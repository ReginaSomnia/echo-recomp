// Self-check of the NUP reader:
//   cmake --build build --target nup_reader_test && build/nup_reader_test "build/nup test"
// The argument is a scratch folder, it gets created. The packages come from nup_test_packages.h.
#include <cstdio>

#include "nup_reader.h"
#include "nup_test_packages.h"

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

template <typename F>
static std::string error_of(F f) {
    try {
        f();
    } catch (const nup::Error& e) {
        return e.what();
    }
    return "";
}

static bool has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

int main(int argc, char** argv) {
    if (argc != 2) {
        printf("usage: nup_reader_test <scratch folder>\n");
        return 2;
    }
    std::error_code ec;
    // Spaces, an accent and Japanese in every path the reader gets
    const fs::path dir = fs::path(argv[1]) / fs::path(u8"paquetes ñ 日本");
    fs::remove_all(dir, ec);
    fs::create_directories(dir);

    const Game game;
    const NupGame ng{game};
    const Bytes newest_main = random_bytes(7000);
    const nup::Hooks quiet;
    const fs::path out = dir / "game", out2 = dir / "game 2";
    auto nothing_left = [&] { return !fs::exists(out2) && !fs::exists(dir / "game 2.partial"); };
    // Writes the package and tries to extract the game from it: the error it gives, or "" if it worked
    auto game_error = [&](const char* name, const Bytes& nup) {
        write_file(dir / name, nup);
        return error_of([&] { nup::extract_game(utf8(dir / name), kApp, utf8(out2), quiet); });
    };

    // The base game alone
    const fs::path base_only = dir / "base only.nup";
    write_file(base_only, make_nup({ng.base(kApp)}));
    CHECK(!nup::check(utf8(base_only), kApp).update && nup::check(utf8(base_only), kApp).dlc.empty());
    fs::create_directories(out);
    write_file(out / "left over.bin", game.small);
    uint64_t last_done = 0, last_total = 0;
    nup::Hooks hooks;
    hooks.progress = [&](uint64_t done, uint64_t total) {
        last_done = done;
        last_total = total;
    };
    CHECK(nup::extract_game(utf8(base_only), kApp, utf8(out), hooks));
    CHECK(read_file(out / "exefs" / "main") == game.main_base);
    CHECK(read_file(out / "exefs" / "main.npdm") == game.npdm);
    CHECK(read_file(out / "romfs" / "small.txt") == game.small);
    CHECK(read_file(out / "romfs" / "big.bin") == game.big_base);
    CHECK(read_file(out / "romfs" / "deep" / "deep.bin") == game.deep);
    CHECK(read_file(out / "romfs" / "text.txt") == ng.text);
    CHECK(fs::is_regular_file(out / "romfs" / "empty.bin") && fs::file_size(out / "romfs" / "empty.bin") == 0);
    CHECK(fs::is_directory(out / "romfs" / "empty folder"));
    CHECK(!fs::exists(out / "left over.bin") && !fs::exists(dir / "game.partial"));
    CHECK(last_total > 0 && last_done == last_total);

    // With 2 updates and 2 DLC in it: the newest update's files go on top of the base game's
    const fs::path full = dir / "full.nup";
    write_file(full, make_nup({ng.base(kApp), ng.update(kApp, 0x20000, newest_main), ng.update(kApp | 0x800, 0x10000, game.main_update),
                               ng.dlc(kApp + 0x1003), ng.dlc(kApp + 0x1001), ng.dlc(kApp + 0x4001)}));
    const nup::Contents contents = nup::check(utf8(full), kApp);
    CHECK(contents.update && contents.dlc == std::vector<int>({1, 3}));
    CHECK(nup::extract_game(utf8(full), kApp, utf8(out), quiet));
    CHECK(read_file(out / "exefs" / "main") == newest_main);
    CHECK(read_file(out / "romfs" / "big.bin") == game.big_update);
    CHECK(read_file(out / "romfs" / "added.bin") == ng.added);
    CHECK(read_file(out / "romfs" / "only base.bin") == ng.only_base);
    CHECK(read_file(out / "romfs" / "deep" / "deep.bin") == game.deep);

    // A DLC goes to the folder with its number
    CHECK(nup::extract_addon(utf8(full), kApp, 3, utf8(dir / "dlc"), quiet));
    CHECK(read_file(dir / "dlc" / "3" / "unlock.bin") == game.dlc_file);
    CHECK(!fs::exists(dir / "dlc" / "3.partial") && !fs::exists(dir / "dlc" / "1"));
    std::string why = error_of([&] { nup::extract_addon(utf8(full), kApp, 2, utf8(dir / "dlc"), quiet); });
    CHECK(has(why, "DLC 2") && !fs::exists(dir / "dlc" / "2"));

    // Files that aren't a usable package of this game
    write_file(dir / "not.nup", random_bytes(5000));
    why = error_of([&] { nup::check(utf8(dir / "not.nup"), kApp); });
    CHECK(has(why, "isn't a .nup"));
    write_file(dir / "tiny.nup", random_bytes(20));
    why = error_of([&] { nup::check(utf8(dir / "tiny.nup"), kApp); });
    CHECK(has(why, "isn't a .nup"));
    why = error_of([&] { nup::check(utf8(dir / "missing.nup"), kApp); });
    CHECK(has(why, "missing.nup"));
    why = error_of([&] { nup::check(utf8(full), kApp + 0x2000); });
    CHECK(has(why, "another game"));
    NupPackage alone = ng.update(kApp, 0x10000, game.main_update);
    alone.flags = 1;
    write_file(dir / "update only.nup", make_nup({alone}));
    why = error_of([&] { nup::check(utf8(dir / "update only.nup"), kApp); });
    CHECK(has(why, "only holds an update"));
    write_file(dir / "no program.nup", make_nup({{kApp, 0, 0, {{"romfs/small.txt", game.small}}, {}}}));
    why = error_of([&] { nup::extract_game(utf8(dir / "no program.nup"), kApp, utf8(out2), quiet); });
    CHECK(has(why, "exefs") && nothing_left());

    // A file that's cut short, or changed after it was made
    Bytes cut = read_file(full);
    cut.resize(cut.size() - 100);
    CHECK(has(game_error("cut.nup", cut), "isn't complete") && nothing_left());
    Bytes table_changed = read_file(full);
    table_changed[0x80 + 0x40] ^= 1;
    CHECK(has(game_error("table changed.nup", table_changed), "file table") && nothing_left());
    Bytes raw_changed = make_nup({{kApp, 0, 0, {{"exefs/main", game.main_base}}, {}}});
    raw_changed[raw_changed.size() - 5] ^= 1;
    CHECK(has(game_error("raw changed.nup", raw_changed), "checksum") && nothing_left());
    // Every byte of a compressed file changed, one at a time: an error, or (a bit zstd doesn't use) the same content
    const Bytes one_file = make_nup({{kApp, 0, 0, {{"exefs/main", ng.text, true}}, {}}});
    uint64_t stored_at = 0;
    memcpy(&stored_at, &one_file[0x38], 8);
    int wrong = 0;
    for (size_t i = static_cast<size_t>(stored_at); i < one_file.size(); i++) {
        Bytes changed = one_file;
        changed[i] ^= 0x10;
        const bool refused = !game_error("zstd changed.nup", changed).empty();
        if (refused ? !nothing_left() : read_file(out2 / "exefs" / "main") != ng.text) wrong++;
        fs::remove_all(out2, ec);
    }
    CHECK(one_file.size() - stored_at > 10 && wrong == 0);

    // A compressed file whose frame doesn't end, with all of its data there and a matching checksum
    CHECK(has(game_error("frame cut.nup", make_nup({{kApp, 0, 0, {{"exefs/main", ng.text, true, true}}, {}}})), "damaged") &&
          nothing_left());
    // A DLC number the game's filesystem doesn't take (it stops at 2047) isn't listed
    write_file(dir / "dlc numbers.nup", make_nup({ng.base(kApp), ng.dlc(kApp + 0x1000 + 2047), ng.dlc(kApp + 0x1000 + 2048)}));
    CHECK(nup::check(utf8(dir / "dlc numbers.nup"), kApp).dlc == std::vector<int>({2047}));

    // Tables that point where they shouldn't. Each one has a matching checksum, so only the reader's own checks stop it
    auto broken = [&](const NupTweak& tweak) { return game_error("broken.nup", make_nup({ng.base(kApp), ng.dlc(kApp + 0x1001)}, tweak)); };
    CHECK(has(game_error("sneaky.nup", make_nup({{kApp, 0, 0, {{"exefs/main", game.main_base}, {"romfs/../../sneaky", game.small}}, {}}})),
              "unusable name"));
    CHECK(!fs::exists(dir / "sneaky") && nothing_left());
    // The exefs folder holds itself
    CHECK(has(broken([](Bytes& toc, const NupLayout& at) {
              const uint32_t exefs = *reinterpret_cast<uint32_t*>(&toc[at.packages + 0x0C]);
              const uint32_t first = *reinterpret_cast<uint32_t*>(&toc[at.dirs + exefs * 0x18 + 8]);
              put<uint32_t>(toc, at.children + first * 4, exefs);
          }), "file table") && nothing_left());
    CHECK(has(broken([](Bytes& toc, const NupLayout& at) { put<uint32_t>(toc, at.children, 0x7FFFFFFF); }), "file table") && nothing_left());
    CHECK(has(broken([](Bytes& toc, const NupLayout& at) { put<uint32_t>(toc, at.dirs + 8, 0xFFFFFFF0u); }), "file table") && nothing_left());
    CHECK(has(broken([](Bytes& toc, const NupLayout& at) { put<uint32_t>(toc, at.dirs + 12, 0xFFFFFFF0u); }), "file table") && nothing_left());
    CHECK(has(broken([](Bytes& toc, const NupLayout& at) { put<uint32_t>(toc, at.packages + 0x0C, 5000); }), "file table") && nothing_left());
    CHECK(has(broken([](Bytes& toc, const NupLayout& at) { put<uint32_t>(toc, at.files + 4, 0x40000000); }), "file table") && nothing_left());
    CHECK(has(broken([](Bytes& toc, const NupLayout&) { put<uint64_t>(toc, 0x08, 0x1000000000000000ull); }), "file table") && nothing_left());
    CHECK(has(broken([](Bytes& toc, const NupLayout&) { put<uint64_t>(toc, 0x10, 0xFFFFFFFFFFFFFFFFull); }), "file table") && nothing_left());
    CHECK(has(broken([](Bytes& toc, const NupLayout&) { put<uint64_t>(toc, 0x20, 0xFFFFFFFFFFFFFFF0ull); }), "file table") && nothing_left());
    // A file's data outside the package, a size that doesn't match what's stored, and a compression this can't read
    CHECK(has(broken([](Bytes& toc, const NupLayout& at) { put<uint64_t>(toc, at.files + 0x10, 0xFFFFFFFFFFFFFF00ull); }), "file table") &&
          nothing_left());
    CHECK(has(broken([](Bytes& toc, const NupLayout& at) { put<uint64_t>(toc, at.files + 0x18, 0xFFFFFFFFFFFFFF00ull); }), "file table") &&
          nothing_left());
    CHECK(has(broken([](Bytes& toc, const NupLayout& at) { put<uint64_t>(toc, at.files + 0x08, 10); }), "checksum") && nothing_left());
    CHECK(has(broken([](Bytes& toc, const NupLayout& at) { put<uint64_t>(toc, at.files + 0x08, 1ull << 40); }), "checksum") && nothing_left());
    CHECK(has(broken([](Bytes& toc, const NupLayout& at) { toc[at.files + 0x40] = 2; }), "compression") && nothing_left());
    CHECK(has(broken([](Bytes& toc, const NupLayout& at) { toc[at.packages + 0x18] = 9; }), "file table") && nothing_left());

    // Cancel leaves nothing that looks finished
    nup::Hooks stop;
    stop.cancelled = [] { return true; };
    CHECK(!nup::extract_game(utf8(full), kApp, utf8(out2), stop) && nothing_left());
    CHECK(!nup::extract_addon(utf8(full), kApp, 1, utf8(dir / "dlc"), stop));
    CHECK(!fs::exists(dir / "dlc" / "1") && !fs::exists(dir / "dlc" / "1.partial"));

    printf("%s\n", g_failed ? "nup_reader_test FAILED" : "nup_reader_test passed");
    return g_failed ? 1 : 0;
}
