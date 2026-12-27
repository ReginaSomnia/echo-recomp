#pragma once
// Windows stand-in for glibc's <execinfo.h> (posix_compat.c).

#ifdef __cplusplus
extern "C" {
#endif

int backtrace(void **buffer, int size);
// One malloc'd block, free() it. Each entry reads "module+0xoffset".
char **backtrace_symbols(void *const *buffer, int size);
void backtrace_symbols_fd(void *const *buffer, int size, int fd);

#ifdef __cplusplus
}
#endif
