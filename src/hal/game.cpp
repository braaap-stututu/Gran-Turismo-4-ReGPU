// Booting the native game code (gt4game.lib, from tools/port_link.py).
//
// 1. CORE.GT4's data section is placed at its PS2 address (guest RAM, hal/memory.h).
// 2. Code pointers in that data (vtables, callback and constructor tables) still hold PS2 code
//    addresses; each aligned word that equals a known PS2 function start is replaced by the native
//    function's address (gt4_functable). Native code lives at 0x60000000+, far from the PS2 range,
//    so a relocated word can never be mistaken for an unrelocated one.
// 3. The PS2 entry (0x00100008, hand-written start-up) is replaced by its call sequence
//    (gt4-decomp knowledge/architecture.md, section 1), run on a thread with a 16 MB stack.
extern "C" void gt4_fpe_thread_init();
extern "C" void gt4_watch_enter(const char* name); // main.cpp: GT4_WATCH=abs:<addr>@@start arms on the game thread at start-up
#include "hal/packed_args.h"
#include "hal/iop.h"
#include "hal/game.h"
#include "hal/ipu.h"
#include "host/settings.h"

#include <windows.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <atomic>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>

#include "disc/core_gt4.h"
#include "disc/iso9660.h"
#include "hal/kernel.h"
#include "hal/memory.h"
#include "host/log.h"

#include <tlhelp32.h>

struct FuncEntry
{
    unsigned ps2;
#if GT4_X64
    unsigned native; // the game side's pointers are 4 bytes
#else
    void (*native)(void);
#endif
};
extern "C" const FuncEntry gt4_functable[];
extern "C" const unsigned gt4_functable_count;

namespace
{
std::mutex g_stubMutex;
std::set<std::string> g_stubsSeen;
std::atomic<unsigned> g_stubCalls{ 0 };
}

// Called by every generated stub (a PS2 function with no native source yet).
static std::map<uint32_t, uint64_t> g_stubCounts;
// printf-style log line from game code (a debugging aid for overrides)
extern "C" void GT4_GAME_ABI gt4_dbg(const char* fmt, GT4_VARARGS)
{
    char buf[2048];
#if GT4_X64
    FormatPacked(buf, sizeof buf, fmt, args);
#else
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
#endif
    Log("dbg: %s", buf);
}

// The frames a menu page change darkens the old page before the new one zooms in: the page load
// (mRootWindow__virtual_89) waits until they have gone by, as long as the PS2's disc load lasts, and the
// page fades to about a seventh of its brightness as in PCSX2 (mCrossTransition__end). GT4_CROSS_DIM_FRAMES=n
// changes it, 0 is the port's own load time.
extern "C" int GT4_GAME_ABI gt4port_cross_min_out_frames()
{
    static const int frames = getenv("GT4_CROSS_DIM_FRAMES") ? atoi(getenv("GT4_CROSS_DIM_FRAMES")) : 40;
    return frames;
}

// GT4_DIRECT_RACE=course[,car[,race[,camera]]][;course...] (the test hook in the override of
// func_0010B290: Arcade races straight from boot, one after another; a lone "1" is the default
// race). Field `field` of race `entry` into out (n bytes; an empty field gets the default); 0 when
// the variable is not set or the list is done. Defaults: the --race route's race (nurburgring,
// ka_01, sample_entry_6), camera 2 (the chase view). When the list is done and
// GT4_DIRECT_EXIT=1, the process ends (the GT4_VIDEO files are complete then).
extern "C" int GT4_GAME_ABI gt4_direct_race(int entry, int field, char* out, int n)
{
    const char* e = getenv("GT4_DIRECT_RACE");
    if (!e || !*e || n <= 0)
        return 0;
    std::string list(e), one;
    size_t at = 0;
    for (int k = 0; k <= entry; k++)
    {
        if (at > list.size())
        {
            if (field == 0 && getenv("GT4_DIRECT_EXIT"))
            {
                Log("direct race: list done after %d races, exiting", entry);
                ExitProcess(0);
            }
            return 0;
        }
        const size_t end = std::min(list.find(';', at), list.size());
        one = list.substr(at, end - at);
        at = end + 1;
    }
    static const char* const defaults[4] = { "nurburgring", "ka_01", "sample_entry_6", "2" };
    std::string v;
    size_t f = 0;
    for (int k = 0; k <= field; k++)
    {
        if (f > one.size())
        {
            v.clear();
            break;
        }
        const size_t end = std::min(one.find(',', f), one.size());
        v = one.substr(f, end - f);
        f = end + 1;
    }
    if (v.empty() || (field == 0 && v == "1"))
        v = field < 4 ? defaults[field] : "";
    snprintf(out, size_t(n), "%s", v.c_str());
    return 1;
}

