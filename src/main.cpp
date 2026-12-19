// GT4 PC: entry point.
//   gt4pc                     window + calibration frame (until the GS back end draws the game)
//   gt4pc --check-disc <iso>  verifies the disc image and unpacks CORE.GT4
#if GT4_PGO_GEN
#include <pgobootrun.h> // (GT4_PGO=gen)
#endif
#include <algorithm>
#include <set>
#include <xmmintrin.h>
#include <float.h>
#include <cstdlib>
#include <csignal>
#include <windows.h>
#include <tlhelp32.h>
#include <atomic>
#include <bcrypt.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#if defined(_M_X64)
// The crash and watch code below reads a thread's registers by their 32-bit names. The game side of the 64-bit
// build runs with every address below 2 GB, so the low halves it prints are whole.
#define Eip Rip
#define Esp Rsp
#define Ebp Rbp
#define Eax Rax
#define Ebx Rbx
#define Ecx Rcx
#define Edx Rdx
#define Esi Rsi
#define Edi Rdi
#define FloatSave FltSave
#define CONTEXT_EXTENDED_REGISTERS 0 // x64 has them in CONTEXT_FLOATING_POINT
#pragma clang diagnostic ignored "-Wc++11-narrowing"
#endif
#include "disc/core_gt4.h"
#include "disc/iso9660.h"
#include "host/gs_renderer.h"
#include "hal/disc_volume.h"
#include "hal/chase_camera.h"
#include "hal/dmac.h"
#include "hal/gs.h"
#include "hal/mp3_music.h"
#include "hal/music_pack.h"
#include "hal/texpack.h"
#include "hal/iop.h"
#include "hal/kernel.h"
#include "hal/low_memory.h"
#include "hal/vu0.h"
#include "hal/memory.h"
#if GT4_HAVE_GAME
#include "hal/game.h"
#endif
#include "host/events.h"
#include "host/log.h"
#include "host/audio.h"
#include "host/automation.h"
#include "host/presenter.h"
#include "host/settings.h"
#include "host/wheel.h"
#include "host/xr.h"
#include <thread>
extern "C" void gt4_heap_dump(const char* why); // src/host/heap_trace.cpp
extern "C" void gt4_heap_summary();

extern "C" void gt4_recomp_dump(); // src/hal/game.cpp (GT4_RECOMP_TRACE)

namespace
{
// the thread's FXSAVE area: x87 and SSE state
BYTE* FxArea(CONTEXT* c)
{
#if defined(_M_X64)
    return reinterpret_cast<BYTE*>(&c->FltSave);
#else
    return c->ExtendedRegisters;
#endif
}
const BYTE* FxArea(const CONTEXT* c) { return FxArea(const_cast<CONTEXT*>(c)); }
DWORD StackBase() { return DWORD(uintptr_t(reinterpret_cast<const NT_TIB*>(NtCurrentTeb())->StackBase)); }

// SCUS-97328 v1.01, CORE.GT4 as on disc (gt4-decomp orig/README.md).
constexpr const char* kCoreSha1 = "30031137ce494323816bb707b90d3ec0d07937d2";

std::string Sha1Hex(const std::vector<uint8_t>& data)
{
    uint8_t hash[20] = {};
    BCryptHash(BCRYPT_SHA1_ALG_HANDLE, nullptr, 0, const_cast<PUCHAR>(data.data()), ULONG(data.size()), hash, sizeof(hash));
    char hex[41];
    for (int i = 0; i < 20; i++)
        snprintf(hex + i * 2, 3, "%02x", hash[i]);
    return hex;
}

int CheckDisc(const std::filesystem::path& path)
{
    IsoImage iso;
    if (!iso.Open(path))
        return 1;
    Log("disc: volume '%s'", iso.VolumeId().c_str());
    auto core = iso.Find("CORE.GT4");
    if (!core)
    {
        Log("disc: no CORE.GT4 in the root directory: not a GT4 disc");
        return 1;
    }
    const std::vector<uint8_t> packed = iso.ReadFile(*core);
    const std::string sha = Sha1Hex(packed);
    const bool known = sha == kCoreSha1;
    Log("disc: CORE.GT4 %u bytes, SHA-1 %s (%s)", core->size, sha.c_str(), known ? "SCUS-97328 v1.01" : "UNKNOWN version, unsupported");
    CoreImage image;
    std::string error;
    if (!UnpackCore(packed, image, error))
    {
        Log("disc: CORE.GT4 does not unpack: %s", error.c_str());
        return 1;
    }
    Log("disc: entry 0x%08X, boot flags 0x%04X, %zu sections", image.entry, image.bootFlags, image.sections.size());
    for (const CoreSection& s : image.sections)
    {
        Log("disc:   0x%08X - 0x%08X  (%zu bytes)", s.address, uint32_t(s.address + s.bytes.size()), s.bytes.size());
        // Data is placed at its original address in the guest RAM map and read back through the
        // mirror. Code is not: the port runs native code (memory.h).
        if (s.address < hal::kRamFirst)
            continue;
        memcpy(hal::Ptr(s.address), s.bytes.data(), s.bytes.size());
        if (memcmp(hal::Ptr(hal::kUncachedMirror + s.address), s.bytes.data(), s.bytes.size()) != 0)
        {
            Log("disc: section at 0x%08X did not land in guest RAM", s.address);
            return 1;
        }
    }
    Log("disc: data placed at its original addresses");
    for (const char* name : { "SYSTEM.CNF", "GT4.VOL" })
        if (auto e = iso.Find(name))
            Log("disc: %s %u bytes", name, e->size);
        else
            Log("disc: %s missing", name);
    return known ? 0 : 2;
}

// Logs a crash's code, address and registers, then lets it end the process. Addresses resolve to
// game functions through build\Release\gt4pc.map (tools/addr2func.py).
// The EE's div never traps (dividing by zero leaves LO/HI undefined, the game carries on); x86's
// div/idiv does. Finish such a division in game code as the EE does: quotient and remainder 0
// here (what the game sees is undefined either way), and step past the instruction.
bool SkipDivideByZero(CONTEXT* c)
{
    const uint8_t* p = reinterpret_cast<const uint8_t*>(uintptr_t(c->Eip));
    int n = 0;
    while (p[n] == 0x66 || p[n] == 0x67)
        n++;
#if defined(_M_X64)
    if ((p[n] & 0xF0) == 0x40) // REX
        n++;
#endif
    if (p[n] != 0xF7 && p[n] != 0xF6)
        return false;
    const uint8_t modrm = p[n + 1];
    const int reg = (modrm >> 3) & 7, mod = modrm >> 6, rm = modrm & 7;
    if (reg != 6 && reg != 7)
        return false;
    n += 2;
    if (mod != 3 && rm == 4)
    {
        const uint8_t sib = p[n++];
        if (mod == 0 && (sib & 7) == 5)
            n += 4;
    }
    if (mod == 1)
        n += 1;
    else if (mod == 2 || (mod == 0 && rm == 5))
        n += 4;
    static int logged = 0;
    if (logged++ < 20)
        Log("game: division by zero at 0x%08lX, result 0 (the EE does not trap)", c->Eip);
    c->Eax = 0;
    c->Edx = 0;
    c->Eip += n;
    return true;
}

// GT4_WATCH=<hex offset>@<recompiled function>: when that function is first entered
// (GT4_RECOMP_TRACE must be on), a hardware write watchpoint is set, in that thread, on the 4 bytes
// that far below its stack base (the crash report logs the base of the crashing thread). Each
// write of 0 there is logged with the writer's eip and esp: finds what zeroes a return address.
// The watch must be armed late and in one thread: under WOW64 the system's own 64-bit code writes
// to a shallow thread's stack, and a trap there cannot be handled.
DWORD g_watchOffset = 0;
// GT4_WATCH=abs:<hex address>@<recompiled function>: the same, on an absolute address (a heap
// object's field); every write is logged with its value and the code addresses on the stack.
DWORD g_watchAbs = 0;
char g_watchAt[64];
const DWORD kWatchArm = 0xE0475434;

// GT4_WATCH_EXEC=<hex ps2 address>[,<hex>[,<hex>]] (task 4.2): hardware execute breakpoints (Dr1..Dr3,
// Dr0 stays the data watch) on the native versions of those game functions, in every thread (a helper
// thread arms new threads as they appear). Each hit logs the calling thread and the first arguments
// (cdecl, at esp+4..), and for an argument that points into RAM the fields the race start depends on,
// read both as a RaceBase (+0x6C organization, +0xD48) and as the organization (+0xB0 +0xB4 +0xBC +0x900).
// Reads only; the first 24 hits of each address are logged, then every 256th.
DWORD g_execAddr[3];
DWORD g_execNative[3];
int g_execCount = 0;
std::atomic<unsigned> g_execHits[3];
volatile DWORD g_execDataAddr = 0, g_execDataOwner = 0; // the GT4_WATCH_EXEC_DATA address and the thread that armed it

bool RamPtr(DWORD p)
{
    return p >= 0x00100000 && p < 0x01FFFF00 && !(p & 3);
}
DWORD RamWord(DWORD p)
{
    return RamPtr(p) ? *reinterpret_cast<const DWORD*>(uintptr_t(p)) : 0xDEADDEAD;
}
void ExecWatchHit(CONTEXT* c, int slot)
{
    const unsigned n = ++g_execHits[slot];
    if (n > 24 && (n & 255))
        return;
    const DWORD* sp = reinterpret_cast<const DWORD*>(uintptr_t(c->Esp));
#if defined(_M_X64) // System V arguments (docs/X64.md)
    const DWORD a0 = DWORD(c->Rdi), a1 = DWORD(c->Rsi), a2 = DWORD(c->Rdx);
#else
    const DWORD a0 = sp[1], a1 = sp[2], a2 = sp[3];
#endif
    Log("watchexec: %08lX hit %u thread %lu a0 %08lX a1 %08lX a2 %08lX ret %08lX; args 4-9 %08lX %08lX %08lX %08lX %08lX %08lX; esi %08lX edi %08lX ebx %08lX ebp %08lX", g_execAddr[slot], n,
        GetCurrentThreadId(), a0, a1, a2, sp[0], sp[4], sp[5], sp[6], sp[7], sp[8], sp[9], c->Esi, c->Edi,
        c->Ebx, c->Ebp);
    if (RamPtr(a0))
    {
        const DWORD org = RamWord(a0 + 0x6C);
        Log("watchexec:   a0 as RaceBase: +6C org %08lX +D48 %08lX +CC8 %08lX +CD0 %08lX; org +B0 %08lX +B4 %08lX +BC %08lX +900 %08lX", org,
            RamWord(a0 + 0xD48), RamWord(a0 + 0xCC8), RamWord(a0 + 0xCD0), RamWord(org + 0xB0), RamWord(org + 0xB4), RamWord(org + 0xBC),
            RamWord(org + 0x900));
        Log("watchexec:   a0 as org: +B0 %08lX +B4 %08lX +BC %08lX +900 %08lX", RamWord(a0 + 0xB0), RamWord(a0 + 0xB4), RamWord(a0 + 0xBC),
            RamWord(a0 + 0x900));
    }
    // GT4_WATCH_EXEC_DATA=R<hex>|O<hex>: on the first hit of the first address, also write-watch (Dr0, this
    // thread, same log as GT4_WATCH=abs:) the word at that offset in a0 taken as the RaceBase (R) or
    // as the organization at RaceBase+0x6C (O), so the object addresses need not be known beforehand.
    char dv[32];
    if (n == 1 && slot == 0 && RamPtr(a0) && !g_watchAbs && GetEnvironmentVariableA("GT4_WATCH_EXEC_DATA", dv, sizeof(dv)) && dv[0])
    {
        const DWORD off = strtoul(dv + 1, nullptr, 16);
        const DWORD base = (dv[0] == 'O' || dv[0] == 'o') ? RamWord(a0 + 0x6C) : a0;
        if (RamPtr(base))
        {
            g_watchAbs = base + off;
            g_watchOffset = 1;
            g_execDataOwner = GetCurrentThreadId();
            g_execDataAddr = g_watchAbs;
            c->Dr0 = g_watchAbs;
            c->Dr7 = (c->Dr7 & ~0xF0003ul) | 1 | (1ul << 16) | (3ul << 18);
            c->ContextFlags |= CONTEXT_DEBUG_REGISTERS;
            Log("watchexec: data watch armed on %08lX (%c+%lX), holds %08lX", g_watchAbs, dv[0], off, RamWord(g_watchAbs));
        }
    }
    LogFlush();
}
DWORD WINAPI ExecWatchThread(LPVOID)
{
    std::set<DWORD> armed, dataArmed;
    DWORD dataAddr = 0;
    // GT4_WATCH_VPTR=<vptr>:<delta>:<offset> (hex): once an object whose vtable pointer is <vptr>
    // turns up in RAM at p (0x01000000-0x02000000), write-watch p - delta + offset in every thread
    // (objects whose address differs from run to run: the race conductor is 679CE8:10140:...)
    char vw[64];
    DWORD vptr = 0, vdelta = 0, voff = 0;
    if (GetEnvironmentVariableA("GT4_WATCH_VPTR", vw, sizeof(vw)))
        sscanf(vw, "%lx:%lx:%lx", &vptr, &vdelta, &voff);
    for (;;)
    {
        Sleep(200);
        if (vptr && !g_execDataAddr)
            for (DWORD p = 0x01000000 + vdelta; p < 0x02000000; p += 4)
                if (*reinterpret_cast<const volatile DWORD*>(uintptr_t(p)) == vptr)
                {
                    g_watchAbs = p - vdelta + voff;
                    g_watchOffset = 1;
                    g_execDataOwner = 0;
                    g_execDataAddr = g_watchAbs;
                    Log("watch: object with vptr %08lX at %08lX: watching %08lX, holds %08lX", vptr, p - vdelta, g_watchAbs, RamWord(g_watchAbs));
                    break;
                }
        if (g_execDataAddr != dataAddr)
            dataArmed.clear(), dataAddr = g_execDataAddr;
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snap == INVALID_HANDLE_VALUE)
            continue;
        THREADENTRY32 te = { sizeof(te) };
        for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
        {
            if (te.th32OwnerProcessID != GetCurrentProcessId() || te.th32ThreadID == GetCurrentThreadId())
                continue;
            const bool needExec = !armed.count(te.th32ThreadID);
            const bool needData = dataAddr && !dataArmed.count(te.th32ThreadID) && te.th32ThreadID != g_execDataOwner;
            if (!needExec && !needData)
                continue;
            HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, te.th32ThreadID);
            if (!th)
                continue;
            if (SuspendThread(th) != DWORD(-1))
            {
                CONTEXT c = {};
                c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
                if (GetThreadContext(th, &c))
                {
                    decltype(&c.Dr1) dr[3] = { &c.Dr1, &c.Dr2, &c.Dr3 };
                    if (needData)
                    {
                        c.Dr0 = dataAddr; // same write watch as the owning thread
                        c.Dr7 = (c.Dr7 & ~0xF0003ul) | 1 | (1ul << 16) | (3ul << 18);
                        dataArmed.insert(te.th32ThreadID);
                        Log("watchexec: data watch armed in thread %lu", te.th32ThreadID);
                    }
                    for (int i = 0; needExec && i < g_execCount; i++)
                    {
                        *dr[i] = g_execNative[i];
                        c.Dr7 = (c.Dr7 & ~((0xFul << (20 + i * 4)) | (3ul << ((i + 1) * 2)))) | (1ul << ((i + 1) * 2)); // execute, 1 byte
                    }
                    c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
                    if (SetThreadContext(th, &c) && needExec)
                    {
                        armed.insert(te.th32ThreadID);
                        Log("watchexec: armed thread %lu", te.th32ThreadID);
                    }
                }
                ResumeThread(th);
            }
            CloseHandle(th);
        }
        CloseHandle(snap);
    }
}
// Debug: game code (a temporary override) hands over an address to write-watch in every thread, for heap
// objects whose address moves from run to run. The calling thread is armed at once (a write right after
// the call is caught); the watch thread then arms the rest. The first call wins. Logged like
// GT4_WATCH=abs: (GT4_WATCH_AFTER / GT4_WATCH_VAL filter).
extern "C" void gt4_watch_set(unsigned addr)
{
    if (g_execDataAddr || g_watchAbs)
        return;
    g_watchAbs = addr;
    g_watchOffset = 1;
    Log("watch: game asked to watch %08X", addr);
    RaiseException(kWatchArm, 0, 0, nullptr);
}
void ExecWatchStart()
{
    char buf[96];
    if (!GetEnvironmentVariableA("GT4_WATCH_EXEC", buf, sizeof(buf)))
    {
        if (GetEnvironmentVariableA("GT4_WATCH_VPTR", buf, sizeof(buf)))
            CreateThread(nullptr, 0, ExecWatchThread, nullptr, 0, nullptr);
        return;
    }
    char* save = nullptr;
    for (char* t = strtok_s(buf, ",", &save); t && g_execCount < 3; t = strtok_s(nullptr, ",", &save))
    {
        const DWORD ps2 = strtoul(t, nullptr, 16);
        void* native = hal::NativeFunction(ps2);
        Log("watchexec: %08lX -> native %p", ps2, native);
        if (native)
        {
            g_execAddr[g_execCount] = ps2;
            g_execNative[g_execCount++] = DWORD(uintptr_t(native));
        }
    }
    if (g_execCount)
        CreateThread(nullptr, 0, ExecWatchThread, nullptr, 0, nullptr);
}

