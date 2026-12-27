// The launcher's side of .nup support: what has to be extracted into the data folder, and what's there already
// from the last time. The reading itself is nup_reader.cpp.
#include "launcher.h"
#include "launcher_build.h"
#include "nup_reader.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <vector>

namespace fs = std::filesystem;

namespace launcher_build {
namespace {

// Final Fantasy Resonance. Its update is this + 0x800, its DLC this + 0x1000 + the DLC's number.
constexpr uint64_t kAppId = 0x0100606026F12000ull;

fs::path to_path(const std::string& utf8) {
    return fs::path(std::u8string(utf8.begin(), utf8.end()));
}

std::string to_utf8(const fs::path& path) {
    const std::u8string s = path.u8string();
    return std::string(s.begin(), s.end());
}

// What tells one file from another without reading it: name, size and when it was last written. This is what the
// .source files hold, so the same .nup isn't extracted twice. Empty if the file isn't there.
std::string source_line(const std::string& path) {
    std::error_code ec;
    const fs::path p = to_path(path);
    if (!fs::is_regular_file(p, ec)) return "";
    const uintmax_t size = fs::file_size(p, ec);
    const auto written = std::chrono::duration_cast<std::chrono::microseconds>(fs::last_write_time(p, ec).time_since_epoch());
    return to_utf8(p.filename()) + "\t" + std::to_string(size) + "\t" + std::to_string(static_cast<long long>(written.count()));
}

std::string read_text(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void write_text(const fs::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
}

// A name that ends like that (in small or capital letters) and isn't a folder
bool has_extension(const std::string& path, const char* wanted) {
    std::error_code ec;
    const fs::path p = to_path(path);
    std::string ext = to_utf8(p.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char ch) { return static_cast<char>(tolower(ch)); });
    return ext == wanted && !fs::is_directory(p, ec);
}

// The DLC this function extracted before: number -> what its .source file says
std::map<int, std::string> extracted_dlc(const fs::path& dlc_root) {
    std::map<int, std::string> out;
    std::error_code ec;
    for (fs::directory_iterator it(dlc_root, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path& p = it->path();
        const std::string stem = to_utf8(p.stem());
        if (p.extension() != ".source" || stem.empty() || stem.size() > 4 ||
            !std::all_of(stem.begin(), stem.end(), [](char ch) { return ch >= '0' && ch <= '9'; })) {
            continue;
        }
        out[std::stoi(stem)] = read_text(p);
    }
    return out;
}

}  // namespace

bool is_nup_path(const std::string& path) {
    return has_extension(path, ".nup");
}

std::string extracted_game_dir() {
    return nier_data_dir() + "/game";
}

bool extract_nup(BuildState& st, const std::string& nup_path, const std::function<void(float, const char*)>& progress) {
    const fs::path data = to_path(nier_data_dir()), game = data / "game", dlc_root = data / "dlc";
    std::error_code ec;
    fs::create_directories(data, ec);

    // Everything is checked before anything is written, so a dlc folder in the way doesn't show up after 8 GB of game.
    const std::string line = source_line(nup_path);
    if (line.empty()) throw nup::Error("File not found.");
    // Always read, it's only the .nup's file table: the DLC list below needs it even when the game is extracted
    const nup::Contents in_nup = nup::check(nup_path, kAppId);
    const std::string game_stamp = line + "\n", old_stamp = read_text(data / "game.source");
    const bool game_needed = old_stamp != game_stamp || !fs::is_regular_file(game / "exefs" / "main", ec);
    if (game_needed && old_stamp.empty() && fs::exists(game, ec)) {
        throw nup::Error("The data folder already has a game folder that didn't come from a .nup (" + to_utf8(game) +
                         "). Move it or delete it first.");
    }

    const std::map<int, std::string> before = extracted_dlc(dlc_root);
    std::vector<int> dlc_needed;
    for (const int number : in_nup.dlc) {
        const auto old = before.find(number);
        if (old != before.end() && old->second == line && fs::is_directory(dlc_root / std::to_string(number), ec)) continue;
        if (old == before.end() && fs::exists(dlc_root / std::to_string(number), ec)) {
            throw nup::Error("The data folder already has a dlc/" + std::to_string(number) +
                             " folder that didn't come from a .nup. Move it or delete it first.");
        }
        dlc_needed.push_back(number);
    }

    nup::Hooks hooks;
    hooks.cancelled = [&] { return st.cancel.load(std::memory_order_relaxed); };
    hooks.log = [&](const std::string& text) { st.append(text); };

    if (game_needed) {
        st.set_status("Extracting the game files...");
        hooks.progress = [&](uint64_t done, uint64_t total) {
            char text[96];
            snprintf(text, sizeof text, "Extracting the game files (%llu of %llu MB)", static_cast<unsigned long long>(done >> 20),
                     static_cast<unsigned long long>(total >> 20));
            st.set_status(text);
            if (progress) progress(total ? static_cast<float>(static_cast<double>(done) / static_cast<double>(total)) : 1.0f, text);
        };
        if (!nup::extract_game(nup_path, kAppId, to_utf8(game), hooks)) return false;
        write_text(data / "game.source", game_stamp);
        hooks.progress = nullptr;
    } else {
        st.append("The game files from this .nup are extracted already.\n");
    }

    for (const int number : dlc_needed) {
        st.set_status("Extracting DLC " + std::to_string(number) + "...");
        if (!nup::extract_addon(nup_path, kAppId, number, to_utf8(dlc_root), hooks)) return false;
        write_text(dlc_root / (std::to_string(number) + ".source"), line);
        st.append("Extracted DLC " + std::to_string(number) + ".\n");
    }
    for (const auto& [n, old_line] : before) {
        if (std::find(in_nup.dlc.begin(), in_nup.dlc.end(), n) != in_nup.dlc.end()) continue;
        fs::remove_all(dlc_root / std::to_string(n), ec);
        fs::remove(dlc_root / (std::to_string(n) + ".source"), ec);
        st.append("Removed DLC " + std::to_string(n) + ", it isn't in this .nup.\n");
    }
    return true;
}

std::string load_nup_input() {
    std::ifstream file(to_path(nier_data_dir()) / "nup_input.txt", std::ios::binary);
    std::string line;
    std::getline(file, line);
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    return line;
}

void save_nup_input(const std::string& nup_path) {
    std::error_code ec;
    const fs::path data = to_path(nier_data_dir());
    fs::create_directories(data, ec);
    write_text(data / "nup_input.txt", nup_path + "\n");
}

}  // namespace launcher_build

extern "C" bool echo_nup_game_dir(const char* game, char* out, size_t out_size) {
    if (!game || !launcher_build::is_nup_path(game)) return false;
    snprintf(out, out_size, "%s", launcher_build::extracted_game_dir().c_str());
    return true;
}
