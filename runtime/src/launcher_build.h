#pragma once
// The parts of the launcher's build step that differ per system: launcher_posix.cpp and launcher_win.cpp.

#include <sys/stat.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <string>

namespace launcher_build {

inline std::string nier_data_dir() {
    const char* d = getenv("NIER_DATA");
    return (d && d[0]) ? std::string(d) : std::string(".");
}

struct BuildState {
    std::mutex mu;
    std::string log;
    std::string log_path;
    FILE* log_fp = nullptr;
    std::atomic<bool> running{false};
    std::atomic<bool> cancel{false};
    std::atomic<int> active_pid{-1};
    std::atomic<float> progress{0.0f};
    std::string status = "Ready to set up.";
    std::atomic<bool> finished_ok{false};
    std::atomic<bool> failed{false};

    void open_log_file() {
        std::lock_guard lock(mu);
        if (log_fp) {
            fclose(log_fp);
            log_fp = nullptr;
        }
        std::string dir = nier_data_dir();
        mkdir(dir.c_str(), 0755);
        log_path = dir + "/launcher.log";
        log_fp = fopen(log_path.c_str(), "wb");
    }

    void close_log_file() {
        std::lock_guard lock(mu);
        if (log_fp) {
            fflush(log_fp);
            fclose(log_fp);
            log_fp = nullptr;
        }
    }

    void append(const std::string& line) {
        std::lock_guard lock(mu);
        log += line;
        if (log.size() > 128 * 1024) {
            log.erase(0, log.size() - 96 * 1024);
        }
        if (log_fp) {
            fwrite(line.data(), 1, line.size(), log_fp);
            fflush(log_fp);
        }
        fwrite(line.data(), 1, line.size(), stderr);
        fflush(stderr);
    }

    void set_status(const std::string& s) {
        std::lock_guard lock(mu);
        status = s;
    }

    std::string get_status() {
        std::lock_guard lock(mu);
        return status;
    }
};

// Runs a shell command line with its output appended to st. Returns its exit code, -1 if it couldn't run.
int run_shell_stream(const std::string& cmd, BuildState& st);

// Asks the process started by run_shell_stream (st.active_pid) to stop.
void stop_process(int pid);

// The system's folder picker. Empty string if the user closed it or there's none.
std::string pick_directory_dialog(const char* title = "Choose Folder");

// The same for one file with this extension ("nup").
std::string pick_file_dialog(const char* title, const char* extension);

// The game as a .nup package instead of an extracted folder: launcher_nup.cpp. A .nup has the base game, its
// update and maybe DLC inside as plain files.

// A name that ends in .nup and isn't a folder. The file doesn't have to be there: at play time the game is
// extracted already, and the .nup may be on a drive that isn't plugged in.
bool is_nup_path(const std::string& path);

// Where the game from the .nup is extracted to: <data folder>/game
std::string extracted_game_dir();

// Extracts the .nup into <data folder>/game and its DLC into <data folder>/dlc/<number>, only what changed since
// the last time, and removes the DLC it extracted before that isn't in this .nup. progress gets 0..1 of the game's
// extraction and a line for it. False if st.cancel was set, throws nup::Error if the file can't be used.
bool extract_nup(BuildState& st, const std::string& nup_path, const std::function<void(float, const char*)>& progress);

// The file of the launcher's .nup row between runs: <data folder>/nup_input.txt, which only has the path.
std::string load_nup_input();
void save_nup_input(const std::string& nup_path);

#ifdef _WIN32
struct BuildRequest {
    std::string tools_root;  // has tools/gen.py and runtime/src/*.h
    std::string work_root;   // gets generated/
    std::string build_root;  // gets obj/ and toolchain/ (the downloaded compiler)
    std::string game_dir;
    std::string import_lib;  // libecho_recomp.dll.a: what echo_game.dll takes from the exe
    bool do_gen = false, do_jt = false, do_compile = false;
    bool clean_all_obj = false, clean_entry_obj = false;
};

// The launcher's build without bash: same steps, order, messages and files as the Linux command lines in launcher.cpp.
// step names the step that starts, step_done says one finished. Returns false if the build was cancelled, and throws
// std::runtime_error with the text for the status line if a step failed.
bool run_build_steps_windows(const BuildRequest& req, BuildState& st, const std::function<void(const char*)>& step,
                             const std::function<void()>& step_done);
#endif

}  // namespace launcher_build
