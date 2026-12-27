#ifndef ECHO_PLUGIN_H
#define ECHO_PLUGIN_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Public C ABI for echo-recomp native plugins (.so on Linux, .dll on Windows).
 *
 * Placement:
 *   $ECHO_MODS_DIR/<mod_name>/plugin/<anything>.so   (Linux)
 *   $ECHO_MODS_DIR/<mod_name>/plugin/<anything>.dll  (Windows)
 *
 * Disable per mod via $NIER_DATA/disabled_mods.txt or F1 -> Mods, or globally
 * with ECHO_PLUGINS=0.
 *
 * Required export:
 *   int echo_plugin_init(const EchoHostAPI *host, EchoPluginInfo *out_info);
 *   Return 0 on success, non-zero to abort loading this plugin.
 *
 * Optional exports:
 *   void echo_plugin_on_frame(uint64_t monotonic_ns);
 *   void echo_plugin_shutdown(void);
 */

#define ECHO_PLUGIN_ABI 1

#if defined(_WIN32)
#define ECHO_PLUGIN_EXPORT __declspec(dllexport)
#else
#define ECHO_PLUGIN_EXPORT __attribute__((visibility("default")))
#endif

struct Cpu;

/* Called when a hooked indirect rt_dispatch() target executes.
 * Return 1 if the plugin handled the call (and called orig_fn if desired).
 * Return 0 to fall through to the original guest function. */
typedef int (*EchoDispatchHookFn)(struct Cpu *cpu, uint64_t guest_pc,
                                  void (*orig_fn)(struct Cpu *cpu));

typedef struct EchoPluginInfo {
    uint32_t abi;              /* Set to ECHO_PLUGIN_ABI */
    const char *name;          /* Display name (static string) */
    const char *version;       /* Semantic version string */
    const char *author;        /* Optional author string */
    const char *description;   /* Optional short description */
} EchoPluginInfo;

typedef struct EchoHostAPI {
    uint32_t abi;              /* ECHO_PLUGIN_ABI */
    const char *echo_version;  /* Host version string (e.g. "v0.6.2") */
    const char *data_dir;      /* $NIER_DATA path */
    const char *mods_dir;      /* $ECHO_MODS_DIR / $NIER_DATA/mods path */

    /* Formatted host log output (same stream as echo-recomp logs). */
    void (*log)(const char *fmt, ...);

    /* Crash-safe read from guest/host virtual address space. Returns 1 on success. */
    int (*mem_read)(uint64_t addr, void *dst, size_t size);

    /* Write bytes into guest address space after checking readability/mapping. Returns 1 on success. */
    int (*mem_write)(uint64_t addr, const void *src, size_t size);

    /* Register an indirect rt_dispatch() hook for a guest function PC.
     * Note: intercepts virtual calls, function pointers, ProcessEvent, FUNC_Native, and HLE calls.
     * Returns 1 on success, 0 if hook table is full or arguments invalid. */
    int (*hook_dispatch)(uint64_t guest_pc, EchoDispatchHookFn fn);

    /* Unregister a previously registered hook. Returns 1 if removed. */
    int (*unhook_dispatch)(uint64_t guest_pc, EchoDispatchHookFn fn);
} EchoHostAPI;

typedef int (*EchoPluginInitFn)(const EchoHostAPI *host, EchoPluginInfo *out_info);
typedef void (*EchoPluginOnFrameFn)(uint64_t monotonic_ns);
typedef void (*EchoPluginShutdownFn)(void);

#ifdef __cplusplus
}
#endif

#endif /* ECHO_PLUGIN_H */
