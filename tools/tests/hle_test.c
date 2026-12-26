// The HLE_FUNC entries of every source file have to end up in one table that hle_lookup_impl can walk.
#include <stdio.h>
#include <string.h>

#include "hle.h"

static int g_failed;

#define CHECK(cond)                                                    \
    do {                                                               \
        if (cond) {                                                    \
            printf("ok   %s\n", #cond);                                \
        } else {                                                       \
            printf("FAIL %s (%s:%d)\n", #cond, __FILE__, __LINE__);    \
            g_failed = 1;                                              \
        }                                                              \
    } while (0)

HLE_FUNC("test_alpha", test_alpha) { c->x[0] = 1; }
HLE_FUNC("test_beta", test_beta) { c->x[0] = 2; }

static uint64_t call(const char *name) {
    static Cpu cpu;
    HostFn fn = hle_lookup_impl(name);
    if (!fn) return 0;
    memset(&cpu, 0, sizeof cpu);
    fn(&cpu);
    return cpu.x[0];
}

int main(void) {
    CHECK(hle_impl_count() == 3);
    CHECK(call("test_alpha") == 1);
    CHECK(call("test_beta") == 2);
    // Registered from hle_test_other.c
    CHECK(call("test_gamma") == 3);
    CHECK(hle_lookup_impl("test_missing") == NULL);
    CHECK(hle_lookup_impl("") == NULL);
    printf("%s\n", g_failed ? "hle_test FAILED" : "hle_test passed");
    return g_failed;
}
