#include "plat.h"

#include <errno.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <windows.h>

void *plat_mem_reserve(void *addr, size_t size) {
    void *p = VirtualAlloc(addr, size, MEM_RESERVE, PAGE_NOACCESS);
    // VirtualAlloc rounds addr down to a 64 KB boundary instead of failing.
    if (p && addr && p != addr) {
        VirtualFree(p, 0, MEM_RELEASE);
        return NULL;
    }
    return p;
}

bool plat_mem_commit(void *addr, size_t size) {
    if (!size) return true;
    return VirtualAlloc(addr, size, MEM_COMMIT, PAGE_READWRITE) != NULL;
}

bool plat_mem_decommit(void *addr, size_t size) {
    // Size 0 would mean "the whole reservation" to VirtualFree.
    if (!size) return true;
    return VirtualFree(addr, size, MEM_DECOMMIT) != 0;
}

bool plat_mem_release(void *addr, size_t size) {
    (void)size;
    return VirtualFree(addr, 0, MEM_RELEASE) != 0;
}

void *plat_mem_alloc(size_t size) {
    return VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
}

// Windows counts the whole block against RAM + pagefile when it's committed, there's no mmap(MAP_NORESERVE).
// Pages still only take real memory once they're written.
void *plat_mem_alloc_lazy(size_t size) {
    return VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
}

bool plat_mem_zero(void *addr, size_t size) {
    // Decommitting and committing again would be shorter, but in between the range is gone for any thread that
    // reads it, which Linux's mmap over the range never does. So pages that are in use are cleared where they are.
    uint8_t *p = addr, *end = p + size;
    while (p < end) {
        MEMORY_BASIC_INFORMATION info;
        if (!VirtualQuery(p, &info, sizeof info)) return false;
        uint8_t *part_end = (uint8_t *)info.BaseAddress + info.RegionSize;
        if (part_end > end) part_end = end;
        size_t part = (size_t)(part_end - p);
        if (info.State != MEM_COMMIT) {
            if (!VirtualAlloc(p, part, MEM_COMMIT, PAGE_READWRITE)) return false;
        } else {
            DWORD old;
            if (info.Protect != PAGE_READWRITE && !VirtualProtect(p, part, PAGE_READWRITE, &old)) return false;
            memset(p, 0, part);
            // Windows can take the physical memory back now. What a later read finds is "the old bytes or zeros",
            // and both are zeros here.
            VirtualAlloc(p, part, MEM_RESET, PAGE_READWRITE);
        }
        p = part_end;
    }
    return true;
}

bool plat_mem_read(const void *src, void *dst, size_t size) {
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), src, dst, size, &got) && got == size;
}

size_t plat_page_size(void) {
    static size_t page;
    if (!page) {
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        page = si.dwPageSize;
    }
    return page;
}

// free() can't release an aligned block on Windows, so these keep where the real malloc block starts,
// and how many bytes were asked for, right in front of the pointer they hand out.
typedef struct {
    void *base;
    size_t size;
    size_t align;
} AlignedHeader;

void *plat_aligned_alloc(size_t align, size_t size) {
    if (align < 16) align = 16;
    if (align & (align - 1)) return NULL;
    // The game picks the size: one that wraps around here would get a block far smaller than it asked for.
    if (align > SIZE_MAX - sizeof(AlignedHeader) || size > SIZE_MAX - sizeof(AlignedHeader) - align) return NULL;
    uint8_t *base = malloc(size + align + sizeof(AlignedHeader));
    if (!base) return NULL;
    uintptr_t user = ((uintptr_t)base + sizeof(AlignedHeader) + align - 1) & ~(uintptr_t)(align - 1);
    AlignedHeader *h = (AlignedHeader *)user - 1;
    h->base = base;
    h->size = size;
    h->align = align;
    return (void *)user;
}

void *plat_aligned_zalloc(size_t size) {
    void *p = plat_aligned_alloc(16, size);
    if (p) memset(p, 0, size);
    return p;
}

void *plat_aligned_realloc(void *ptr, size_t size) {
    if (!ptr) return plat_aligned_alloc(16, size);
    AlignedHeader *old_h = (AlignedHeader *)ptr - 1;
    size_t align = old_h->align >= 16 ? old_h->align : 16;
    void *fresh = plat_aligned_alloc(align, size);
    if (!fresh) return NULL;
    size_t old_size = old_h->size;
    memcpy(fresh, ptr, old_size < size ? old_size : size);
    plat_aligned_free(ptr);
    return fresh;
}

void plat_aligned_free(void *ptr) {
    if (ptr) free(((AlignedHeader *)ptr - 1)->base);
}

// Forward slashes, like every path the runtime builds itself.
bool plat_exe_path(char *out, size_t out_size) {
    if (!out || !out_size) return false;
    DWORD n = GetModuleFileNameA(NULL, out, (DWORD)out_size);
    if (n == 0 || n >= out_size) {
        out[0] = '\0';
        return false;
    }
    for (char *p = out; *p; p++) {
        if (*p == '\\') *p = '/';
    }
    return true;
}

bool plat_exe_dir(char *out, size_t out_size) {
    if (!plat_exe_path(out, out_size)) return false;
    char *slash = strrchr(out, '/');
    if (!slash) return false;
    *slash = '\0';
    return true;
}

