// A thread context's instruction and stack pointer, whichever width the build has.
#pragma once
#include <windows.h>
#if defined(_M_X64)
inline DWORD64& CtxIp(CONTEXT& c) { return c.Rip; }
inline DWORD64& CtxSp(CONTEXT& c) { return c.Rsp; }
#else
inline DWORD& CtxIp(CONTEXT& c) { return c.Eip; }
inline DWORD& CtxSp(CONTEXT& c) { return c.Esp; }
#endif