// Nonzero when address lies in the calling thread's own stack (game code has no Windows headers).
extern "C" int GT4_GAME_ABI gt4_on_thread_stack(unsigned address)
{
    const NT_TIB* tib = reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
    return address >= uintptr_t(tib->StackLimit) && address < uintptr_t(tib->StackBase);
}

extern "C" void GT4_GAME_ABI gt4_unimplemented(unsigned address, const char* name)
{
    g_stubCalls++;
    bool first;
    {
        std::lock_guard lock(g_stubMutex);
        first = g_stubsSeen.insert(name).second;
        const uint64_t n = ++g_stubCounts[address];
        if (n == 100 || n == 1000 || n == 100000)
            Log("game: unimplemented PS2 function %s (0x%08X) called %llu times", name, address, (unsigned long long)n);
    }
    if (first)
        Log("game: unimplemented PS2 function %s (0x%08X), returning 0", name, address);
    if (getenv("GT4_STUB_FATAL"))
        Fatal("game: stopping at the first unimplemented function (GT4_STUB_FATAL)");
}

// GT4_RECOMP_TRACE=1: functions tools/gen_recomp.py recompiled log their first call, and the last
// 64 calls are kept for the crash report (gt4_recomp_dump), to find a native that misbehaves.
extern "C" int gt4_recomp_tracing = getenv("GT4_RECOMP_TRACE") != nullptr;
static const char* g_recompRing[64];
static std::atomic<unsigned> g_recompNext{ 0 };
extern "C" void gt4_watch_enter(const char* name); // main.cpp: GT4_WATCH
extern "C" void GT4_GAME_ABI gt4_recomp_enter(const char* name)
{
    gt4_watch_enter(name);
    g_recompRing[g_recompNext++ & 63] = name;
    static std::mutex m;
    static std::set<const char*> seen;
    std::lock_guard lock(m);
    if (seen.insert(name).second)
        Log("recomp: first call %s", name);
}
extern "C" void gt4_recomp_dump()
{
    if (!gt4_recomp_tracing)
        return;
    const unsigned n = g_recompNext;
    for (unsigned i = n > 64 ? n - 64 : 0; i < n; i++)
        Log("recomp: call %u %s", i, g_recompRing[i & 63]);
}

// A call through a pointer from recompiled code that has float arguments loaded (a virtual call:
// `mov.s $f12, ...; jalr`). On the EE the floats travel in f12.. whatever the target's parameter
// order; natively they sit in declaration order among the integers, which only the target's
// signature gives. tools/gen_recomp.py writes the signatures it knows (gt4_fsig_table, sorted by
// PS2 address, "<return><parameters>" in i / f); the target's is looked up here by its native
// address and the arguments are laid out to match. cdecl: extra arguments are harmless.
struct FsigEntry
{
    unsigned ps2;
#if GT4_X64
    unsigned sig;
#else
    const char* sig;
#endif
};
extern "C" const FsigEntry gt4_fsig_table[];
extern "C" const unsigned gt4_fsig_count;

