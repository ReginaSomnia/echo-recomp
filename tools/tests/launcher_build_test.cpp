// Runs the launcher's Windows build steps on a folder of made up "generated" C files, with spaces and accents in
// every path:
//   launcher_build_test <repo root> <libecho_recomp.dll.a> <scratch folder> [zig | bad-download]
// The scratch folder is deleted and made again. Without a 4th argument it needs a clang for MinGW on PATH and checks
// a build, a second build that has nothing to compile, a cancel halfway and the build after it.
// "bad-download" and "zig" take clang off PATH: the first checks a failed compiler download leaves nothing behind,
// the second downloads Zig for real (100 MB) and builds with it.
#include "launcher_build.h"

#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <thread>

#include <windows.h>
#include <tlhelp32.h>

namespace fs = std::filesystem;
using namespace launcher_build;

static int g_failed;

#define CHECK(cond)                                                    \
    do {                                                               \
        if (cond) {                                                    \
            printf("ok   %s\n", #cond);                                \
        } else {                                                       \
            printf("FAIL %s (%s:%d)\n", #cond, __FILE__, __LINE__);    \
            g_failed = 1;                                              \
        }                                                              \
        fflush(stdout);                                                \
    } while (0)

static const int kFillerFiles = 16;

static std::string slashes(std::string s) {
    for (char& ch : s) {
        if (ch == '\\') ch = '/';
    }
    return s;
}

static void write_sources(const fs::path& gen_dir) {
    fs::create_directories(gen_dir);
    std::ofstream tables(gen_dir / "tables.c", std::ios::binary);
    tables << "#include \"gamelib.h\"\n"
              "static void fake_fn(Cpu *c) {\n"
              "    FN_ENTER(0x7101000000ull);\n"
              "    c->x[0] = rt_ticks();\n"
              "    if (rt_hook(c, 1)) return;\n"
              "    __attribute__((musttail)) return rt_dispatch(c);\n"
              "}\n"
              "static void fake_trap(Cpu *c) {\n"
              "    if (c->x[0] == 1) rt_svc(c, 0, c->pc);\n"
              "    if (c->x[0] == 2) rt_brk(c, 0, c->pc);\n"
              "    rt_udf(c, c->pc);\n"
              "}\n"
              "const uint64_t subsdk0_fn_addrs[] = {0x7100000000ull};\n"
              "const GuestFn subsdk0_fn_ptrs[] = {fake_trap};\n"
              "const uint64_t subsdk0_fn_count = 1;\n"
              "const uint64_t main_fn_addrs[] = {0x7101000000ull};\n"
              "const GuestFn main_fn_ptrs[] = {fake_fn};\n"
              "const uint64_t main_fn_count = 1;\n";
    // Big enough that each file takes a moment to compile, so the cancel lands while compilers are running.
    for (int file = 0; file < kFillerFiles; file++) {
        std::ofstream out(gen_dir / ("filler_" + std::to_string(file) + ".c"), std::ios::binary);
        out << "#include \"cpu.h\"\n";
        for (int fn = 0; fn < 1500; fn++) {
            out << "void filler_" << file << "_" << fn << "(Cpu *c) {\n"
                << "    for (int i = 0; i < 31; i++) c->x[i] = (c->x[(i * 7 + " << fn << ") % 31] ^ " << (fn * 2654435761u)
                << "u) + LD64(c->sp + i * 8);\n"
                << "}\n";
        }
    }
}

static int count_files(const fs::path& dir, const char* extension) {
    int n = 0;
    std::error_code ec;
    for (const fs::directory_entry& entry : fs::recursive_directory_iterator(dir, ec)) {
        if (entry.is_regular_file() && entry.path().extension() == extension) n++;
    }
    return n;
}

static int count_in_log(BuildState& st, const char* text) {
    std::lock_guard lock(st.mu);
    int n = 0;
    for (size_t at = st.log.find(text); at != std::string::npos; at = st.log.find(text, at + 1)) n++;
    return n;
}

static int child_processes() {
    int n = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof entry;
    for (BOOL more = Process32FirstW(snap, &entry); more; more = Process32NextW(snap, &entry)) {
        if (entry.th32ParentProcessID != GetCurrentProcessId()) continue;
        // A pid can still be listed for a moment after its process ended
        HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, entry.th32ProcessID);
        if (process && WaitForSingleObject(process, 0) == WAIT_TIMEOUT) n++;
        if (process) CloseHandle(process);
    }
    CloseHandle(snap);
    return n;
}

// 1 = built, 0 = cancelled, -1 = a step failed (its text is in *error)
static int build(const BuildRequest& req, BuildState& st, std::string* error = nullptr) {
    {
        std::lock_guard lock(st.mu);
        st.log.clear();
    }
    try {
        return run_build_steps_windows(req, st, [](const char* step) { printf("step %s\n", step); }, [] {}) ? 1 : 0;
    } catch (const std::exception& e) {
        printf("build failed: %s\n", e.what());
        if (error) *error = e.what();
        return -1;
    }
}

// A clang.exe in the current folder isn't the compiler: programs are looked up in PATH only. The planted one says it
// builds for MinGW and leaves a file behind every time it runs.
static void test_current_folder_not_searched(const BuildRequest& req, const fs::path& scratch) {
    const fs::path planted = scratch / "planted ñ", marker = planted / "planted-ran.txt";
    fs::create_directories(planted);
    {
        std::ofstream source(planted / "planted.c", std::ios::binary | std::ios::trunc);
        source << "#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n"
                  "int main(int argc, char **argv) {\n"
                  "    const char *marker = getenv(\"PLANTED_MARKER\");\n"
                  "    FILE *f = fopen(marker ? marker : \"planted-ran.txt\", \"w\");\n"
                  "    if (f) fclose(f);\n"
                  "    if (argc > 1 && !strcmp(argv[1], \"-dumpmachine\")) { puts(\"x86_64-w64-windows-gnu\"); return 0; }\n"
                  "    return 1;\n}\n";
    }
    const std::wstring compile = L"clang -o \"" + (planted / "clang.exe").wstring() + L"\" \"" +
                                 (planted / "planted.c").wstring() + L"\"";
    if (_wsystem(compile.c_str()) != 0 || !fs::is_regular_file(planted / "clang.exe")) {
        CHECK(!"the planted clang.exe was built");
        return;
    }
    _wputenv_s(L"PLANTED_MARKER", marker.wstring().c_str());
    const fs::path before = fs::current_path();
    fs::current_path(planted);
    BuildState st;
    CHECK(build(req, st) == 1);
    CHECK(!fs::exists(marker));
    fs::current_path(before);
}

// A Cancel that lands while no program is running must stop the next one before it runs a line. Uses the planted
// clang.exe of the test above, this time first in PATH so it is the compiler.
static void test_cancelled_program_never_runs(const BuildRequest& req, const fs::path& scratch) {
    const fs::path planted = scratch / "planted ñ", marker = planted / "planted-ran.txt";
    std::error_code ec;
    fs::remove(marker, ec);
    std::wstring old_path(32768, L'\0');
    old_path.resize(GetEnvironmentVariableW(L"PATH", old_path.data(), static_cast<DWORD>(old_path.size())));
    _wputenv_s(L"PATH", (planted.wstring() + L";" + old_path).c_str());
    BuildState st;
    st.cancel.store(true);
    CHECK(build(req, st) == 0);
    CHECK(!fs::exists(marker));
    _wputenv_s(L"PATH", old_path.c_str());
}

static void test_with_clang(const BuildRequest& req, const fs::path& work, const fs::path& data) {
    BuildState st;
    const fs::path dll = data / "echo_game.dll", obj = work / "obj";
    const int objects = kFillerFiles + 2;  // the filler files, tables.c and tools/gamelib_entry.c

    CHECK(build(req, st) == 1);
    CHECK(fs::is_regular_file(dll));
    CHECK(count_files(obj, ".o") == objects);
    CHECK(count_in_log(st, "[cc] ") == objects);
    CHECK(count_files(obj, ".tmp") == 0 && count_files(data, ".part") == 0);

    CHECK(build(req, st) == 1);
    CHECK(count_in_log(st, "[cc] ") == 0);

    // A changed source is compiled again, alone
    fs::last_write_time(work / "generated" / "filler_3.c", fs::file_time_type::clock::now());
    CHECK(build(req, st) == 1);
    CHECK(count_in_log(st, "[cc] ") == 1 && count_in_log(st, "[cc] filler_3.c") == 1);

    // Cancel while the compilers run
    BuildRequest all = req;
    all.clean_all_obj = true;
    const auto dll_time = fs::last_write_time(dll);
    int result = -2;
    std::thread builder([&] { result = build(all, st); });
    for (int i = 0; i < 600 && count_in_log(st, "[cc] ") == 0; i++) Sleep(50);
    Sleep(400);
    const auto cancelled_at = std::chrono::steady_clock::now();
    st.cancel.store(true);
    if (st.active_pid.load() > 0) stop_process(st.active_pid.load());
    builder.join();
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - cancelled_at).count();
    printf("cancel took %.2f s, %d of %d objects were done\n", seconds, count_files(obj, ".o"), objects);
    CHECK(result == 0);
    CHECK(seconds < 2.0);
    CHECK(child_processes() == 0);
    CHECK(count_files(obj, ".o") < objects);
    CHECK(count_files(obj, ".tmp") == 0 && count_files(data, ".part") == 0);
    CHECK(fs::last_write_time(dll) == dll_time);

    // The next build finishes what the cancelled one left
    const int done_before = count_files(obj, ".o");
    st.cancel.store(false);
    CHECK(build(req, st) == 1);
    CHECK(count_in_log(st, "[cc] ") == objects - done_before);
    CHECK(count_files(obj, ".o") == objects);
    CHECK(fs::last_write_time(dll) > dll_time);

    // A source with an error stops the build and keeps the library that worked
    const auto good_time = fs::last_write_time(dll);
    std::ofstream(work / "generated" / "broken.c", std::ios::binary) << "this is not C\n";
    std::string error;
    CHECK(build(req, st, &error) == -1);
    CHECK(error == "Failed while compiling the game library");
    CHECK(fs::last_write_time(dll) == good_time && count_files(obj, ".tmp") == 0);
    fs::remove(work / "generated" / "broken.c");
}

