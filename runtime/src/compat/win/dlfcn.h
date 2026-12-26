#pragma once
// Windows stand-in for <dlfcn.h> on top of LoadLibrary (posix_compat.c).

#define RTLD_LAZY 0x1
#define RTLD_NOW 0x2
#define RTLD_GLOBAL 0x100
#define RTLD_LOCAL 0

#ifdef __cplusplus
extern "C" {
#endif

void *dlopen(const char *path, int flags);
void *dlsym(void *handle, const char *name);
int dlclose(void *handle);
// Text of the last failed call on this thread, NULL if none since the last dlerror().
char *dlerror(void);

#ifdef __cplusplus
}
#endif