// Called by recompiled code right after a call through a pointer that it typed as returning int.
// A call starts with the x87 stack empty (cdecl) and an int return leaves it empty, so anything
// there now is the result of a target that returns float: the EE had it in $f0, which the caller
// does not read. Left alone it leaks a slot per call (RaceCarModel::virtual_33 lost one per car per
// frame) until every float load is NaN. This file does its float math in SSE, so the x87 stack holds
// only what the target left.
extern "C" void GT4_GAME_ABI gt4_x87_drop()
{
#if !GT4_X64
    unsigned short sw;
    __asm fxam
    __asm fnstsw sw
    if ((sw & 0x4500) != 0x4100) // C3 C0 = empty
        __asm emms
#endif
}
extern "C" int GT4_GAME_ABI gt4_fcall(unsigned target, const int* ia, const int* fa, int nf, int* f0)
{
    static std::once_flag once;
    static std::vector<std::pair<uintptr_t, unsigned>> byNative;
    std::call_once(once, [] {
        byNative.reserve(gt4_functable_count);
        for (unsigned i = 0; i < gt4_functable_count; i++)
            byNative.emplace_back(uintptr_t(gt4_functable[i].native), gt4_functable[i].ps2);
        std::sort(byNative.begin(), byNative.end());
    });
    unsigned ps2 = target;
    if (target < 0x00100000 || target >= 0x00617A14)
    {
        auto it = std::lower_bound(byNative.begin(), byNative.end(), std::make_pair(uintptr_t(target), 0u));
        ps2 = it != byNative.end() && it->first == target ? it->second : 0;
    }
    const FsigEntry* end = gt4_fsig_table + gt4_fsig_count;
    const FsigEntry* e = std::lower_bound(gt4_fsig_table, end, ps2, [](const FsigEntry& x, unsigned a) { return x.ps2 < a; });
    const char* sig = e != end && e->ps2 == ps2 && ps2 ? reinterpret_cast<const char*>(uintptr_t(e->sig)) : nullptr;
    // GT4_TRACE_FCALL=<hex PS2 address>: log the arguments of calls through a pointer to that function
    // (first 8 calls), to see what a float argument holds (task NAN); off by default
    static const unsigned traceFcall = getenv("GT4_TRACE_FCALL") ? unsigned(strtoul(getenv("GT4_TRACE_FCALL"), nullptr, 16)) : 0;
    if (traceFcall && ps2 == traceFcall)
    {
        static int logged = 0;
        if (logged++ < 8)
        {
            float f0, f1;
            memcpy(&f0, &fa[0], 4);
            memcpy(&f1, &fa[1], 4);
            Log("fcall: 0x%08X sig %s ints %08X %08X %08X %08X floats %08X (%g) %08X (%g) nf %X", ps2, sig ? sig : "?", ia[0], ia[1], ia[2], ia[3],
                fa[0], f0, fa[1], f1, nf);
            // the object this+0 and its table entries +0x48 / +0x50 (short delta, short index, code pointer)
            const unsigned obj = *reinterpret_cast<const unsigned*>(uintptr_t(ia[0]));
            if (obj >= 0x00100000 && obj < 0x02000000)
            {
                const unsigned tab = *reinterpret_cast<const unsigned*>(uintptr_t(obj));
                if (tab >= 0x00100000 && tab < 0x02000000)
                {
                    const unsigned* e48 = reinterpret_cast<const unsigned*>(uintptr_t(tab + 0x48));
                    const unsigned* e50 = reinterpret_cast<const unsigned*>(uintptr_t(tab + 0x50));
                    Log("fcall:   object %08X table %08X  +48: %08X %08X  +50: %08X %08X", obj, tab, e48[0], e48[1], e50[0], e50[1]);
                    // call the slot +0x50 getter (func_003D72A0: x, y, z of wheel i) and show its inputs
                    typedef void(GT4_GAME_ABI* VecFn)(float*, const void*, int, float);
                    for (int i = 0; i < 4; i++)
                    {
                        float v[3] = {};
                        float t;
                        memcpy(&t, &fa[0], 4);
                        reinterpret_cast<VecFn>(uintptr_t(e50[1]))(v, reinterpret_cast<const void*>(uintptr_t(obj)), i, t);
                        unsigned h[3];
                        memcpy(h, v, 12);
                        const unsigned self = *reinterpret_cast<const unsigned*>(uintptr_t(obj + 4));
                        const int n = *reinterpret_cast<const signed char*>(uintptr_t(obj + i + 12));
                        Log("fcall:   wheel %d -> %08X %08X %08X; self %08X n %d  self+0x554 %08X  self+0x16C+236n %08X  self+0x900+4n %08X", i, h[0], h[1],
                            h[2], self, n, *reinterpret_cast<const unsigned*>(uintptr_t(self + 0x554)),
                            *reinterpret_cast<const unsigned*>(uintptr_t(self + 0x16C + 236 * n)),
                            *reinterpret_cast<const unsigned*>(uintptr_t(self + 0x900 + 4 * n)));
                    }
                }
                else
                    Log("fcall:   object %08X table %08X (not a pointer)", obj, tab);
            }
            else
                Log("fcall:   this+0 = %08X (not an object pointer)", obj);
        }
    }
#if GT4_X64
    // System V counts integers and floats on their own, as the EE does: every target finds its arguments in
    // place whatever order it declares them in.
    typedef int(GT4_GAME_ABI* IntFn64)(int, int, int, int, int, int, int, int, int, int, int, int, float, float, float, float, float, float, float, float);
    typedef float(GT4_GAME_ABI* FloatFn64)(int, int, int, int, int, int, int, int, int, int, int, int, float, float, float, float, float, float, float, float);
    float xf[8];
    memcpy(xf, fa, sizeof xf);
    if ((sig && sig[0] == 'f') || (nf & 0x100))
    {
        const float r = reinterpret_cast<FloatFn64>(uintptr_t(target))(ia[0], ia[1], ia[2], ia[3], ia[4], ia[5], ia[6], ia[7], 0, 0, 0, 0, xf[0],
                                                                        xf[1], xf[2], xf[3], xf[4], xf[5], xf[6], xf[7]);
        memcpy(f0, &r, 4);
        return 0;
    }
    return reinterpret_cast<IntFn64>(uintptr_t(target))(ia[0], ia[1], ia[2], ia[3], ia[4], ia[5], ia[6], ia[7], 0, 0, 0, 0, xf[0], xf[1], xf[2],
                                                         xf[3], xf[4], xf[5], xf[6], xf[7]);
#else
    int argv[12] = {};
    int n = 0, ni = 0, nfl = 0;
    if (!sig && !(nf & 0xFF))
        ; // no floats loaded: nothing to place
    else if (sig)
        for (const char* c = sig + 1; *c && n < 12; c++)
            argv[n++] = *c == 'f' ? (nfl < 8 ? fa[nfl++] : 0) : (ni < 8 ? ia[ni++] : 0);
    else
    {
        static std::mutex m;
        static std::set<unsigned> seen;
        std::lock_guard lock(m);
        if (seen.insert(target).second)
            Log("game: call through a pointer with %d float argument(s) to 0x%08X (PS2 0x%08X): no float signature known, integers only", nf & 0xFF,
                target, ps2);
    }
    while (n < 12 && ni < 8)
        argv[n++] = ia[ni++];
    typedef int (*IntFn)(int, int, int, int, int, int, int, int, int, int, int, int);
    typedef float (*FloatFn)(int, int, int, int, int, int, int, int, int, int, int, int);
    // nf bit 8: the caller reads f0 after the call, so the target returns a float
    if ((sig && sig[0] == 'f') || (nf & 0x100))
    {
        const float r = reinterpret_cast<FloatFn>(uintptr_t(target))(argv[0], argv[1], argv[2], argv[3], argv[4], argv[5], argv[6], argv[7],
                                                                      argv[8], argv[9], argv[10], argv[11]);
        memcpy(f0, &r, 4);
        return 0;
    }
    const int r = reinterpret_cast<IntFn>(uintptr_t(target))(argv[0], argv[1], argv[2], argv[3], argv[4], argv[5], argv[6], argv[7], argv[8],
                                                             argv[9], argv[10], argv[11]);
    gt4_x87_drop();
    return r;
#endif
}

