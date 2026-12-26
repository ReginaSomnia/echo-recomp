#pragma once
// What Linux and Windows do differently, behind one set of calls: plat_posix.c and plat_win.c.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Address space only: no access and nothing counted as used memory until plat_mem_commit.
// addr NULL picks any address. Otherwise the result is exactly addr, or NULL if that range is taken.
void *plat_mem_reserve(void *addr, size_t size);
// Makes pages inside a reservation readable and writable. New pages read as zero.
bool plat_mem_commit(void *addr, size_t size);
// Drops the contents and goes back to no access. The addresses stay reserved.
bool plat_mem_decommit(void *addr, size_t size);
// Gives back a whole block from plat_mem_reserve, plat_mem_alloc or plat_mem_alloc_lazy (addr is its start).
bool plat_mem_release(void *addr, size_t size);
// Readable and writable zeroed memory at any address. NULL on failure.
void *plat_mem_alloc(size_t size);
// Same, for blocks much larger than what ends up touched.
void *plat_mem_alloc_lazy(size_t size);
// Replaces [addr, addr + size) with zero pages. The range is inside a block made by the calls above.
bool plat_mem_zero(void *addr, size_t size);
// Copies size bytes from src. Returns false if any of them can't be read, instead of crashing.
bool plat_mem_read(const void *src, void *dst, size_t size);
size_t plat_page_size(void);

// Host heap blocks with an alignment above malloc's. They only go back through the 2 calls below,
// never free() or realloc(). plat_aligned_realloc keeps the contents and 16 byte alignment, like realloc.
void *plat_aligned_alloc(size_t align, size_t size);
// A zeroed block with 16 byte alignment, like calloc.
void *plat_aligned_zalloc(size_t size);
void *plat_aligned_realloc(void *ptr, size_t size);
void plat_aligned_free(void *ptr);

// Full path of the running program, and its folder. false if it doesn't fit in out.
bool plat_exe_path(char *out, size_t out_size);
bool plat_exe_dir(char *out, size_t out_size);
// Starts the program again with argv and ends this process. Only returns if that failed (errno says why).
void plat_restart(char **argv);

#ifdef __cplusplus
}
#endif
