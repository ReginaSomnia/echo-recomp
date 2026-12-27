#pragma once
// What the .nup reader is built on: reading a file by offset, and writing a folder that's either complete
// or not there. Not part of what the launcher uses, that's nup_reader.h.

#include "nup_reader.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace package_io {

namespace fs = std::filesystem;

[[noreturn]] __attribute__((format(printf, 1, 2))) inline void fail(const char* fmt, ...) {
    char text[1024];
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof text, fmt, args);
    va_end(args);
    throw nup::Error(text);
}

struct Cancelled {};

inline fs::path to_path(const std::string& utf8) {
    return fs::path(std::u8string(utf8.begin(), utf8.end()));
}

inline std::string to_utf8(const fs::path& path) {
    const std::u8string s = path.u8string();
    return std::string(s.begin(), s.end());
}

inline std::string file_name(const fs::path& path) {
    return to_utf8(path.filename());
}

template <typename T>
T get(const uint8_t* p) {
    T v;
    memcpy(&v, p, sizeof v);
    return v;
}

struct Reader {
    virtual ~Reader() = default;
    virtual void read(uint64_t offset, void* dst, size_t size) = 0;
};

struct FileReader : Reader {
    FILE* f;
    std::string name;
    explicit FileReader(const fs::path& path) : name(file_name(path)) {
#ifdef _WIN32
        f = _wfopen(path.c_str(), L"rb");
#else
        f = fopen(path.c_str(), "rb");
#endif
        if (!f) fail("can't open %s", name.c_str());
        setvbuf(f, nullptr, _IONBF, 0);
    }
    ~FileReader() override { fclose(f); }
    void read(uint64_t offset, void* dst, size_t size) override {
#ifdef _WIN32
        int moved = _fseeki64(f, static_cast<long long>(offset), SEEK_SET);
#else
        int moved = fseeko(f, static_cast<off_t>(offset), SEEK_SET);
#endif
        if (moved != 0 || fread(dst, 1, size, f) != size) fail("%s is cut short, the file isn't complete", name.c_str());
    }
};

struct Run {
    const nup::Hooks& hooks;
    uint64_t total = 0, done = 0, shown = 0;
    std::vector<uint8_t> chunk = std::vector<uint8_t>(4u << 20);

    void stop_if_cancelled() const {
        if (hooks.cancelled && hooks.cancelled()) throw Cancelled{};
    }
    void add(uint64_t n) {
        done += n;
        if (hooks.progress && (done - shown >= (32ull << 20) || done == total)) {
            shown = done;
            hooks.progress(done, total);
        }
    }
    void log(const std::string& line) const {
        if (hooks.log) hooks.log(line);
    }
};

inline fs::path join_utf8(const fs::path& dir, const std::string& name) {
    return dir / to_path(name);
}

inline void make_folders(const fs::path& dir) {
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) fail("can't create the folder %s", to_utf8(dir).c_str());
}

inline bool safe_name(const std::string& name) {
    return !name.empty() && name != "." && name != ".." && name.find_first_of("/\\:") == std::string::npos &&
           name.find('\0') == std::string::npos;
}

// <target>.partial while it's being written, so target is either complete or not there
struct Staged {
    fs::path target, partial;
    explicit Staged(const fs::path& target) : target(target), partial(target) {
        partial += ".partial";
        discard();
        make_folders(partial);
    }
    void discard() const {
        std::error_code ec;
        fs::remove_all(partial, ec);
    }
    void finish() const {
        std::error_code ec;
        fs::remove_all(target, ec);
        if (ec) fail("can't replace the folder %s, a program may have a file open in it", to_utf8(target).c_str());
        fs::rename(partial, target, ec);
        if (ec) fail("can't move the extracted files to %s", to_utf8(target).c_str());
    }
};

template <typename Work>
bool staged(const fs::path& target, Work work) {
    const Staged stage(target);
    try {
        work(stage.partial);
        stage.finish();
        return true;
    } catch (const Cancelled&) {
        stage.discard();
        return false;
    } catch (...) {
        stage.discard();
        throw;
    }
}

}  // namespace package_io
