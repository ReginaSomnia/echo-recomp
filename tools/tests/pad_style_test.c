// Which button pictures a pad gets, and which Switch buttons its 4 face buttons become.
#include <stdio.h>
#include <string.h>

#include "pad_style.h"

static int g_failed;

#define CHECK(cond)                                                    \
    do {                                                               \
        if (cond) {                                                    \
            printf("ok   %s\n", #cond);                                \
        } else {                                                       \
            printf("FAIL %s (%s:%d)\n", #cond, __FILE__, __LINE__);    \
            g_failed = 1;                                              \
        }                                                              \
    } while (0)

enum { A = 1 << 0, B = 1 << 1, X = 1 << 2, Y = 1 << 3 };

int main(void) {
    // Auto goes by the pad that's plugged in, and with none it stays the Switch's
    CHECK(pad_style_pick(0, PAD_KIND_NONE) == PAD_STYLE_NINTENDO);
    CHECK(pad_style_pick(0, PAD_KIND_NINTENDO) == PAD_STYLE_NINTENDO);
    CHECK(pad_style_pick(0, PAD_KIND_PS5) == PAD_STYLE_PS5);
    CHECK(pad_style_pick(0, PAD_KIND_PS4) == PAD_STYLE_PS4);
    CHECK(pad_style_pick(0, PAD_KIND_OTHER) == PAD_STYLE_XBOX);
    // A choice in the menu wins over the pad
    CHECK(pad_style_pick(1, PAD_KIND_PS5) == PAD_STYLE_NINTENDO);
    CHECK(pad_style_pick(2, PAD_KIND_NINTENDO) == PAD_STYLE_PS5);
    CHECK(pad_style_pick(3, PAD_KIND_NONE) == PAD_STYLE_PS4);
    CHECK(pad_style_pick(4, PAD_KIND_PS4) == PAD_STYLE_XBOX);
    CHECK(pad_style_pick(9, PAD_KIND_PS5) == PAD_STYLE_PS5 && pad_style_pick(-1, PAD_KIND_PS5) == PAD_STYLE_PS5);
    // The names the game's own picture sets answer to
    CHECK(!strcmp(pad_style_set_name(PAD_STYLE_NINTENDO), "Switch"));
    CHECK(!strcmp(pad_style_set_name(PAD_STYLE_PS5), "PS5") && !strcmp(pad_style_set_name(PAD_STYLE_PS4), "PS4"));
    CHECK(!strcmp(pad_style_set_name(PAD_STYLE_XBOX), "Generic"));
    CHECK(pad_style_from_set_name("PS4") == PAD_STYLE_PS4 && pad_style_from_set_name("Generic") == PAD_STYLE_XBOX);
    CHECK(pad_style_from_set_name("PS5") == PAD_STYLE_PS5 && pad_style_from_set_name("Switch") == PAD_STYLE_NINTENDO);
    CHECK(pad_style_from_set_name("nope") == PAD_STYLE_NINTENDO && pad_style_from_set_name(NULL) == PAD_STYLE_NINTENDO);

    // Bottom confirms on the PS and Xbox styles
    CHECK(!pad_style_wants_swap(PAD_STYLE_NINTENDO));
    CHECK(pad_style_wants_swap(PAD_STYLE_PS5) && pad_style_wants_swap(PAD_STYLE_PS4));
    CHECK(pad_style_wants_swap(PAD_STYLE_XBOX));

    // sdl a, b, x, y. On a Nintendo pad those are the letters on it, on the others the places: bottom, right, left, top
    CHECK(pad_face_bits(1, 0, 0, 0, true, false) == A && pad_face_bits(0, 1, 0, 0, true, false) == B);
    CHECK(pad_face_bits(0, 0, 1, 0, true, false) == X && pad_face_bits(0, 0, 0, 1, true, false) == Y);
    // By place: right is the Switch's A, bottom its B, top its X, left its Y
    CHECK(pad_face_bits(1, 0, 0, 0, false, false) == B && pad_face_bits(0, 1, 0, 0, false, false) == A);
    CHECK(pad_face_bits(0, 0, 1, 0, false, false) == Y && pad_face_bits(0, 0, 0, 1, false, false) == X);
    // Swapped: bottom is A and right is B, top and left stay
    CHECK(pad_face_bits(1, 0, 0, 0, false, true) == A && pad_face_bits(0, 1, 0, 0, false, true) == B);
    CHECK(pad_face_bits(0, 0, 1, 0, false, true) == Y && pad_face_bits(0, 0, 0, 1, false, true) == X);
    CHECK(pad_face_bits(1, 1, 1, 1, false, true) == (A | B | X | Y) && pad_face_bits(0, 0, 0, 0, false, true) == 0);
    // A Nintendo pad made to show another style swaps its A and B too
    CHECK(pad_face_bits(1, 0, 0, 0, true, true) == B && pad_face_bits(0, 1, 0, 0, true, true) == A);

    // Nothing to tell the game while the Switch's own pictures are wanted from the start
    CHECK(pad_style_is_applied() && !pad_style_swap_active());
    // The buttons only swap once the pictures are reported swapped for the style that's wanted
    pad_style_set_wanted(PAD_STYLE_PS5, true);
    PadStyle style = PAD_STYLE_NINTENDO;
    bool swap = false;
    pad_style_get_wanted(&style, &swap);
    CHECK(style == PAD_STYLE_PS5 && swap);
    CHECK(!pad_style_is_applied() && !pad_style_swap_active());
    pad_style_set_applied(PAD_STYLE_PS4, true);
    CHECK(!pad_style_is_applied() && !pad_style_swap_active());
    pad_style_set_applied(PAD_STYLE_PS5, false);
    CHECK(!pad_style_is_applied() && !pad_style_swap_active());
    pad_style_set_applied(PAD_STYLE_PS5, true);
    CHECK(pad_style_is_applied() && pad_style_swap_active());
    pad_style_set_wanted(PAD_STYLE_PS5, false);
    CHECK(!pad_style_is_applied() && !pad_style_swap_active());
    pad_style_set_applied(PAD_STYLE_PS5, false);
    CHECK(pad_style_is_applied() && !pad_style_swap_active());
    pad_style_set_wanted(PAD_STYLE_XBOX, true);
    CHECK(!pad_style_is_applied() && !pad_style_swap_active());
    // Back to the Switch's pictures after another style was shown: the game still has to be told
    pad_style_set_wanted(PAD_STYLE_NINTENDO, false);
    CHECK(!pad_style_is_applied() && !pad_style_swap_active());
    pad_style_set_applied(PAD_STYLE_NINTENDO, false);
    CHECK(pad_style_is_applied());

    if (g_failed) {
        printf("pad_style_test FAILED\n");
        return 1;
    }
    printf("pad_style_test passed\n");
    return 0;
}