namespace hal
{
void* NativeFunction(uint32_t ps2Address)
{
    const FuncEntry* begin = gt4_functable;
    const FuncEntry* end = gt4_functable + gt4_functable_count;
    const FuncEntry* it = std::lower_bound(begin, end, ps2Address, [](const FuncEntry& e, uint32_t a) { return e.ps2 < a; });
    return it != end && it->ps2 == ps2Address ? reinterpret_cast<void*>(uintptr_t(it->native)) : nullptr;
}

uint32_t RelocateCodePointers(uint32_t first, uint32_t last)
{
    uint32_t count = 0;
    for (uint32_t a = first; a + 4 <= last; a += 4)
    {
        uint32_t* word = reinterpret_cast<uint32_t*>(Ptr(a));
        const uint32_t v = *word;
        if (v < 0x00100000 || v >= 0x00617A14 || (v & 3))
            continue;
        if (void* native = NativeFunction(v))
        {
            *word = uint32_t(uintptr_t(native));
            count++;
        }
    }
    return count;
}

bool LoadGame(const std::filesystem::path& disc)
{
    IsoImage iso;
    if (!iso.Open(disc))
        return false;
    auto core = iso.Find("CORE.GT4");
    if (!core)
    {
        Log("game: no CORE.GT4 on %s", disc.string().c_str());
        return false;
    }
    CoreImage image;
    std::string error;
    if (!UnpackCore(iso.ReadFile(*core), image, error))
    {
        Log("game: CORE.GT4: %s", error.c_str());
        return false;
    }
    uint32_t dataFirst = ~0u, dataLast = 0;
    for (const CoreSection& s : image.sections)
    {
        // Code below EE RAM is replaced by the native build. A section that runs into EE RAM
        // (the code section's tail: the .ctors/.dtors lists and constant pools) is placed from
        // there on.
        const uint32_t end = uint32_t(s.address + s.bytes.size());
        if (end <= kRamFirst)
            continue;
        const uint32_t from = std::max(s.address, kRamFirst);
        memcpy(Ptr(from), s.bytes.data() + (from - s.address), end - from);
        dataFirst = std::min(dataFirst, from);
        dataLast = std::max(dataLast, end);
    }
    const uint32_t relocated = RelocateCodePointers(dataFirst, dataLast);
    Log("game: data 0x%08X-0x%08X placed, %u code pointers relocated (%u native functions)", dataFirst, dataLast, relocated,
        gt4_functable_count);
    // The EE FPU has no NaN or infinity: a word with exponent 255 is an ordinary value, and
    // 0x7FFFFFFF is the largest float. The game loads these words with lwc1 as "bigger than
    // anything" seeds for minimum searches; on x86 they are NaN and every compare fails. Give
    // each the largest IEEE float of the same sign. List: tools/scan_fpu_nonfinite_consts.py
    // (0x006AF790 is left alone: it feeds VU0, whose model clamps).
    static const uint32_t kEeHugeFloats[] = {
    0x0069F3B8u, // 7FFFFFFF, lwc1 at 0x0033D1EC
    0x0069F3BCu, // FFFFFFFF, lwc1 at 0x0033D238 0x0033D2BC
    0x006A0110u, // 7FFFFFFF, returned by RaceBGMBase::nextTiming
    0x006A39F4u, // 7FFFFFFF, lwc1 at 0x003E6048: RunwayData::checkHit nearest-hit seed (cars had no course position)
    0x006AFC04u, // 7FFFFFFF, returned by func_004A78C8
    0x006CC938u, // 7FFFFFFF, returned on overflow by func_0057D488
    0x006CC93Cu, // FFFFFFFF, returned by func_0057D5A8
    0x006A0344u, // 7FFFFFFF, lwc1 at 0x00395CFC
    0x006A0348u, // 7FFFFFFF, lwc1 at 0x00395F30
    0x006A05D0u, // 7FFFFFFF, lwc1 at 0x0039CC5C
    0x006A14C0u, // 7FFFFFFF, lwc1 at 0x003A5CE4
    0x006A14C4u, // 7FFFFFFF, lwc1 at 0x003A5D14
    0x006A14DCu, // 7FFFFFFF, lwc1 at 0x003A5D70
    0x006A1628u, // 7FFFFFFF, lwc1 at 0x003A9868
    0x006A162Cu, // 7FFFFFFF, lwc1 at 0x003A98B8
    0x006A1630u, // 7FFFFFFF, lwc1 at 0x003A9948
    0x006A2364u, // 7FFFFFFF, lwc1 at 0x003B0244
    0x006A28A0u, // 7FFFFFFF, lwc1 at 0x003BE258
    0x006A2918u, // 7FFFFFFF, lwc1 at 0x003BE678
    0x006A29D4u, // 7FFFFFFF, lwc1 at 0x003C0FA0
    0x006A3620u, // 7FFFFFFF, lwc1 at 0x003DD7E0
    0x006A396Cu, // 7FFFFFFF, lwc1 at 0x003E4784
    0x006A39F8u, // 7FFFFFFF, lwc1 at 0x003E690C
    0x006AB060u, // FFFFFFFF, lwc1 at 0x0045762C
    0x006AB064u, // 7FFFFFFF, lwc1 at 0x00458184
    };
    int hugeFixed = 0;
    for (uint32_t a : kEeHugeFloats)
    {
        uint32_t w;
        memcpy(&w, Ptr(a), 4);
        if (((w >> 23) & 0xFF) != 0xFF)
            continue;
        w = (w & 0x80000000u) | 0x7F7FFFFFu;
        memcpy(Ptr(a), &w, 4);
        hugeFixed++;
    }
    Log("game: %d EE huge-float constants made finite for the host FPU", hugeFixed);
    CdvdInit(disc.c_str());
    PadInit();
    PdiInit();
    McInit();
    SoundInit();
    BgmInit();
    IpuInit();
    return true;
}

namespace
{
using VoidFn = void(GT4_GAME_ABI*)(void);

void Call(uint32_t ps2, const char* what)
{
    auto fn = reinterpret_cast<VoidFn>(NativeFunction(ps2));
    if (!fn)
        Fatal("game: start-up function 0x%08X (%s) has no native code", ps2, what);
    Log("game: -> %s (0x%08X)", what, ps2);
    fn();
    Log("game: <- %s", what);
}

// GT4_RCX=lo-hi[,lo-hi...] (indices into gt4_rcx_table): the decomp copies there jump to the
// recompiled shadow copies (tools/gen_recomp.py GT4GEN_SHADOW): bisects decomp-vs-MIPS differences.
extern "C" unsigned gt4_rcx_table[]; // pointers of the game side: 4 bytes
extern "C" int gt4_rcx_count;
void ApplyRcx()
{
    const char* e = getenv("GT4_RCX");
    if (!e || !gt4_rcx_count)
        return;
    int n = 0;
    while (*e)
    {
        char* end;
        long lo = strtol(e, &end, 10), hi = lo;
        if (end == e)
            break;
        if (*end == '-')
            hi = strtol(end + 1, &end, 10);
        for (long k = lo; k <= hi && k < gt4_rcx_count; k++)
        {
            unsigned char* at = reinterpret_cast<unsigned char*>(uintptr_t(gt4_rcx_table[2 * k + 1]));
            const auto to = uintptr_t(gt4_rcx_table[2 * k]);
            DWORD old;
            VirtualProtect(at, 5, PAGE_EXECUTE_READWRITE, &old);
            at[0] = 0xE9;
            const int32_t rel = int32_t(to - (reinterpret_cast<uintptr_t>(at) + 5));
            memcpy(at + 1, &rel, 4);
            VirtualProtect(at, 5, old, &old);
            n++;
        }
        if (*end != ',')
            break;
        e = end + 1;
    }
    FlushInstructionCache(GetCurrentProcess(), nullptr, 0);
    Log("rcx: %d of %d decomp functions jump to their recompiled copies", n, gt4_rcx_count);
}

DWORD WINAPI GameThread(void*)
{
    hal::BusyThread();
    ApplyRcx();
    gt4_fpe_thread_init();
    gt4_watch_enter("@start");
    KernelInit();
    // The PS2 entry at 0x00100008, as a call sequence.
    Call(0x005B7560, "SDK initialiser");
    Call(0x005ADF20, "C runtime initialiser");
    Call(0x0048EF90, "library initialiser");
    Call(0x00107F08, "main");
    Call(0x005A3140, "exit");
    Log("game: main returned");
    return 0;
}

HANDLE g_thread = nullptr;
}

bool StartGame()
{
    g_thread = CreateThread(nullptr, 16u << 20, GameThread, nullptr, GT4_GAME_STACK, nullptr);
    return g_thread != nullptr;
}

bool GameRunning() { return g_thread && WaitForSingleObject(g_thread, 0) == WAIT_TIMEOUT; }
unsigned StubCalls() { return g_stubCalls; }
}

