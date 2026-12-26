// Windows side of posix_compat.h and of the stand-in headers in this folder.

#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <windows.h>

#include "dlfcn.h"
#include "execinfo.h"
#include "sys/resource.h"
#include "sys/syscall.h"
#include "sys/uio.h"

// name = the folder in Windows' own variable, with forward slashes, unless name is already set.
static void default_from(const char *name, const char *windows_variable) {
    const char *have = getenv(name);
    const char *folder = getenv(windows_variable);
    if ((have && have[0]) || !folder || !folder[0]) return;
    char path[1024];
    snprintf(path, sizeof path, "%s", folder);
    for (char *p = path; *p; p++) {
        if (*p == '\\') *p = '/';
    }
    _putenv_s(name, path);
}

#undef fopen
FILE *compat_fopen(const char *path, const char *mode) {
    char fixed[32];
    size_t n = 0;
    const char *p = mode;
    // Only in front of a comma: after it comes Windows' own "ccs=<encoding>"
    for (; *p && *p != ',' && n < sizeof fixed - 1; p++) fixed[n++] = *p == 'e' ? 'N' : *p;
    for (; *p && n < sizeof fixed - 1; p++) fixed[n++] = *p;
    fixed[n] = '\0';
    return fopen(path, fixed);
}

// Runs before main.
__attribute__((constructor)) static void windows_defaults(void) {
    // open() and fopen() without "b" read and write bytes untouched, as on Linux. In text mode Windows turns \n into
    // \r\n and stops reading at a 0x1A byte, which breaks the cache files written through plain open().
    _set_fmode(_O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);

    // The runtime picks its data and config folders the XDG way. With these 2 set, that same code gives
    // %LOCALAPPDATA%\echo-recomp for data and %APPDATA%\echo-recomp for the saved folder choice.
    default_from("XDG_DATA_HOME", "LOCALAPPDATA");
    default_from("XDG_CONFIG_HOME", "APPDATA");
}

int setenv(const char *name, const char *value, int overwrite) {
    if (!name || !name[0] || strchr(name, '=')) {
        errno = EINVAL;
        return -1;
    }
    if (!overwrite && getenv(name)) return 0;
    // _putenv_s removes the variable when the value is empty, POSIX keeps it set to "". Nothing here sets one.
    errno_t err = _putenv_s(name, value ? value : "");
    if (err) {
        errno = err;
        return -1;
    }
    return 0;
}

int unsetenv(const char *name) {
    if (!name || !name[0] || strchr(name, '=')) {
        errno = EINVAL;
        return -1;
    }
    return _putenv_s(name, "") ? -1 : 0;
}

int gettid(void) {
    return (int)GetCurrentThreadId();
}

static ssize_t file_io_at(int fd, void *buf, size_t count, off_t offset, bool writing) {
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    if (h == INVALID_HANDLE_VALUE) {
        errno = EBADF;
        return -1;
    }
    OVERLAPPED at;
    memset(&at, 0, sizeof at);
    at.Offset = (DWORD)((uint64_t)offset & 0xFFFFFFFFu);
    at.OffsetHigh = (DWORD)((uint64_t)offset >> 32);
    DWORD want = count > 0x7FFFFFFFu ? 0x7FFFFFFFu : (DWORD)count;
    DWORD done = 0;
    BOOL ok = writing ? WriteFile(h, buf, want, &done, &at) : ReadFile(h, buf, want, &done, &at);
    if (!ok) {
        if (!writing && GetLastError() == ERROR_HANDLE_EOF) return 0;
        errno = EIO;
        return -1;
    }
    return (ssize_t)done;
}

ssize_t pread(int fd, void *buf, size_t count, off_t offset) {
    return file_io_at(fd, buf, count, offset, false);
}

ssize_t pwrite(int fd, const void *buf, size_t count, off_t offset) {
    return file_io_at(fd, (void *)buf, count, offset, true);
}

int fsync(int fd) {
    return _commit(fd);
}

int fdatasync(int fd) {
    return _commit(fd);
}

int compat_rename(const char *from, const char *to) {
    wchar_t wide_from[1024], wide_to[1024];
    if (!MultiByteToWideChar(CP_ACP, 0, from, -1, wide_from, 1024) || !MultiByteToWideChar(CP_ACP, 0, to, -1, wide_to, 1024)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    if (MoveFileExW(wide_from, wide_to, MOVEFILE_REPLACE_EXISTING)) return 0;
    DWORD error = GetLastError();
    errno = error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? ENOENT : EACCES;
    return -1;
}

// ---- execinfo.h ----

int backtrace(void **buffer, int size) {
    if (size <= 0) return 0;
    return (int)CaptureStackBackTrace(1, (DWORD)size, buffer, NULL);
}

// "echo_recomp.exe+0x1a2b3c", or the bare address when it's in no module (guest code, the stack of a fiber).
static int describe_address(void *addr, char *out, size_t out_size) {
    HMODULE mod = NULL;
    char path[MAX_PATH];
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)addr, &mod) &&
        mod && GetModuleFileNameA(mod, path, sizeof path)) {
        const char *name = strrchr(path, '\\');
        name = name ? name + 1 : path;
        return snprintf(out, out_size, "%s+0x%llx", name,
                        (unsigned long long)((uintptr_t)addr - (uintptr_t)mod));
    }
    return snprintf(out, out_size, "%p", addr);
}

char **backtrace_symbols(void *const *buffer, int size) {
    enum { kLine = 320 };
    if (size < 0) size = 0;
    char **out = malloc((size_t)size * (sizeof(char *) + kLine) + 1);
    if (!out) return NULL;
    char *text = (char *)(out + size);
    for (int i = 0; i < size; i++) {
        out[i] = text + (size_t)i * kLine;
        describe_address(buffer[i], out[i], kLine);
    }
    return out;
}

