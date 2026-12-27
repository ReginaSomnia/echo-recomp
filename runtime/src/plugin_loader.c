#include "plugin_loader.h"
#include "echo_plugin.h"
#include "plat.h"
#include "ue4ss_mini.h"

#include <dirent.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#ifndef ECHO_VERSION
#define ECHO_VERSION "dev"
#endif

#define MAX_PLUGINS 32
#define MAX_PLUGIN_HOOKS 128
#define MAX_PLUGIN_OPTIONS 128

#if defined(_WIN32)
#define PLUGIN_EXT ".dll"
#else
#define PLUGIN_EXT ".so"
#endif

extern const char *echo_fs_mods_dir(void);
extern bool echo_fs_mod_name_enabled(const char *name);

typedef struct {
    void *handle;
    char mod_name[128];
    char name[128];
    char version[32];
    char author[64];
    EchoPluginOnFrameFn on_frame;
    EchoPluginShutdownFn shutdown;
} LoadedPlugin;

typedef struct {
    uint64_t pc;
    EchoDispatchHookFn fn;
} PluginHook;

static pthread_mutex_t g_plugin_mu = PTHREAD_MUTEX_INITIALIZER;
static LoadedPlugin g_plugins[MAX_PLUGINS];
static int g_plugin_count = 0;
static int g_plugin_initialized = 0;

static PluginHook g_hooks[MAX_PLUGIN_HOOKS];
volatile int g_plugin_hook_count = 0;

static EchoPluginOption g_options[MAX_PLUGIN_OPTIONS];
static int g_option_count = 0;
static int g_loading_plugin_index = -1;

static int host_add_toggle(const char *label, const char *desc, int *value, EchoOptionChangedFn on_change) {
    if (!label || !label[0] || !value) return 0;
    pthread_mutex_lock(&g_plugin_mu);
    if (g_option_count >= MAX_PLUGIN_OPTIONS) {
        pthread_mutex_unlock(&g_plugin_mu);
        return 0;
    }
    EchoPluginOption *opt = &g_options[g_option_count++];
    opt->plugin_index = g_loading_plugin_index;
    opt->kind = ECHO_OPT_TOGGLE;
    opt->label = label;
    opt->desc = desc ? desc : "";
    opt->value = value;
    opt->min_val = 0;
    opt->max_val = 1;
    opt->on_change = on_change;
    pthread_mutex_unlock(&g_plugin_mu);
    return 1;
}

static int host_add_slider_int(const char *label, const char *desc, int *value,
                               int min_val, int max_val, EchoOptionChangedFn on_change) {
    if (!label || !label[0] || !value || min_val >= max_val) return 0;
    pthread_mutex_lock(&g_plugin_mu);
    if (g_option_count >= MAX_PLUGIN_OPTIONS) {
        pthread_mutex_unlock(&g_plugin_mu);
        return 0;
    }
    EchoPluginOption *opt = &g_options[g_option_count++];
    opt->plugin_index = g_loading_plugin_index;
    opt->kind = ECHO_OPT_SLIDER_INT;
    opt->label = label;
    opt->desc = desc ? desc : "";
    opt->value = value;
    opt->min_val = min_val;
    opt->max_val = max_val;
    opt->on_change = on_change;
    pthread_mutex_unlock(&g_plugin_mu);
    return 1;
}

static int host_get_uobject_name(uint64_t uobj, char *out, size_t out_cap) {
    return ue4ss_get_object_name(uobj, out, out_cap);
}

static void host_get_uobject_full_name(uint64_t uobj, char *out, size_t out_cap) {
    ue4ss_get_object_full_name(uobj, out, out_cap);
}

static void host_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "[plugin] ");
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fflush(stderr);
}

static int host_mem_read(uint64_t addr, void *dst, size_t size) {
    if (!dst || size == 0) return 0;
    return plat_mem_read((const void *)(uintptr_t)addr, dst, size) ? 1 : 0;
}

static int host_mem_write(uint64_t addr, const void *src, size_t size) {
    if (!src || size == 0) return 0;
    if (size > UINT64_MAX - addr) return 0;
    /* Probe every page in [addr, addr + size) so large cross-page writes fail safely. */
    size_t page = plat_page_size();
    if (page == 0) page = 4096;
    uint8_t probe;
    uint64_t cur = addr;
    uint64_t end = addr + size;
    while (cur < end) {
        if (!plat_mem_read((const void *)(uintptr_t)cur, &probe, 1)) return 0;
        uint64_t next = (cur & ~(uint64_t)(page - 1)) + page;
        cur = (next > cur && next < end) ? next : end;
    }
    if (!plat_mem_read((const void *)(uintptr_t)(end - 1), &probe, 1)) return 0;
    memcpy((void *)(uintptr_t)addr, src, size);
    return 1;
}