extern "C" void GT4_GAME_ABI gt4_log_missing(unsigned ps2, const char* what)
{
    Log("game: %s at 0x%08X has no native code, skipped", what, ps2);
}

// The game's TTY (printf through DECI2 on the PS2): collected into lines for the log.
extern "C" void GT4_GAME_ABI gt4_tty(const char* s, int len)
{
    static std::mutex m;
    static std::string line;
    std::lock_guard lock(m);
    for (int i = 0; i < len; i++)
    {
        if (s[i] == '\n')
        {
            Log("tty: %s", line.c_str());
            line.clear();
        }
        else if (s[i] != '\r')
            line += s[i];
    }
}

// Debug: a labelled 64-bit value in the log, from game code (no formatter there).
extern "C" void GT4_GAME_ABI gt4_tty_hex(const char* what, unsigned long long v)
{
    Log("tty: %s %016llX", what, v);
}

// The race grid size (src/game/include/grid_ext.h): gt4.ini grid_cars (the launcher's Fun stuff
// option), GT4_GRID_CARS for test runs. 6 is the game's own.
extern "C" int GT4_GAME_ABI gt4_grid_cars_host(void)
{
    char num[16];
    DWORD n = GetEnvironmentVariableA("GT4_GRID_CARS", num, sizeof num);
    if (n > 0 && n < sizeof num)
        return atoi(num);
    return int(GetSettings().gridCars);
}

