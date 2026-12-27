// Turns a .nup package into the exefs/ and romfs/ folders the runtime reads, and a DLC in it into its
// dlc/<number>/ folder. The format is https://github.com/a55uka/nup (SPEC.md): a table of packages (the base game,
// its updates, its DLC), each one a tree of files stored as they are or as one zstd frame, with a SHA-256 per file.
#include "nup_reader.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <map>
#include <set>

#include <zstd.h>

extern "C" {
#include <libavutil/mem.h>
#include <libavutil/sha.h>
}

#include "package_io.h"

namespace nup {
namespace {

using namespace package_io;

constexpr uint32_t kNoDir = 0xFFFFFFFFu;

struct Package {
    uint64_t title_id;
    uint32_t exefs, romfs, version;
    uint8_t kind;  // 0 base, 1 update, 2 DLC
};

struct Dir {
    uint32_t name_off, name_len, first_child, child_count;
};

struct File {
    uint32_t name_off, name_len;
    uint64_t size, extent_offset, extent_size;
    const uint8_t* sha256;
    uint8_t codec;  // 0 as it is, 1 zstd
};

// An open package with its file table read and checked: after the constructor, every number in the table points
// inside the table or inside the file, so the rest of this file can use them as they are.
struct Nup {
    std::string name;
    FileReader file;
    std::vector<uint8_t> toc;
    std::vector<Package> packages;
    uint64_t dir_count = 0, file_count = 0;
    size_t dirs_at = 0, files_at = 0, children_at = 0, pool_at = 0;

    [[noreturn]] void broken() const { fail("%s has a broken file table", name.c_str()); }

    Dir dir(uint64_t i) const {
        const uint8_t* r = &toc[dirs_at + i * 0x18];
        return {get<uint32_t>(r), get<uint32_t>(r + 4), get<uint32_t>(r + 8), get<uint32_t>(r + 12)};
    }
    File file_at(uint64_t i) const {
        const uint8_t* r = &toc[files_at + i * 0x50];
        return {get<uint32_t>(r), get<uint32_t>(r + 4), get<uint64_t>(r + 0x08), get<uint64_t>(r + 0x10), get<uint64_t>(r + 0x18), r + 0x20, r[0x40]};
    }
    // A folder's number, or the folder count plus a file's number
    uint64_t child(uint64_t slot) const { return get<uint32_t>(&toc[children_at + slot * 4]); }
    std::string text(uint32_t off, uint32_t len) const { return std::string(reinterpret_cast<const char*>(&toc[pool_at + off]), len); }