// One argument, quoted the way CommandLineToArgvW and the C runtime read it back:
// a run of backslashes is only special before a quote, where each one has to be doubled.
static size_t quote_arg(const char *arg, char *out) {
    size_t n = 0;
    bool plain = arg[0] && !strpbrk(arg, " \t\"");
    if (plain) {
        n = strlen(arg);
        if (out) memcpy(out, arg, n);
        return n;
    }
#define PUT(ch) do { if (out) out[n] = (ch); n++; } while (0)
    PUT('"');
    for (const char *p = arg;; p++) {
        size_t slashes = 0;
        while (*p == '\\') {
            slashes++;
            p++;
        }
        if (!*p) {
            for (size_t i = 0; i < slashes * 2; i++) PUT('\\');
            break;
        }
        if (*p == '"') {
            for (size_t i = 0; i < slashes * 2 + 1; i++) PUT('\\');
        } else {
            for (size_t i = 0; i < slashes; i++) PUT('\\');
        }
        PUT(*p);
    }
    PUT('"');
#undef PUT
    return n;
}

void plat_restart(char **argv) {
    char exe[MAX_PATH * 4];
    DWORD got = GetModuleFileNameA(NULL, exe, sizeof exe);
    if (!argv || !argv[0] || got == 0 || got >= sizeof exe) {
        errno = ENOENT;
        return;
    }

    size_t len = 0;
    for (char **a = argv; *a; a++) len += quote_arg(*a, NULL) + 1;
    char *cmd = malloc(len + 1);
    if (!cmd) {
        errno = ENOMEM;
        return;
    }
    size_t pos = 0;
    for (char **a = argv; *a; a++) {
        if (pos) cmd[pos++] = ' ';
        pos += quote_arg(*a, cmd + pos);
    }
    cmd[pos] = '\0';

    // The new process gets this one's standard input and outputs and no other open file, so nothing it never
    // asked for stays open (or locked) for as long as it runs.
    HANDLE std[3] = {GetStdHandle(STD_INPUT_HANDLE), GetStdHandle(STD_OUTPUT_HANDLE), GetStdHandle(STD_ERROR_HANDLE)};
    HANDLE keep[3];
    DWORD kept = 0;
    for (int i = 0; i < 3; i++) {
        DWORD flags;
        bool seen = false;
        for (DWORD k = 0; k < kept; k++) seen = seen || keep[k] == std[i];
        if (seen || !std[i] || std[i] == INVALID_HANDLE_VALUE) continue;
        if (GetHandleInformation(std[i], &flags) && (flags & HANDLE_FLAG_INHERIT)) keep[kept++] = std[i];
    }
    STARTUPINFOEXA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.StartupInfo.cb = sizeof si;
    SIZE_T list_size = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &list_size);
    LPPROC_THREAD_ATTRIBUTE_LIST list = kept ? malloc(list_size) : NULL;
    if (list && !(InitializeProcThreadAttributeList(list, 1, 0, &list_size) &&
                  UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, keep, kept * sizeof keep[0],
                                            NULL, NULL))) {
        free(list);
        list = NULL;
    }
    si.lpAttributeList = list;
    if (!CreateProcessA(exe, cmd, NULL, NULL, list != NULL, list ? EXTENDED_STARTUPINFO_PRESENT : 0, NULL, NULL,
                        &si.StartupInfo, &pi)) {
        DWORD err = GetLastError();
        free(list);
        free(cmd);
        errno = err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND ? ENOENT
              : err == ERROR_ACCESS_DENIED ? EACCES
              : EIO;
        return;
    }
    // Like execv: this process stops here, no exit handlers run.
    TerminateProcess(GetCurrentProcess(), 0);
}

int plat_guest_errno(int host_errno) {
    // Only what the thread calls can return. The rest of them have the same number on both systems.
    switch (host_errno) {
    case EDEADLK: return 35;
    case ENOSYS: return 38;
    case ENOTSUP: return 95;
    case ETIMEDOUT: return 110;
    case EOWNERDEAD: return 130;
    case ENOTRECOVERABLE: return 131;
    default: return host_errno;
    }
}

// The generator of musl, the C library the game's own one comes from.
static _Atomic uint64_t g_rand_state;

int plat_guest_rand(void) {
    uint64_t cur = atomic_load(&g_rand_state);
    uint64_t next;
    do {
        next = 6364136223846793005ull * cur + 1;
    } while (!atomic_compare_exchange_weak(&g_rand_state, &cur, next));
    return (int)(next >> 33);
}

void plat_guest_srand(unsigned seed) {
    atomic_store(&g_rand_state, (uint64_t)seed - 1);
}

// Declared in rt.h, next to FATAL().
static char g_fatal_text[512];

void plat_note_fatal(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_fatal_text, sizeof g_fatal_text, fmt, ap);
    va_end(ap);
    size_t len = strlen(g_fatal_text);
    while (len > 0 && (g_fatal_text[len - 1] == '\n' || g_fatal_text[len - 1] == '\r')) g_fatal_text[--len] = '\0';
}

const char *plat_fatal_text(void) {
    return g_fatal_text;
}