// Extended Grid's lap multiplier for career races (gt4_career_laps), in hundredths: gt4.ini lap_multiplier or the
// game's own Options screen, read as each race is set up; GT4_LAP_MULTIPLIER for test runs.
extern "C" int GT4_GAME_ABI gt4_lap_percent_host(void)
{
    char num[16];
    DWORD n = GetEnvironmentVariableA("GT4_LAP_MULTIPLIER", num, sizeof num);
    const float m = n > 0 && n < sizeof num ? float(atof(num)) : GetSettings().lapMultiplier;
    return int(std::clamp(m, 1.0f, 10.0f) * 100.0f + 0.5f);
}

// How far race cars keep their detailed models (runtime/car_detail.c): gt4.ini car_detail or the game's own Options
// screen, from the next picture; GT4_CAR_DETAIL for test runs.
extern "C" int GT4_GAME_ABI gt4_car_detail_host(void)
{
    static const int forced = [] { const char* e = getenv("GT4_CAR_DETAIL"); return e ? int(ParseCarDetail(e)) : -1; }();
    return forced >= 0 ? forced : int(GetSettings().carDetail);
}

// Debug switches for game code (overrides have no getenv): nonzero when the variable is set to
// anything but "0".
extern "C" int GT4_GAME_ABI gt4_envflag(const char* name)
{
    char buf[16];
    DWORD n = GetEnvironmentVariableA(name, buf, sizeof buf);
    return n > 0 && n < sizeof buf && !(n == 1 && buf[0] == '0');
}
