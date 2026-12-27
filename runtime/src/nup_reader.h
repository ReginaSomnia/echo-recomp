#pragma once
// Reads the game out of a .nup package (https://github.com/a55uka/nup): the base game, its updates and its DLC in
// 1 file as plain file trees, not encrypted, so no keys are needed. Paths are UTF-8. Every function throws
// nup::Error with one line that says what to fix.

#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace nup {

struct Error : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct Hooks {
    std::function<void(uint64_t done, uint64_t total)> progress;  // bytes of game data written so far
    std::function<bool()> cancelled;
    std::function<void(const std::string& line)> log;
};

struct Contents {
    bool update = false;   // it holds an update of the game
    std::vector<int> dlc;  // the numbers of the DLC it holds, sorted
};

// What the file holds of the game app_id. An Error if it isn't a .nup, is damaged or has no base game of app_id.
Contents check(const std::string& nup_path, uint64_t app_id);

// Writes <out_dir>/exefs and <out_dir>/romfs: the base game's files with the newest update's files on top, each one
// checked against its SHA-256. It all goes to <out_dir>.partial first, so out_dir is either complete or not there.
// False if hooks.cancelled said so.
bool extract_game(const std::string& nup_path, uint64_t app_id, const std::string& out_dir, const Hooks& hooks);

// Writes the DLC with this number to <dlc_root>/<number>. False if hooks.cancelled said so.
bool extract_addon(const std::string& nup_path, uint64_t app_id, int number, const std::string& dlc_root,
                   const Hooks& hooks);

}  // namespace nup
