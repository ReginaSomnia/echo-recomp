#pragma once
// Windows stand-in for <sys/resource.h> (posix_compat.c): thread priority and CPU time.

#include <sys/time.h>
#include <sys/types.h>

#define PRIO_PROCESS 0
#define RUSAGE_SELF 0
#define RUSAGE_THREAD 1

typedef unsigned int id_t;

struct rusage {
    struct timeval ru_utime;
    struct timeval ru_stime;
    long ru_nvcsw;   // always 0, Windows doesn't count context switches per thread here
    long ru_nivcsw;  // always 0
};

#ifdef __cplusplus
extern "C" {
#endif

// Only for the calling thread (who is 0 or gettid()), which is how the runtime uses them. The Linux nice value
// becomes a Windows thread priority: below 0 above normal, 0 normal, 1 to 10 below normal, 11 to 19 lowest.
int setpriority(int which, id_t who, int prio);
int getpriority(int which, id_t who);
int getrusage(int who, struct rusage *usage);

#ifdef __cplusplus
}
#endif
