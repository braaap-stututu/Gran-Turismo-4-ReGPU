// Memory below 2 GB for what game code points at (docs/X64.md): its pointers are 4 bytes in the 64-bit build
// too, whose own allocations can lie anywhere.
#pragma once
#include <windows.h>
#include <cstddef>

namespace hal
{
// CreateThread for a thread that runs game code: in the 64-bit build its stack lies below 2 GB
HANDLE CreateGameThread(size_t stack, LPTHREAD_START_ROUTINE entry, void* param);
#if defined(_M_X64)
void* LowAlloc(size_t n);
void LowFree(void* p);
void LogLowMemory(const char* when); // how much is free below 2 GB, for the log
#endif
}
