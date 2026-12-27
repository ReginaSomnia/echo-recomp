#define _GNU_SOURCE
#include "plat.h"

#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/uio.h>
#include <unistd.h>

void *plat_mem_reserve(void *addr, size_t size) {
    int flags = MAP_PRIVATE | MAP_ANONYMOUS | (addr ? MAP_FIXED_NOREPLACE : MAP_NORESERVE);
    void *p = mmap(addr, size, PROT_NONE, flags, -1, 0);
    if (p == MAP_FAILED) return NULL;
    // Kernels before 4.17 don't know MAP_FIXED_NOREPLACE and take addr as a hint.
    if (addr && p != addr) {
        munmap(p, size);
        return NULL;
    }
    return p;
}

bool plat_mem_commit(void *addr, size_t size) {
    return mprotect(addr, size, PROT_READ | PROT_WRITE) == 0;
}

bool plat_mem_decommit(void *addr, size_t size) {
    madvise(addr, size, MADV_DONTNEED);
    return mprotect(addr, size, PROT_NONE) == 0;
}

bool plat_mem_release(void *addr, size_t size) {
    return munmap(addr, size) == 0;
}

void *plat_mem_alloc(size_t size) {
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? NULL : p;
}

void *plat_mem_alloc_lazy(size_t size) {
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    return p == MAP_FAILED ? NULL : p;
}

bool plat_mem_zero(void *addr, size_t size) {
    return mmap(addr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0) !=
           MAP_FAILED;
}

// process_vm_readv on the own process returns EFAULT where a plain read would be a SIGSEGV.
bool plat_mem_read(const void *src, void *dst, size_t size) {
    struct iovec local = {dst, size};
    struct iovec remote = {(void *)src, size};
    return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == (ssize_t)size;
}

size_t plat_page_size(void) {
    return (size_t)sysconf(_SC_PAGESIZE);
}

void *plat_aligned_alloc(size_t align, size_t size) {
    void *p = NULL;
    return posix_memalign(&p, align, size) == 0 ? p : NULL;
}

void *plat_aligned_zalloc(size_t size) {
    return calloc(1, size);
}

void *plat_aligned_realloc(void *ptr, size_t size) {
    return realloc(ptr, size);
}

void plat_aligned_free(void *ptr) {
    free(ptr);
}

bool plat_exe_path(char *out, size_t out_size) {
    if (!out || !out_size) return false;
    ssize_t n = readlink("/proc/self/exe", out, out_size - 1);
    // readlink cuts silently, so a full buffer can't be told from a cut path.
    if (n <= 0 || (size_t)n >= out_size - 1) {
        out[0] = '\0';
        return false;
    }
    out[n] = '\0';
    return true;
}

bool plat_exe_dir(char *out, size_t out_size) {
    if (!plat_exe_path(out, out_size)) return false;
    char *slash = strrchr(out, '/');
    if (!slash) return false;
    if (slash == out) slash++;
    *slash = '\0';
    return true;
}

void plat_restart(char **argv) {
    execv("/proc/self/exe", argv);
}

int plat_guest_errno(int host_errno) {
    return host_errno;
}

int plat_guest_rand(void) {
    return rand();
}

void plat_guest_srand(unsigned seed) {
    srand(seed);
}
