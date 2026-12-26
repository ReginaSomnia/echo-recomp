#pragma once
#include <stdlib.h>
#include "rt.h"

typedef struct {
    const char *name;
    HostFn fn;
} HleImplEntry;

#define HLE_CAT2(a, b) a##b
#define HLE_CAT(a, b) HLE_CAT2(a, b)
#ifdef _WIN32
// Windows executables have no __start_/__stop_ symbols for a section. Their linker joins "hle$a", "hle$m" and "hle$z"
// into one section, ordered by what comes after the $, so a marker in $a and one in $z end up right before and after
// the entries (hle_registry.c).
#define HLE_SECTION "hle$m"
#else
#define HLE_SECTION "hle_impls"
#endif

#define HLE_FUNC(sym, fn)                                                                   \
    static void fn(Cpu *c);                                                                 \
    __attribute__((used, section(HLE_SECTION))) static const HleImplEntry                   \
        HLE_CAT(hle_entry_, __LINE__) = {sym, fn};                                          \
    static void fn(Cpu *c)

#define RES_OK 0u
#define MAKE_RESULT(module, desc) ((uint32_t)(module) | ((uint32_t)(desc) << 9))
