// Self-check of the launcher's side of .nup support: what gets extracted, when, and what's left alone.
//   cmake --build build --target launcher_nup_test && build/launcher_nup_test "build/nup setup test"
// The argument is a scratch folder, it gets created. The packages come from nup_test_packages.h.
#include <chrono>
#include <cstdio>

#include "launcher.h"
#include "launcher_build.h"
#include "nup_reader.h"
#include "nup_test_packages.h"

using namespace launcher_build;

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

struct Outcome {
    bool done = false;
    std::string why;
    float last_progress = -1.0f;
};

static Outcome run(const fs::path& nup, bool cancel = false) {
    Outcome o;
    BuildState st;
    st.cancel.store(cancel);
    try {
        o.done = extract_nup(st, utf8(nup), [&](float fraction, const char*) { o.last_progress = fraction; });
    } catch (const nup::Error& e) {
        o.why = e.what();
    }
    return o;
}

static bool has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

static std::string read_file_text(const fs::path& path) {
    const Bytes b = read_file(path);
    return std::string(b.begin(), b.end());
}

int main(int argc, char** argv) {
    if (argc != 2) {
        printf("usage: launcher_nup_test <scratch folder>\n");
        return 2;
    }
    std::error_code ec;
    const fs::path root = fs::path(argv[1]);
    fs::remove_all(root, ec);
    const fs::path files = root / fs::path(u8"mis juegos ñ 日本"), data = root / "data folder";
    fs::create_directories(files);
    fs::create_directories(data);
    setenv("NIER_DATA", utf8(data).c_str(), 1);

    const Game game;
    const NupGame ng{game};
    const fs::path nup = files / "game.NUP", nup_bare = files / "bare.nup", other = files / "other.nup";
    write_file(nup, make_nup({ng.base(kApp), ng.update(kApp, 0x10000, game.main_update), ng.dlc(kApp + 0x1003), ng.dlc(kApp + 0x1005)}));
    write_file(nup_bare, make_nup({ng.base(kApp)}));
    write_file(other, make_nup({ng.base(kApp + 0x2000)}));
    write_file(files / "notes.txt", game.small);

    CHECK(is_nup_path(utf8(nup)) && is_nup_path(utf8(nup_bare)) && is_nup_path(utf8(files / "missing.nup")));
    CHECK(!is_nup_path(utf8(files / "notes.txt")) && !is_nup_path(utf8(files)));
    fs::create_directories(files / "folder.nup");
    CHECK(!is_nup_path(utf8(files / "folder.nup")));
    CHECK(fs::path(extracted_game_dir()) == data / "game");
    char from_c[1024];
    CHECK(echo_nup_game_dir(utf8(nup).c_str(), from_c, sizeof from_c) && fs::path(from_c) == data / "game");
    CHECK(!echo_nup_game_dir(utf8(files).c_str(), from_c, sizeof from_c));

    // The game with its update on top, and the DLC the file holds
    Outcome o = run(nup);
    CHECK(o.done && o.last_progress == 1.0f);
    CHECK(read_file(data / "game" / "exefs" / "main") == game.main_update);
    CHECK(read_file(data / "game" / "romfs" / "big.bin") == game.big_update);
    CHECK(read_file(data / "game" / "romfs" / "only base.bin") == ng.only_base);
    CHECK(read_file(data / "dlc" / "3" / "unlock.bin") == game.dlc_file && read_file(data / "dlc" / "5" / "unlock.bin") == game.dlc_file);
    CHECK(has(read_file_text(data / "dlc" / "5.source"), "game.NUP"));

    // The same file again: nothing is extracted, and what's in the folders stays
    write_file(data / "game" / "marker", game.small);
    write_file(data / "dlc" / "5" / "marker", game.small);
    o = run(nup);
    CHECK(o.done && o.last_progress == -1.0f && fs::exists(data / "game" / "marker") && fs::exists(data / "dlc" / "5" / "marker"));

    // A file that isn't there, and one from another game: the reason comes back and what's extracted stays
    o = run(files / "missing.nup");
    CHECK(!o.done && has(o.why, "not found"));
    o = run(other);
    CHECK(!o.done && has(o.why, "another game") && fs::exists(data / "game" / "marker"));

    // The file changed: the game and its DLC are extracted again
    fs::last_write_time(nup, fs::last_write_time(nup) + std::chrono::seconds(10));
    o = run(nup);
    CHECK(o.done && o.last_progress == 1.0f && !fs::exists(data / "game" / "marker") && !fs::exists(data / "dlc" / "5" / "marker"));
    CHECK(read_file(data / "game" / "exefs" / "main") == game.main_update);

    // Another .nup: the game is extracted again and the DLC the first one had is removed. A folder somebody made
    // by hand isn't
    fs::create_directories(data / "dlc" / "9");
    write_file(data / "dlc" / "9" / "mine.bin", game.small);
    o = run(nup_bare);
    CHECK(o.done && read_file(data / "game" / "exefs" / "main") == game.main_base);
    CHECK(!fs::exists(data / "dlc" / "3") && !fs::exists(data / "dlc" / "5") && !fs::exists(data / "dlc" / "5.source"));
    CHECK(fs::exists(data / "dlc" / "9" / "mine.bin"));

    // A dlc folder that didn't come from a .nup isn't replaced, and that's found before the game is extracted
    fs::create_directories(data / "dlc" / "5");
    write_file(data / "dlc" / "5" / "mine.bin", game.small);
    write_file(data / "game" / "marker", game.small);
    o = run(nup);
    CHECK(!o.done && has(o.why, "dlc/5") && o.last_progress == -1.0f);
    CHECK(fs::exists(data / "dlc" / "5" / "mine.bin") && fs::exists(data / "game" / "marker"));

    // A game folder in the data folder that didn't come from a .nup isn't replaced
    const fs::path data2 = root / "data 2";
    fs::create_directories(data2 / "game" / "exefs");
    setenv("NIER_DATA", utf8(data2).c_str(), 1);
    write_file(data2 / "game" / "exefs" / "main", game.small);
    o = run(nup);
    CHECK(!o.done && has(o.why, "game folder") && read_file(data2 / "game" / "exefs" / "main") == game.small);
    fs::remove_all(data2 / "game");

    // Cancel: no game folder, and the next run does it all
    o = run(nup, true);
    CHECK(!o.done && o.why.empty() && !fs::exists(data2 / "game") && !fs::exists(data2 / "game.partial"));
    o = run(nup);
    CHECK(o.done && read_file(data2 / "game" / "exefs" / "main") == game.main_update);
    CHECK(read_file(data2 / "dlc" / "3" / "unlock.bin") == game.dlc_file);

    // The window's row comes back as it was saved
    CHECK(load_nup_input().empty());
    save_nup_input(utf8(nup));
    CHECK(load_nup_input() == utf8(nup));

    printf("%s\n", g_failed ? "launcher_nup_test FAILED" : "launcher_nup_test passed");
    return g_failed ? 1 : 0;
}
