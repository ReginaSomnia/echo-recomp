#pragma once
// Makes .nup packages for the tests, laid out as the format's spec says (https://github.com/a55uka/nup, SPEC.md).
// No real game data is involved.
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include <zstd.h>

extern "C" {
#include <libavutil/mem.h>
#include <libavutil/sha.h>
}

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

// The real game's id, since the launcher only takes packages of that one. Everything else in them is made up.
inline const uint64_t kApp = 0x0100606026F12000ull;
inline const size_t kBlock = 0x1000;

inline uint32_t g_seed = 0x20261227;

inline Bytes random_bytes(size_t n) {
    Bytes out(n);
    for (uint8_t& b : out) {
        g_seed = g_seed * 1664525u + 1013904223u;
        b = static_cast<uint8_t>(g_seed >> 24);
    }
    return out;
}

template <typename T>
inline void put(Bytes& b, size_t at, T v) {
    if (b.size() < at + sizeof v) b.resize(at + sizeof v);
    memcpy(&b[at], &v, sizeof v);
}

inline size_t align(size_t v, size_t to) { return (v + to - 1) / to * to; }

inline std::string utf8(const fs::path& p) {
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}

inline void write_file(const fs::path& path, const Bytes& data) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
}

inline Bytes read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// The made up game: a base version, and an update that replaces main and changes one block of a data file
struct Game {
    Bytes main_base = random_bytes(5000), main_update = random_bytes(6100), npdm = random_bytes(300);
    Bytes small = random_bytes(700), big_base = random_bytes(3 * kBlock + 123), big_update, deep = random_bytes(2 * kBlock);
    Bytes dlc_file = random_bytes(900);

    Game() {
        big_update = big_base;
        for (size_t i = kBlock; i < 2 * kBlock; i++) big_update[i] ^= 0x5A;
    }
};

struct NupFile {
    std::string path;  // from the package's root, like "romfs/deep/deep.bin"
    Bytes data;
    bool zstd = false;
    bool frame_cut = false;  // zstd without the frame's last 4 bytes (its checksum): all the data is there, its end isn't
};

struct NupPackage {
    uint64_t title_id;
    uint32_t version;
    uint8_t kind;  // 0 base, 1 update, 2 DLC
    std::vector<NupFile> files;
    std::vector<std::string> empty_dirs;
    uint8_t flags = 0;
};

// Where each table starts inside the file table (TOC), for the tests that break one field of it
struct NupLayout {
    size_t packages = 0, dirs = 0, files = 0, children = 0, pool = 0;
    size_t dir_count = 0, file_count = 0;
};

// Runs on the finished file table before its checksum is taken, so a broken field still has a matching checksum
using NupTweak = std::function<void(Bytes& toc, const NupLayout& at)>;

inline Bytes sha256_of(const uint8_t* data, size_t size) {
    Bytes digest(32);
    AVSHA* sha = av_sha_alloc();
    av_sha_init(sha, 256);
    av_sha_update(sha, data, size);
    av_sha_final(sha, digest.data());
    av_free(sha);
    return digest;
}

