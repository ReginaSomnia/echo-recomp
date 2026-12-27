#include "pad_style.h"

#include <string.h>

static const char *const kSetNames[] = {"Switch", "PS5", "PS4", "Generic"};

// A style in the low byte, the swap in bit 8. Written by the input poll and by the game thread.
static int g_wanted, g_applied;

static int pack(PadStyle style, bool swap) {
    return (int)style | (swap ? 0x100 : 0);
}

PadStyle pad_style_pick(int choice, PadKind kind) {
    switch (choice) {
    case 1: return PAD_STYLE_NINTENDO;
    case 2: return PAD_STYLE_PS5;
    case 3: return PAD_STYLE_PS4;
    case 4: return PAD_STYLE_XBOX;
    default: break;
    }
    switch (kind) {
    case PAD_KIND_PS5: return PAD_STYLE_PS5;
    case PAD_KIND_PS4: return PAD_STYLE_PS4;
    case PAD_KIND_OTHER: return PAD_STYLE_XBOX;
    default: return PAD_STYLE_NINTENDO;
    }
}

const char *pad_style_set_name(PadStyle style) {
    return kSetNames[style >= PAD_STYLE_NINTENDO && style <= PAD_STYLE_XBOX ? style : PAD_STYLE_NINTENDO];
}

PadStyle pad_style_from_set_name(const char *name) {
    for (int i = PAD_STYLE_PS5; name && i <= PAD_STYLE_XBOX; i++) {
        if (!strcmp(name, kSetNames[i])) return (PadStyle)i;
    }
    return PAD_STYLE_NINTENDO;
}

bool pad_style_wants_swap(PadStyle style) {
    return style != PAD_STYLE_NINTENDO;
}

uint64_t pad_face_bits(int a, int b, int x, int y, bool by_label, bool swap) {
    // Which SDL button is the Switch's A and which its B. By place the right one (b) is A, and the swap undoes that
    const bool a_is_a = by_label != swap;
    uint64_t bits = 0;
    if (a_is_a ? a : b) bits |= 1u << 0;
    if (a_is_a ? b : a) bits |= 1u << 1;
    if (by_label ? x : y) bits |= 1u << 2;
    if (by_label ? y : x) bits |= 1u << 3;
    return bits;
}

void pad_style_set_wanted(PadStyle style, bool swap) {
    __atomic_store_n(&g_wanted, pack(style, swap), __ATOMIC_RELAXED);
}

void pad_style_get_wanted(PadStyle *style, bool *swap) {
    const int wanted = __atomic_load_n(&g_wanted, __ATOMIC_RELAXED);
    *style = (PadStyle)(wanted & 0xff);
    *swap = (wanted & 0x100) != 0;
}

void pad_style_set_applied(PadStyle style, bool swapped) {
    __atomic_store_n(&g_applied, pack(style, swapped), __ATOMIC_RELAXED);
}

bool pad_style_swap_active(void) {
    const int wanted = __atomic_load_n(&g_wanted, __ATOMIC_RELAXED);
    return (wanted & 0x100) && wanted == __atomic_load_n(&g_applied, __ATOMIC_RELAXED);
}

bool pad_style_is_applied(void) {
    return __atomic_load_n(&g_wanted, __ATOMIC_RELAXED) == __atomic_load_n(&g_applied, __ATOMIC_RELAXED);
}