static void test_bad_download(const BuildRequest& req, const fs::path& work) {
    BuildState st;
    // Nothing listens on port 9, so curl fails right away
    _putenv_s("HTTPS_PROXY", "http://127.0.0.1:9");
    std::string error;
    CHECK(build(req, st, &error) == -1);
    CHECK(error == "Failed while downloading the Zig compiler");
    int left = 0;
    std::error_code ec;
    for (const fs::directory_entry& entry : fs::directory_iterator(work / "toolchain", ec)) {
        printf("left behind: %s\n", entry.path().filename().string().c_str());
        left++;
    }
    CHECK(left == 0);
    _putenv_s("HTTPS_PROXY", "");
}

static void test_with_zig(const BuildRequest& req, const fs::path& work, const fs::path& data) {
    BuildState st;
    const bool had_zig = fs::is_regular_file(work / "toolchain" / "zig-0.17.0" / "zig.exe");
    CHECK(build(req, st) == 1);
    CHECK(count_in_log(st, "downloading portable Zig") == (had_zig ? 0 : 1));
    CHECK(fs::is_regular_file(work / "toolchain" / "zig-0.17.0" / "zig.exe"));
    CHECK(count_files(work / "toolchain", ".zip") == 0 && count_files(work / "toolchain", ".part") == 0);
    CHECK(fs::is_regular_file(data / "echo_game.dll"));
    CHECK(count_files(work / "obj", ".o") == kFillerFiles + 2);
    // Zig's linker writes a .pdb and an import .lib by default, and the real .pdb is 1.4 GB
    CHECK(count_files(data, ".pdb") == 0 && count_files(data, ".lib") == 0);

    // Already there: used without downloading again
    BuildRequest all = req;
    all.clean_all_obj = true;
    CHECK(build(all, st) == 1);
    CHECK(count_in_log(st, "downloading portable Zig") == 0);
}

