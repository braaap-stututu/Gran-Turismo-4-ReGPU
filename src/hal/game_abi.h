// The calling convention of the native game code (docs/X64.md).
//
// In the 64-bit build the game side is compiled for System V (tools/x64_obj.py): integers and floats
// in their own registers, as on the EE. The host is Win64 code, so whatever crosses the border says so:
// host functions the game calls, and game functions the host calls. Nothing in the 32-bit build, where
// both sides are cdecl.
#pragma once
#if defined(_M_X64) || defined(__x86_64__)
#define GT4_GAME_ABI __attribute__((sysv_abi))
// CreateThread's flags for a thread that runs game code: 64-bit game code grows its stack without touching each
// page in turn, so all of it is committed from the start
#define GT4_GAME_STACK 0
#define GT4_X64 1
// a host function's variable arguments from game code: a block of 4-byte slots (src/hal/packed_args.cpp)
#define GT4_VARARGS const char* args
#else
#define GT4_GAME_ABI
#define GT4_GAME_STACK STACK_SIZE_PARAM_IS_A_RESERVATION
#define GT4_X64 0
#define GT4_VARARGS ...
#endif