void WatchStart()
{
    char buf[96];
    if (GetEnvironmentVariableA("GT4_WATCH", buf, sizeof(buf)))
    {
        int vfn = 0;
        if (!strncmp(buf, "vu0:", 4) && sscanf(buf + 4, "%d@%63s", &vfn, g_watchAt) == 2 && vfn >= 0 && vfn < 32)
        {
            // GT4_WATCH=vu0:<vf index>@<fn>: lane x of that VU0 register (the shared native/recompiled
            // file, hal::Vu0()); with GT4_WATCH_NAN set only writes that leave a NaN are logged
            g_watchAbs = DWORD(uintptr_t(&hal::Vu0().vf[vfn]));
            g_watchOffset = 1;
        }
        else if (!strncmp(buf, "abs:", 4))
        {
            sscanf(buf + 4, "%lx@%63s", &g_watchAbs, g_watchAt);
            g_watchOffset = 1;
        }
        else
            sscanf(buf, "%lx@%63s", &g_watchOffset, g_watchAt);
    }
}

}
// from gt4_recomp_enter (hal/game.cpp), in the game thread
extern "C" void gt4_watch_enter(const char* name)
{
    static std::atomic<bool> armed{ false };
    if (g_watchOffset && !strcmp(name, g_watchAt) && !armed.exchange(true))
        RaiseException(kWatchArm, 0, 0, nullptr);
}
// GT4_FPE_TRAP=1: unmask the SSE/x87 invalid-operation and divide-by-zero exceptions on every game
// thread and log the first 64 unique faulting eips (the EE FPU has no NaN or inf, so each one is a
// place where the port produces a value the PS2 never could). Optional GT4_FPE_TRAP_AFTER=<seconds>
// delays the logging (the traps are still taken and ignored before that).
namespace
{
const bool g_fpeOn = GetEnvironmentVariableA("GT4_FPE_TRAP", nullptr, 0) != 0;
double FpeAfter()
{
    char b[32];
    return GetEnvironmentVariableA("GT4_FPE_TRAP_AFTER", b, sizeof(b)) ? atof(b) : 0.0;
}
const double g_fpeAfter = g_fpeOn ? FpeAfter() : 0.0;
const ULONGLONG g_fpeT0 = GetTickCount64();
thread_local bool t_fpeRearm = false;

DWORD& CtxMxcsr(CONTEXT* c) { return *reinterpret_cast<DWORD*>(&FxArea(c)[24]); }
void FpeUnmask(CONTEXT* c)
{
    CtxMxcsr(c) = (CtxMxcsr(c) & ~((1u << 7) | (1u << 9))) & ~0x3Fu; // IM, ZM; stale sticky flags would blur the kind
    c->FloatSave.ControlWord &= ~5ul;        // x87 IM, ZM
}
void FpeMask(CONTEXT* c)
{
    CtxMxcsr(c) = (CtxMxcsr(c) | (1u << 7) | (1u << 9)) & ~0x3Fu; // mask IM, ZM; clear sticky flags
    c->FloatSave.ControlWord |= 5ul;
    c->FloatSave.StatusWord &= ~0x80FFul; // clear x87 exception flags and busy
}
const int kFpeCap = 512;
int FpeMax()
{
    char b[16];
    const int v = GetEnvironmentVariableA("GT4_FPE_MAX", b, sizeof(b)) ? atoi(b) : 64;
    return v < 1 ? 1 : v > kFpeCap ? kFpeCap : v;
}
const int g_fpeMax = g_fpeOn ? FpeMax() : 64;
char g_fpeRec[kFpeCap][1400];
volatile LONG g_fpeReady[kFpeCap];
volatile long g_fpeTotal = 0;
// GT4_X87_STEP=<seconds>: once the first FP trap on a thread after that time fires, single-step that
// thread and track the x87 stack depth across calls. A call that returns with the stack deeper and a
// next instruction that is not an x87 one is a float/double-returning function that the caller treats
// as returning nothing or an integer (the value stays on the x87 stack: a leak that ends in a stack
// overflow and a QNaN, which the PS2 FPU has no equivalent of). Logged as "fpe: x87 leak".
struct X87Leak { DWORD callee, ret, caller, delta; };
const int kX87Cap = 128;
X87Leak g_x87Leak[kX87Cap];
volatile LONG g_x87Ready[kX87Cap];
int g_x87N = 0;
volatile LONG g_x87Steps = 0;
thread_local bool t_x87Step = false;
thread_local int t_x87Prev = 0; // 1 call, 2 ret
struct X87Frame { int depth; DWORD ret, callee; };
thread_local X87Frame t_x87Stack[512];
thread_local int t_x87Sp = 0;
int X87Depth(const CONTEXT* c)
{
    int n = 0;
    for (int b = FxArea(c)[4]; b; b >>= 1)
        n += b & 1;
    return n;
}
thread_local int t_x87PendSp = -1;
thread_local DWORD t_x87PendCallee = 0, t_x87PendRet = 0;
bool X87Inside(DWORD eip)
{
    static const DWORD base = DWORD(uintptr_t(GetModuleHandleA(nullptr)));
    static const DWORD size = reinterpret_cast<const IMAGE_NT_HEADERS*>(uintptr_t(base) + reinterpret_cast<const IMAGE_DOS_HEADER*>(uintptr_t(base))->e_lfanew)->OptionalHeader.SizeOfImage;
    return eip >= base && eip < base + size;
}
struct X87Ev { DWORD at, prev; int depth; };
X87Ev g_x87Ring[64];
volatile LONG g_x87RingDump = 0;
thread_local DWORD t_x87PrevEip = 0;
thread_local int t_x87PrevDepth = 0, t_x87RingN = 0;
void X87Step(CONTEXT* c)
{
    g_x87Steps++;
    {
        const int dd = X87Depth(c);
        if (dd != t_x87PrevDepth)
        {
            if (dd >= 7 && !g_x87RingDump)
            {
                g_x87Ring[t_x87RingN++ & 63] = { c->Eip, t_x87PrevEip, dd };
                if (!InterlockedExchange(&g_x87RingDump, 1))
                    g_x87RingDump = 2 + (t_x87RingN & 63) * 0; // flag, then the flusher dumps the ring
                g_x87RingDump = 2;
            }
            else
                g_x87Ring[t_x87RingN++ & 63] = { c->Eip, t_x87PrevEip, dd };
            t_x87PrevDepth = dd;
        }
        t_x87PrevEip = c->Eip;
    }
    if (c->Dr6 & 1) // the breakpoint on the return address of a call into a system DLL
    {
        c->Dr6 = 0;
        c->Dr7 &= ~3ul;
        c->ContextFlags |= CONTEXT_DEBUG_REGISTERS;
        t_x87Prev = 2;
    }
    const BYTE* ip = reinterpret_cast<const BYTE*>(uintptr_t(c->Eip));
    const int d = X87Depth(c);
    int k = 0;
    while (ip[k] == 0x66 || ip[k] == 0x9B)
        k++;
    const bool isX87 = ip[k] >= 0xD8 && ip[k] <= 0xDF;
    if (t_x87PendSp >= 0)
    {
        if (t_x87Sp < t_x87PendSp) // the caller returned without ever touching the value
        {
            if (g_x87N < kX87Cap)
            {
                g_x87Leak[g_x87N] = { t_x87PendCallee, t_x87PendRet, c->Eip, 1 };
                g_x87Ready[g_x87N] = 1;
                g_x87N++;
            }
            t_x87PendSp = -1;
        }
        else if (isX87 && t_x87Sp == t_x87PendSp)
            t_x87PendSp = -1;
    }
    if (t_x87Prev == 1 && t_x87Sp < 512)
        t_x87Stack[t_x87Sp++] = { d, *reinterpret_cast<const DWORD*>(uintptr_t(c->Esp)), c->Eip };
    else if (t_x87Prev == 2 && t_x87Sp > 0)
    {
        const X87Frame f = t_x87Stack[--t_x87Sp];
        if (f.ret == c->Eip && d > f.depth && t_x87PendSp < 0)
        {
            t_x87PendSp = t_x87Sp, t_x87PendCallee = f.callee, t_x87PendRet = f.ret;
            if (isX87) // consumed by the very next instruction
                t_x87PendSp = -1;
        }
    }
    if (!X87Inside(c->Eip))
    {
        // outside the game image (a system DLL, where single-stepping would only be slow): run
        // free to the return address, which is at esp right after a call (or a thunk's jump)
        c->Dr0 = *reinterpret_cast<const DWORD*>(uintptr_t(c->Esp));
        c->Dr7 = (c->Dr7 & ~0xF0003ul) | 1;
        c->Dr6 = 0;
        c->ContextFlags |= CONTEXT_DEBUG_REGISTERS;
        c->EFlags &= ~0x100u;
        return;
    }
    t_x87Prev = 0;
    if (ip[0] == 0xE8 || (ip[0] == 0xFF && (((ip[1] >> 3) & 7) == 2 || ((ip[1] >> 3) & 7) == 3)))
        t_x87Prev = 1;
    else if (ip[0] == 0xC3 || ip[0] == 0xC2)
        t_x87Prev = 2;
    c->EFlags |= 0x100u;
}
DWORD WINAPI FpeFlusher(void*)
{
    int done = 0, x87Done = 0;
    long lastTotal = 0;
    for (;;)
    {
        Sleep(20);
        while (done < kFpeCap && g_fpeReady[done])
        {
            Log("%s", g_fpeRec[done]);
            done++;
            LogFlush();
        }
        while (x87Done < kX87Cap && g_x87Ready[x87Done])
        {
            Log("fpe: x87 leak: callee %08lX returned to %08lX (+%lu x87 slot) and the caller returned without using it", g_x87Leak[x87Done].callee, g_x87Leak[x87Done].ret, g_x87Leak[x87Done].delta);
            x87Done++;
            LogFlush();
        }
        {
            static LONG lastSteps = 0;
            const LONG st = g_x87Steps;
            if (st >= lastSteps * 4 && st >= 1000)
                lastSteps = st, Log("fpe: x87 step: %ld instructions stepped, %d leaks", st, g_x87N), LogFlush();
        }
        if (g_x87RingDump == 2)
        {
            g_x87RingDump = 3;
            for (int i = 0; i < 64; i++)
                Log("fpe: x87 depth event: now %d at eip %08lX (previous instruction at %08lX)", g_x87Ring[i].depth, g_x87Ring[i].at, g_x87Ring[i].prev);
            LogFlush();
        }
        const long tot = g_fpeTotal;
        if (tot >= lastTotal * 10 && tot >= 10)
            lastTotal = tot, Log("fpe: %ld traps taken so far (%d unique eips)", tot, done), LogFlush();
    }
}
bool FpeEffectiveAddress(const CONTEXT* c, const BYTE* ip, DWORD* ea, bool* push)
{
    int k = 0;
    while (ip[k] == 0x66 || ip[k] == 0xF2 || ip[k] == 0xF3)
        k++;
    if (ip[k] == 0x0F)
        k += 2;
    else if (ip[k] >= 0xD8 && ip[k] <= 0xDF)
        k++;
    else
        return false;
    const int modrm = ip[k++], mod = modrm >> 6, reg = (modrm >> 3) & 7, rm = modrm & 7;
    const int op = ip[k - 2 >= 0 ? k - 2 : 0];
    (void)op;
    const DWORD r[8] = { c->Eax, c->Ecx, c->Edx, c->Ebx, c->Esp, c->Ebp, c->Esi, c->Edi };
    DWORD a = 0;
    if (mod == 3)
        return false;
    if (rm == 4)
    {
        const int sib = ip[k++], ss = sib >> 6, idx = (sib >> 3) & 7, base = sib & 7;
        if (idx != 4)
            a += r[idx] << ss;
        if (base == 5 && mod == 0)
            a += *reinterpret_cast<const DWORD*>(ip + k), k += 4;
        else
            a += r[base];
    }
    else if (rm == 5 && mod == 0)
        a = *reinterpret_cast<const DWORD*>(ip + k), k += 4;
    else
        a = r[rm];
    if (mod == 1)
        a += DWORD(int((signed char)(ip[k])));
    else if (mod == 2)
        a += *reinterpret_cast<const DWORD*>(ip + k);
    *ea = a;
    (void)reg;
    (void)push;
    return true;
}
// x87 instruction at ip pushes (fld/fild/fld1/fldz/fld st(i)): its stack fault is an overflow
bool FpeX87Push(const BYTE* ip)
{
    int k = 0;
    while (ip[k] == 0x66 || ip[k] == 0x9B)
        k++;
    const int o = ip[k], m = ip[k + 1], reg = (m >> 3) & 7, mod = m >> 6;
    if (o == 0xD9 && mod != 3)
        return reg == 0;
    if (o == 0xDD && mod != 3)
        return reg == 0;
    if (o == 0xDB && mod != 3)
        return reg == 0 || reg == 5;
    if (o == 0xDF && mod != 3)
        return reg == 0 || reg == 5;
    if (o == 0xD9 && (m >= 0xC0 && m <= 0xC7 || m >= 0xE8 && m <= 0xEE))
        return true;
    return false;
}
void FpeReadMem(DWORD ea, DWORD out[4])
{
    __try
    {
        for (int i = 0; i < 4; i++)
            out[i] = reinterpret_cast<const DWORD*>(uintptr_t(ea))[i];
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        out[0] = out[1] = out[2] = out[3] = 0xDEADDEAD;
    }
}
bool FpeHandle(EXCEPTION_POINTERS* info)
{
    CONTEXT* c = info->ContextRecord;
    const DWORD code = info->ExceptionRecord->ExceptionCode;
    if (code == EXCEPTION_SINGLE_STEP && (t_fpeRearm || t_x87Step))
    {
        if (t_fpeRearm)
        {
            t_fpeRearm = false;
            c->EFlags &= ~0x100u;
            FpeUnmask(c);
        }
        if (t_x87Step)
            X87Step(c);
        return true;
    }
    if (code != 0xC0000090 && code != 0xC000008E && code != 0xC00002B4 && code != 0xC00002B5 && code != 0xC0000092)
        return false;
    const DWORD mx = CtxMxcsr(c);
    const DWORD sw = c->FloatSave.StatusWord;
    const char* kind = "?";
    const char* unit = "sse";
    if (mx & 1)
        kind = "invalid";
    else if (mx & 4)
        kind = "divide-by-zero";
    else if (sw & 1)
        kind = "invalid", unit = "x87";
    else if (sw & 4)
        kind = "divide-by-zero", unit = "x87";
    if (code == 0xC0000092)
        kind = FpeX87Push(reinterpret_cast<const BYTE*>(uintptr_t(c->Eip))) ? "x87-stack-overflow" : "x87-stack-underflow", unit = "x87";
    if (mx & 1 && mx & 4)
        kind = "invalid+divzero";
    const ULONGLONG ms = GetTickCount64() - g_fpeT0;
    const double t = double(ms) / 1000.0;
    // No Log (it takes a lock the faulting thread may hold), no heap: fixed records, written out by
    // FpeFlusher on a thread whose FP exceptions stay masked.
    static std::atomic<int> lock{ 0 };
    while (lock.exchange(1))
        Sleep(0);
    static DWORD seen[kFpeCap], owner[kFpeCap];
    static int nseen = 0;
    bool fresh = false;
    if (t >= g_fpeAfter && nseen < g_fpeMax)
    {
        fresh = true;
        for (int i = 0; i < nseen; i++)
            if (seen[i] == c->Eip)
                fresh = false;
        if (fresh)
            owner[nseen] = GetCurrentThreadId(), seen[nseen++] = c->Eip;
    }
    static long total = 0;
    total++;
    if (fresh)
    {
        char* o = g_fpeRec[nseen - 1];
        const int cap = int(sizeof(g_fpeRec[0]));
        const BYTE* ip = reinterpret_cast<const BYTE*>(uintptr_t(c->Eip));
        int n = snprintf(o, cap, "fpe: %s(%s) eip %08lX thread %lu t=%lu.%03lu code %08lX mxcsr %08lX x87sw %04lX bytes %02X %02X %02X %02X %02X %02X %02X %02X\n",
                         kind, unit, c->Eip, GetCurrentThreadId(), (unsigned long)(ms / 1000), (unsigned long)(ms % 1000), code, mx, sw, ip[0], ip[1], ip[2],
                         ip[3], ip[4], ip[5], ip[6], ip[7]);
        n += snprintf(o + n, cap - n, "fpe:   regs");
        for (int i = 0; i < 8; i++)
        {
            const DWORD* v = reinterpret_cast<const DWORD*>(&FxArea(c)[160 + 16 * i]);
            n += snprintf(o + n, cap - n, " xmm%d=%08lX,%08lX,%08lX,%08lX", i, v[0], v[1], v[2], v[3]);
        }
        DWORD ea = 0, mem[4];
        bool pushed = false;
        if (FpeEffectiveAddress(c, ip, &ea, &pushed))
        {
            FpeReadMem(ea, mem);
            n += snprintf(o + n, cap - n, "\nfpe:   mem@%08lX = %08lX %08lX %08lX %08lX", ea, mem[0], mem[1], mem[2], mem[3]);
        }
        n += snprintf(o + n, cap - n, "\nfpe:   eax %08lX ecx %08lX edx %08lX ebx %08lX esi %08lX edi %08lX; code words above esp:", c->Eax, c->Ecx, c->Edx,
                      c->Ebx, c->Esi, c->Edi);
        const DWORD* sp = reinterpret_cast<const DWORD*>(uintptr_t(c->Esp));
        int found = 0;
        for (int k = 0; k < 128 && found < 8; k++)
            if (sp[k] >= 0x60001000 && sp[k] < 0x64000000)
                n += snprintf(o + n, cap - n, " %08lX", sp[k]), found++;
        g_fpeReady[nseen - 1] = 1;
    }
    g_fpeTotal = total;
    lock = 0;
    // GT4_FPE_X87_RESET=1 (diagnostic, changes behaviour): on an x87 stack fault empty the x87 stack
    // (what emms does) instead of masking, so the leak does not fill the stack again at once and
    // the sites after it become visible.
    static const bool x87Reset = GetEnvironmentVariableA("GT4_FPE_X87_RESET", nullptr, 0) != 0;
    if (x87Reset && code == 0xC0000092)
    {
        c->FloatSave.StatusWord &= ~0xB8FFul; // TOP, exception flags, busy
        c->FloatSave.TagWord = 0xFFFF;
        *reinterpret_cast<WORD*>(&FxArea(c)[2]) &= ~0xB8FFu;
        FxArea(c)[4] = 0;
        return true;
    }
    static const double x87StepAt = GetEnvironmentVariableA("GT4_X87_STEP", nullptr, 0) ? atof([] { static char b[32]; GetEnvironmentVariableA("GT4_X87_STEP", b, sizeof(b)); return b; }()) : -1.0;
    int owned = 0; // the game thread is the one that first hit most of the unique sites
    for (int i = 0; i < nseen; i++)
        owned += owner[i] == GetCurrentThreadId();
    if (x87StepAt >= 0 && t >= x87StepAt && !t_x87Step && owned >= 2)
        t_x87Step = true, t_x87Sp = 0, t_x87Prev = 0, t_x87PendSp = -1;
    FpeMask(c);
    c->EFlags |= 0x100u; // trap flag: re-unmask after this instruction
    t_fpeRearm = true;
    return true;
}
}
// GT4_X87_SAMPLE=1: a sampler thread suspends each game thread every ~1 ms and logs "x87sample:" when its
// x87 stack depth reaches a new maximum, with the eip and the code addresses on the stack (leak hunting).
namespace
{
HANDLE g_x87Threads[256];
int g_x87ThreadN = 0;
// GT4_PROF=<game seconds>: from then on the same sampler counts each game thread's eip (a thread
// outside the exe, blocked in the OS, counts under the first exe return address on its stack, tagged
// "w") and logs the 40 busiest every 10 wall seconds as "prof:" lines (symbolize with addr2func.py).
#if GT4_SPECII
static unsigned gt4_ee_add(unsigned, unsigned) { return 0; } // (not in the Spec II build)
#else
extern "C" unsigned GT4_GAME_ABI gt4_ee_add(unsigned, unsigned);
#endif
struct ProfSlot { DWORD eip; DWORD n; DWORD tid; };
ProfSlot g_prof[1 << 16];
DWORD g_profTotal = 0, g_profWait = 0;
// GT4_PROF_CALLER=1: a sample in memcpy counts at its caller instead (the first return address on the
// stack that follows a call), so the copies show who makes them
DWORD ProfCaller(const CONTEXT& c, DWORD eip)
{
    static const bool on = getenv("GT4_PROF_CALLER") != nullptr;
    // (GT4_PROF_CALLER=2: a sample in the EE's divide, root or out-of-line add and multiply, ee_float.c)
    static const bool ee = on && atoi(getenv("GT4_PROF_CALLER")) == 2;
    const DWORD mc = ee ? DWORD(uintptr_t(&gt4_ee_add)) : DWORD(uintptr_t(&memcpy));
    if (!on || eip < mc || eip >= mc + (ee ? 0x1000 : 0x400))
        return eip;
    const DWORD* sp = reinterpret_cast<const DWORD*>(uintptr_t(c.Esp));
    for (int j = 0; j < 24 && !IsBadReadPtr(sp + j, 4); j++)
    {
        const DWORD r = sp[j];
        if (r < 0x60001005 || r >= 0x64000000 || IsBadReadPtr(reinterpret_cast<const void*>(uintptr_t(r - 6)), 6))
            continue;
        const uint8_t* b = reinterpret_cast<const uint8_t*>(uintptr_t(r));
        if (b[-5] == 0xE8 || b[-6] == 0xFF || b[-2] == 0xFF || b[-3] == 0xFF)
            return r;
    }
    return eip;
}

// (read before anything is sampled: read here, a thread stopped inside getenv of its own held the lock this one then waited for)
const bool g_profWaits = getenv("GT4_PROF_WAITS") != nullptr, g_profGame = g_profWaits && atoi(getenv("GT4_PROF_WAITS")) == 2;
const int g_profDepth = getenv("GT4_PROF_DEPTH") ? atoi(getenv("GT4_PROF_DEPTH")) : 1;
void ProfCount(const CONTEXT& c, DWORD tid = 0)
{
    DWORD eip = ProfCaller(c, c.Eip);
    if (eip < 0x60001000 || eip >= 0x64000000)
    {
        g_profWait++;
        g_profTotal++;
        // GT4_PROF_WAITS=1: under the first address of ours on its stack that follows a call, tagged "w"
        if (!g_profWaits)
            return;
        DWORD st[256];
        SIZE_T got = 0;
        for (SIZE_T want = sizeof st; want >= 256 && !got; want /= 2) // (near the stack's top less is there)
            if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(uintptr_t(c.Esp)), st, want, &got))
                got = 0;
        eip = 0;
        // (GT4_PROF_DEPTH=n: the nth such address, past the CRT's own lock and wait functions)
        const int depth = g_profDepth; // (read before sampling: a getenv here can deadlock, see g_profWaits)
        int found = 0;
        for (SIZE_T j = 0; j < got / 4 && !eip; j++)
        {
            const DWORD r = st[j];
            if (r < 0x60001008 || r >= (g_profGame ? 0x6076E000u : 0x60900000u)) // (the code; data above it. 2: the game's own only)
                continue;
            const uint8_t* b = reinterpret_cast<const uint8_t*>(uintptr_t(r));
            if ((b[-5] == 0xE8 || b[-6] == 0xFF || b[-2] == 0xFF || b[-3] == 0xFF) && ++found >= depth)
                eip = r;
        }
        if (!eip)
            return;
        eip |= 0x80000000u, g_profTotal--;
    }
    g_profTotal++;
    // per thread: the dump names the thread, so the game thread's share reads apart from the GS thread's
    for (DWORD h = ((eip ^ tid * 40503u) * 2654435761u) >> 16;; h = (h + 1) & 0xFFFF)
        if ((g_prof[h].eip == eip && g_prof[h].tid == tid) || !g_prof[h].eip) { g_prof[h].eip = eip; g_prof[h].tid = tid; g_prof[h].n++; return; }
}
// every thread of the process (host GS/presenter threads too), with its CPU time at the last dump
struct ProfThread { DWORD id; HANDLE h; ULONGLONG cpu; };
ProfThread g_profThreads[512];
int g_profThreadN = 0;
ULONGLONG ThreadCpu(HANDLE h)
{
    FILETIME a, b, k, u;
    if (!GetThreadTimes(h, &a, &b, &k, &u)) return 0;
    return ((ULONGLONG(k.dwHighDateTime) << 32 | k.dwLowDateTime) + (ULONGLONG(u.dwHighDateTime) << 32 | u.dwLowDateTime)) / 10000;
}
void ProfThreadsRefresh()
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 te = { sizeof(te) };
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
    {
        if (te.th32OwnerProcessID != GetCurrentProcessId() || te.th32ThreadID == GetCurrentThreadId()) continue;
        int k = 0;
        while (k < g_profThreadN && g_profThreads[k].id != te.th32ThreadID) k++;
        if (k == g_profThreadN && k < 512)
        {
            HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
            if (!h) continue;
            g_profThreads[g_profThreadN++] = { te.th32ThreadID, h, ThreadCpu(h) };
        }
    }
    CloseHandle(snap);
}
void ProfDump()
{
    Log("prof: %lu samples, %lu outside the exe", g_profTotal, g_profWait);
    for (int k = 0; k < g_profThreadN; k++)
    {
        const ULONGLONG c = ThreadCpu(g_profThreads[k].h);
        if (c - g_profThreads[k].cpu >= 100)
            Log("prof: thread %lu used %llu ms CPU", g_profThreads[k].id, c - g_profThreads[k].cpu);
        g_profThreads[k].cpu = c;
    }
    bool used[1 << 16] = {};
    for (int k = 0; k < 3000; k++)
    {
        int b = -1;
        for (int h = 0; h < (1 << 16); h++)
            if (g_prof[h].eip && !used[h] && (b < 0 || g_prof[h].n > g_prof[b].n)) b = h;
        if (b < 0) break;
        used[b] = true;
        Log("prof: %6lu %s%08lX t%lu", g_prof[b].n, (g_prof[b].eip & 0x80000000u) ? "w " : "  ", g_prof[b].eip & 0x7FFFFFFFu, g_prof[b].tid);
    }
}
DWORD WINAPI X87Sampler(void*)
{
    int best[256] = {};
    const char* profEnv = getenv("GT4_PROF");
    const double profAt = profEnv ? atof(profEnv) : -1;
    ULONGLONG profNext = 0;
    for (;;)
    {
        Sleep(1);
        const bool prof = profAt >= 0 && hal::GameSeconds() >= profAt;
        if (prof && !profNext) profNext = GetTickCount64() + 10000, ProfThreadsRefresh();
        if (prof && GetTickCount64() >= profNext) { profNext += 10000; ProfDump(); ProfThreadsRefresh(); }
        if (prof)
        {
            for (int i = 0; i < g_profThreadN; i++)
            {
                if (SuspendThread(g_profThreads[i].h) == DWORD(-1)) continue;
                CONTEXT c = {};
                c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
                if (GetThreadContext(g_profThreads[i].h, &c)) ProfCount(c, g_profThreads[i].id);
                ResumeThread(g_profThreads[i].h);
            }
            continue;
        }
        for (int i = 0; i < g_x87ThreadN; i++)
        {
            if (SuspendThread(g_x87Threads[i]) == DWORD(-1))
                continue;
            CONTEXT c = {};
            c.ContextFlags = CONTEXT_FULL | CONTEXT_FLOATING_POINT | CONTEXT_EXTENDED_REGISTERS;
            if (GetThreadContext(g_x87Threads[i], &c) && prof)
                ProfCount(c);
            else if (GetThreadContext(g_x87Threads[i], &c) && profAt < 0)
            {
                const int d = X87Depth(&c);
                if (d > best[i])
                {
                    best[i] = d;
                    std::string s;
                    const DWORD* sp = reinterpret_cast<const DWORD*>(uintptr_t(c.Esp));
                    int k = 0;
                    for (int j = 0; j < 400 && k < 14 && !IsBadReadPtr(sp + j, 4); j++)
                        if (sp[j] >= 0x60001000 && sp[j] < 0x64000000)
                        {
                            char b[16];
                            snprintf(b, sizeof(b), " %08lX", sp[j]);
                            s += b;
                            k++;
                        }
                    Log("x87sample: thread %d depth %d eip %08lX stack:%s", i, d, c.Eip, s.c_str());
                }
            }
            ResumeThread(g_x87Threads[i]);
        }
    }
}
}
extern "C" void gt4_fpe_thread_init()
{
    if ((GetEnvironmentVariableA("GT4_X87_SAMPLE", nullptr, 0) || GetEnvironmentVariableA("GT4_PROF", nullptr, 0)) && g_x87ThreadN < 256)
    {
        static bool started = (CloseHandle(CreateThread(nullptr, 0, X87Sampler, nullptr, 0, nullptr)), true);
        (void)started;
        HANDLE h = nullptr;
        DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &h, 0, FALSE, DUPLICATE_SAME_ACCESS);
        g_x87Threads[g_x87ThreadN++] = h;
    }
    if (!g_fpeOn)
        return;
    static bool flusher = (CloseHandle(CreateThread(nullptr, 0, FpeFlusher, nullptr, 0, nullptr)), true);
    (void)flusher;
    _mm_setcsr(_mm_getcsr() & ~(unsigned((1u << 7) | (1u << 9)) | 0x3Fu));
    static std::atomic<int> n{ 0 };
    if (n++ < 8)
        Log("fpe: trap armed on thread %lu (MXCSR %08X)", GetCurrentThreadId(), _mm_getcsr());
    _clearfp();
    _control87(0, _EM_INVALID | _EM_ZERODIVIDE);

}
// The last C++ throw on each thread, for the abort report: an exception nothing catches reaches
// abort() from the unhandled-exception filter, whose stack no longer shows where it was thrown.
thread_local void* t_throwFrames[24];
thread_local uint16_t t_throwCount = 0;
thread_local char t_throwWhat[160];
namespace
{
void NoteThrow(const EXCEPTION_RECORD* r, const CONTEXT* c)
{
    // return addresses into the executable on the stack (frame-pointer walks stop in the CRT)
    t_throwCount = 0;
    const DWORD* sp = reinterpret_cast<const DWORD*>(uintptr_t(c->Esp));
    const DWORD top = StackBase();
    for (int i = 0; t_throwCount < 24 && i < 4096 && uintptr_t(sp + i) < top; i++)
        if (sp[i] >= 0x60001000 && sp[i] < 0x64000000)
            t_throwFrames[t_throwCount++] = reinterpret_cast<void*>(uintptr_t(sp[i]));
    t_throwWhat[0] = 0;
    if (r->NumberParameters < 3 || !r->ExceptionInformation[2])
        return;
#if defined(_M_X64)
    // x64 ThrowInfo: the same fields as offsets from the image (the record's fourth parameter)
    const uintptr_t image = r->NumberParameters > 3 ? r->ExceptionInformation[3] : 0;
#else
    const uintptr_t image = 0;
#endif
    // x86 ThrowInfo: +0x0C the CatchableTypeArray (count, then CatchableType*), each with its
    // TypeDescriptor at +4, whose decorated name starts at +8
    const uint32_t* ti = reinterpret_cast<const uint32_t*>(r->ExceptionInformation[2]);
    const uint32_t* cta = reinterpret_cast<const uint32_t*>(image + ti[3]);
    const char* first = nullptr;
    bool stdException = false;
    for (uint32_t k = 0; k < cta[0] && k < 16; k++)
    {
        const uint32_t* ct = reinterpret_cast<const uint32_t*>(image + cta[1 + k]);
        const char* name = reinterpret_cast<const char*>(image + ct[1] + 2 * sizeof(void*));
        if (!first)
            first = name;
        stdException |= strcmp(name, ".?AVexception@std@@") == 0;
    }
    const char* what = stdException ? reinterpret_cast<const std::exception*>(r->ExceptionInformation[1])->what() : "";
    snprintf(t_throwWhat, sizeof t_throwWhat, "%s %s", first ? first : "?", what);
}

LONG CALLBACK CrashHandler(EXCEPTION_POINTERS* info)
{
    const DWORD code = info->ExceptionRecord->ExceptionCode;
    if (code == 0xE06D7363) // a C++ throw (first chance: it may yet be caught)
    {
        NoteThrow(info->ExceptionRecord, info->ContextRecord);
        return EXCEPTION_CONTINUE_SEARCH;
    }
    if (g_fpeOn && FpeHandle(info))
        return EXCEPTION_CONTINUE_EXECUTION;
    if (code == kWatchArm)
    {
        CONTEXT* c = info->ContextRecord;
        c->Dr0 = g_watchAbs ? g_watchAbs : StackBase() - g_watchOffset;
        c->Dr7 = (c->Dr7 & ~0xF0003ul) | 1 | (1ul << 16) | (3ul << 18); // L0, write, 4 bytes
        c->ContextFlags |= CONTEXT_DEBUG_REGISTERS;
        if (g_watchAbs && !g_execDataAddr)
        {
            // an absolute address can be written by any thread: the watch thread copies Dr0 to the others
            g_execDataOwner = GetCurrentThreadId();
            g_execDataAddr = g_watchAbs;
            if (!g_execCount)
                CreateThread(nullptr, 0, ExecWatchThread, nullptr, 0, nullptr);
        }
        Log("watch: armed on %08lX (esp %08lX), holds %08lX", c->Dr0, c->Esp,
            g_watchAbs ? *reinterpret_cast<const DWORD*>(uintptr_t(c->Dr0)) : 0ul);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (code == EXCEPTION_SINGLE_STEP && g_execCount && (info->ContextRecord->Dr6 & 0xE))
    {
        CONTEXT* c = info->ContextRecord;
        for (int i = 0; i < g_execCount; i++)
            if (c->Dr6 & (2ul << i))
                ExecWatchHit(c, i);
        c->Dr6 = 0;
        c->EFlags |= 0x10000; // RF: resume past the breakpointed instruction
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (code == EXCEPTION_SINGLE_STEP && g_watchOffset)
    {
        // zero writes are logged at once (the crash that follows may not be reportable), each with
        // the write before it
        static int logged = 0;
        static DWORD lastEip, lastEsp, lastV;
        const CONTEXT* c = info->ContextRecord;
        const DWORD v = *reinterpret_cast<volatile DWORD*>(uintptr_t(c->Dr0));
        static const bool nanOnly = GetEnvironmentVariableA("GT4_WATCH_NAN", nullptr, 0) != 0;
        static const long long onlyVal = [] { char b[32]; return GetEnvironmentVariableA("GT4_WATCH_VAL", b, sizeof(b)) ? strtoll(b, nullptr, 16) : -1ll; }();
        static const double after = [] { char b[32]; return GetEnvironmentVariableA("GT4_WATCH_AFTER", b, sizeof(b)) ? atof(b) : 0.0; }();
        if (g_watchAbs && ((nanOnly && (v & 0x7F800000) != 0x7F800000) || (after > 0 && hal::GameSeconds() < after) || (onlyVal >= 0 && v != DWORD(onlyVal))))
        {
        }
        else if (g_watchAbs && logged < 60)
        {
            logged++;
            const DWORD* sp = reinterpret_cast<const DWORD*>(uintptr_t(c->Esp));
            std::string code;
            for (int k = 0; k < 160 && sp + k < static_cast<const DWORD*>(reinterpret_cast<NT_TIB*>(NtCurrentTeb())->StackBase); k++)
                if (sp[k] >= 0x60001000 && sp[k] < 0x64000000)
                {
                    char b[24];
                    snprintf(b, sizeof(b), " %08lX", sp[k]);
                    code += b;
                }
            Log("watch: %08lX written before eip %08lX (esi %08lX edi %08lX); stack:%s", v, c->Eip, c->Esi, c->Edi, code.c_str());
            LogFlush();
        }
        else if (v == 0 && logged++ < 300)
        {
            Log("watch: 0 written before eip %08lX (esp %08lX); previous write %08lX before eip %08lX (esp %08lX)", c->Eip, c->Esp, lastV,
                lastEip, lastEsp);
            const DWORD* sp = reinterpret_cast<const DWORD*>(uintptr_t(c->Esp));
            Log("watch:   esi %08lX edi %08lX ecx %08lX; at esp: %08lX %08lX %08lX %08lX %08lX %08lX %08lX %08lX %08lX %08lX %08lX %08lX", c->Esi,
                c->Edi, c->Ecx, sp[0], sp[1], sp[2], sp[3], sp[4], sp[5], sp[6], sp[7], sp[8], sp[9], sp[10], sp[11]);
            std::string code;
            for (int k = 0; k < 96; k++)
                if (sp[k] >= 0x60001000 && sp[k] < 0x64000000)
                {
                    char b[24];
                    snprintf(b, sizeof(b), " +%X:%08lX", k * 4, sp[k]);
                    code += b;
                }
            Log("watch:   code addresses above esp:%s", code.c_str());
            LogFlush();
        }
        lastEip = c->Eip, lastEsp = c->Esp, lastV = v;
        info->ContextRecord->Dr6 = 0;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION && code != EXCEPTION_INT_DIVIDE_BY_ZERO &&
        code != EXCEPTION_STACK_OVERFLOW && code != EXCEPTION_BREAKPOINT && code != 0xC000001D && code != EXCEPTION_PRIV_INSTRUCTION)
        return EXCEPTION_CONTINUE_SEARCH;
    if (code == EXCEPTION_INT_DIVIDE_BY_ZERO && SkipDivideByZero(info->ContextRecord))
        return EXCEPTION_CONTINUE_EXECUTION;
    // A call into the PS2 code region: a code pointer in game data (a vtable slot, a callback) to a
    // function with no native version, so relocation left it as is. Do what a generated stub does:
    // log it once and return 0 to the caller (cdecl: the caller pops the arguments).
    if (code == EXCEPTION_ACCESS_VIOLATION && info->ExceptionRecord->ExceptionInformation[1] == info->ContextRecord->Eip &&
        info->ContextRecord->Eip >= 0x00100000 && info->ContextRecord->Eip < 0x00617A14)
    {
        CONTEXT* m = info->ContextRecord;
        const DWORD ret = *reinterpret_cast<const DWORD*>(uintptr_t(m->Esp));
        static std::set<DWORD> seen;
        // a pointer that was built after load (not in the relocated data): run the native function
        if (void* native = hal::NativeFunction(m->Eip))
        {
            if (seen.insert(m->Eip).second)
            {
                Log("game: PS2 code pointer 0x%08lX called from %08lX, running its native function", m->Eip, ret);
                hal::NoteCodePointer(uint32_t(m->Eip));
            }
            m->Eip = DWORD(uintptr_t(native));
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        if (seen.insert(m->Eip).second)
            Log("game: unimplemented PS2 function 0x%08lX (through a data pointer, called from %08lX), returning 0", m->Eip, ret);
        m->Eip = ret;
        m->Esp += sizeof(void*);
        m->Eax = 0;
        m->Edx = 0;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    const CONTEXT* c = info->ContextRecord;
    Log("crash: code 0x%08lX at eip 0x%08lX%s", code, c->Eip, code == EXCEPTION_ACCESS_VIOLATION ? "" : "");
    if (code == EXCEPTION_ACCESS_VIOLATION)
        Log("crash: %s address 0x%08lX", info->ExceptionRecord->ExceptionInformation[0] ? "writing" : "reading",
            DWORD(info->ExceptionRecord->ExceptionInformation[1]));
    Log("crash: eax %08lX ebx %08lX ecx %08lX edx %08lX esi %08lX edi %08lX ebp %08lX esp %08lX", c->Eax, c->Ebx, c->Ecx, c->Edx,
        c->Esi, c->Edi, c->Ebp, c->Esp);
#if defined(_M_X64)
    // (the lines above have the low halves only: the address in full, the module it is in, and the call chain by the
    // unwind data, which drivers and system DLLs have too: a crash in a graphics driver otherwise named nothing)
    {
        const auto where = [](DWORD64 at, char* out, size_t cap) {
            HMODULE mod = nullptr;
            char path[MAX_PATH] = "";
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   reinterpret_cast<LPCSTR>(at), &mod) && GetModuleFileNameA(mod, path, MAX_PATH))
            {
                const char* name = strrchr(path, '\\') ? strrchr(path, '\\') + 1 : path;
                snprintf(out, cap, "%s+%llX", name, (unsigned long long)(at - DWORD64(uintptr_t(mod))));
            }
            else
                snprintf(out, cap, "%016llX", (unsigned long long)at);
        };
        char at[MAX_PATH + 32];
        where(c->Rip, at, sizeof(at));
        Log("crash: rip %016llX (%s), address %016llX", (unsigned long long)c->Rip, at,
            (unsigned long long)(code == EXCEPTION_ACCESS_VIOLATION ? info->ExceptionRecord->ExceptionInformation[1] : 0));
        Log("crash: rax %016llX rbx %016llX rcx %016llX rdx %016llX rsi %016llX rdi %016llX", (unsigned long long)c->Rax,
            (unsigned long long)c->Rbx, (unsigned long long)c->Rcx, (unsigned long long)c->Rdx, (unsigned long long)c->Rsi, (unsigned long long)c->Rdi);
        Log("crash: rbp %016llX rsp %016llX r8 %016llX r9 %016llX r10 %016llX r11 %016llX", (unsigned long long)c->Rbp,
            (unsigned long long)c->Rsp, (unsigned long long)c->R8, (unsigned long long)c->R9, (unsigned long long)c->R10, (unsigned long long)c->R11);
        CONTEXT u = *c;
        for (int frame = 0; frame < 24 && u.Rip; frame++)
        {
            DWORD64 base = 0;
            PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(u.Rip, &base, nullptr);
            where(u.Rip, at, sizeof(at));
            Log("crash: frame %2d %s", frame, at);
            if (!fn) // (a leaf function: its return address is at rsp)
            {
                MEMORY_BASIC_INFORMATION mbi{};
                if (!VirtualQuery(reinterpret_cast<void*>(u.Rsp), &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT)
                    break;
                u.Rip = *reinterpret_cast<const DWORD64*>(u.Rsp), u.Rsp += 8;
                continue;
            }
            void* data = nullptr;
            DWORD64 frameAt = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, u.Rip, fn, &u, &data, &frameAt, nullptr);
        }
        LogFlush();
    }
#endif
    EventsDump();
    // the dumps below read through the registers and the stack and can fault again: keep these lines
    LogFlush();
    // Game memory around each register that points into EE RAM.
    {
        const DWORD regs[] = { c->Eax, c->Ebx, c->Ecx, c->Edx, c->Esi, c->Edi, c->Ebp };
        const char* names[] = { "eax", "ebx", "ecx", "edx", "esi", "edi", "ebp" };
        for (int i = 0; i < 7; i++)
        {
            const DWORD a = regs[i] & ~3u;
            if (a < 0x00618000 || a >= 0x02000000 - 0x40)
                continue;
            const DWORD* m = reinterpret_cast<const DWORD*>(uintptr_t(a - 0x20));
            Log("crash: %s-20 %08lX %08lX %08lX %08lX %08lX %08lX %08lX %08lX", names[i], m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7]);
            Log("crash: %s+00 %08lX %08lX %08lX %08lX %08lX %08lX %08lX %08lX %08lX %08lX %08lX %08lX", names[i], m[8], m[9], m[10], m[11], m[12], m[13], m[14], m[15], m[16], m[17], m[18], m[19]);
        }
    }
    gt4_recomp_dump();
    Log("crash: thread stack base %08lX, game thread entry %08X", StackBase(),
        hal::ThreadFuncOfHost(GetCurrentThreadId()));
    // Return addresses on the stack that point into the executable: a rough backtrace.
    const DWORD* sp = reinterpret_cast<const DWORD*>(uintptr_t(c->Esp));
    {
        // the words at esp as they are (after a call through a bad pointer, the first is its
        // return address)
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(sp, &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT)
        {
            // and the 64 bytes below: the frame of a function that just returned through a
            // clobbered return address
            int z = 0; // zero words straight below esp (a memset that ran up to the return address)
            while (z < 16384 && VirtualQuery(sp - z - 1, &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT && sp[-z - 1] == 0)
                z++;
            Log("crash: %d zero words below esp; the 8 below them: %08lX %08lX %08lX %08lX %08lX %08lX %08lX %08lX", z,
                sp[-z - 8], sp[-z - 7], sp[-z - 6], sp[-z - 5], sp[-z - 4], sp[-z - 3], sp[-z - 2], sp[-z - 1]);
            {
                // game memory around the first distinct EE RAM pointers on the stack
                DWORD seen[12];
                int n = 0;
                for (int k = 0; k < 64 && n < 12; k++)
                {
                    const DWORD a = sp[k] & ~3u;
                    if (a < 0x00618000 || a >= 0x02000000 - 0x40)
                        continue;
                    bool dup = false;
                    for (int j = 0; j < n; j++)
                        dup |= seen[j] == a;
                    if (dup)
                        continue;
                    seen[n++] = a;
                    const DWORD* m = reinterpret_cast<const DWORD*>(uintptr_t(a - 0x20));
                    Log("crash: [%08lX-20] %08lX %08lX %08lX %08lX %08lX %08lX %08lX %08lX", a, m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7]);
                    Log("crash: [%08lX+00] %08lX %08lX %08lX %08lX %08lX %08lX %08lX %08lX %08lX %08lX %08lX %08lX", a, m[8], m[9], m[10], m[11], m[12], m[13], m[14], m[15], m[16], m[17], m[18], m[19]);
                }
            }
            for (int k = -16; k < 160; k += 8)
                Log("crash: esp%+04d %08lX %08lX %08lX %08lX %08lX %08lX %08lX %08lX", k * 4, sp[k], sp[k + 1], sp[k + 2], sp[k + 3],
                    sp[k + 4], sp[k + 5], sp[k + 6], sp[k + 7]);
        }
    }
    std::string trace;
    int found = 0;
    // x64: 8-byte slots, and only what follows a call instruction
    for (int i = 0; i < 4096 && found < (sizeof(void*) == 8 ? 48 : 16); i += sizeof(void*) / 4)
    {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(sp + i, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT)
            break;
        const DWORD v = sp[i];
#if defined(_M_X64)
        const BYTE* after = reinterpret_cast<const BYTE*>(uintptr_t(v));
        if (sp[i + 1] || v < 0x60001000 || v >= 0x64000000 || !VirtualQuery(after - 7, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
            !(mbi.Protect & 0xF0) || (after[-5] != 0xE8 && after[-2] != 0xFF && after[-3] != 0xFF && after[-4] != 0xFF && after[-6] != 0xFF))
            continue;
#endif
        if (v >= 0x60001000 && v < 0x64000000)
        {
            char buf[16];
            snprintf(buf, sizeof(buf), " %08lX", v);
            trace += buf;
            found++;
        }
    }
    Log("crash: stack%s", trace.c_str());
    if (code == EXCEPTION_STACK_OVERFLOW)
    {
        // what recursed: the code addresses nearest the stack base (the outermost frames) and their count
        const DWORD* base = reinterpret_cast<const DWORD*>(uintptr_t(StackBase()));
        std::vector<DWORD> all;
        for (const DWORD* p = sp; p < base; p++)
            if (*p >= 0x60001000 && *p < 0x64000000)
                all.push_back(*p);
        std::string outer;
        for (size_t i = all.size() > 64 ? all.size() - 64 : 0; i < all.size(); i++)
        {
            char buf[16];
            snprintf(buf, sizeof(buf), " %08lX", all[i]);
            outer += buf;
        }
        Log("crash: %zu code addresses on the stack; outermost%s", all.size(), outer.c_str());
    }
    LogFlush();
    ExitProcess(0xDEAD);
}

std::filesystem::path ExeDir()
{
    wchar_t buf[MAX_PATH];
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return std::filesystem::path(buf).parent_path();
}
}

// abort() (std::terminate, a failed check in the C++ library) ends in a fast fail that no
// exception handler sees: SIGABRT comes first, so the return addresses go to the log from here
void AbortHandler(int)
{
    void* frames[48];
    const USHORT n = RtlCaptureStackBackTrace(0, 48, frames, nullptr);
    char line[48 * 10 + 64];
    int len = snprintf(line, sizeof line, "crash: abort() from thread %lu:", GetCurrentThreadId());
    for (USHORT k = 0; k < n && len < int(sizeof line) - 10; k++)
        len += snprintf(line + len, sizeof line - len, " %08lX", DWORD(uintptr_t(frames[k])));
    Log("%s", line);
    if (t_throwCount)
    {
        len = snprintf(line, sizeof line, "crash: last C++ throw on this thread (%s):", t_throwWhat);
        for (USHORT k = 0; k < t_throwCount && len < int(sizeof line) - 10; k++)
            len += snprintf(line + len, sizeof line - len, " %08lX", DWORD(uintptr_t(t_throwFrames[k])));
        Log("%s", line);
    }
    EventsDump();
    LogFlush();
}

extern "C" int gt4_vuf_selftest();
int wmain(int argc, wchar_t** argv)
{
    signal(SIGABRT, AbortHandler);
    // The game's threads, the device threads and the renderer hand work to one another many times a
    // frame; on a busy machine each hand-over would wait behind other programs for a time slice (the
    // intro movie drops to two thirds speed with the processors loaded). Run ahead of normal work.
    SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);
    AddVectoredExceptionHandler(1, CrashHandler);
    if (GetEnvironmentVariableW(L"GT4_VUF_TEST", nullptr, 0))
    {
        const int bad = gt4_vuf_selftest();
        LogFlush();
        return bad;
    }
    if (!GetEnvironmentVariableW(L"GT4_GUEST_PROCESS", nullptr, 0))
    {
        const int rc = hal::RunWithGuestMemory();
        LogFlush(); // why it couldn't start, if it couldn't
        return rc;
    }
    if (!hal::GuestMemoryMapped())
    {
        Log("FATAL: the game's memory was changed while it started. Antivirus or overlay programs can cause this. Send a report from the Report tab.");
        LogFlush();
        return 3;
    }
    WatchStart();
    ExecWatchStart();
#ifdef GT4PC_VERSION
    Log("gt4pc %s", GT4PC_VERSION);
#endif
    if (const char* t = getenv("GT4_GUEST_PROCESS"); t && atoi(t) > 1)
        Log("memory: the game process took %d tries to place", atoi(t));
    Log("memory: EE RAM at 0x%08X (mirrors at 0x%08X, 0x%08X), scratchpad at 0x%08X", hal::kRamFirst, hal::kUncachedMirror + hal::kRamFirst,
        hal::kUncachedAccelMirror + hal::kRamFirst, hal::kScratchpad);
    // GT4_INI=path: another gt4.ini (test runs: the in-race camera page saves into the one read)
    if (const char* ini = getenv("GT4_INI"); ini && *ini)
        LoadSettings(std::filesystem::path(ini));
    else
        LoadSettings(ExeDir() / "gt4.ini");
    {
        const char* e = getenv("GT4_PACK_DIR"); // test runs: another folder of texture packs
        hal::PackStart(e && *e ? std::filesystem::path(e) : ExeDir() / "textures");
    }
    {
        const char* e = getenv("GT4_CAMERAS"); // test runs: another cameras file
        ChaseCamerasFile(e && *e ? std::filesystem::path(e) : ExeDir() / "cameras.ini");
    }
#ifndef GT4_SPECII // the folder beside the exe holds GT4's files, not Spec II's
    {
        const char* e = getenv("GT4_MODS_DIR"); // test runs: another folder of mods
        hal::DiscModsFolder(e && *e ? std::filesystem::path(e) : ExeDir() / "mods");
    }
#endif
    {
        const char* e = getenv("GT4_MUSIC_DIR"); // test runs: another folder of extra menu songs
        hal::MusicPackStart(e && *e ? std::filesystem::path(e) : ExeDir() / "music");
    }
#ifndef GT4_SPECII // its Jukebox doesn't ask here yet
    {
        const char* e = getenv("GT4_MP3_DIR"); // test runs: another folder of your own songs
        hal::Mp3Start(e && *e ? std::filesystem::path(e) : ExeDir() / "mp3");
    }
#endif
    if (const char* e = getenv("GT4_RENDER_SCALE")) // test runs: a scale without editing gt4.ini
        GetSettings().renderScale = atof(e) <= 0.0 ? 0.0f : std::clamp(float(atof(e)), 0.25f, 8.0f), Log("settings: render scale %.2f (GT4_RENDER_SCALE)", GetSettings().renderScale);
    if (const char* e = getenv("GT4_CLARITY")) // test runs: clarity and deflicker on or off (1/0)
        GetSettings().clarity = atoi(e) != 0, Log("settings: clarity %d (GT4_CLARITY)", int(GetSettings().clarity));
    if (const char* e = getenv("GT4_SOUND_FILTER")) // test runs: ps2 or clear
        GetSettings().clearSound = !strcmp(e, "clear"), Log("settings: sound filter %s (GT4_SOUND_FILTER)", GetSettings().clearSound ? "clear" : "ps2");
    if (const char* e = getenv("GT4_DEFLICKER"))
        GetSettings().deflicker = atoi(e) != 0, Log("settings: deflicker %d (GT4_DEFLICKER)", int(GetSettings().deflicker));
    host::AutomationStart();
    for (int i = 1; i < argc; i++)
    {
        if (wcscmp(argv[i], L"--boot") == 0)
        {
#if GT4_HAVE_GAME
            std::filesystem::path disc = i + 1 < argc && argv[i + 1][0] != L'-' ? std::filesystem::path(argv[i + 1]) : GetSettings().disc;
            if (disc.empty() || !hal::LoadGame(disc) || !hal::StartGame())
                return 1;
            const bool headless = getenv("GT4_HEADLESS") != nullptr;
            if (!headless)
                PresenterInit(), XrStart(); // (VR: its headset thread, src/host/xr.h)
            AudioStart();
            // GT4_RUN_SECONDS: stop after that long and describe the kernel state (headless runs)
            const char* runFor = getenv("GT4_RUN_SECONDS");
            const double stopAt = runFor ? atof(runFor) : 1e300; // game seconds, as GT4_INPUT
            ULONGLONG nextReport = GetTickCount64() + 5000;
            for (uint64_t frame = 0; hal::GameRunning(); frame++)
            {
                if (GetTickCount64() >= nextReport)
                {
                    nextReport += 5000;
                    uint64_t prims = 0, uploads = 0;
                    hal::GsStats(&prims, &uploads);
                    Log("boot: %llu vsyncs, %u stub calls, %llu DMA transfers, %llu GS primitives, %llu GS uploads",
                        (unsigned long long)hal::VsyncCount(), hal::StubCalls(), (unsigned long long)hal::DmacTransfers(),
                        (unsigned long long)prims, (unsigned long long)uploads);
                    // Hang watchdog: the VBLANK keeps counting but the game has drawn next to nothing for
                    // two reports running (a menu or a race draws hundreds of thousands of primitives in
                    // 5 s; a stuck load about 2000). The game threads and their stacks go to the log once
                    // per stall, so a player's report says where it stopped. On its own thread: describing
                    // takes the kernel's lock, which a stuck thread may hold.
                    static uint64_t lastPrims = 0;
                    static int quiet = 0;
                    quiet = prims - lastPrims < 20000 && hal::GameSeconds() > 30 ? quiet + 1 : 0; // (past the boot's logos)
                    lastPrims = prims;
                    if (quiet == 2)
                    {
                        Log("boot: the game has drawn almost nothing for 10 s (stuck?): its threads follow");
#if defined(_M_X64)
                        hal::LogLowMemory("now");
#endif
                        EventsDump();
                        std::thread([] { gt4_heap_summary(); hal::KernelDescribe(); LogFlush(); }).detach();
                    }
                    gt4_heap_dump("5 s report");
                }
                // GT4_CRASH_TEST=segv|abort|fatal (test runs): stop that way at GT4_CRASH_AT game seconds
                static const char* const crashTest = getenv("GT4_CRASH_TEST");
                if (crashTest && hal::GameSeconds() >= (getenv("GT4_CRASH_AT") ? atof(getenv("GT4_CRASH_AT")) : 30))
                {
                    if (!strcmp(crashTest, "abort"))
                        abort();
                    if (!strcmp(crashTest, "fatal"))
                        Fatal("GT4_CRASH_TEST");
                    *reinterpret_cast<volatile int*>(uintptr_t(0x10)) = 1;
                }
                if (hal::GameSeconds() >= stopAt)
                {
                    gt4_heap_summary();
                    hal::KernelDescribe();
                    EventsDump();
                    Log("boot: stopping after GT4_RUN_SECONDS");
                    AudioStop(); // closes GT4_AUDIO_WAV
#if GT4_PGO_GEN
                    PgoAutoSweep(L"gt4pc"); // (an instrumented build: its counts, before TerminateProcess skips the exit that writes them)
#endif
                    hal::PadStop();
                    LogFlush();
                    TerminateProcess(GetCurrentProcess(), 0);
                }
                if (headless)
                    Sleep(16);
                else if (!PresenterPump())
                    break;
                else
                {
                    // one present per game frame: wait for the next VBLANK's frame (the game's
                    // 59.94 Hz clock and the display's are not in step) rather than show a stale one
                    hal::GsWaitFrame(25);
                    GsRendererFrame();
                }
            }
            hal::PadStop();
            AudioStop();
            Log("boot: game thread ended, %u stub calls", hal::StubCalls());
            LogFlush();
            // not a return: the game's threads (EE, VU1, GS) are still running, and the static
            // destructors a return runs pulled tables out from under them (closing the window
            // crashed in GsCloseFrame's g_batchSeen)
            TerminateProcess(GetCurrentProcess(), 0);
            return 0;
#else
            Log("this build has no game code (run tools/port_link.py, then rebuild)");
            return 1;
#endif
        }
        // the launcher's Wheel page: the wheels DirectInput lists, and with a time the axis moved most in it
        // Not a return: the watchdog threads (WatchStart) and DirectInput's are still running, and a return's
        // exit (static destructors, DLL detach) hung with one of them spinning a core. A stuck probe kept the
        // launcher thinking the game was running, which disabled its update button.
        if (wcscmp(argv[i], L"--wheel-probe") == 0)
        {
            const int rc = WheelProbe(i + 1 < argc ? argv[i + 1] : L"wheels.json", i + 2 < argc ? _wtof(argv[i + 2]) : 0.0);
            LogFlush();
            TerminateProcess(GetCurrentProcess(), UINT(rc));
            return rc;
        }
        // the launcher's Wheel tab: every device's inputs as JSON lines on stdout until the launcher closes it
        if (wcscmp(argv[i], L"--wheel-watch") == 0)
        {
            const int rc = WheelWatch();
            LogFlush();
            TerminateProcess(GetCurrentProcess(), UINT(rc));
            return rc;
        }
#ifndef GT4_SPECII
        // The disc's files, for mods (docs/MODS.md; the launcher asks for the list to know where a mod's files go):
        // --list-files <image> <out.txt> writes every path in GT4.VOL, --get-files <image> <path> <folder> copies a
        // file or a folder of them out, unpacked.
        const bool list = wcscmp(argv[i], L"--list-files") == 0;
        if (list || wcscmp(argv[i], L"--get-files") == 0)
        {
            if (i + (list ? 2 : 3) >= argc)
            {
                Log("usage: gt4pc --list-files <disc image> <out.txt>  or  gt4pc --get-files <disc image> <path in GT4.VOL> <folder>");
                return 1;
            }
            hal::DiscModsFolder({});
            hal::CdvdInit(argv[i + 1]);
            int rc = 1;
            if (list)
            {
                std::string text;
                for (const std::string& path : hal::DiscVolumeList())
                    text += path + "\n";
                const HANDLE h = text.empty() ? INVALID_HANDLE_VALUE : CreateFileW(argv[i + 2], GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
                DWORD put = 0;
                if (h != INVALID_HANDLE_VALUE)
                {
                    rc = WriteFile(h, text.data(), DWORD(text.size()), &put, nullptr) && put == text.size() ? 0 : 1;
                    CloseHandle(h);
                }
                Log(rc ? "disc: no GT4.VOL files listed" : "disc: files listed");
            }
            else
            {
                const int made = hal::DiscVolumeCopyOut(std::filesystem::path(argv[i + 2]).string(), argv[i + 3]);
                Log(made > 0 ? "disc: %d file(s) copied out" : "disc: nothing copied out (%d)", made);
                rc = made > 0 ? 0 : 1;
            }
            LogFlush();
            TerminateProcess(GetCurrentProcess(), UINT(rc)); // (as the wheel questions above)
            return rc;
        }
#endif
#ifndef GT4_SPECII
        // --mod-files <image> <folder>: what the mods folder's new cars, makers and rims come to, as files of GT4.VOL;
        // the log says what was left out and why. Nothing is shown and the game doesn't run.
        if (wcscmp(argv[i], L"--mod-files") == 0)
        {
            if (i + 2 >= argc)
            {
                Log("usage: gt4pc --mod-files <disc image> <folder to write to>");
                return 1;
            }
            const bool open = hal::LoadGame(argv[i + 1]);
            const size_t made = open ? hal::DiscModsCopyOut(argv[i + 2]).size() : 0;
            Log("mods: %zu file(s) written", made);
            LogFlush();
            TerminateProcess(GetCurrentProcess(), open ? 0u : 1u); // (as the questions above)
            return open ? 0 : 1;
        }
#endif
        if (wcscmp(argv[i], L"--check-disc") == 0)
        {
            std::filesystem::path disc = i + 1 < argc ? std::filesystem::path(argv[i + 1]) : GetSettings().disc;
            if (disc.empty())
            {
                Log("usage: gt4pc --check-disc <disc image>  (or set disc = ... in gt4.ini)");
                return 1;
            }
            return CheckDisc(disc);
        }
    }

    PresenterInit();
    for (uint64_t frame = 0; PresenterPump(); frame++)
        PresenterDrawTestFrame(frame);
    PresenterShutdown();
    return 0;
}