static int host_hook_dispatch(uint64_t guest_pc, EchoDispatchHookFn fn) {
    if (!guest_pc || !fn) return 0;
    pthread_mutex_lock(&g_plugin_mu);
    /* Reuse a cleared slot first so repeated hook/unhook doesn't exhaust MAX_PLUGIN_HOOKS. */
    for (int i = 0; i < g_plugin_hook_count; i++) {
        if (__atomic_load_n(&g_hooks[i].fn, __ATOMIC_RELAXED) == NULL) {
            __atomic_store_n(&g_hooks[i].pc, guest_pc, __ATOMIC_RELEASE);
            __atomic_store_n(&g_hooks[i].fn, fn, __ATOMIC_RELEASE);
            pthread_mutex_unlock(&g_plugin_mu);
            LOG("[plugin] hooked rt_dispatch(0x%llx)\n", (unsigned long long)guest_pc);
            return 1;
        }
    }
    if (g_plugin_hook_count >= MAX_PLUGIN_HOOKS) {
        pthread_mutex_unlock(&g_plugin_mu);
        return 0;
    }
    int idx = g_plugin_hook_count;
    g_hooks[idx].pc = guest_pc;
    __atomic_store_n(&g_hooks[idx].fn, fn, __ATOMIC_RELEASE);
    __atomic_store_n(&g_plugin_hook_count, idx + 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_plugin_mu);
    LOG("[plugin] hooked rt_dispatch(0x%llx)\n", (unsigned long long)guest_pc);
    return 1;
}

static int host_unhook_dispatch(uint64_t guest_pc, EchoDispatchHookFn fn) {
    if (!guest_pc || !fn) return 0;
    pthread_mutex_lock(&g_plugin_mu);
    int removed = 0;
    for (int i = 0; i < g_plugin_hook_count; i++) {
        if (g_hooks[i].pc == guest_pc && g_hooks[i].fn == fn) {
            /* Tombstone instead of swapping with last to stay lock-free/race-free for readers. */
            __atomic_store_n(&g_hooks[i].fn, NULL, __ATOMIC_RELEASE);
            removed = 1;
            break;
        }
    }
    pthread_mutex_unlock(&g_plugin_mu);
    return removed;
}

static void *plugin_open(const char *path) {
#if defined(_WIN32)
    return (void *)LoadLibraryA(path);
#else
    return dlopen(path, RTLD_NOW | RTLD_LOCAL);
#endif
}

static void *plugin_sym(void *handle, const char *sym) {
#if defined(_WIN32)
    return (void *)GetProcAddress((HMODULE)handle, sym);
#else
    return dlsym(handle, sym);
#endif
}

static const char *plugin_last_err(void) {
#if defined(_WIN32)
    static char buf[64];
    snprintf(buf, sizeof buf, "Win32 error %lu", (unsigned long)GetLastError());
    return buf;
#else
    const char *e = dlerror();
    return e ? e : "unknown error";
#endif
}

static void plugin_close(void *handle) {
#if defined(_WIN32)
    FreeLibrary((HMODULE)handle);
#else
    dlclose(handle);
#endif
}

static bool has_plugin_ext(const char *name) {
    size_t len = strlen(name);
    size_t elen = strlen(PLUGIN_EXT);
    if (len <= elen) return false;
#if defined(_WIN32)
    return strcasecmp(name + len - elen, PLUGIN_EXT) == 0;
#else
    return strcmp(name + len - elen, PLUGIN_EXT) == 0;
#endif
}

static EchoHostAPI g_host_api;

static void try_load_plugin(const char *mod_name, const char *path) {
    if (g_plugin_count >= MAX_PLUGINS) return;
    void *h = plugin_open(path);
    if (!h) {
        LOG("[plugin] failed to load %s: %s\n", path, plugin_last_err());
        return;
    }
    EchoPluginInitFn init_fn = (EchoPluginInitFn)plugin_sym(h, "echo_plugin_init");
    if (!init_fn) {
        LOG("[plugin] skipping %s: missing echo_plugin_init\n", path);
        plugin_close(h);
        return;
    }
    EchoPluginInfo info;
    memset(&info, 0, sizeof info);
    info.abi = ECHO_PLUGIN_ABI;
    int opt_start = g_option_count;
    g_loading_plugin_index = g_plugin_count;
    int rc = init_fn(&g_host_api, &info);
    g_loading_plugin_index = -1;
    if (rc != 0 || info.abi != ECHO_PLUGIN_ABI) {
        g_option_count = opt_start;
        LOG("[plugin] rejected %s (rc=%d, abi=%u, expected=%u)\n",
            path, rc, info.abi, (unsigned)ECHO_PLUGIN_ABI);
        plugin_close(h);
        return;
    }

    LoadedPlugin *p = &g_plugins[g_plugin_count++];
    memset(p, 0, sizeof *p);
    p->handle = h;
    snprintf(p->mod_name, sizeof p->mod_name, "%s", mod_name);
    snprintf(p->name, sizeof p->name, "%s", (info.name && info.name[0]) ? info.name : mod_name);
    snprintf(p->version, sizeof p->version, "%s", (info.version && info.version[0]) ? info.version : "0.0.0");
    snprintf(p->author, sizeof p->author, "%s", info.author ? info.author : "");
    p->on_frame = (EchoPluginOnFrameFn)plugin_sym(h, "echo_plugin_on_frame");
    p->shutdown = (EchoPluginShutdownFn)plugin_sym(h, "echo_plugin_shutdown");

    LOG("[plugin] loaded '%s' v%s from mod '%s' (%s)\n", p->name, p->version, p->mod_name, path);
}

