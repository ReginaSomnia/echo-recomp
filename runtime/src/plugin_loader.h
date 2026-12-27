#ifndef ECHO_PLUGIN_LOADER_H
#define ECHO_PLUGIN_LOADER_H

#include <stdint.h>
#include "rt.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Fast flag checked in rt_dispatch() — 0 when no native plugin hooks are registered. */
extern volatile int g_plugin_hook_count;

/* Scan $NIER_DATA/mods/<mod>/plugin/ and load enabled native plugins (.so / .dll).
 * Safe to call when no plugins exist or when ECHO_PLUGINS=0. */
void plugin_loader_init(void);

/* Called from rt_dispatch() only when g_plugin_hook_count > 0.
 * Returns 1 if a plugin hook handled the call, 0 to continue to orig_fn. */
int plugin_on_dispatch(Cpu *c, uint64_t pc, GuestFn orig_fn);

/* Called periodically from hid_poll_locked(). */
void plugin_loader_tick(uint64_t t_ns);

/* Invoke optional echo_plugin_shutdown() on all loaded plugins. */
void plugin_loader_shutdown(void);

/* Metadata accessors for the F1 -> Mods overlay. */
int plugin_loader_count(void);
const char *plugin_loader_name(int index);
const char *plugin_loader_version(int index);
const char *plugin_loader_mod_name(int index);

#ifdef __cplusplus
}
#endif

#endif /* ECHO_PLUGIN_LOADER_H */
