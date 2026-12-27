// Self-check of the list of disabled mods, the file modes the runtime opens files with and the DLC folders:
//   cmake --build build --target hle_fs_test && build/hle_fs_test "build/fs test"
// The argument is a scratch folder, it gets created.
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "hle.h"

const char *g_game_dir = ".";

bool echo_fs_mod_name_enabled(const char *name);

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

// What the F1 menu saves when a mod is switched off is what decides if a mod loads, Lua ones too
static void test_disabled_list(const char *dir) {
    char path[1100];
    snprintf(path, sizeof path, "%s/disabled_mods.txt", dir);
    remove(path);
    CHECK(echo_fs_mod_name_enabled("ModA"));

    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    if (!f) return;
    fputs("ModB\nMod C\r\n", f);
    fclose(f);
    CHECK(echo_fs_mod_name_enabled("ModA"));
    CHECK(!echo_fs_mod_name_enabled("ModB"));
    CHECK(!echo_fs_mod_name_enabled("Mod C"));
    CHECK(echo_fs_mod_name_enabled("Mod"));
}

// glibc's "e" (close the file in programs started later) is in a few fopen calls, every host has to take it
static void test_fopen_e(const char *dir) {
    char path[1100], line[32] = "";
    snprintf(path, sizeof path, "%s/mode e.txt", dir);
    FILE *f = fopen(path, "we");
    CHECK(f != NULL);
    if (!f) return;
    fputs("kept\n", f);
    fclose(f);
    f = fopen(path, "re");
    CHECK(f != NULL);
    if (!f) return;
    CHECK(fgets(line, sizeof line, f) != NULL && strcmp(line, "kept\n") == 0);
    fclose(f);
}

static uint64_t call(const char *name, uint64_t x0, uint64_t x1, uint64_t x2) {
    static Cpu cpu;
    HostFn fn = hle_lookup_impl(name);
    if (!fn) return ~0ull;
    memset(&cpu, 0, sizeof cpu);
    cpu.x[0] = x0;
    cpu.x[1] = x1;
    cpu.x[2] = x2;
    fn(&cpu);
    return cpu.x[0];
}

static void write_text(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fputs(text, f);
    fclose(f);
}

static bool open_reads(const char *guest_path, const char *expected) {
    uint64_t handle = 0;
    if (call("_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci", (uintptr_t)&handle, (uintptr_t)guest_path, 1) != 0) return false;
    char text[32] = "";
    bool same = fgets(text, sizeof text, (FILE *)(uintptr_t)handle) != NULL && strcmp(text, expected) == 0;
    call("_ZN2nn2fs9CloseFileENS0_10FileHandleE", handle, 0, 0);
    return same;
}

// A DLC is a numbered folder in dlc/, next to exefs and romfs or in the data folder. The game asks which ones there
// are and mounts each under a name of its own.
static void test_dlc(const char *dir) {
    static char game[1100];
    char path[1300];
    const char *made[] = {"%s/game", "%s/game/dlc", "%s/game/dlc/2", "%s/game/dlc/x", "%s/game/dlc/0", "%s/dlc", "%s/dlc/1", "%s/dlc/2"};
    for (size_t i = 0; i < sizeof made / sizeof made[0]; i++) {
        snprintf(path, sizeof path, made[i], dir);
        mkdir(path, 0755);
    }
    snprintf(path, sizeof path, "%s/game/dlc/2/file.txt", dir);
    write_text(path, "from the game folder\n");
    snprintf(path, sizeof path, "%s/dlc/2/file.txt", dir);
    write_text(path, "from the data folder\n");
    snprintf(path, sizeof path, "%s/dlc/1/file.txt", dir);
    write_text(path, "add-on 1\n");
    snprintf(path, sizeof path, "%s/outside.txt", dir);
    write_text(path, "outside\n");
    snprintf(game, sizeof game, "%s/game", dir);
    g_game_dir = game;

    const char *count = "_ZN2nn3aoc17CountAddOnContentEv", *list = "_ZN2nn3aoc16ListAddOnContentEPiii";
    const char *mount = "_ZN2nn2fs17MountAddOnContentEPKciPvm", *unmount = "_ZN2nn2fs7UnmountEPKc";
    CHECK(call(count, 0, 0, 0) == 2);
    int found[8] = {0};
    CHECK(call(list, (uintptr_t)found, 0, 8) == 2);
    CHECK(found[0] == 1 && found[1] == 2);
    found[0] = found[1] = 0;
    CHECK(call(list, (uintptr_t)found, 1, 8) == 1);
    CHECK(found[0] == 2 && found[1] == 0);
    CHECK(call(list, (uintptr_t)found, 0, 1) == 1);
    CHECK(call(list, (uintptr_t)found, 5, 8) == 0);

    uint64_t cache_size = 0;
    CHECK(call("_ZN2nn2fs31QueryMountAddOnContentCacheSizeEPmi", (uintptr_t)&cache_size, 2, 0) == 0);
    CHECK(call(mount, (uintptr_t) "aoc0", 2, 0) == 0);
    CHECK(call(mount, (uintptr_t) "aoc1", 1, 0) == 0);
    CHECK(call(mount, (uintptr_t) "aoc2", 7, 0) != 0);
    CHECK(open_reads("aoc0:/file.txt", "from the game folder\n"));
    CHECK(open_reads("aoc1:/file.txt", "add-on 1\n"));
    CHECK(!open_reads("aoc2:/file.txt", "add-on 1\n"));
    CHECK(!open_reads("aoc1:/../../outside.txt", "outside\n"));

    uint32_t type = 9;
    CHECK(call("_ZN2nn2fs12GetEntryTypeEPNS0_18DirectoryEntryTypeEPKc", (uintptr_t)&type, (uintptr_t) "aoc1:/file.txt", 0) == 0 && type == 1);
    CHECK(call("_ZN2nn2fs12GetEntryTypeEPNS0_18DirectoryEntryTypeEPKc", (uintptr_t)&type, (uintptr_t) "aoc1:/", 0) == 0 && type == 0);

    uint64_t handle = 0;
    CHECK(call("_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci", (uintptr_t)&handle, (uintptr_t) "aoc1:/new.txt", 2) != 0);
    CHECK(call("_ZN2nn2fs10CreateFileEPKcl", (uintptr_t) "aoc1:/new.txt", 0, 0) != 0);
    snprintf(path, sizeof path, "%s/dlc/1/new.txt", dir);
    struct stat st;
    CHECK(stat(path, &st) != 0);

    call(unmount, (uintptr_t) "aoc1", 0, 0);
    CHECK(!open_reads("aoc1:/file.txt", "add-on 1\n"));
    CHECK(open_reads("aoc0:/file.txt", "from the game folder\n"));
    g_game_dir = ".";
}

int main(int argc, char **argv) {
    if (argc != 2) {
        printf("usage: hle_fs_test <scratch folder>\n");
        return 2;
    }
    mkdir(argv[1], 0755);
    setenv("NIER_DATA", argv[1], 1);
    test_disabled_list(argv[1]);
    test_fopen_e(argv[1]);
    test_dlc(argv[1]);
    printf("%s\n", g_failed ? "hle_fs_test FAILED" : "hle_fs_test passed");
    return g_failed ? 1 : 0;
}
