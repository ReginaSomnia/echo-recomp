// The game is AArch64 Linux-like code: its long, size_t and pointers are 64 bits, whatever the host's long is.
#include <pthread.h>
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

// hle_libc.c calls back into the game for qsort and friends. Nothing here gets that far.
void rt_dispatch(Cpu *c) {
    (void)c;
}

static Cpu g_cpu;

static uint64_t call(const char *name, uint64_t x0, uint64_t x1, uint64_t x2) {
    HostFn fn = hle_lookup_impl(name);
    if (!fn) {
        printf("FAIL no HLE function named %s\n", name);
        g_failed = 1;
        return 0;
    }
    g_cpu.x[0] = x0;
    g_cpu.x[1] = x1;
    g_cpu.x[2] = x2;
    fn(&g_cpu);
    return g_cpu.x[0];
}

static uint64_t str(const char *s) {
    return (uint64_t)(uintptr_t)s;
}

static void test_number_parsing(void) {
    CHECK((int64_t)call("strtol", str("9000000000"), 0, 10) == 9000000000ll);
    CHECK((int64_t)call("strtol", str("-9000000000"), 0, 10) == -9000000000ll);
    CHECK(call("strtoul", str("ffffffffff"), 0, 16) == 0xffffffffffull);
    CHECK((int64_t)call("atol", str("-9000000000"), 0, 0) == -9000000000ll);
    char *end = NULL;
    CHECK(call("strtoul", str("123456789012 rest"), (uint64_t)(uintptr_t)&end, 10) == 123456789012ull);
    CHECK(end && !strcmp(end, " rest"));
}

static const char *format5(const char *fmt, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e) {
    static char out[128];
    memset(out, 0, sizeof out);
    g_cpu.x[3] = a;
    g_cpu.x[4] = b;
    g_cpu.x[5] = c;
    g_cpu.x[6] = d;
    g_cpu.x[7] = e;
    call("snprintf", (uint64_t)(uintptr_t)out, sizeof out, str(fmt));
    return out;
}

static void test_formatting(void) {
    uint64_t big = 9000000000ull;
    CHECK(!strcmp(format5("%ld|%lu|%lx|%zu|%d", (uint64_t)-(int64_t)big, big, big, big, (uint64_t)-7),
                  "-9000000000|9000000000|218711a00|9000000000|-7"));
    CHECK(!strcmp(format5("%lld|%12ld|%-12lu|%s|%jd", big, big, big, str("text"), big),
                  "9000000000|  9000000000|9000000000  |text|9000000000"));
    CHECK(!strcmp(format5("%hd|%u|%c|%td|%%", 0x1ffff, 0xffffffffull, 'x', big, 0), "-1|4294967295|x|9000000000|%"));
}

static void test_aligned_blocks(void) {
    uint8_t *p = (uint8_t *)(uintptr_t)call("multimedia_AllocAlign", 1000, 4096, 0);
    CHECK(p != NULL && ((uintptr_t)p & 4095) == 0 && p[0] == 0 && p[999] == 0);
    if (!p) return;
    for (int i = 0; i < 1000; i++) p[i] = (uint8_t)i;
    uint8_t *q = (uint8_t *)(uintptr_t)call("multimedia_Realloc", (uint64_t)(uintptr_t)p, 100000, 0);
    CHECK(q != NULL && q[1] == 1 && q[999] == (uint8_t)999);
    call("multimedia_Free", (uint64_t)(uintptr_t)q, 0, 0);

    // The same Free and Realloc get the blocks of the plain Alloc too
    for (int round = 0; round < 200; round++) {
        uint8_t *plain = (uint8_t *)(uintptr_t)call("multimedia_Alloc", 100 + round, 0, 0);
        if (!plain || plain[0] != 0 || plain[99] != 0) {
            CHECK(!"multimedia_Alloc gives a zeroed block");
            return;
        }
        memset(plain, 0x5a, 100);
        if (round % 2) {
            plain = (uint8_t *)(uintptr_t)call("multimedia_Realloc", (uint64_t)(uintptr_t)plain, 50000, 0);
            if (!plain || plain[0] != 0x5a || plain[99] != 0x5a) {
                CHECK(!"multimedia_Realloc keeps the bytes of a plain block");
                return;
            }
        }
        call("multimedia_Free", (uint64_t)(uintptr_t)plain, 0, 0);
    }
    CHECK(call("multimedia_Alloc", 0, 0, 0) != 0);
}

static void *seed_42(void *arg) {
    call("srand", 42, 0, 0);
    return arg;
}

static void test_rand(void) {
    call("srand", 42, 0, 0);
    uint64_t first = call("rand", 0, 0, 0);
    int above_15_bits = 0;
    for (int i = 0; i < 1000; i++) {
        uint64_t v = call("rand", 0, 0, 0);
        if (v > 0x7fffffffull) {
            CHECK(!"rand stays within 31 bits");
            return;
        }
        above_15_bits += v > 32767;
    }
    // The game was built with RAND_MAX = 2^31 - 1. A host rand() of 15 bits would look like values near 0 to it
    CHECK(above_15_bits > 900);
    // One seed for the whole process, like the game's libc: seeding on another thread counts here too
    pthread_t other;
    if (pthread_create(&other, NULL, seed_42, NULL) != 0) {
        CHECK(!"thread started");
        return;
    }
    pthread_join(other, NULL);
    CHECK(call("rand", 0, 0, 0) == first);
}

int main(void) {
    test_rand();
    test_number_parsing();
    test_formatting();
    test_aligned_blocks();
    printf("%s\n", g_failed ? "hle_libc_test FAILED" : "hle_libc_test passed");
    return g_failed;
}
