#include "hle.h"
#include <string.h>

#ifdef _WIN32
// The 2 markers hle.h talks about: every HLE_FUNC entry of the program is between them.
__attribute__((used, section("hle$a"))) static const HleImplEntry hle_impls_before = {NULL, NULL};
__attribute__((used, section("hle$z"))) static const HleImplEntry hle_impls_after = {NULL, NULL};
#define HLE_IMPLS_START (&hle_impls_before + 1)
#define HLE_IMPLS_STOP (&hle_impls_after)
#else
extern const HleImplEntry __start_hle_impls[] __attribute__((weak));
extern const HleImplEntry __stop_hle_impls[] __attribute__((weak));
#define HLE_IMPLS_START __start_hle_impls
#define HLE_IMPLS_STOP __stop_hle_impls
#endif

HostFn hle_lookup_impl(const char *name) {
    if (!HLE_IMPLS_START || !HLE_IMPLS_STOP) return NULL;
    const HleImplEntry *start = HLE_IMPLS_START, *stop = HLE_IMPLS_STOP;
    __asm__("" : "+r"(start), "+r"(stop));
    for (const HleImplEntry *p = start; p < stop; p++) {
        if (p->name && !strcmp(p->name, name)) return p->fn;
    }
    return NULL;
}

size_t hle_impl_count(void) {
    if (!HLE_IMPLS_START || !HLE_IMPLS_STOP) return 0;
    const HleImplEntry *start = HLE_IMPLS_START, *stop = HLE_IMPLS_STOP;
    __asm__("" : "+r"(start), "+r"(stop));
    size_t count = 0;
    for (const HleImplEntry *p = start; p < stop; p++) {
        if (p->name) count++;
    }
    return count;
}