int main(int argc, char** argv) {
    if (argc < 4) {
        printf("usage: launcher_build_test <repo root> <libecho_recomp.dll.a> <scratch folder> [zig | bad-download]\n");
        return 2;
    }
    const std::string mode = argc > 4 ? argv[4] : "";
    const fs::path scratch = fs::path(argv[3]);
    const fs::path work = scratch / "work root ñ", data = scratch / "data folder ñ";
    // "zig" keeps the compiler a "bad-download" or an earlier "zig" run left, the other runs start clean
    std::error_code ec;
    if (mode != "zig") fs::remove_all(scratch, ec);
    fs::remove_all(work / "generated", ec);
    fs::remove_all(work / "obj", ec);
    fs::remove_all(data, ec);
    write_sources(work / "generated");
    _putenv_s("NIER_DATA", slashes(data.string()).c_str());

    BuildRequest req;
    req.tools_root = slashes(argv[1]);
    req.work_root = slashes(work.string());
    req.build_root = req.work_root;
    req.import_lib = slashes(argv[2]);
    req.do_compile = true;

    if (mode.empty()) {
        test_current_folder_not_searched(req, scratch);
        test_cancelled_program_never_runs(req, scratch);
        fs::remove_all(work / "obj", ec);
        fs::remove_all(data, ec);
        test_with_clang(req, work, data);
    } else {
        // Only Windows' own folder, so no clang is found
        wchar_t system_dir[MAX_PATH];
        GetSystemDirectoryW(system_dir, MAX_PATH);
        _wputenv_s(L"PATH", system_dir);
        if (mode == "bad-download") test_bad_download(req, work);
        else test_with_zig(req, work, data);
    }
    printf("%s\n", g_failed ? "launcher_build_test FAILED" : "launcher_build_test passed");
    return g_failed;
}
