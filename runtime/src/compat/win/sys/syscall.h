#pragma once
// Windows stand-in for <sys/syscall.h>: the one syscall the runtime makes by number.

#include <sys/uio.h>

#define SYS_process_vm_readv 310

#ifdef __cplusplus
extern "C" {
#endif

// number has to be SYS_process_vm_readv, anything else returns -1 with errno ENOSYS.
long long compat_syscall(long number, pid_t pid, const struct iovec *local, unsigned long local_count,
                         const struct iovec *remote, unsigned long remote_count, unsigned long flags);

#ifdef __cplusplus
}
#endif

#define syscall(...) compat_syscall(__VA_ARGS__)
