// Self-check of the list of disabled mods:
//   cmake --build build --target hle_fs_test && build/hle_fs_test "build/fs test"
// The argument is a scratch folder, it gets created.
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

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

int main(int argc, char **argv) {
    if (argc != 2) {
        printf("usage: hle_fs_test <scratch folder>\n");
        return 2;
    }
    mkdir(argv[1], 0755);
    setenv("NIER_DATA", argv[1], 1);
    test_disabled_list(argv[1]);
    printf("%s\n", g_failed ? "hle_fs_test FAILED" : "hle_fs_test passed");
    return g_failed ? 1 : 0;
}
