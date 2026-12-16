// What the game side of the 64-bit build needs from Windows and the C runtime (docs/X64.md): it cannot call
// either directly, as both use the Win64 calling convention and 8-byte pointers.
#include "hal/low_memory.h"
#include "hal/packed_args.h"
#if GT4_X64
#include <windows.h>
#include <cmath>
#include <cstdlib>
#include <cstring>

extern "C" long long GT4_GAME_ABI gt4_host_ticks()
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}
extern "C" long long GT4_GAME_ABI gt4_host_tick_rate()
{
    LARGE_INTEGER t;
    QueryPerformanceFrequency(&t);
    return t.QuadPart;
}
// wsprintfA as the game side uses it: buffers of a few hundred bytes
extern "C" int GT4_GAME_ABI gt4_host_sprintf(char* out, const char* fmt, GT4_VARARGS) { return FormatPacked(out, 1024, fmt, args); }
extern "C" void* GT4_GAME_ABI gt4_host_alloc(unsigned n) { return hal::LowAlloc(n); }
extern "C" void GT4_GAME_ABI gt4_host_free(void* p) { hal::LowFree(p); }
// (asked once each, at the first use: the copies stay)
extern "C" const char* GT4_GAME_ABI gt4_host_getenv(const char* name)
{
    const char* e = getenv(name);
    void* p = e ? hal::LowAlloc(strlen(e) + 1) : nullptr;
    return p ? static_cast<const char*>(memcpy(p, e, strlen(e) + 1)) : nullptr;
}
extern "C" float GT4_GAME_ABI gt4_host_sinf(float x) { return sinf(x); }
extern "C" float GT4_GAME_ABI gt4_host_cosf(float x) { return cosf(x); }
#endif