    explicit Nup(const std::string& path) : name(file_name(to_path(path))), file(to_path(path)) {
        std::error_code ec;
        const uint64_t actual = fs::file_size(to_path(path), ec);
        uint8_t sb[0x80];
        if (ec || actual < sizeof sb) fail("%s isn't a .nup file", name.c_str());
        file.read(0, sb, sizeof sb);
        if (memcmp(sb, "NUP", 3) != 0) fail("%s isn't a .nup file", name.c_str());
        if (sb[3] != 1 || get<uint32_t>(sb + 0x4C) != 0) fail("%s is a newer kind of .nup (version %d), which isn't supported", name.c_str(), sb[3]);
        const uint64_t header_size = get<uint16_t>(sb + 0x04), toc_offset = get<uint64_t>(sb + 0x08), toc_size = get<uint64_t>(sb + 0x10);
        const uint64_t blob_offset = get<uint64_t>(sb + 0x38), file_size = get<uint64_t>(sb + 0x40);
        if (file_size > actual) fail("%s is cut short, the file isn't complete", name.c_str());
        if (file_size != actual || header_size < 0x80 || toc_offset != header_size || toc_offset > file_size || toc_size < 0x30 || toc_size > (1ull << 30) ||
            toc_size > file_size - toc_offset || blob_offset < toc_offset + toc_size || blob_offset > file_size || blob_offset % 16) {
            broken();
        }

        toc.resize(static_cast<size_t>(toc_size));
        file.read(toc_offset, toc.data(), toc.size());
        uint8_t digest[32];
        AVSHA* sha = av_sha_alloc();
        av_sha_init(sha, 256);
        av_sha_update(sha, toc.data(), toc.size());
        av_sha_final(sha, digest);
        av_free(sha);
        if (memcmp(digest, sb + 0x18, 32) != 0) fail("%s is damaged: its file table doesn't match its checksum", name.c_str());

        const uint32_t package_count = get<uint32_t>(&toc[4]);
        dir_count = get<uint64_t>(&toc[0x08]);
        file_count = get<uint64_t>(&toc[0x10]);
        const uint64_t pool_off = get<uint64_t>(&toc[0x18]), pool_size = get<uint64_t>(&toc[0x20]);
        if (memcmp(&toc[0], "TOC\x01", 4) != 0 || package_count != get<uint32_t>(sb + 0x48) || package_count < 1 || package_count > 4096 ||
            dir_count > toc_size / 0x18 || file_count > toc_size / 0x50) {
            broken();
        }
        dirs_at = 0x30 + package_count * 0x40ull;
        files_at = dirs_at + static_cast<size_t>(dir_count) * 0x18;
        children_at = files_at + static_cast<size_t>(file_count) * 0x50;
        if (children_at > toc_size || pool_off < children_at || pool_off > toc_size || pool_size > toc_size - pool_off) broken();
        pool_at = static_cast<size_t>(pool_off);
        const uint64_t slots = (pool_off - children_at) / 4;

        for (uint32_t i = 0; i < package_count; i++) {
            const uint8_t* r = &toc[0x30 + i * 0x40ull];
            const Package p = {get<uint64_t>(r), get<uint32_t>(r + 0x0C), get<uint32_t>(r + 0x10), get<uint32_t>(r + 0x14), r[0x18]};
            if (p.kind > 4 || (r[0x19] & ~1) || get<uint32_t>(r + 0x08) >= dir_count || (p.exefs != kNoDir && p.exefs >= dir_count) ||
                (p.romfs != kNoDir && p.romfs >= dir_count)) {
                broken();
            }
            packages.push_back(p);
        }
        for (uint64_t i = 0; i < dir_count; i++) {
            const Dir d = dir(i);
            if (d.name_off > pool_size || d.name_len > pool_size - d.name_off || d.first_child > slots || d.child_count > slots - d.first_child) broken();
        }
        for (uint64_t i = 0; i < slots; i++) {
            if (child(i) >= dir_count + file_count) broken();
        }
        for (uint64_t i = 0; i < file_count; i++) {
            const File f = file_at(i);
            if (f.name_off > pool_size || f.name_len > pool_size - f.name_off) broken();
            if (f.size == 0) continue;
            if (f.codec > 1) fail("%s uses a compression this can't read (codec %d)", name.c_str(), f.codec);
            if (f.extent_offset < blob_offset || f.extent_offset > file_size || f.extent_size == 0 || f.extent_size > file_size - f.extent_offset ||
                (f.codec == 0 && f.extent_size != f.size)) {
                broken();
            }
        }
    }
};

// The files to write, by their path from the target folder. A package added later replaces the files of the ones
// before it that have the same path, which is how an update goes on top of the base game.
struct Tree {
    std::map<std::string, uint64_t> files;  // path -> file number
    std::set<std::string> folders;
};

void add_tree(const Nup& n, uint32_t dir, const std::string& prefix, int depth, std::vector<bool>& seen, Tree& tree) {
    // The table could say a folder holds itself, or holds the same folder twice
    if (depth > 64 || seen[dir]) n.broken();
    seen[dir] = true;
    const Dir d = n.dir(dir);
    for (uint64_t slot = d.first_child; slot < static_cast<uint64_t>(d.first_child) + d.child_count; slot++) {
        const uint64_t id = n.child(slot);
        const bool is_dir = id < n.dir_count;
        const std::string name = is_dir ? n.text(n.dir(id).name_off, n.dir(id).name_len)
                                        : n.text(n.file_at(id - n.dir_count).name_off, n.file_at(id - n.dir_count).name_len);
        if (!safe_name(name)) fail("%s has a file with an unusable name", n.name.c_str());
        const std::string path = prefix + name;
        if (is_dir ? tree.files.count(path) : tree.folders.count(path)) {
            fail("%s has a file and a folder with the same name (%s)", n.name.c_str(), path.c_str());
        }
        if (is_dir) {
            tree.folders.insert(path);
            add_tree(n, static_cast<uint32_t>(id), path + "/", depth + 1, seen, tree);
        } else {
            tree.files[path] = id - n.dir_count;
        }
    }
}

void add_package(const Nup& n, uint32_t dir, const std::string& prefix, Tree& tree) {
    if (dir == kNoDir) return;
    std::vector<bool> seen(static_cast<size_t>(n.dir_count));
    add_tree(n, dir, prefix, 0, seen, tree);
}

struct Unpacker {
    ZSTD_DCtx* zstd = ZSTD_createDCtx();
    AVSHA* sha = av_sha_alloc();
    std::vector<uint8_t> in = std::vector<uint8_t>(1u << 20);
    Unpacker() = default;
    Unpacker(const Unpacker&) = delete;
    ~Unpacker() {
        ZSTD_freeDCtx(zstd);
        av_free(sha);
    }
};

void write_file(Nup& n, const File& f, const std::string& label, const fs::path& to, Run& run, Unpacker& u) {
    auto damaged = [&] { fail("%s is damaged: %s doesn't match its checksum", n.name.c_str(), label.c_str()); };
    std::ofstream out(to, std::ios::binary | std::ios::trunc);
    if (!out) fail("can't create %s", to_utf8(to).c_str());
    av_sha_init(u.sha, 256);
    uint64_t written = 0;
    auto put = [&](const uint8_t* data, size_t size) {
        written += size;
        // More than the table says: stop here, a compressed file could go on for as long as it likes
        if (written > f.size) damaged();
        av_sha_update(u.sha, data, size);
        out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
        if (!out) fail("can't write %s, the disk may be full", to_utf8(to).c_str());
        run.add(size);
    };

    uint64_t at = f.extent_offset, left = f.size ? f.extent_size : 0;
    bool ended = false;  // the zstd frame is complete
    if (f.codec == 1) ZSTD_DCtx_reset(u.zstd, ZSTD_reset_session_only);
    while (left > 0) {
        run.stop_if_cancelled();
        const size_t take = static_cast<size_t>(std::min<uint64_t>(left, u.in.size()));
        n.file.read(at, u.in.data(), take);
        at += take;
        left -= take;
        if (f.codec == 0) {
            put(u.in.data(), take);
            continue;
        }
        ZSTD_inBuffer in = {u.in.data(), take, 0};
        for (;;) {
            if (ended) {
                if (in.pos < in.size) damaged();
                break;
            }
            ZSTD_outBuffer o = {run.chunk.data(), run.chunk.size(), 0};
            const size_t more = ZSTD_decompressStream(u.zstd, &o, &in);
            if (ZSTD_isError(more)) fail("%s is damaged: %s can't be decompressed", n.name.c_str(), label.c_str());
            put(run.chunk.data(), o.pos);
            ended = more == 0;
            // It took all of this piece and has nothing more to give until it gets the next one
            if (!ended && in.pos == in.size && o.pos < o.size) break;
        }
    }
    // All the data can be there with the frame's end missing
    if (f.codec == 1 && f.size > 0 && !ended) damaged();
    uint8_t digest[32];
    av_sha_final(u.sha, digest);
    if (written != f.size || memcmp(digest, f.sha256, 32) != 0) damaged();
    out.close();
    if (!out) fail("can't write %s, the disk may be full", to_utf8(to).c_str());
}

void write_tree(Nup& n, const Tree& tree, const fs::path& out, Run& run) {
    for (const auto& [path, index] : tree.files) run.total += n.file_at(index).size;
    char line[160];
    snprintf(line, sizeof line, "Extracting %zu files, %llu MB\n", tree.files.size(), static_cast<unsigned long long>(run.total >> 20));
    run.log(line);
    // A set is sorted, so a folder comes before what's inside it
    for (const std::string& folder : tree.folders) make_folders(join_utf8(out, folder));
    Unpacker unpacker;
    for (const auto& [path, index] : tree.files) write_file(n, n.file_at(index), path, join_utf8(out, path), run, unpacker);
    run.stop_if_cancelled();
}

struct Game {
    const Package* base = nullptr;
    const Package* update = nullptr;  // the one with the highest version
};

Game game_in(const Nup& n, uint64_t app_id) {
    Game g;
    const Package* other = nullptr;
    for (const Package& p : n.packages) {
        if (p.kind == 0 && p.title_id == app_id) {
            if (!g.base) g.base = &p;
        } else if (p.kind == 0) {
            other = &p;
        } else if (p.kind == 1 && (p.title_id == app_id || p.title_id == app_id + 0x800)) {
            if (!g.update || p.version > g.update->version) g.update = &p;
        }
    }
    if (g.base) return g;
    if (other) fail("%s is from another game (title id %016llx)", n.name.c_str(), static_cast<unsigned long long>(other->title_id));
    if (g.update) fail("%s only holds an update, the base game has to be in it too", n.name.c_str());
    fail("%s has no base game in it", n.name.c_str());
}

// 0 if the package isn't a DLC of the game. The numbers stop at 2047, like the ones the game's filesystem takes
int dlc_number(const Package& p, uint64_t app_id) {
    return p.kind == 2 && p.title_id > app_id + 0x1000 && p.title_id <= app_id + 0x17FF ? static_cast<int>(p.title_id - app_id - 0x1000) : 0;
}

}  // namespace

Contents check(const std::string& nup_path, uint64_t app_id) {
    const Nup n(nup_path);
    Contents c;
    c.update = game_in(n, app_id).update != nullptr;
    for (const Package& p : n.packages) {
        if (dlc_number(p, app_id)) c.dlc.push_back(dlc_number(p, app_id));
    }
    std::sort(c.dlc.begin(), c.dlc.end());
    c.dlc.erase(std::unique(c.dlc.begin(), c.dlc.end()), c.dlc.end());
    return c;
}

bool extract_game(const std::string& nup_path, uint64_t app_id, const std::string& out_dir, const Hooks& hooks) {
    Run run{hooks};
    Nup n(nup_path);
    const Game g = game_in(n, app_id);
    Tree tree;
    for (const Package* p : {g.base, g.update}) {
        if (!p) continue;
        add_package(n, p->exefs, "exefs/", tree);
        add_package(n, p->romfs, "romfs/", tree);
    }
    if (!tree.files.count("exefs/main")) fail("%s has no program files (exefs/main) in it", n.name.c_str());
    tree.folders.insert("exefs");
    tree.folders.insert("romfs");
    return staged(to_path(out_dir), [&](const fs::path& out) { write_tree(n, tree, out, run); });
}

bool extract_addon(const std::string& nup_path, uint64_t app_id, int number, const std::string& dlc_root, const Hooks& hooks) {
    Run run{hooks};
    Nup n(nup_path);
    Tree tree;
    bool found = false;
    for (const Package& p : n.packages) {
        if (number <= 0 || dlc_number(p, app_id) != number) continue;
        found = true;
        add_package(n, p.romfs, "", tree);
    }
    if (!found) fail("%s has no DLC %d in it", n.name.c_str(), number);
    const fs::path root = to_path(dlc_root);
    make_folders(root);
    return staged(root / std::to_string(number), [&](const fs::path& out) { write_tree(n, tree, out, run); });
}

}  // namespace nup