void plugin_loader_init(void) {
    pthread_mutex_lock(&g_plugin_mu);
    if (g_plugin_initialized) {
        pthread_mutex_unlock(&g_plugin_mu);
        return;
    }
    g_plugin_initialized = 1;
    pthread_mutex_unlock(&g_plugin_mu);

    const char *env = getenv("ECHO_PLUGINS");
    if (env && env[0] == '0') {
        LOG("[plugin] disabled via ECHO_PLUGINS=0\n");
        return;
    }

    const char *data = getenv("NIER_DATA");
    const char *mods_dir = echo_fs_mods_dir();
    if (!mods_dir || !mods_dir[0]) return;

    g_host_api.abi = ECHO_PLUGIN_ABI;
    g_host_api.echo_version = ECHO_VERSION;
    g_host_api.data_dir = (data && data[0]) ? data : ".";
    g_host_api.mods_dir = mods_dir;
    g_host_api.log = host_log;
    g_host_api.mem_read = host_mem_read;
    g_host_api.mem_write = host_mem_write;
    g_host_api.hook_dispatch = host_hook_dispatch;
    g_host_api.unhook_dispatch = host_unhook_dispatch;
    g_host_api.add_toggle = host_add_toggle;
    g_host_api.add_slider_int = host_add_slider_int;
    g_host_api.get_uobject_name = host_get_uobject_name;
    g_host_api.get_uobject_full_name = host_get_uobject_full_name;

    DIR *d = opendir(mods_dir);
    if (!d) return;

    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        if (strcasecmp(de->d_name, "shared") == 0) continue;
        if (!echo_fs_mod_name_enabled(de->d_name)) continue;

        char pdir[1200];
        snprintf(pdir, sizeof pdir, "%s/%s/plugin", mods_dir, de->d_name);
        struct stat st;
        if (stat(pdir, &st) != 0 || !S_ISDIR(st.st_mode)) continue;

        DIR *pd = opendir(pdir);
        if (!pd) continue;
        struct dirent *pe;
        while ((pe = readdir(pd)) != NULL) {
            if (pe->d_name[0] == '.') continue;
            if (!has_plugin_ext(pe->d_name)) continue;
            char full[1500];
            snprintf(full, sizeof full, "%s/%s", pdir, pe->d_name);
            try_load_plugin(de->d_name, full);
        }
        closedir(pd);
    }
    closedir(d);

    if (g_plugin_count > 0) {
        LOG("[plugin] %d native plugin(s) active (%d dispatch hooks)\n", g_plugin_count, g_plugin_hook_count);
    }
}

int plugin_on_dispatch(Cpu *c, uint64_t pc, GuestFn orig_fn) {
    int count = __atomic_load_n(&g_plugin_hook_count, __ATOMIC_ACQUIRE);
    for (int i = 0; i < count; i++) {
        EchoDispatchHookFn fn = __atomic_load_n(&g_hooks[i].fn, __ATOMIC_ACQUIRE);
        if (fn && __atomic_load_n(&g_hooks[i].pc, __ATOMIC_ACQUIRE) == pc) {
            if (fn((struct Cpu *)c, pc, (void (*)(struct Cpu *))orig_fn)) {
                return 1;
            }
        }
    }
    return 0;
}

void plugin_loader_tick(uint64_t t_ns) {
    for (int i = 0; i < g_plugin_count; i++) {
        if (g_plugins[i].on_frame) {
            g_plugins[i].on_frame(t_ns);
        }
    }
}

void plugin_loader_shutdown(void) {
    for (int i = g_plugin_count - 1; i >= 0; i--) {
        if (g_plugins[i].shutdown) {
            g_plugins[i].shutdown();
        }
    }
}

int plugin_loader_count(void) { return g_plugin_count; }
const char *plugin_loader_name(int index) {
    return (index >= 0 && index < g_plugin_count) ? g_plugins[index].name : "";
}
const char *plugin_loader_version(int index) {
    return (index >= 0 && index < g_plugin_count) ? g_plugins[index].version : "";
}
const char *plugin_loader_mod_name(int index) {
    return (index >= 0 && index < g_plugin_count) ? g_plugins[index].mod_name : "";
}

int plugin_loader_option_count(void) { return g_option_count; }
const EchoPluginOption *plugin_loader_option_get(int index) {
    return (index >= 0 && index < g_option_count) ? &g_options[index] : NULL;
}
