#include <execinfo.h>
#include <fcntl.h>
#include <io.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>

#include <windows.h>

#include "rt.h"
#include "ue4ss_mini.h"

extern _Thread_local Cpu *g_tls_cpu;

// stderr, and <data folder>/crash.log too: started from Explorer or a launcher there may be no console to read.
static void report(const char *headline, void *const *frames, int count) {
    char text[512];
    int n = snprintf(text, sizeof text, "\nFATAL: %s", headline);
    Cpu *c = g_tls_cpu;
    if (c && n > 0 && (size_t)n < sizeof text) {
        n += snprintf(text + n, sizeof text - (size_t)n, " (guest pc=0x%llx lr=0x%llx x0=0x%llx x1=0x%llx x2=0x%llx)",
                      (unsigned long long)c->pc, (unsigned long long)c->x[30], (unsigned long long)c->x[0],
                      (unsigned long long)c->x[1], (unsigned long long)c->x[2]);
    }
    if (n < 0 || (size_t)n >= sizeof text - 1) n = (int)sizeof text - 2;
    text[n++] = '\n';

    int out[2] = {_fileno(stderr), -1};
    const char *data = getenv("NIER_DATA");
    if (data && data[0]) {
        char path[1100];
        snprintf(path, sizeof path, "%s/crash.log", data);
        out[1] = _open(path, _O_WRONLY | _O_CREAT | _O_TRUNC | _O_BINARY, 0666);
    }
    for (int i = 0; i < 2; i++) {
        if (out[i] < 0) continue;
        _write(out[i], text, (unsigned)n);
        // The last calls from Lua mods, which it only prints to stderr
        if (i == 0) ue4ss_dump_ring();
        backtrace_symbols_fd(frames, count, out[i]);
    }
    if (out[1] >= 0) _close(out[1]);
}

static LONG WINAPI on_exception(EXCEPTION_POINTERS *info) {
    const EXCEPTION_RECORD *rec = info->ExceptionRecord;
    // For a bad read or write, the address that was touched. Otherwise where the code was.
    void *addr = rec->ExceptionAddress;
    const char *kind = "";
    if ((rec->ExceptionCode == EXCEPTION_ACCESS_VIOLATION || rec->ExceptionCode == EXCEPTION_IN_PAGE_ERROR) &&
        rec->NumberParameters >= 2) {
        addr = (void *)rec->ExceptionInformation[1];
        kind = rec->ExceptionInformation[0] == 1 ? " writing" : rec->ExceptionInformation[0] == 8 ? " executing" : " reading";
    }
    char headline[160];
    snprintf(headline, sizeof headline, "exception 0x%08lx%s at addr=%p", (unsigned long)rec->ExceptionCode, kind, addr);

    void *frames[33];
    frames[0] = rec->ExceptionAddress;
    int count = 1 + backtrace(frames + 1, 32);
    report(headline, frames, count);
    TerminateProcess(GetCurrentProcess(), 128 + SIGSEGV);
    return EXCEPTION_EXECUTE_HANDLER;
}

// FATAL() and failed asserts end in abort().
static void on_abort(int sig) {
    void *frames[32];
    int count = backtrace(frames, 32);
    const char *why = plat_fatal_text();
    report(why[0] ? why : "abort", frames, count);
    TerminateProcess(GetCurrentProcess(), 128 + (UINT)sig);
}

void crash_handler_install(void) {
    // No "has stopped working" window and no abort message box: the report above is what's left.
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    SetUnhandledExceptionFilter(on_exception);
    signal(SIGABRT, on_abort);
}
