#pragma once
// MinGW has no <langinfo.h>. The runtime includes it but answers the game's nl_langinfo itself (hle_libc.c).

typedef int nl_item;
#define CODESET 14
