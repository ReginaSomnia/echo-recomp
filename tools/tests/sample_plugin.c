#include "echo_plugin.h"

/* Minimal example native plugin for echo-recomp.
 *
 * Build on Linux:
 *   clang -shared -fPIC -O2 -Iruntime/src tools/tests/sample_plugin.c -o sample_plugin.so
 *
 * Install into:
 *   $NIER_DATA/mods/SamplePlugin/plugin/sample_plugin.so
 */

static const EchoHostAPI *g_host = NULL;
static int g_enabled = 1;
static int g_strength = 50;

static void on_enabled_changed(int v) {
    if (g_host) g_host->log("Sample Plugin toggle changed: %d\n", v);
}

static void on_strength_changed(int v) {
    if (g_host) g_host->log("Sample Plugin slider changed: %d\n", v);
}

static int sample_hook(struct Cpu *cpu, uint64_t guest_pc, void (*orig_fn)(struct Cpu *cpu)) {
    (void)guest_pc;
    orig_fn(cpu);
    return 1;
}

ECHO_PLUGIN_EXPORT int echo_plugin_init(const EchoHostAPI *host, EchoPluginInfo *out_info) {
    if (!host || host->abi != ECHO_PLUGIN_ABI || !out_info) return 1;
    g_host = host;

    out_info->abi = ECHO_PLUGIN_ABI;
    out_info->name = "Sample Plugin";
    out_info->version = "0.1.0";
    out_info->author = "echo-recomp";
    out_info->description = "Minimal ABI v1 example native plugin.";

    g_host->log("Sample Plugin initialized (host=%s, data_dir=%s)\n",
                g_host->echo_version, g_host->data_dir);

    g_host->add_toggle("Enable Sample Feature", "Demonstrates a plugin-registered F1 toggle.",
                       &g_enabled, on_enabled_changed);
    g_host->add_slider_int("Sample Strength", "Demonstrates a plugin-registered F1 integer slider.",
                           &g_strength, 0, 100, on_strength_changed);

    /* Example: register a hook on an indirect rt_dispatch target if desired:
     * g_host->hook_dispatch(0x7101472d10ull, sample_hook); */
    (void)sample_hook;
    return 0;
}

ECHO_PLUGIN_EXPORT void echo_plugin_on_frame(uint64_t monotonic_ns) {
    (void)monotonic_ns;
}

ECHO_PLUGIN_EXPORT void echo_plugin_shutdown(void) {
    if (g_host) g_host->log("Sample Plugin shutting down\n");
}
