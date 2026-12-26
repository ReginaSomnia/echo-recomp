#pragma once
// Windows stand-in for <sys/uio.h> (posix_compat.c).

#include <stddef.h>
#include <sys/types.h>

struct iovec {
    void *iov_base;
    size_t iov_len;
};

#ifdef __cplusplus
extern "C" {
#endif

// Only the way the runtime calls it: its own pid, 1 local and 1 remote range, to read memory that might be gone.
// Returns the bytes copied up to the first unreadable page, or -1 with errno EFAULT if there were none.
ssize_t process_vm_readv(pid_t pid, const struct iovec *local, unsigned long local_count,
                         const struct iovec *remote, unsigned long remote_count, unsigned long flags);

#ifdef __cplusplus
}
#endif