void backtrace_symbols_fd(void *const *buffer, int size, int fd) {
    for (int i = 0; i < size; i++) {
        char line[340];
        int n = describe_address(buffer[i], line, sizeof line - 2);
        if (n < 0) continue;
        if ((size_t)n > sizeof line - 2) n = (int)(sizeof line - 2);
        line[n++] = '\n';
        _write(fd, line, (unsigned)n);
    }
}

// ---- dlfcn.h ----

static _Thread_local char g_dl_error[300];
static _Thread_local bool g_dl_failed;

static void dl_fail(const char *what, const char *name) {
    DWORD code = GetLastError();
    char reason[200] = "";
    FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, code, 0, reason, sizeof reason,
                   NULL);
    size_t len = strlen(reason);
    while (len && (reason[len - 1] == '\n' || reason[len - 1] == '\r' || reason[len - 1] == ' ' ||
                   reason[len - 1] == '.')) {
        reason[--len] = '\0';
    }
    snprintf(g_dl_error, sizeof g_dl_error, "%s %s: %s (error %lu)", what, name ? name : "", reason,
             (unsigned long)code);
    g_dl_failed = true;
}

void *dlopen(const char *path, int flags) {
    (void)flags;
    // No error box from Windows when a DLL the library needs is missing, the caller reports it.
    UINT old_mode = SetErrorMode(SEM_FAILCRITICALERRORS);
    HMODULE mod = path ? LoadLibraryA(path) : GetModuleHandleA(NULL);
    if (!mod) dl_fail("cannot load", path);
    SetErrorMode(old_mode);
    return (void *)mod;
}

void *dlsym(void *handle, const char *name) {
    void *sym = (void *)(uintptr_t)GetProcAddress((HMODULE)handle, name);
    if (!sym) dl_fail("cannot find symbol", name);
    return sym;
}

int dlclose(void *handle) {
    if (FreeLibrary((HMODULE)handle)) return 0;
    dl_fail("cannot unload", NULL);
    return -1;
}

char *dlerror(void) {
    if (!g_dl_failed) return NULL;
    g_dl_failed = false;
    return g_dl_error;
}

// ---- sys/resource.h ----

static _Thread_local int g_thread_nice;

static bool is_calling_thread(id_t who) {
    return who == 0 || who == (id_t)GetCurrentThreadId();
}

int setpriority(int which, id_t who, int prio) {
    if (which != PRIO_PROCESS || !is_calling_thread(who)) {
        errno = ESRCH;
        return -1;
    }
    int level = prio < 0 ? THREAD_PRIORITY_ABOVE_NORMAL
              : prio == 0 ? THREAD_PRIORITY_NORMAL
              : prio <= 10 ? THREAD_PRIORITY_BELOW_NORMAL
              : THREAD_PRIORITY_LOWEST;
    if (!SetThreadPriority(GetCurrentThread(), level)) {
        errno = EACCES;
        return -1;
    }
    g_thread_nice = prio;
    return 0;
}

int getpriority(int which, id_t who) {
    if (which != PRIO_PROCESS || !is_calling_thread(who)) {
        errno = ESRCH;
        return -1;
    }
    return g_thread_nice;
}

// FILETIME counts 100 ns steps.
static struct timeval to_timeval(FILETIME ft) {
    uint64_t ticks = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    struct timeval tv;
    tv.tv_sec = (long)(ticks / 10000000u);
    tv.tv_usec = (long)((ticks % 10000000u) / 10u);
    return tv;
}

int getrusage(int who, struct rusage *usage) {
    FILETIME created, exited, kernel, user;
    BOOL ok = who == RUSAGE_THREAD ? GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)
                                   : GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
    if (!usage || !ok) {
        errno = EINVAL;
        return -1;
    }
    memset(usage, 0, sizeof *usage);
    usage->ru_utime = to_timeval(user);
    usage->ru_stime = to_timeval(kernel);
    return 0;
}

// ---- sys/uio.h, sys/syscall.h ----

ssize_t process_vm_readv(pid_t pid, const struct iovec *local, unsigned long local_count,
                         const struct iovec *remote, unsigned long remote_count, unsigned long flags) {
    (void)flags;
    if (pid != (pid_t)GetCurrentProcessId() || local_count != 1 || remote_count != 1) {
        errno = ENOSYS;
        return -1;
    }
    size_t size = local->iov_len < remote->iov_len ? local->iov_len : remote->iov_len;
    const uint8_t *src = remote->iov_base;
    uint8_t *dst = local->iov_base;
    // ReadProcessMemory fails the whole call if any page is missing. Linux copies up to the first bad page and says
    // how much it got, and the shader code relies on that, so go page by page.
    size_t done = 0;
    while (done < size) {
        size_t to_page_end = 0x1000 - ((uintptr_t)(src + done) & 0xFFF);
        size_t chunk = size - done < to_page_end ? size - done : to_page_end;
        SIZE_T got = 0;
        if (!ReadProcessMemory(GetCurrentProcess(), src + done, dst + done, chunk, &got) || got != chunk) break;
        done += chunk;
    }
    if (!done && size) {
        errno = EFAULT;
        return -1;
    }
    return (ssize_t)done;
}

long long compat_syscall(long number, pid_t pid, const struct iovec *local, unsigned long local_count,
                         const struct iovec *remote, unsigned long remote_count, unsigned long flags) {
    if (number != SYS_process_vm_readv) {
        errno = ENOSYS;
        return -1;
    }
    return process_vm_readv(pid, local, local_count, remote, remote_count, flags);
}
