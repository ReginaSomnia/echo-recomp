#include "launcher_build.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <windows.h>
#include <bcrypt.h>
#include <shobjidl.h>

namespace fs = std::filesystem;

namespace launcher_build {

namespace {

using Env = std::vector<std::pair<std::string, std::string>>;

// Every process a build starts is in this job, so stopping the build stops the compilers and whatever they started.
// It's never closed: Windows ends what's left in it when the launcher itself exits.
HANDLE build_job() {
    static HANDLE job = [] {
        HANDLE h = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (h) SetInformationJobObject(h, JobObjectExtendedLimitInformation, &limits, sizeof limits);
        return h;
    }();
    return job;
}

// The launcher's Cancel button only calls stop_process while st.active_pid is above 0, and several compilers run at
// once, so active_pid stays set from the first process started until the last one ends.
std::mutex g_running_mu;
int g_running = 0;

// The runtime's strings are in the process code page (UTF-8 through the exe's manifest on Windows 10 1903 and later).
std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_ACP, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_ACP, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::string narrow(const wchar_t* w) {
    int n = WideCharToMultiByte(CP_ACP, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string out(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_ACP, 0, w, -1, out.data(), n, nullptr, nullptr);
    return out;
}

fs::path to_path(const std::string& s) {
    return fs::path(widen(s));
}

// Forward slashes, like every path the runtime builds itself.
std::string to_string(const fs::path& p) {
    std::string out = narrow(p.c_str());
    std::replace(out.begin(), out.end(), '\\', '/');
    return out;
}

// One argument, quoted the way the C runtime of the started program splits its command line:
// backslashes are only special in front of a quote, where each one is doubled.
void append_quoted(std::string& line, const std::string& arg) {
    if (!line.empty()) line += ' ';
    if (!arg.empty() && arg.find_first_of(" \t\"") == std::string::npos) {
        line += arg;
        return;
    }
    line += '"';
    size_t slashes = 0;
    for (char ch : arg) {
        if (ch == '\\') {
            slashes++;
            continue;
        }
        line.append(ch == '"' ? slashes * 2 + 1 : slashes, '\\');
        slashes = 0;
        line += ch;
    }
    line.append(slashes * 2, '\\');
    line += '"';
}

// This process's environment with the names in extra replaced or added.
std::vector<wchar_t> environment_with(const Env& extra) {
    std::vector<wchar_t> block;
    if (LPWCH current = GetEnvironmentStringsW()) {
        for (const wchar_t* entry = current; *entry; entry += wcslen(entry) + 1) {
            const wchar_t* eq = wcschr(entry + 1, L'=');
            std::wstring name = eq ? std::wstring(entry, eq) : std::wstring(entry);
            bool replaced = false;
            for (const auto& [key, value] : extra) {
                if (_wcsicmp(name.c_str(), widen(key).c_str()) == 0) replaced = true;
            }
            if (!replaced) block.insert(block.end(), entry, entry + wcslen(entry) + 1);
        }
        FreeEnvironmentStringsW(current);
    }
    for (const auto& [key, value] : extra) {
        std::wstring entry = widen(key) + L"=" + widen(value);
        block.insert(block.end(), entry.c_str(), entry.c_str() + entry.size() + 1);
    }
    block.push_back(L'\0');
    return block;
}

// Runs argv[0] with the rest as its arguments. Its stdout and stderr go to st, or to *capture when that's given.
// Returns the exit code, or -1 if it couldn't start or the build was cancelled.
int run_process(const std::vector<std::string>& argv, const Env& env, BuildState& st, std::string* capture = nullptr) {
    std::string line;
    for (const std::string& arg : argv) append_quoted(line, arg);

    SECURITY_ATTRIBUTES inherit{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE out_read = nullptr, out_write = nullptr;
    if (!CreatePipe(&out_read, &out_write, &inherit, 0)) return -1;
    SetHandleInformation(out_read, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr);

    // Only these 2 handles go to the child. With plain inheritance, compilers started at the same time from other
    // threads would each hold the others' pipes open, and no pipe would report its end until all of them exit.
    HANDLE passed[2] = {out_write, nul};
    SIZE_T attr_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
    std::vector<char> attr_buf(attr_size);
    auto* attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_buf.data());
    bool attrs_ok = InitializeProcThreadAttributeList(attrs, 1, 0, &attr_size) &&
                    UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, passed,
                                              (nul != INVALID_HANDLE_VALUE ? 2 : 1) * sizeof(HANDLE), nullptr, nullptr);

    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof si;
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = nul;
    si.StartupInfo.hStdOutput = out_write;
    si.StartupInfo.hStdError = out_write;
    si.lpAttributeList = attrs;

    std::wstring wline = widen(line);
    std::vector<wchar_t> env_block = environment_with(env);
    HANDLE job = build_job();
    PROCESS_INFORMATION pi{};
    // Suspended until it's in the job, so nothing it starts can be outside of it.
    BOOL started = attrs_ok &&
                   CreateProcessW(nullptr, wline.data(), nullptr, nullptr, TRUE,
                                  CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
                                  env_block.data(), nullptr, &si.StartupInfo, &pi);
    DWORD start_error = started ? 0 : GetLastError();
    if (attrs_ok) DeleteProcThreadAttributeList(attrs);
    CloseHandle(out_write);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!started) {
        st.append("could not start " + (argv.empty() ? std::string("(nothing)") : argv[0]) + " (Windows error " +
                  std::to_string(start_error) + ")\n");
        CloseHandle(out_read);
        return -1;
    }
    if (job) AssignProcessToJobObject(job, pi.hProcess);
    {
        std::lock_guard lock(g_running_mu);
        if (g_running++ == 0) st.active_pid.store(static_cast<int>(pi.dwProcessId), std::memory_order_release);
    }
    // A Cancel from before this point found no process to stop, or stopped the job before this one was in it
    if (st.cancel.load(std::memory_order_acquire)) TerminateProcess(pi.hProcess, 1);
    ResumeThread(pi.hThread);

