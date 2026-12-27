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
