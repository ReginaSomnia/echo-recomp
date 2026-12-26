#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "plat.h"

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#endif

#define GUEST_LO   0x7100000000ull
#define GUEST_SIZE 0x0200000000ull

static int g_failed;

#define CHECK(cond)                                                    \
    do {                                                               \
        if (cond) {                                                    \
            printf("ok    %s\n", #cond);                               \
        } else {                                                       \
            printf("FAIL  %s (line %d)\n", #cond, __LINE__);           \
            g_failed++;                                                \
        }                                                              \
    } while (0)

/* Memory this process has promised to back, in MB. Reserving address space must not move it. */
static uint64_t committed_mb(void) {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS pmc;
    if (!GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc)) return 0;
    return (uint64_t)pmc.PagefileUsage >> 20;
#else
    return 0;
#endif
}

static void test_guest_window(void) {
    uint8_t *lo = (uint8_t *)(uintptr_t)GUEST_LO;
    uint64_t before = committed_mb();
    CHECK(plat_mem_reserve(lo, GUEST_SIZE) == lo);
    CHECK(committed_mb() < before + 16);
    CHECK(plat_mem_reserve(lo, GUEST_SIZE) == NULL);

    uint8_t probe[16];
    CHECK(!plat_mem_read(lo + 0x1000, probe, sizeof probe));

    uint8_t *block = lo + 0x60000000;
    CHECK(plat_mem_commit(block, 1 << 20));
    memset(block, 0xAB, 1 << 20);
    memset(probe, 0, sizeof probe);
    CHECK(plat_mem_read(block + 0x800, probe, sizeof probe));
    CHECK(probe[0] == 0xAB && probe[15] == 0xAB);

    CHECK(plat_mem_zero(block, 1 << 16));
    CHECK(block[0] == 0 && block[(1 << 16) - 1] == 0);
    CHECK(block[1 << 16] == 0xAB);
    // Also where nothing was committed yet, and across the edge of what was
    uint8_t *fresh = lo + 0x70000000;
    CHECK(plat_mem_zero(fresh, 1 << 16));
    CHECK(fresh[0] == 0 && fresh[(1 << 16) - 1] == 0);
    fresh[0] = 0xCD;
    CHECK(plat_mem_zero(fresh, 1 << 17));
    CHECK(fresh[0] == 0 && fresh[(1 << 17) - 1] == 0);
    CHECK(plat_mem_decommit(fresh, 1 << 17));

    CHECK(plat_mem_decommit(block, 1 << 20));
    CHECK(!plat_mem_read(block, probe, sizeof probe));
    CHECK(plat_mem_release(lo, GUEST_SIZE));
    CHECK(plat_mem_reserve(lo, GUEST_SIZE) == lo);
    CHECK(plat_mem_release(lo, GUEST_SIZE));
}

static volatile int g_reader_stop;

static void *read_block(void *arg) {
    volatile uint8_t *block = arg;
    uintptr_t sum = 0;
    while (!g_reader_stop) {
        for (size_t i = 0; i < (1 << 16); i += 4096) sum += block[i];
    }
    return (void *)sum;
}

// Another thread can read the range while it's zeroed: it gets old bytes or zeros, never a fault
static void test_zero_with_reader(void) {
    uint8_t *block = plat_mem_alloc(1 << 16);
    CHECK(block != NULL);
    if (!block) return;
    pthread_t reader;
    g_reader_stop = 0;
    CHECK(pthread_create(&reader, NULL, read_block, block) == 0);
    bool ok = true;
    for (int i = 0; i < 20000 && ok; i++) {
        block[i % (1 << 16)] = 0xAB;
        ok = plat_mem_zero(block, 1 << 16);
    }
    g_reader_stop = 1;
    pthread_join(reader, NULL);
    CHECK(ok);
    CHECK(block[0] == 0 && block[(1 << 16) - 1] == 0);
    CHECK(plat_mem_release(block, 1 << 16));
}

static void test_blocks(void) {
    size_t page = plat_page_size();
    CHECK(page >= 4096 && (page & (page - 1)) == 0);

    uint8_t *a = plat_mem_alloc(3 << 20);
    CHECK(a != NULL);
    if (a) {
        CHECK(a[0] == 0 && a[(3 << 20) - 1] == 0);
        a[(3 << 20) - 1] = 7;
        CHECK(plat_mem_release(a, 3 << 20));
    }

    uint8_t *lazy = plat_mem_alloc_lazy(64 << 20);
    CHECK(lazy != NULL);
    if (lazy) {
        lazy[(64 << 20) - 1] = 9;
        CHECK(lazy[0] == 0 && lazy[(64 << 20) - 1] == 9);
        CHECK(plat_mem_release(lazy, 64 << 20));
    }

    uint8_t *region = plat_mem_reserve(NULL, 256 << 20);
    CHECK(region != NULL);
    if (region) {
        uint8_t probe[8];
        CHECK(!plat_mem_read(region, probe, sizeof probe));
        CHECK(plat_mem_commit(region + (16 << 20), 1 << 20));
        region[(16 << 20) + 5] = 3;
        CHECK(plat_mem_read(region + (16 << 20), probe, sizeof probe) && probe[5] == 3);
        CHECK(plat_mem_release(region, 256 << 20));
    }
}

static void test_aligned_heap(void) {
    // The zeroed kind goes through the same realloc and free
    uint8_t *z = plat_aligned_zalloc(1000);
    CHECK(z != NULL && ((uintptr_t)z & 15) == 0);
    if (z) {
        int zeroed = 1;
        for (int k = 0; k < 1000; k++) zeroed &= z[k] == 0;
        CHECK(zeroed);
        memset(z, 0x33, 1000);
        z = plat_aligned_realloc(z, 5000);
        CHECK(z != NULL && z[0] == 0x33 && z[999] == 0x33);
        plat_aligned_free(z);
    }
    CHECK(plat_aligned_zalloc(SIZE_MAX - 8) == NULL);

    static const size_t aligns[] = {16, 64, 4096};
    for (int i = 0; i < 3; i++) {
        uint8_t *p = plat_aligned_alloc(aligns[i], 1000);
        CHECK(p != NULL && ((uintptr_t)p & (aligns[i] - 1)) == 0);
        if (!p) continue;
        for (int k = 0; k < 1000; k++) p[k] = (uint8_t)k;
        uint8_t *q = plat_aligned_realloc(p, 5000);
        CHECK(q != NULL && ((uintptr_t)q & 15) == 0);
        if (!q) continue;
        CHECK(q[0] == 0 && q[255] == 255 && q[999] == (uint8_t)999);
        q[4999] = 1;
        q = plat_aligned_realloc(q, 10);
        CHECK(q != NULL && q[9] == 9);
        plat_aligned_free(q);
    }
    uint8_t *fresh = plat_aligned_realloc(NULL, 32);
    CHECK(fresh != NULL);
    plat_aligned_free(fresh);
    plat_aligned_free(NULL);

    // A size too big to add the alignment and the bookkeeping to: no block, and the old one stays as it was
    CHECK(plat_aligned_alloc(16, SIZE_MAX - 8) == NULL);
    CHECK(plat_aligned_alloc(4096, SIZE_MAX - 4000) == NULL);
    uint8_t *kept = plat_aligned_alloc(16, 64);
    CHECK(kept != NULL);
    if (kept) {
        memset(kept, 0x7e, 64);
        CHECK(plat_aligned_realloc(kept, SIZE_MAX - 8) == NULL);
        CHECK(kept[0] == 0x7e && kept[63] == 0x7e);
        plat_aligned_free(kept);
    }
}

static void test_paths(const char *argv0) {
    char path[1024], dir[1024];
    CHECK(plat_exe_path(path, sizeof path));
    CHECK(plat_exe_dir(dir, sizeof dir));
    CHECK(strlen(dir) > 0 && strncmp(path, dir, strlen(dir)) == 0);
    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);
    if (f) fclose(f);
    CHECK(strstr(path, "plat_test") != NULL);
    char tiny[4];
    CHECK(!plat_exe_path(tiny, sizeof tiny));
    (void)argv0;
}