inline Bytes make_nup(const std::vector<NupPackage>& packages, const NupTweak& tweak = nullptr) {
    struct Node {
        const NupFile* file = nullptr;  // null for a folder
        std::map<std::string, Node> kids;  // std::string compares byte by byte, the order the spec asks for
        uint32_t id = 0;
    };
    std::vector<Node> roots(packages.size());
    for (size_t p = 0; p < packages.size(); p++) {
        auto folder = [&](const std::string& path, bool last_is_file) {
            Node* at = &roots[p];
            size_t from = 0;
            for (;;) {
                const size_t slash = path.find('/', from);
                if (slash == std::string::npos && last_is_file) return std::pair<Node*, std::string>(at, path.substr(from));
                at = &at->kids[path.substr(from, slash == std::string::npos ? std::string::npos : slash - from)];
                if (slash == std::string::npos) return std::pair<Node*, std::string>(at, "");
                from = slash + 1;
            }
        };
        for (const std::string& d : packages[p].empty_dirs) folder(d, false);
        for (const NupFile& f : packages[p].files) {
            const auto [dir, name] = folder(f.path, true);
            dir->kids[name].file = &f;
        }
    }

    // Folder numbers first, then file numbers: a child is a folder's number, or the folder count plus a file's
    std::vector<Node*> dirs, files;
    std::vector<std::string> dir_names, file_names;
    std::function<void(Node&, const std::string&)> number = [&](Node& n, const std::string& name) {
        if (n.file) {
            n.id = static_cast<uint32_t>(files.size());
            files.push_back(&n);
            file_names.push_back(name);
            return;
        }
        n.id = static_cast<uint32_t>(dirs.size());
        dirs.push_back(&n);
        dir_names.push_back(name);
        for (auto& [kid_name, kid] : n.kids) number(kid, kid_name);
    };
    for (Node& root : roots) number(root, "");

    Bytes pool;
    std::map<std::string, uint32_t> interned;
    auto intern = [&](const std::string& s) {
        const auto found = interned.find(s);
        if (found != interned.end()) return found->second;
        const uint32_t at = static_cast<uint32_t>(pool.size());
        pool.insert(pool.end(), s.begin(), s.end());
        return interned[s] = at;
    };

    std::vector<uint32_t> children;
    std::vector<std::pair<uint32_t, uint32_t>> ranges;
    for (Node* d : dirs) {
        ranges.push_back({static_cast<uint32_t>(children.size()), static_cast<uint32_t>(d->kids.size())});
        for (auto& [kid_name, kid] : d->kids) {
            children.push_back(kid.file ? static_cast<uint32_t>(dirs.size()) + kid.id : kid.id);
        }
    }
    for (const std::string& s : dir_names) intern(s);
    for (const std::string& s : file_names) intern(s);

    NupLayout at;
    at.dir_count = dirs.size();
    at.file_count = files.size();
    at.packages = 0x30;
    at.dirs = at.packages + packages.size() * 0x40;
    at.files = at.dirs + dirs.size() * 0x18;
    at.children = at.files + files.size() * 0x50;
    at.pool = at.children + children.size() * 4;
    const size_t toc_size = at.pool + pool.size(), blob_offset = align(0x80 + toc_size, 16);

    Bytes toc(toc_size), blob;
    memcpy(&toc[0], "TOC\x01", 4);
    put<uint32_t>(toc, 4, static_cast<uint32_t>(packages.size()));
    put<uint64_t>(toc, 0x08, dirs.size());
    put<uint64_t>(toc, 0x10, files.size());
    put<uint64_t>(toc, 0x18, at.pool);
    put<uint64_t>(toc, 0x20, pool.size());
    for (size_t p = 0; p < packages.size(); p++) {
        const size_t r = at.packages + p * 0x40;
        auto dir_of = [&](const char* name) {
            const auto found = roots[p].kids.find(name);
            return found == roots[p].kids.end() || found->second.file ? 0xFFFFFFFFu : found->second.id;
        };
        put<uint64_t>(toc, r, packages[p].title_id);
        put<uint32_t>(toc, r + 0x08, roots[p].id);
        put<uint32_t>(toc, r + 0x0C, dir_of("exefs"));
        put<uint32_t>(toc, r + 0x10, dir_of("romfs"));
        put<uint32_t>(toc, r + 0x14, packages[p].version);
        toc[r + 0x18] = packages[p].kind;
        toc[r + 0x19] = packages[p].flags;
    }
    for (size_t d = 0; d < dirs.size(); d++) {
        const size_t r = at.dirs + d * 0x18;
        put<uint32_t>(toc, r, intern(dir_names[d]));
        put<uint32_t>(toc, r + 4, static_cast<uint32_t>(dir_names[d].size()));
        put<uint32_t>(toc, r + 8, ranges[d].first);
        put<uint32_t>(toc, r + 12, ranges[d].second);
    }
    for (size_t f = 0; f < files.size(); f++) {
        const size_t r = at.files + f * 0x50;
        const NupFile& file = *files[f]->file;
        put<uint32_t>(toc, r, intern(file_names[f]));
        put<uint32_t>(toc, r + 4, static_cast<uint32_t>(file_names[f].size()));
        put<uint64_t>(toc, r + 0x08, file.data.size());
        memcpy(&toc[r + 0x20], sha256_of(file.data.data(), file.data.size()).data(), 32);
        if (file.data.empty()) continue;
        Bytes stored = file.data;
        if (file.zstd) {
            ZSTD_CCtx* zstd = ZSTD_createCCtx();
            ZSTD_CCtx_setParameter(zstd, ZSTD_c_compressionLevel, 3);
            ZSTD_CCtx_setParameter(zstd, ZSTD_c_checksumFlag, file.frame_cut ? 1 : 0);
            stored.resize(ZSTD_compressBound(file.data.size()));
            stored.resize(ZSTD_compress2(zstd, stored.data(), stored.size(), file.data.data(), file.data.size()));
            ZSTD_freeCCtx(zstd);
            if (file.frame_cut) stored.resize(stored.size() - 4);
        }
        blob.resize(align(blob.size(), 16));
        put<uint64_t>(toc, r + 0x10, blob_offset + blob.size());
        put<uint64_t>(toc, r + 0x18, stored.size());
        toc[r + 0x40] = file.zstd ? 1 : 0;
        blob.insert(blob.end(), stored.begin(), stored.end());
    }
    for (size_t c = 0; c < children.size(); c++) put<uint32_t>(toc, at.children + c * 4, children[c]);
    if (!pool.empty()) memcpy(&toc[at.pool], pool.data(), pool.size());
    if (tweak) tweak(toc, at);

    Bytes nup(blob_offset);
    memcpy(&nup[0], "NUP\x01", 4);
    put<uint16_t>(nup, 0x04, 0x80);
    put<uint16_t>(nup, 0x06, 1);
    put<uint64_t>(nup, 0x08, 0x80);
    put<uint64_t>(nup, 0x10, toc.size());
    memcpy(&nup[0x18], sha256_of(toc.data(), toc.size()).data(), 32);
    put<uint64_t>(nup, 0x38, blob_offset);
    put<uint64_t>(nup, 0x40, blob_offset + blob.size());
    put<uint32_t>(nup, 0x48, static_cast<uint32_t>(packages.size()));
    Bytes identity;
    for (const NupPackage& p : packages) {
        put<uint64_t>(identity, identity.size(), p.title_id);
        put<uint32_t>(identity, identity.size(), p.version);
        identity.push_back(p.kind);
    }
    memcpy(&nup[0x50], sha256_of(identity.data(), identity.size()).data(), 16);
    memcpy(&nup[0x80], toc.data(), toc.size());
    nup.insert(nup.end(), blob.begin(), blob.end());
    return nup;
}

// The made up game as .nup packages
struct NupGame {
    const Game& game;
    Bytes text = Bytes(200000, 'a'), only_base = random_bytes(333), added = random_bytes(444);

    NupPackage base(uint64_t title_id) const {
        return {title_id, 0, 0,
                {{"exefs/main", game.main_base, true},
                 {"exefs/main.npdm", game.npdm},
                 {"romfs/small.txt", game.small},
                 {"romfs/big.bin", game.big_base, true},
                 {"romfs/deep/deep.bin", game.deep},
                 {"romfs/text.txt", text, true},
                 {"romfs/only base.bin", only_base},
                 {"romfs/empty.bin", {}}},
                {"romfs/empty folder"}};
    }
    // What an update changes: the program, one data file, and one file that's new
    NupPackage update(uint64_t title_id, uint32_t version, const Bytes& main) const {
        return {title_id, version, 1,
                {{"exefs/main", main, true}, {"exefs/main.npdm", game.npdm}, {"romfs/big.bin", game.big_update}, {"romfs/added.bin", added}},
                {}};
    }
    NupPackage dlc(uint64_t title_id) const { return {title_id, 0, 2, {{"romfs/unlock.bin", game.dlc_file, true}}, {}}; }
};