    char buf[512];
    DWORD got = 0;
    while (ReadFile(out_read, buf, sizeof buf, &got, nullptr) && got > 0) {
        if (capture) capture->append(buf, got);
        else st.append(std::string(buf, got));
        if (job && st.cancel.load(std::memory_order_relaxed)) TerminateJobObject(job, 1);
    }
    CloseHandle(out_read);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    {
        std::lock_guard lock(g_running_mu);
        if (--g_running == 0) st.active_pid.store(-1, std::memory_order_release);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return st.cancel.load(std::memory_order_relaxed) ? -1 : static_cast<int>(code);
}

// ---- the build steps ----

// Same Zig release the Linux steps in launcher.cpp use. Address and sha256 are from https://ziglang.org/download/index.json
constexpr const char* kZigUrl = "https://ziglang.org/download/0.17.0/zig-x86_64-windows-0.17.0.zip";
constexpr const char* kZigSha256 = "b5663f69581dcf391293fbf16c06cb80d81d806545ce618b4d0bab7f0eb8c428";
constexpr const char* kZigArchiveFolder = "zig-x86_64-windows-0.17.0";

struct Cancelled {};

struct Tool {
    std::vector<std::string> argv;
    Env env;
    bool is_zig = false;
};

void stop_if_cancelled(BuildState& st) {
    if (st.cancel.load(std::memory_order_relaxed)) throw Cancelled{};
}

// Runs a tool with more arguments after its own. Throws what if it doesn't exit with 0.
void run_tool(const Tool& tool, std::vector<std::string> args, BuildState& st, const char* what) {
    std::vector<std::string> argv = tool.argv;
    argv.insert(argv.end(), std::make_move_iterator(args.begin()), std::make_move_iterator(args.end()));
    int rc = run_process(argv, tool.env, st);
    stop_if_cancelled(st);
    if (rc != 0) throw std::runtime_error(what);
}

std::string utf8(const fs::path& p) {
    const std::wstring& w = p.native();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    std::replace(out.begin(), out.end(), '\\', '/');
    return out;
}

// Full path of a program from the folders in PATH, or "". Not the way Windows itself looks for one: that starts with
// the current folder, where a clang.exe or python.exe that came with a download would be run as ours. Entries of PATH
// that aren't full paths are skipped for the same reason.
std::string find_program(const wchar_t* name) {
    std::wstring path(32768, L'\0');
    DWORD n = GetEnvironmentVariableW(L"PATH", path.data(), static_cast<DWORD>(path.size()));
    if (n == 0 || n >= path.size()) return {};
    path.resize(n);
    std::error_code ec;
    size_t start = 0;
    while (start <= path.size()) {
        size_t end = path.find(L';', start);
        if (end == std::wstring::npos) end = path.size();
        std::wstring entry = path.substr(start, end - start);
        start = end + 1;
        if (entry.size() >= 2 && entry.front() == L'"' && entry.back() == L'"') entry = entry.substr(1, entry.size() - 2);
        const fs::path dir(entry);
        if (!dir.is_absolute()) continue;
        const fs::path candidate = dir / name;
        if (fs::is_regular_file(candidate, ec)) return to_string(candidate);
    }
    return {};
}

// curl.exe and tar.exe come with Windows 10 since 1803.
std::string system_tool(const wchar_t* name) {
    wchar_t dir[MAX_PATH];
    UINT n = GetSystemDirectoryW(dir, MAX_PATH);
    return n > 0 && n < MAX_PATH ? to_string(fs::path(dir) / name) : narrow(name);
}

std::string sha256_of(const fs::path& file) {
    std::string hex;
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    FILE* f = _wfopen(file.c_str(), L"rb");
    if (f && BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 &&
        BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
        std::vector<unsigned char> buf(1 << 16);
        bool ok = true;
        for (size_t n; ok && (n = fread(buf.data(), 1, buf.size(), f)) > 0;) {
            ok = BCryptHashData(hash, buf.data(), static_cast<ULONG>(n), 0) == 0;
        }
        unsigned char digest[32];
        if (ok && !ferror(f) && BCryptFinishHash(hash, digest, sizeof digest, 0) == 0) {
            static const char* digits = "0123456789abcdef";
            for (unsigned char byte : digest) {
                hex += digits[byte >> 4];
                hex += digits[byte & 15];
            }
        }
    }
    if (hash) BCryptDestroyHash(hash);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    if (f) fclose(f);
    return hex;
}

// An antivirus can hold a file open for a moment right after it's written, which makes the rename fail.
bool replace_file(const fs::path& from, const fs::path& to) {
    std::error_code ec;
    for (int attempt = 0; attempt < 20; attempt++) {
        fs::rename(from, to, ec);
        if (!ec) return true;
        Sleep(100);
    }
    return false;
}

Tool find_python(const BuildRequest& req) {
    Tool py;
    const fs::path tools = to_path(req.tools_root), work = to_path(req.work_root);
    std::error_code ec;
    // The release zip has its own Python. A checkout uses the venv in the repo.
    for (const fs::path& candidate : {tools / "python" / "python.exe", tools / ".venv" / "Scripts" / "python.exe",
                                      work / ".venv" / "Scripts" / "python.exe"}) {
        if (fs::is_regular_file(candidate, ec)) {
            py.argv = {to_string(candidate)};
            break;
        }
    }
    if (py.argv.empty()) {
        std::string launcher = find_program(L"py.exe"), plain = find_program(L"python.exe");
        // python.exe under WindowsApps is the shortcut that opens the Microsoft Store, not a Python.
        if (!launcher.empty()) py.argv = {launcher, "-3"};
        else if (!plain.empty() && plain.find("/WindowsApps/") == std::string::npos) py.argv = {plain};
        else throw std::runtime_error("Python 3 not found (install it from python.org)");
    }
    py.env.emplace_back("PYTHONUTF8", "1");
    if (fs::is_directory(tools / "pylibs", ec)) py.env.emplace_back("PYTHONPATH", to_string(tools / "pylibs"));
    return py;
}

// Zig comes with the headers and C libraries of every system it can build for. Only the Windows ones are used
// here, and the rest is more than half of its size on disk.
void trim_zig(const fs::path& zig) {
    std::error_code ec;
    std::vector<fs::path> unused = {zig / "lib" / "libcxx", zig / "lib" / "libcxxabi", zig / "lib" / "libtsan",
                                    zig / "lib" / "docs", zig / "doc"};
    for (const fs::directory_entry& entry : fs::directory_iterator(zig / "lib" / "libc" / "include", ec)) {
        if (entry.path().filename().string().find("windows") == std::string::npos) unused.push_back(entry.path());
    }
    for (const fs::directory_entry& entry : fs::directory_iterator(zig / "lib" / "libc", ec)) {
        if (entry.path().filename() != "include" && entry.path().filename() != "mingw") unused.push_back(entry.path());
    }
    for (const fs::path& path : unused) fs::remove_all(path, ec);
}

void download_zig(const fs::path& toolchain, const fs::path& zig_dir, BuildState& st) {
    st.append("[cc] No clang for Windows found; downloading portable Zig 0.17.0 compiler (100 MB)...\n");
    const fs::path zip = toolchain / (std::string(kZigArchiveFolder) + ".zip");
    const fs::path part = toolchain / (std::string(kZigArchiveFolder) + ".zip.part");
    const fs::path unpacked = toolchain / kZigArchiveFolder;
    std::error_code ec;
    auto clean_up = [&] {
        fs::remove(part, ec);
        fs::remove(zip, ec);
        fs::remove_all(unpacked, ec);
    };
    fs::create_directories(toolchain);
    clean_up();
    fs::remove_all(zig_dir, ec);

    try {
        // Gives up after a minute without a connection or without a single byte, instead of waiting for Cancel
        run_tool({{system_tool(L"curl.exe")}, {}},
                 {"-fsSL", "--proto", "=https", "--connect-timeout", "60", "--speed-limit", "1", "--speed-time", "60",
                  "-o", to_string(part), kZigUrl},
                 st, "Failed while downloading the Zig compiler");
        if (!replace_file(part, zip)) throw std::runtime_error("Failed while downloading the Zig compiler");
        if (sha256_of(zip) != kZigSha256) {
            st.append("ERROR: Zig archive sha256 mismatch\n");
            throw std::runtime_error("Failed while downloading the Zig compiler (sha256 mismatch)");
        }
        run_tool({{system_tool(L"tar.exe")}, {}}, {"-xf", to_string(zip), "-C", to_string(toolchain)}, st,
                 "Failed while unpacking the Zig compiler");
        trim_zig(unpacked);
        if (!replace_file(unpacked, zig_dir)) throw std::runtime_error("Failed while unpacking the Zig compiler");
        fs::remove(zip, ec);
    } catch (...) {
        clean_up();
        throw;
    }
}

Tool find_compiler(const BuildRequest& req, BuildState& st) {
    // A clang on PATH only works if it builds for the same C library as the exe (MinGW). The one from the LLVM
    // installer builds for Visual Studio's and can't link the game library against the exe.
    std::string clang = find_program(L"clang.exe");
    if (!clang.empty()) {
        std::string machine;
        if (run_process({clang, "-dumpmachine"}, {}, st, &machine) == 0 &&
            (machine.find("windows-gnu") != std::string::npos || machine.find("mingw") != std::string::npos)) {
            return {{clang}, {}};
        }
        stop_if_cancelled(st);
    }
    const fs::path toolchain = to_path(req.build_root) / "toolchain";
    const fs::path zig_dir = toolchain / "zig-0.17.0";
    std::error_code ec;
    if (!fs::is_regular_file(zig_dir / "zig.exe", ec)) download_zig(toolchain, zig_dir, st);
    std::string cache = to_string(toolchain / "cache");
    return {{to_string(zig_dir / "zig.exe"), "cc", "-target", "x86_64-windows-gnu"},
            {{"ZIG_GLOBAL_CACHE_DIR", cache}, {"ZIG_LOCAL_CACHE_DIR", cache}},
            true};
}

bool same_bytes(const fs::path& a, const fs::path& b) {
    std::error_code ec;
    if (fs::file_size(a, ec) != fs::file_size(b, ec) || ec) return false;
    std::ifstream fa(a, std::ios::binary), fb(b, std::ios::binary);
    std::vector<char> ba(1 << 16), bb(1 << 16);
    while (fa && fb) {
        fa.read(ba.data(), static_cast<std::streamsize>(ba.size()));
        fb.read(bb.data(), static_cast<std::streamsize>(bb.size()));
        if (fa.gcount() != fb.gcount() || !std::equal(ba.begin(), ba.begin() + fa.gcount(), bb.begin())) return false;
    }
    return fa.eof() && fb.eof();
}

// Moves a fresh generation into generated/ touching only the files whose bytes changed, so the compile step
// only redoes those.
void sync_generated(const fs::path& fresh, const fs::path& gen_dir, const fs::path& obj_dir, BuildState& st) {
    int changed = 0, kept = 0, removed = 0;
    for (const fs::directory_entry& entry : fs::directory_iterator(fresh)) {
        if (!entry.is_regular_file()) continue;
        const fs::path dst = gen_dir / entry.path().filename();
        if (fs::is_regular_file(dst) && same_bytes(entry.path(), dst)) {
            kept++;
        } else {
            fs::copy_file(entry.path(), dst, fs::copy_options::overwrite_existing);
            // A copy keeps the source's time on Windows. The object has to end up older than its source.
            fs::last_write_time(dst, fs::file_time_type::clock::now());
            changed++;
        }
    }
    std::vector<fs::path> stale;
    for (const fs::directory_entry& entry : fs::directory_iterator(gen_dir)) {
        if (entry.is_regular_file() && entry.path().extension() == ".c" && !fs::exists(fresh / entry.path().filename())) {
            stale.push_back(entry.path());
        }
    }
    std::error_code ec;
    for (const fs::path& file : stale) {
        fs::remove(file);
        fs::remove(obj_dir / (file.filename().native() + L".o"), ec);
        removed++;
    }
    fs::remove_all(fresh);
    st.append("[sync] updated=" + std::to_string(changed) + " unchanged=" + std::to_string(kept) +
              " removed=" + std::to_string(removed) + "\n");
}

void compile_and_link(const BuildRequest& req, const fs::path& gen_dir, const fs::path& obj_dir, BuildState& st) {
    const fs::path data_dir = to_path(nier_data_dir());
    const fs::path out_lib = data_dir / "echo_game.dll";
    const std::string include_dir = req.tools_root + "/runtime/src";
    std::error_code ec;
    if (req.clean_all_obj) fs::remove_all(obj_dir, ec);
    else if (req.clean_entry_obj) fs::remove(obj_dir / "gamelib_entry.c.o", ec);
    fs::create_directories(data_dir);
    fs::create_directories(obj_dir);
    // What a stopped compiler left half written: our own .tmp, and the one clang makes next to its output.
    auto remove_partial = [&] {
        for (const fs::directory_entry& entry : fs::directory_iterator(obj_dir, ec)) {
            if (entry.path().extension() == ".tmp") fs::remove(entry.path(), ec);
        }
    };
    remove_partial();

    std::vector<fs::path> sources;
    for (const fs::directory_entry& entry : fs::directory_iterator(gen_dir)) {
        if (entry.is_regular_file() && entry.path().extension() == ".c") sources.push_back(entry.path());
    }
    std::sort(sources.begin(), sources.end());
    sources.push_back(to_path(req.tools_root) / "tools" / "gamelib_entry.c");

    if (!fs::is_regular_file(to_path(req.import_lib), ec)) {
        st.append(req.import_lib + " is missing. It comes with echo_recomp.exe and has to stay next to it.\n");
        throw std::runtime_error("Failed while compiling the game library");
    }
    const Tool cc = find_compiler(req, st);
    stop_if_cancelled(st);

    auto object_of = [&](const fs::path& source) { return obj_dir / (source.filename().native() + L".o"); };
    std::atomic<size_t> next{0};
    std::atomic<bool> failed{false};
    auto worker = [&] {
        for (;;) {
            size_t i = next.fetch_add(1);
            if (i >= sources.size() || failed.load() || st.cancel.load(std::memory_order_relaxed)) return;
            const fs::path& source = sources[i];
            const fs::path object = object_of(source);
            std::error_code time_ec;
            if (fs::exists(object, time_ec) && fs::last_write_time(object, time_ec) > fs::last_write_time(source, time_ec)) continue;
            st.append("[cc] " + to_string(source.filename()) + "\n");
            // Written under another name first: a compiler stopped halfway never leaves a broken .o behind.
            fs::path tmp = object;
            tmp += L".tmp";
            std::vector<std::string> argv = cc.argv;
            argv.insert(argv.end(), {"-O2", "-Wno-unused-variable", "-Wno-unused-label", "-Wno-parentheses",
                                     "-Wno-shift-count-overflow", "-Wno-unused-function", "-Wno-unused-but-set-variable",
                                     "-I", include_dir, "-c", to_string(source), "-o", to_string(tmp)});
            if (run_process(argv, cc.env, st) != 0 || !replace_file(tmp, object)) {
                fs::remove(tmp, time_ec);
                failed.store(true);
            }
        }
    };
    std::vector<std::thread> pool;
    for (unsigned i = 0, n = std::max(1u, std::thread::hardware_concurrency()); i < n; i++) pool.emplace_back(worker);
    for (std::thread& t : pool) t.join();
    if (failed.load() || st.cancel.load(std::memory_order_relaxed)) remove_partial();
    stop_if_cancelled(st);
    if (failed.load()) throw std::runtime_error("Failed while compiling the game library");

    st.append("[ld] Linking echo_game.dll...\n");
    // Thousands of object paths don't fit in a Windows command line, so they go in a file the compiler reads.
    const fs::path list = obj_dir / "objects.rsp";
    {
        std::ofstream out(list, std::ios::binary | std::ios::trunc);
        for (const fs::path& source : sources) out << '"' << utf8(object_of(source)) << "\"\n";
    }
    fs::path part = out_lib;
    part += L".part";
    std::vector<std::string> link = {"-shared", "@" + to_string(list), req.import_lib, "-o", to_string(part)};
    if (cc.is_zig) {
        // Zig's linker also writes a .pdb (1.4 GB for the real game) and an import .lib next to the dll. -s leaves
        // the .pdb out, and the .lib goes to the object folder.
        link.push_back("-s");
        link.push_back("-Wl,--out-implib," + to_string(obj_dir / "echo_game.lib"));
    }
    try {
        run_tool(cc, link, st, "Failed while compiling the game library");
        if (!replace_file(part, out_lib)) throw std::runtime_error("Failed while compiling the game library");
    } catch (...) {
        fs::remove(part, ec);
        throw;
    }
}

}  // namespace

// The Linux build steps are bash command lines. Windows has its own steps (run_build_steps_windows below), so nothing
// should reach this.
int run_shell_stream(const std::string& cmd, BuildState& st) {
    st.append("$ " + cmd + "\n(shell command lines aren't available on Windows)\n");
    return -1;
}

bool run_build_steps_windows(const BuildRequest& req, BuildState& st, const std::function<void(const char*)>& step,
                             const std::function<void()>& step_done) {
    const fs::path work = to_path(req.work_root);
    const fs::path gen_dir = work / "generated", obj_dir = to_path(req.build_root) / "obj";
    const char* failure = "Failed while preparing the build";
    try {
        std::error_code ec;
        const bool use_staging = req.do_gen && fs::is_regular_file(gen_dir / "main_table.c", ec);
        const fs::path gen_target = use_staging ? work / "generated_tmp" : gen_dir;
        const std::string gen_py = req.tools_root + "/tools/gen.py", out_dir = to_string(gen_target);
        const std::string main_nso = req.game_dir + "/exefs/main";

        if (req.do_gen || req.do_jt) {
            const Tool py = find_python(req);
            if (req.do_gen) {
                if (use_staging) fs::remove_all(gen_target);
                fs::create_directories(gen_target);
                step("Reading game modules (subsdk0)...");
                failure = "Failed while reading subsdk0";
                run_tool(py, {gen_py, "subsdk0", req.game_dir + "/exefs/subsdk0", "0x7100000000", out_dir, "--simd", "c"}, st,
                         failure);
                step_done();

                step("Reading game modules (main)...");
                failure = "Failed while reading main";
                run_tool(py, {gen_py, "main", main_nso, "0x7101000000", out_dir, "--simd", "c"}, st, failure);
                step_done();
            }
            if (req.do_jt) {
                step("Resolving jump tables...");
                failure = "Failed while resolving jump tables";
                run_tool(py, {req.tools_root + "/tools/fix_jumptables.py", "--gen-dir", out_dir, "--nso", main_nso}, st, failure);
                step_done();
            }
        }
        if (use_staging) {
            step("Syncing changed generated files...");
            failure = "Failed while syncing generated files";
            sync_generated(gen_target, gen_dir, obj_dir, st);
            stop_if_cancelled(st);
        }
        if (req.do_compile) {
            step("Compiling game library (this may take a few minutes)...");
            failure = "Failed while compiling the game library";
            compile_and_link(req, gen_dir, obj_dir, st);
            step_done();
        }
        return true;
    } catch (const Cancelled&) {
        return false;
    } catch (const fs::filesystem_error& e) {
        // The log gets Windows' own words (which file, access denied or disk full), the status line the step.
        st.append(std::string(e.what()) + "\n");
        throw std::runtime_error(failure);
    }
}

void stop_process(int pid) {
    (void)pid;
    if (HANDLE job = build_job()) TerminateJobObject(job, 1);
}

namespace {

// extension null: a folder. Otherwise one file, with only that extension listed ("nup").
std::string pick_dialog(const char* title, const char* extension) {
    std::string result;
    // SDL may have set COM up on this thread already, in either mode. The dialog works in both.
    HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    IFileOpenDialog* dialog = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) {
        DWORD options = 0;
        dialog->GetOptions(&options);
        const std::wstring pattern = L"*." + widen(extension ? extension : "");
        const COMDLG_FILTERSPEC types[] = {{pattern.c_str(), pattern.c_str()}};
        if (extension) {
            dialog->SetFileTypes(1, types);
            dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST);
        } else {
            dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        }
        if (title) dialog->SetTitle(widen(title).c_str());
        IShellItem* item = nullptr;
        if (SUCCEEDED(dialog->Show(GetActiveWindow())) && SUCCEEDED(dialog->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                result = narrow(path);
                CoTaskMemFree(path);
            }
            item->Release();
        }
        dialog->Release();
    }
    if (SUCCEEDED(com)) CoUninitialize();
    for (char& ch : result) {
        if (ch == '\\') ch = '/';
    }
    return result;
}

}  // namespace

std::string pick_directory_dialog(const char* title) {
    return pick_dialog(title, nullptr);
}

std::string pick_file_dialog(const char* title, const char* extension) {
    return pick_dialog(title, extension);
}

}  // namespace launcher_build
