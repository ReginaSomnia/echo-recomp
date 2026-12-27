#pragma once
// Makes the game show the button pictures of the pad in use (pad_style.h says which), in native code.

#include <stdint.h>

#include "cpu.h"

#ifdef __cplusplus
extern "C" {
#endif

// Fast flag checked on every rt_dispatch(ProcessEvent) call: the game has to be told or asked something.
extern volatile int g_pad_pictures_due;

// From the input poll, after pad_style_set_wanted.
void pad_pictures_poll(uint64_t now_ns);

// From rt_dispatch at the start of a ProcessEvent call, while g_pad_pictures_due is set.
void pad_pictures_on_process_event(Cpu *c);

#ifdef __cplusplus
}
#endif