static void read_text(const char *path, char *text, size_t size) {
    text[0] = '\0';
    FILE *f = fopen(path, "rb");
    if (!f) return;
    size_t got = fread(text, 1, size - 1, f);
    text[got] = '\0';
    fclose(f);
}

// plat_test restart-stage1 <result file>: opens 1 more file and restarts itself as stage2
static int restart_stage1(const char *exe, const char *result) {
    char handle_text[32] = "0";
#ifdef _WIN32
    char extra[1100];
    snprintf(extra, sizeof extra, "%s.extra", result);
    SECURITY_ATTRIBUTES inherit = {sizeof inherit, NULL, TRUE};
    HANDLE h = CreateFileA(extra, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &inherit,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    snprintf(handle_text, sizeof handle_text, "%llu", (unsigned long long)(uintptr_t)h);
#endif
    char *args[] = {(char *)exe, "restart-stage2", (char *)result, "two words", handle_text, NULL};
    plat_restart(args);
    return 3;
}

// plat_test restart-stage2 <result file> <argument> <handle>: writes what reached the restarted program
static int restart_stage2(const char *result, const char *arg, const char *handle_text) {
    printf("stage2 stdout\n");
    fflush(stdout);
    FILE *f = fopen(result, "wb");
    if (!f) return 4;
    fprintf(f, "arg=%s\n", arg);
    const char *extra = "closed";
#ifdef _WIN32
    // The number alone could be another handle of this process by now, so look at what it points to
    HANDLE h = (HANDLE)(uintptr_t)strtoull(handle_text, NULL, 10);
    char name[1200];
    DWORD len = GetFinalPathNameByHandleA(h, name, sizeof name, 0);
    if (len > 6 && len < sizeof name && strcmp(name + len - 6, ".extra") == 0) extra = "open";
#else
    (void)handle_text;
#endif
    fprintf(f, "extra=%s\n", extra);
    fclose(f);
    return 0;
}

// The restarted program gets the arguments and the standard output, and on Windows no other open file
static void test_restart(void) {
    char exe[1024], dir[1024], result[1100], out[1100], cmd[4096];
    CHECK(plat_exe_path(exe, sizeof exe));
    CHECK(plat_exe_dir(dir, sizeof dir));
    snprintf(result, sizeof result, "%s/plat_test_restart.txt", dir);
    snprintf(out, sizeof out, "%s/plat_test_restart.out", dir);
    remove(result);
    remove(out);
#ifdef _WIN32
    for (char *p = exe; *p; p++) {
        if (*p == '/') *p = '\\';
    }
    // cmd.exe takes away the outer pair of quotes
    snprintf(cmd, sizeof cmd, "\"\"%s\" restart-stage1 \"%s\" > \"%s\"\"", exe, result, out);
#else
    snprintf(cmd, sizeof cmd, "\"%s\" restart-stage1 \"%s\" > \"%s\"", exe, result, out);
#endif
    int status = system(cmd);
    (void)status;
    // On Windows the restarted program is a new process, it can still be starting when the first one is gone
    char text[256];
    read_text(result, text, sizeof text);
    for (int i = 0; i < 100 && !strstr(text, "extra="); i++) {
        struct timespec wait = {0, 50 * 1000 * 1000};
        nanosleep(&wait, NULL);
        read_text(result, text, sizeof text);
    }
    CHECK(strstr(text, "arg=two words\n") != NULL);
    CHECK(strstr(text, "extra=closed\n") != NULL);
    char printed[256];
    read_text(out, printed, sizeof printed);
    CHECK(strstr(printed, "stage2 stdout") != NULL);
}

// The numbers the game's own libc uses, which are Linux's
static void test_guest_errno(void) {
    CHECK(plat_guest_errno(0) == 0);
    CHECK(plat_guest_errno(EBUSY) == 16);
    CHECK(plat_guest_errno(EINVAL) == 22);
    CHECK(plat_guest_errno(EDEADLK) == 35);
    CHECK(plat_guest_errno(ETIMEDOUT) == 110);
}

int main(int argc, char **argv) {
    if (argc == 3 && !strcmp(argv[1], "restart-stage1")) return restart_stage1(argv[0], argv[2]);
    if (argc == 5 && !strcmp(argv[1], "restart-stage2")) return restart_stage2(argv[2], argv[3], argv[4]);
    test_guest_errno();
    test_guest_window();
    test_zero_with_reader();
    test_blocks();
    test_aligned_heap();
    test_paths(argv[0]);
    test_restart();
    printf("%s\n", g_failed ? "plat_test FAILED" : "plat_test passed");
    return g_failed ? 1 : 0;
}
