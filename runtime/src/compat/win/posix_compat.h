#pragma once
// Windows builds only, included in front of every file of the runtime (CMake passes -include).
// The POSIX names the runtime uses that MinGW doesn't have, or has with another signature, so the
// sources stay the same for both systems. Implemented in posix_compat.c; nothing here includes
// <windows.h>, its macros (near, far, min, max, ERROR) would leak into every file.

// MinGW only declares localtime_r and gmtime_r with this set.
#ifndef _POSIX_THREAD_SAFE_FUNCTIONS
#define _POSIX_THREAD_SAFE_FUNCTIONS 200112L
#endif

#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#ifdef __cplusplus
extern "C" {
#endif

// mkdir takes no mode on Windows. The headers above are already in, so this can't hit their declarations.
#define mkdir(path, mode) _mkdir(path)

// glibc's "e" in an fopen mode (programs started later don't get the file) is an error for Windows, which spells
// it "N".
FILE *compat_fopen(const char *path, const char *mode);
#define fopen compat_fopen

// Files are opened in binary mode by default (posix_compat.c), like on Linux.
#ifndef O_CLOEXEC
#define O_CLOEXEC _O_NOINHERIT
#endif

int setenv(const char *name, const char *value, int overwrite);
int unsetenv(const char *name);

int gettid(void);

// Unlike the POSIX ones these move the file position, which nothing in the runtime depends on.
ssize_t pread(int fd, void *buf, size_t count, off_t offset);
ssize_t pwrite(int fd, const void *buf, size_t count, off_t offset);
int fsync(int fd);
int fdatasync(int fd);

// rename puts the new file in place of one that's already there, like on Linux. Windows' own fails instead, and the
// runtime saves its files by writing a .tmp and renaming it over the old one.
int compat_rename(const char *from, const char *to);
#define rename compat_rename

#ifdef __cplusplus
}
#endif
