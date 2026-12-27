#ifndef ECHO_UE5_LAYOUT_H
#define ECHO_UE5_LAYOUT_H

/* Addresses, offsets and pointer checks of the game's UE5 build, for the runtime code that reads its objects
 * (ue4ss_mini.c, pad_pictures.c). */

#include <stdint.h>
#include "rt.h"

/* Confirmed UE5 Switch addresses (MAIN_BASE = 0x7101000000) */
#define UE5_GUOBJECTARRAY    (MAIN_BASE + 0x07c8e690ull)
#define UE5_FNAMEPOOL        (MAIN_BASE + 0x07c54940ull)
#define UE5_FNAMEPOOL_GUARD  (MAIN_BASE + 0x07c6f910ull)
#define UE5_PROCESSEVENT     (MAIN_BASE + 0x00472d10ull)
#define UE5_FFRAME_STEP      (MAIN_BASE + 0x00470e14ull) /* FFrame::Step(Stack, Context, Result) */
#define UE5_STATIC_CONSTRUCT (MAIN_BASE + 0x00498f30ull)
#define UE5_FMEMORY_MALLOC   (MAIN_BASE + 0x000b7040ull) /* FMemory::Malloc(Count, Alignment) */
#define UE5_FMEMORY_FREE     (MAIN_BASE + 0x000b70f8ull) /* FMemory::Free(Original) */
#define UE5_COPY_SCRIPT_STR  (MAIN_BASE + 0x002f5c20ull) /* UScriptStruct::CopyScriptStruct */

/* Confirmed UE5 struct offsets */
#define UOBJ_FLAGS_OFF       0x08ull
#define UOBJ_CLASS_OFF       0x10ull
#define UOBJ_NAME_OFF        0x18ull
#define UOBJ_OUTER_OFF       0x20ull
#define UFIELD_NEXT_OFF      0x28ull
#define USTR_SUPER_OFF       0x40ull
#define USTR_CHILDREN_OFF    0x48ull
#define USTR_CHILDPROPS_OFF  0x50ull
#define UCLASS_INTERFACES_OFF 0x228ull /* Confirmed @ 0x71003110cc (UClass::ImplementsInterface) */
#define UFUNC_FLAGS_OFF      0xb0ull
#define UFUNC_NUMPARMS_OFF   0xb4ull
#define UFUNC_PARMSSIZE_OFF  0xb6ull
#define UFUNC_RETOFF_OFF     0xb8ull
#define UFUNC_FUNC_OFF       0xd8ull

/* Confirmed UE5.3/5.4 FField / FProperty offsets */
#define FFIELD_CLASS_OFF     0x08ull
#define FFIELD_NEXT_OFF      0x18ull
#define FFIELD_NAME_OFF      0x20ull
#define FPROP_ELEMSIZE_OFF   0x30ull /* Confirmed @ 0x710040d27c (PropertyBool.cpp) */
#define FPROP_FLAGS_OFF      0x38ull
#define FPROP_OFFSET_OFF     0x44ull
#define FBOOL_BYTEOFFSET_OFF 0x71ull
#define FBOOL_FIELDMASK_OFF  0x73ull

#define CPF_PARM             0x0000000000000080ull
#define CPF_OUTPARM          0x0000000000000100ull
#define CPF_RETURNPARM       0x0000000000000400ull
#define FUNC_NATIVE          0x00000400u

static inline int ue5_ptr_ok(uint64_t p) {
#ifdef _WIN32
    /* On x86-64 Windows, VirtualAlloc / heap allocations can live below 0x7000000000. */
    return p >= 0x10000ull && p < 0x0000800000000000ull && (p & 7ull) == 0ull;
#else
    /* On x86-64 Linux, valid guest (MAIN_BASE=0x7101000000), PIE/heap (0x55...),
     * and mmap/FMallocBinned2 (0x7f...) pointers are all >= 0x7000000000. */
    return p >= 0x7000000000ull && p < 0x0000800000000000ull && (p & 7ull) == 0ull;
#endif
}

static inline int ue5_data_ptr_ok(uint64_t p) {
#ifdef _WIN32
    return p >= 0x10000ull && p < 0x0000800000000000ull;
#else
    return p >= 0x7000000000ull && p < 0x0000800000000000ull;
#endif
}

static inline uint64_t ue5_array_inner(uint64_t prop) {
    if (!ue5_ptr_ok(prop)) return 0ull;
    /* Confirmed in UE5 Switch build (e.g. SetDisplayEntryList.InList):
     * FArrayProperty::Inner is at +0x78 (+0x70 holds padding/ArrayFlags). */
    uint64_t c78 = *(const uint64_t *)(uintptr_t)(prop + 0x78ull);
    if (ue5_ptr_ok(c78)) return c78;
    uint64_t c70 = *(const uint64_t *)(uintptr_t)(prop + 0x70ull);
    if (ue5_ptr_ok(c70)) return c70;
    return 0ull;
}

#endif
