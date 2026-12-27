#include "launcher_build.h"

#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

namespace launcher_build {

namespace {

std::string shell_single_quote(const char* s) {
    std::string out;
    out.push_back('\'');
    for (const char* p = s ? s : ""; *p; ++p) {
        if (*p == '\'') {
            out += "'\\''";
        } else {
            out.push_back(*p);
        }
    }
    out.push_back('\'');
    return out;
}

}  // namespace

std::string pick_directory_dialog(const char* title) {
    std::string qtitle = shell_single_quote(title);
    std::string zcmd = "zenity --file-selection --directory --title=" + qtitle + " 2>/dev/null";
    std::string kcmd = "kdialog --getexistingdirectory . " + qtitle + " 2>/dev/null";
    const char* cmds[] = {zcmd.c_str(), kcmd.c_str()};
    for (const char* cmd : cmds) {
        FILE* fp = popen(cmd, "r");
        if (!fp) continue;
        char buf[1024];
        std::string res;
        if (fgets(buf, sizeof(buf), fp)) {
            res = buf;
            while (!res.empty() && (res.back() == '\n' || res.back() == '\r')) res.pop_back();
        }
        int rc = pclose(fp);
        if (rc == 0 && !res.empty()) return res;
    }
    return "";
}

std::string pick_file_dialog(const char* title, const char* extension) {
    const std::string qtitle = shell_single_quote(title);
    const std::string qfilter = shell_single_quote((std::string("*.") + extension).c_str());
    std::string zcmd = "zenity --file-selection --title=" + qtitle + " --file-filter=" + qfilter + " 2>/dev/null";
    std::string kcmd = "kdialog --getopenfilename . " + qfilter + " --title " + qtitle + " 2>/dev/null";
    const char* cmds[] = {zcmd.c_str(), kcmd.c_str()};
    for (const char* cmd : cmds) {
        FILE* fp = popen(cmd, "r");
        if (!fp) continue;
        char buf[1024];
        std::string res;
        if (fgets(buf, sizeof(buf), fp)) {
            res = buf;
            while (!res.empty() && (res.back() == '\n' || res.back() == '\r')) res.pop_back();
        }
        int rc = pclose(fp);
        if (rc == 0 && !res.empty()) return res;
    }
    return "";
}

int run_shell_stream(const std::string& cmd, BuildState& st) {
    st.append("$ " + cmd + "\n");
    int fds[2];
    if (pipe(fds) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    if (pid == 0) {
        dup2(fds[1], STDOUT_FILENO);
        dup2(fds[1], STDERR_FILENO);
        close(fds[0]);
        close(fds[1]);
        // Restore host LD_LIBRARY_PATH so system tools (xz, tar, curl, clang, python3)
        // never load older bundled libraries from the AppImage (e.g. liblzma.so.5).
        if (const char* orig_ld = getenv("ECHO_ORIG_LD_LIBRARY_PATH")) {
            if (orig_ld[0] != '\0') {
                setenv("LD_LIBRARY_PATH", orig_ld, 1);
            } else {
                unsetenv("LD_LIBRARY_PATH");
            }
        } else if (getenv("APPIMAGE") || getenv("APPDIR")) {
            unsetenv("LD_LIBRARY_PATH");
        }
        execl("/bin/bash", "bash", "-c", cmd.c_str(), (char*)nullptr);
        _exit(127);
    }
    close(fds[1]);
    st.active_pid.store(static_cast<int>(pid), std::memory_order_release);
    char buf[512];
    ssize_t n;
    while ((n = read(fds[0], buf, sizeof(buf) - 1)) > 0) {
        buf[n] = '\0';
        st.append(buf);
        if (st.cancel.load(std::memory_order_relaxed)) {
            kill(pid, SIGTERM);
            break;
        }
    }
    close(fds[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    st.active_pid.store(-1, std::memory_order_release);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

void stop_process(int pid) {
    kill(pid, SIGTERM);
}

}  // namespace launcher_build
