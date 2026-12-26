#include <execinfo.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>

#include "rt.h"

extern _Thread_local Cpu *g_tls_cpu;

static void crash_handler(int sig, siginfo_t *si, void *uc) {
    (void)uc;
    Cpu *c = g_tls_cpu;
    fprintf(stderr, "\nFATAL: signal %d at addr=%p", sig, si ? si->si_addr : NULL);
    if (c) {
        fprintf(stderr, " (guest pc=0x%llx lr=0x%llx x0=0x%llx x1=0x%llx x2=0x%llx)",
                (unsigned long long)c->pc, (unsigned long long)c->x[30],
                (unsigned long long)c->x[0], (unsigned long long)c->x[1],
                (unsigned long long)c->x[2]);
    }
    fprintf(stderr, "\n");
    extern void ue4ss_dump_ring(void);
    ue4ss_dump_ring();
    void *bt[32];
    int n = backtrace(bt, 32);
    backtrace_symbols_fd(bt, n, STDERR_FILENO);
    _exit(128 + sig);
}

void crash_handler_install(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = crash_handler;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);
}
