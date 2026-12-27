#pragma once
// Which of the game's own button picture sets a pad gets, and whether its bottom button confirms.
// hle_nn_hid.c says what's wanted, pad_pictures.c applies it to the game and says when it's done.

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { PAD_KIND_NONE = 0, PAD_KIND_NINTENDO, PAD_KIND_PS5, PAD_KIND_PS4, PAD_KIND_OTHER } PadKind;
typedef enum { PAD_STYLE_NINTENDO = 0, PAD_STYLE_PS5, PAD_STYLE_PS4, PAD_STYLE_XBOX } PadStyle;

// choice is the menu's Controller Type: 0 Auto (by the pad), 1 Nintendo, 2 PlayStation 5, 3 PlayStation 4, 4 Xbox.
PadStyle pad_style_pick(int choice, PadKind kind);

// The GamepadName of the game's CommonInput set for a style ("Switch", "PS5", "PS4", "Generic"), and back.
const char *pad_style_set_name(PadStyle style);
PadStyle pad_style_from_set_name(const char *name);

// The bottom button confirms on this style.
bool pad_style_wants_swap(PadStyle style);

// The Switch's A, B, X, Y (bits 0 to 3) from SDL's a, b, x, y. by_label: a Nintendo pad, where SDL's names are
// the letters on it. Otherwise they're places: a bottom, b right, x left, y top.
uint64_t pad_face_bits(int a, int b, int x, int y, bool by_label, bool swap);

void pad_style_set_wanted(PadStyle style, bool swap);
void pad_style_get_wanted(PadStyle *style, bool *swap);
void pad_style_set_applied(PadStyle style, bool swapped);

// The game shows what's wanted.
bool pad_style_is_applied(void);
// True once the pictures of the wanted style are swapped in the game, so the hints match the buttons.
bool pad_style_swap_active(void);

#ifdef __cplusplus
}
#endif
