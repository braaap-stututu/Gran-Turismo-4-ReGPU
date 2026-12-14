#pragma once
#include <cstddef>
#include "hal/game_abi.h"
// vsnprintf over the game side's packed 4-byte argument slots (packed_args.cpp); returns the full length
int FormatPacked(char* out, size_t size, const char* fmt, const char* args);
