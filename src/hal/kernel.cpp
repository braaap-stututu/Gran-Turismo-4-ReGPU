// The EE kernel, natively (docs/ARCHITECTURE.md, "HAL").
//
// The game's SDK library (libkernl) reaches the PS2 BIOS kernel through `syscall` stubs; the
// generated stubs (tools/port_link.py) forward the call number and a0-a3 to gt4_syscall here.
//
// Threads. Every EE thread is a host thread, but only one runs game code at a time (the EE has one
// core and a priority scheduler that only switches at kernel calls and interrupts). The thread that
// may run is `g_current`; a thread that blocks hands the CPU to the highest-priority ready thread
// (lowest number, FIFO within a priority) and waits on its own event until it is chosen again.
// The game's own thread stacks go unused: host threads get host stacks.
//
// Interrupts (VBLANK, alarms) come from a host timer thread. When no EE thread is running they run
// there; otherwise the running thread takes them at its next kernel call. Handlers call only the
// i-variants (negative numbers), which never block; a reschedule they cause waits until the
// handler chain is done.
extern "C" void gt4_fpe_thread_init();
#include "hal/low_memory.h"
#include "hal/game_abi.h"
#include "hal/cpu_context.h"
#include "hal/kernel.h"

#include <windows.h>

#include <timeapi.h>

#include <algorithm>
#include <atomic>
#include <intrin.h>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <cstdio>
#include <map>
#include <array>
#include "gif.h"
#include <mutex>
#include <utility>
#include <vector>

#include "hal/dmac.h"
#include "hal/game.h"
#include "hal/gs.h"
#include "hal/iop.h"
#include "host/automation.h"
#include "host/log.h"

using namespace hal;

namespace
{
VideoMode g_video;
// EE thread status bits (ReferThreadStatus)
constexpr int kRun = 0x01, kReady = 0x02, kWait = 0x04, kSuspend = 0x08, kDormant = 0x10;
constexpr int kWaitNone = 0, kWaitSleep = 1, kWaitSema = 2;

struct ThreadParam // the EE kernel's struct ThreadParam
{
    int status;
    uint32_t func;
    uint32_t stack;
    int stackSize;
    uint32_t gpReg;
    int initPriority;
    int currentPriority;
    uint32_t attr;
    uint32_t option;
    int waitType;
    int waitId;
    int wakeupCount;
};
struct SemaParam // struct SemaParam
{
    int count;
    int maxCount;
    int initCount;
    int waitThreads;
    uint32_t attr;
    uint32_t option;
};

struct Thread
{
    int id = 0;
    int status = kDormant;
    int priority = 0, initPriority = 0;
    uint32_t func = 0, arg = 0, stack = 0, gp = 0, attr = 0, option = 0;
    int stackSize = 0;
    int waitType = kWaitNone, waitId = 0;
    int wakeups = 0;
    int wokeBy = -1; // (GT4_PROF: what woke it last: an INTC cause, 100 + a DMA channel, 200 an alarm, 1000 + a thread)
    bool suspended = false;
    bool semaDeleted = false; // woken because the semaphore it waited on was deleted
    HANDLE event = nullptr; // set when this thread becomes g_current
    HANDLE host = nullptr;
    DWORD hostTid = 0; // the host thread's id (asking Windows for it is a system call)
};
struct Sema
{
    int count = 0, max = 0, init = 0;
    uint32_t attr = 0, option = 0;
    std::deque<int> waiters;
};
struct Handler
{
    int id;
    int cause;
    uint32_t func, arg;
    bool enabled = true;
};
struct Alarm
{
    int id;
    uint64_t due; // in hsyncs
    uint32_t func, arg;
    uint16_t time;
};

std::recursive_mutex g_k;
// how deeply this host thread holds g_k: a kernel call made from a handler or callback that runs
// inside another kernel call nests it, and a thread that waits must release every level
thread_local int t_depth = 0;
std::atomic<uint32_t> g_syscallCount[256];
uint32_t g_lastCaller[256];
std::atomic<DWORD> g_owner{ 0 };
std::atomic<ULONGLONG> g_ownerSince{ 0 };
struct KLock
{
    KLock() { g_k.lock(); t_depth++; g_owner = GetCurrentThreadId(); g_ownerSince = GetTickCount64(); }
    ~KLock() { if (--t_depth == 0) g_owner = 0; g_k.unlock(); }
};
void UnlockAll(int depth) { if (depth) g_owner = 0; for (int i = 0; i < depth; i++) g_k.unlock(); }
void RelockAll(int depth) { for (int i = 0; i < depth; i++) g_k.lock(); if (depth) g_owner = GetCurrentThreadId(), g_ownerSince = GetTickCount64(); }
std::map<int, Thread> g_threads;
std::map<int, Sema> g_semas;
std::vector<Handler> g_intc, g_dmac;
std::vector<Alarm> g_alarms;
uint32_t g_intcMask = 0, g_dmacMask = 0;
int g_nextThread = 1, g_nextSema = 1, g_nextHandler = 1, g_nextAlarm = 1;
int g_current = 0;           // the EE thread allowed to run, 0 when the CPU is idle
bool g_dispatchDisabled = false;
bool g_inHandler = false;    // inside an interrupt handler chain: no switching
int g_handlerTag = -1;       // (GT4_PROF) which: an INTC cause, 100 + a DMA channel, 200 an alarm, 300 SIF
bool g_needResched = false;
uint32_t g_pendingIntc = 0;  // causes raised while a thread was running
uint32_t g_pendingDmac = 0;  // DMA channels completed, handlers not run yet
// SIF RPC end callbacks: on the PS2 they run in interrupt context when the IOP's reply arrives,
// after sceSifCallRpc has returned (callers finish setting up before then)
std::vector<std::pair<uint32_t, uint32_t>> g_sifDone;
uint32_t g_vsyncFlag = 0, g_vsyncCsr = 0;
std::atomic<uint64_t> g_hsync{ 0 };
std::atomic<uint64_t> g_vsyncs{ 0 };
std::atomic<uint64_t> g_clockHoldCount{ 0 };
uint64_t g_vblankHsync = 0; // g_hsync at the last VBLANK (g_k)
std::chrono::steady_clock::time_point g_vblankAt{}; // and when it was due (g_k)
HANDLE g_idleEvent = nullptr; // the CPU went idle or an interrupt is pending

template <class T>
T* Guest(uint32_t a) { return reinterpret_cast<T*>(uintptr_t(a)); }

// --- scheduling (g_k held) -------------------------------------------------------------------
std::map<int, std::deque<int>> g_ready; // priority -> thread ids

void MakeReady(Thread& t, bool front = false)
{
    t.status = kReady;
    auto& q = g_ready[t.priority];
    front ? q.push_front(t.id) : q.push_back(t.id);
}
void Unready(Thread& t)
{
    auto it = g_ready.find(t.priority);
    if (it == g_ready.end())
        return;
    for (auto i = it->second.begin(); i != it->second.end(); ++i)
        if (*i == t.id)
        {
            it->second.erase(i);
            break;
        }
    if (it->second.empty())
        g_ready.erase(it);
}
int PickReady()
{
    for (auto& [prio, q] : g_ready)
        if (!q.empty())
            return q.front();
    return 0;
}

void RunHandlers(uint32_t causes);

// The calling game thread has interrupts off (di): nothing may be delivered on it until its ei. The game
// guards its lists so, and one such lock (Spec II 0x00522A40) counts its nesting in the object: a handler's
// wake-up that switched threads inside it left a thread's interrupts off for good, after which all its
// locks and waits did nothing. Retail's native code has no di to ask.
#if GT4_SPECII
extern "C" int gt4s_interrupts_off(void); // src/specii/rt/specii_rt.c
bool InterruptsOff() { return gt4s_interrupts_off() != 0; }
#else
constexpr bool InterruptsOff() { return false; }
#endif

// Give the CPU to the best ready thread and, if that is not `self`, wait until `self` is chosen
// again. `self` must already be in its new state (ready, waiting, ...). Releases every level of g_k this thread holds while it waits.
void Reschedule(int self)
{
    // Interrupt handlers are atomic: a wake-up made inside one (iWakeupThread, iSignalSema, ...)
    // takes effect when the handler chain returns, never in the middle of it. Switching away
    // there left the rest of the chain, and every other interrupt, waiting on that thread.
    if (g_inHandler && self && g_threads[self].status == kRun)
    {
        g_needResched = true;
        return;
    }
    for (;;)
    {
        if (g_pendingIntc && !g_inHandler && !(self && g_threads[self].status == kRun && InterruptsOff()))
        {
            const uint32_t c = g_pendingIntc;
            g_pendingIntc = 0;
            RunHandlers(c);
        }
        Thread* me = self ? &g_threads[self] : nullptr;
        const int next = PickReady();
        if (me && me->status == kRun)
        {
            // still runnable: only yield to a strictly higher priority
            if (!next || g_threads[next].priority >= me->priority || g_dispatchDisabled)
                return;
            MakeReady(*me, true);
        }
        if (next)
        {
            Thread& n = g_threads[next];
            Unready(n);
            n.status = kRun;
            g_current = next;
            if (next == self)
                return;
            SetEvent(n.event);
        }
        else
        {
            g_current = 0;
            SetEvent(g_idleEvent);
        }
        if (!self)
            return;
        // wait to be chosen
        const int depth = t_depth;
        // (read once: the CRT's getenv takes a lock and scans the environment, and this runs at
        // every thread switch: 30% of the game thread in a race)
        static const bool schedLog = getenv("GT4_SCHED_LOG") != nullptr;
        if (schedLog) Log("sched: thread %d waits (current %d, depth %d)", self, g_current, depth);
        UnlockAll(depth);
        static const bool prof = getenv("GT4_PROF") != nullptr;
        int why = me->status * 16 + me->waitType;
        const auto t0 = prof ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        static const double waitLog = getenv("GT4_EE_WAITS") ? atof(getenv("GT4_EE_WAITS")) : 0.0;
        const auto w0 = std::chrono::steady_clock::now();
        const int waitType = me->waitType, waitId = me->waitId;
        WaitForSingleObject(me->event, INFINITE);
        const double waited = prof ? std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() : 0.0;
        RelockAll(depth);
        if (prof)
        {
            if (why == kWait * 16 + kWaitSleep)
                why += 256 * (me->wokeBy + 2), me->wokeBy = -1;
            // what held each thread up (under the kernel's lock): (thread, its state and why, who runs now)
            static std::map<std::array<int, 2>, std::pair<double, int>> sum;
            static ULONGLONG next = GetTickCount64() + 5000;
            auto& s = sum[{ self, why }];
            s.first += waited, s.second++;
            if (GetTickCount64() > next)
            {
                for (auto& [k, v] : sum)
                    if (v.second > 100 && v.first > 20)
                        Log("threadwait: thread %d status %d wait %d (woken by %d): %.0f ms, %d times", k[0], (k[1] & 255) / 16, k[1] % 16, k[1] / 256 - 2, v.first, v.second);
                sum.clear(), next = GetTickCount64() + 5000;
            }
        }
        // GT4_EE_WAITS=ms (test): the game threads' waits that long or longer, what for and who asked
        if (waitLog > 0)
            if (const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - w0).count(); ms >= waitLog)
            {
                // (return addresses up the stack, stale ones among them)
                char by[260] = "";
                const uint32_t* sp = reinterpret_cast<const uint32_t*>(_AddressOfReturnAddress());
                const uint32_t* const top = reinterpret_cast<const uint32_t*>(reinterpret_cast<const NT_TIB*>(NtCurrentTeb())->StackBase);
                for (int i = 0, o = 0, n = 0; i < 400 && sp + i < top && n < 24; i++)
                    if (sp[i] > 0x60001008 && sp[i] < 0x60790000 && reinterpret_cast<const uint8_t*>(uintptr_t(sp[i]))[-5] == 0xE8)
                        o += snprintf(by + o, sizeof by - size_t(o), " %x", sp[i]), n++;
                Log("eewait: thread %d %.2f ms, type %d id %d, woke with %d, by%s", self, ms, waitType, waitId, next, by);
            }
        if (schedLog) Log("sched: thread %d woke (current %d)", self, g_current);
        if (g_current == self && g_threads[self].status == kRun)
            return;
    }
}

// --- interrupts ------------------------------------------------------------------------------
using HandlerFn = int(GT4_GAME_ABI*)(int, uint32_t, uint32_t);
using AlarmFn = void(GT4_GAME_ABI*)(int, uint16_t, uint32_t);
#if GT4_SPECII
// The Spec II build (src/specii): game code is translated with the EE's registers in a context, and
// code pointers stay PS2 addresses, so the kernel calls them through the runtime (rt/specii_rt.c).
extern "C" uint32_t gt4s_host_call(uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3);
extern "C" void gt4s_thread_entry(uint32_t fn, uint32_t arg, uint32_t stackTop, uint32_t gp);
extern "C" void gt4s_describe_host(uint32_t tid); // the game code's own view of the thread, for KernelDescribe
#define GT4_CALL_HANDLER(f, a, b, c) gt4s_host_call(f, uint32_t(a), uint32_t(b), uint32_t(c), 0)
#define GT4_CALL_ALARM(f, a, b, c) gt4s_host_call(f, uint32_t(a), uint32_t(b), uint32_t(c), 0)
#define GT4_CALL_SIF(f, a) gt4s_host_call(f, uint32_t(a), 0, 0, 0)
#else
#define GT4_CALL_HANDLER(f, a, b, c) reinterpret_cast<HandlerFn>(uintptr_t(f))(a, b, c)
#define GT4_CALL_ALARM(f, a, b, c) reinterpret_cast<AlarmFn>(uintptr_t(f))(a, b, c)
#define GT4_CALL_SIF(f, a) reinterpret_cast<void(GT4_GAME_ABI*)(uint32_t)>(uintptr_t(f))(a)
#endif

void RunHandlers(uint32_t causes)
{
    const bool was = g_inHandler;
    g_inHandler = true;
    for (int cause = 0; cause < 32; cause++)
    {
        if (!(causes & (1u << cause)) || !(g_intcMask & (1u << cause)))
            continue;
        if (cause == kIntcVblankStart && g_vsyncFlag)
        {
            *Guest<uint32_t>(g_vsyncFlag) = 1;
            if (g_vsyncCsr)
                *Guest<uint64_t>(g_vsyncCsr) = 0x8 | (g_vsyncs & 1 ? 0x2000 : 0); // VSINT, FIELD
        }
        const auto list = g_intc; // a handler may add or remove handlers
        for (const Handler& h : list)
            if (h.cause == cause && h.enabled)
            {
                g_handlerTag = cause;
                GT4_CALL_HANDLER(h.func, cause, h.arg, 0);
            }
    }
    g_inHandler = was;
    hal::DmacNudge(); // (VIF1's interrupt handler resumes it: FBRST.STC)
}

void RunDmacHandlers(uint32_t channels)
{
    const bool was = g_inHandler;
    g_inHandler = true;
    // a channel's interrupt is on through EnableDmac or, as libraries also do, by toggling its CIM
    // bit in D_STAT (bits 16-25)
    const uint32_t enabled = g_dmacMask | (DmacStatus() >> 16);
    for (int ch = 0; ch < 16; ch++)
    {
        if (!(channels & (1u << ch)) || !(enabled & (1u << ch)))
            continue;
        const auto list = g_dmac;
        for (const Handler& h : list)
            if (h.cause == ch && h.enabled)
            {
                g_handlerTag = 100 + ch;
                GT4_CALL_HANDLER(h.func, ch, h.arg, 0);
            }
    }
    g_inHandler = was;
    hal::DmacNudge(); // (a handler may have started a transfer: VIF1's readback steps, the GIF's restart)
}

void RunSifCallbacks()
{
    const bool was = g_inHandler;
    g_inHandler = true;
    while (!g_sifDone.empty())
    {
        const auto list = std::exchange(g_sifDone, {});
        for (const auto& [fn, arg] : list)
            GT4_CALL_SIF(fn, arg);
    }
    g_inHandler = was;
}

void RunAlarms()
{
    const uint64_t now = g_hsync;
    for (size_t i = 0; i < g_alarms.size();)
    {
        if (g_alarms[i].due <= now)
        {
            const Alarm a = g_alarms[i];
            g_alarms.erase(g_alarms.begin() + i);
            const bool was = g_inHandler;
            g_inHandler = true;
            g_handlerTag = 200;
            GT4_CALL_ALARM(a.func, a.id, a.time, a.arg);
            g_inHandler = was;
            i = 0;
        }
        else
            i++;
    }
}

// hal::ClockWaitBegin/End: the DMA side held back by the host renderer (since: when the outermost
// such wait began, QPC)
std::atomic<int> g_clockWaits{ 0 };
std::atomic<int64_t> g_clockWaitSince{ 0 };

// The interrupt source: NTSC timing, 15734 hsyncs and 59.94 vsyncs a second.
DWORD WINAPI TimerThread(void*)
{
    LARGE_INTEGER freq, start, now;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&start);
    uint64_t lastV = 0;
    // QPC ticks the clock stood still (ClockWait past the hold) since `start`
    const char* hm = getenv("GT4_CLOCK_HOLD_MS");
    const int holdMs = hm ? atoi(hm) : 250;
    const int64_t holdAfter = freq.QuadPart * holdMs / 1000;
    int64_t held = 0, lastNow = start.QuadPart;
    unsigned holds = 0;
    bool holding = false;
    // Windows 11 stops honouring a process's timer resolution request while none of its windows
    // shows (minimised, hidden, covered): this thread's 1 ms waits then last 15.6 ms, VBLANKs come
    // in bursts, and frames reach the renderer up to a frame after they were due (too late for
    // in-between pictures; a hidden test run lost a third of them). Keep the request honoured.
#ifndef PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION
#define PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION 0x4
#endif
    PROCESS_POWER_THROTTLING_STATE throttling{};
    throttling.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    throttling.ControlMask = PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
    throttling.StateMask = 0;
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &throttling, sizeof throttling);
    timeBeginPeriod(1);
    // GT4_SPEED=N: the PS2 clock runs N times real time (scripted test runs; the game waits on
    // vsyncs, so menus, movies and loads go N times faster while the host keeps up), until
    // GT4_SPEED_UNTIL=t game seconds (VBLANKs) if set, real time from there
    const char* sp = getenv("GT4_SPEED");
    double speed = sp && atof(sp) > 0 ? atof(sp) : 1.0;
    const char* su = getenv("GT4_SPEED_UNTIL");
    const double until = su && atof(su) > 0 ? atof(su) : 1e300;
    double before = 0.0; // PS2 seconds up to start (at the old speed)
    for (;;)
    {
        // wake for the next hsync batch, or at once when an interrupt is raised while the CPU idles
        WaitForSingleObject(g_idleEvent, 1);
        QueryPerformanceCounter(&now);
        // The DMA side held back by a renderer slower than the GS (software Vulkan under Wine: race
        // load pictures of 400-900 draws at 0.3-0.5 s): the renderer's four-frame limit holds the
        // GS thread, the GS queue the VU1 thread, the VU1 ring the DMA thread, for a second or more
        // at a time. The clock ran on meanwhile, and the game's own DMA wait (120 VBLANK and DMA
        // wake-ups, src/game/runtime/gfx_dma.c) timed out mid-chain, again and again: the race load
        // stalled. On a PS2 the GS keeps up, so past GT4_CLOCK_HOLD_MS (250; 0: never) of such a
        // wait the clock stands still. Shorter waits keep real time.
        if (holdMs > 0)
        {
            const int64_t since = g_clockWaitSince.load(std::memory_order_acquire) + holdAfter;
            const bool hold = g_clockWaits.load(std::memory_order_acquire) > 0 && now.QuadPart > since;
            if (hold)
                held += now.QuadPart - std::max(lastNow, since);
            if (hold && !holding)
            {
                g_clockHoldCount.fetch_add(1, std::memory_order_relaxed);
                if (++holds <= 5 || holds % 100 == 0)
                    Log("kernel: game clock held while the DMA side waits on the renderer (%u times, %.1f s)", holds, double(held) / double(freq.QuadPart));
            }
            holding = hold;
            lastNow = now.QuadPart;
        }
        double secs = before + speed * double(now.QuadPart - start.QuadPart - held) / double(freq.QuadPart);
        // Live automation speed change (set_speed RPC): rebase smoothly without clock jumps.
        const double dynSpeed = host::AutomationSpeedOverride(speed);
        if (std::fabs(dynSpeed - speed) > 1e-6)
            before = secs, start = now, speed = dynSpeed, held = 0;
        // (by the VBLANKs given, game time: the clock runs ahead of them when the host falls behind;
        // the clock itself goes on from where it is, never back: alarms wait on its hsyncs)
        if (speed != 1.0 && (double(g_vsyncs) / 59.94 >= until || hal::MarkSeconds() >= 0.0))
            before = secs, start = now, speed = 1.0, held = 0;
        g_hsync = uint64_t(secs * 15734.26);
        const uint64_t v = uint64_t(secs * 59.94);
        KLock lock;
        uint32_t causes = 0;
        if (v != lastV)
        {
            lastV = v;
            g_vsyncs++;
            // when this VBLANK was due (the clock's own time, not this thread's wake-up)
            g_vblankAt = std::chrono::steady_clock::now() -
                         std::chrono::nanoseconds(int64_t((secs - double(v) / 59.94) / speed * 1e9));
            g_vblankHsync = uint64_t(double(v) * (15734.26 / 59.94));
            // GS CSR: VSINT, and FIELD (the game's VBLANK handler reads it to pick the field to draw)
            {
                volatile long* csr = reinterpret_cast<volatile long*>(uintptr_t(0x12001000));
                if (g_vsyncs & 1)
                    _InterlockedOr(csr, 0x2008);
                else
                    _InterlockedOr(csr, 0x8), _InterlockedAnd(csr, ~0x2000L);
            }
            hal::GsEndFrame();
            if ((g_vsyncs & 15) == 0)
                hal::PdiClock();
            causes |= (1u << kIntcVblankStart) | (1u << kIntcVblankEnd);
        }
        if (g_current == 0)
        {
            // idle CPU: run interrupts here, then start whatever they woke
            if (causes || g_pendingIntc)
                RunHandlers(causes | std::exchange(g_pendingIntc, 0));
            if (g_pendingDmac)
                RunDmacHandlers(std::exchange(g_pendingDmac, 0));
            RunSifCallbacks();
            RunAlarms();
            if (PickReady())
                Reschedule(0);
        }
        else
        {
            g_pendingIntc |= causes;
            bool alarmDue = false;
            for (const Alarm& a : g_alarms)
                alarmDue |= a.due <= g_hsync;
            if (alarmDue)
                g_pendingIntc |= 0x80000000u; // marker: alarms due
        }
    }
}

// --- the calls -------------------------------------------------------------------------------
// A code address the game passed: native already (a C function pointer), or a PS2 address the
// code wrote as a constant, which the function table translates.
uint32_t NativeCode(uint32_t f)
{
#if GT4_SPECII
    return f;
#endif
    if (f >= 0x00100000 && f < 0x00620000)
        if (void* n = hal::NativeFunction(f))
            return uint32_t(uintptr_t(n));
    return f;
}

std::map<int, bool> g_unknownSeen;

// The EE kernel has 256 threads and 256 semaphores and reuses their numbers, and the game counts on
// it: libstream keeps a 256-entry table of each by number (0x00874950 and 0x00874550, game_578968 and
// func_005782E8). Every DelayThread makes a semaphore, so numbers that only went up ran off the
// table's end, through the game's data, and from some 48000 on through the script names at the bottom
// of the game heap. Returns the next free number after the last one given out, -1 with none left.
template <class T> int FreeId(const std::map<int, T>& used, int& next)
{
    constexpr int kIds = 255; // 1..255
    for (int n = 0; n < kIds; n++)
    {
        const int id = next;
        next = id % kIds + 1;
        if (!used.count(id))
            return id;
    }
    return -1;
}

int CreateThreadK(const ThreadParam* p)
{
    const int id = FreeId(g_threads, g_nextThread);
    if (id < 0)
    {
        static bool said = false;
        if (!std::exchange(said, true))
            Log("kernel: no thread number is free");
        return -1;
    }
    Thread t;
    t.id = id;
    t.func = NativeCode(p->func);
    t.stack = p->stack;
    t.stackSize = p->stackSize;
    t.gp = p->gpReg;
    t.priority = t.initPriority = p->initPriority;
    t.attr = p->attr;
    t.option = p->option;
    t.status = kDormant;
    t.event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_threads[t.id] = t;
    return t.id;
}

DWORD WINAPI ThreadMain(void* param)
{
    hal::BusyThread(); // (the game's threads run one at a time: together one busy thread)
    gt4_fpe_thread_init();
    // room for the crash handler's log after a stack overflow (else a second fault ends the process unlogged)
    ULONG guarantee = 64 * 1024;
    SetThreadStackGuarantee(&guarantee);
    const int id = int(uintptr_t(param));
    Thread* t;
    {
        KLock lock;
        t = &g_threads[id];
    }
    WaitForSingleObject(t->event, INFINITE);
#if GT4_SPECII
    gt4s_thread_entry(t->func, t->arg, t->stack + uint32_t(t->stackSize), t->gp);
#else
    using Entry = void(GT4_GAME_ABI*)(uint32_t);
    reinterpret_cast<Entry>(uintptr_t(t->func))(t->arg);
#endif
    // returning from the entry is ExitThread
    KLock lock;
    t->status = kDormant;
    Reschedule(0);
    return 0;
}

void DropThread(Thread& t)
{
    CloseHandle(t.event);
    if (t.host)
        CloseHandle(t.host);
    g_threads.erase(t.id);
}

int StartThreadK(int id, uint32_t arg)
{
    auto it = g_threads.find(id);
    if (it == g_threads.end() || it->second.status != kDormant)
        return -1;
    Thread& t = it->second;
    t.arg = arg;
    t.wakeups = 0;
    t.priority = t.initPriority;
    if (t.host)
        CloseHandle(t.host);
    // host stack: generous, the native code's frames are larger than the EE's
    t.host = CreateGameThread(std::max<SIZE_T>(1u << 20, SIZE_T(t.stackSize) * 8), ThreadMain, (void*)uintptr_t(id));
    t.hostTid = GetThreadId(t.host);
    MakeReady(t);
    return 0;
}

void Block(Thread& me, int waitType, int waitId)
{
    me.status = kWait;
    me.waitType = waitType;
    me.waitId = waitId;
    Reschedule(me.id);
}

void Wake(Thread& t)
{
    t.waitType = kWaitNone;
    t.waitId = 0;
    if (t.suspended)
        t.status = kSuspend;
    else
        MakeReady(t);
    g_needResched = true;
}


int SignalSemaK(int id)
{
    auto it = g_semas.find(id);
    if (it == g_semas.end())
        return -1;
    Sema& s = it->second;
    if (!s.waiters.empty())
    {
        const int tid = s.waiters.front();
        s.waiters.pop_front();
        Wake(g_threads[tid]);
    }
    else if (s.count < s.max || s.max <= 0)
        s.count++;
    return id;
}

int ReferThread(int id, ThreadParam* p)
{
    if (id == 0)
        id = g_current;
    auto it = g_threads.find(id);
    if (it == g_threads.end())
        return -1;
    const Thread& t = it->second;
    p->status = t.status;
    p->func = t.func;
    p->stack = t.stack;
    p->stackSize = t.stackSize;
    p->gpReg = t.gp;
    p->initPriority = t.initPriority;
    p->currentPriority = t.priority;
    p->attr = t.attr;
    p->option = t.option;
    p->waitType = t.waitType;
    p->waitId = t.waitId;
    p->wakeupCount = t.wakeups;
    return t.status;
}

int AddHandler(std::vector<Handler>& list, int cause, uint32_t func, int next, uint32_t arg)
{
    Handler h{ g_nextHandler++, cause, NativeCode(func), arg };
    if (next == 0)
        list.insert(list.begin(), h);
    else
        list.push_back(h);
    return h.id;
}
int RemoveHandler(std::vector<Handler>& list, int id)
{
    for (auto i = list.begin(); i != list.end(); ++i)
        if (i->id == id)
        {
            list.erase(i);
            return 0;
        }
    return -1;
}
int SetHandlerEnabled(std::vector<Handler>& list, int id, bool on)
{
    for (Handler& h : list)
        if (h.id == id)
        {
            h.enabled = on;
            return 0;
        }
    return -1;
}

int Dispatch(int n, int a0, int a1, int a2, int a3)
{
    const bool isr = n < 0; // the i-variants
    const int c = isr ? -n : n;
    Thread* me = g_current ? &g_threads[g_current] : nullptr;
    switch (c)
    {
    case 0x02: // SetGsCrt(interlace, mode, field)
        Log("kernel: SetGsCrt(interlace %d, mode %d, field %d)", a0, a1, a2);
        SetVideoMode(a0, a1, a2);
        return 0;
    case 0x04: // Exit
        Log("kernel: Exit(%d)", a0);
        {
            // the game chose to end: return addresses into the executable say who (tools/addr2func.py)
            const DWORD* sp = reinterpret_cast<const DWORD*>(_AddressOfReturnAddress());
            char trace[16 * 9 + 1] = {};
            int found = 0;
            for (int i = 0; i < 2048 && found < 16; i++)
            {
                MEMORY_BASIC_INFORMATION mbi{};
                if (!VirtualQuery(sp + i, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT)
                    break;
                if (sp[i] >= 0x60001000 && sp[i] < 0x64000000)
                    snprintf(trace + 9 * found++, 10, " %08lX", sp[i]);
            }
            Log("kernel: Exit stack%s", trace);
        }
        PadStop();
        LogFlush();
        ExitProcess(a0);
    case 0x10: return AddHandler(g_intc, a0, uint32_t(a1), a2, uint32_t(a3)); // AddIntcHandler
    case 0x11: return RemoveHandler(g_intc, a1);                              // RemoveIntcHandler(cause, id)
    case 0x12: return AddHandler(g_dmac, a0, uint32_t(a1), a2, uint32_t(a3)); // AddDmacHandler
    case 0x13: return RemoveHandler(g_dmac, a1);
    case 0x14: { const int was = (g_intcMask >> a0) & 1; g_intcMask |= 1u << a0; return was; } // EnableIntc
    case 0x15: { const int was = (g_intcMask >> a0) & 1; g_intcMask &= ~(1u << a0); return was; }
    case 0x16: { const int was = (g_dmacMask >> a0) & 1; g_dmacMask |= 1u << a0; return was; }
    case 0x17: { const int was = (g_dmacMask >> a0) & 1; g_dmacMask &= ~(1u << a0); return was; }
    case 0x18: // SetAlarm(time, handler, arg)
    case 0x1E: // iSetAlarm
    {
        Alarm a{ g_nextAlarm++, g_hsync + uint32_t(a0 & 0xFFFF), NativeCode(uint32_t(a1)), uint32_t(a2), uint16_t(a0) };
        g_alarms.push_back(a);
        return a.id;
    }
    case 0x19:
    case 0x1F: // ReleaseAlarm
        for (auto i = g_alarms.begin(); i != g_alarms.end(); ++i)
            if (i->id == a0)
            {
                g_alarms.erase(i);
                return 0;
            }
        return -1;
    case 0x1A: case 0x1B: case 0x1C: case 0x1D: // i{Enable,Disable}{Intc,Dmac}: as above
        return Dispatch(c - 6, a0, a1, a2, a3);
    case 0x20: return CreateThreadK(Guest<ThreadParam>(uint32_t(a0)));
    case 0x21: // DeleteThread
    {
        auto it = g_threads.find(a0);
        if (it == g_threads.end() || it->second.status != kDormant)
            return -1;
        DropThread(it->second);
        return 0;
    }
    case 0x22: // StartThread
    {
        const int r = StartThreadK(a0, uint32_t(a1));
        if (r == 0 && !isr && me)
            Reschedule(me->id);
        return r;
    }
    case 0x23: // ExitThread
    case 0x24: // ExitDeleteThread
        if (me)
        {
            me->status = kDormant;
            Reschedule(0);
            if (c == 0x24)
                DropThread(*me); // its number is free again
            UnlockAll(t_depth);
            ExitThread(0);
        }
        return 0;
    case 0x25: // TerminateThread
    case 0x26:
    {
        auto it = g_threads.find(a0);
        if (it == g_threads.end() || a0 == g_current)
            return -1;
        Thread& t = it->second;
        Unready(t);
        for (auto& [id, s] : g_semas)
            for (auto i = s.waiters.begin(); i != s.waiters.end(); ++i)
                if (*i == t.id)
                {
                    s.waiters.erase(i);
                    break;
                }
        t.status = kDormant;
        if (t.host)
        {
            TerminateThread(t.host, 0); // it is parked on its event: never inside game code
            CloseHandle(t.host);
            t.host = nullptr;
        }
        return 0;
    }
    case 0x27: g_dispatchDisabled = true; return 0;  // DisableDispatchThread
    case 0x28: g_dispatchDisabled = false; return 0; // EnableDispatchThread
    case 0x29: // ChangeThreadPriority
    case 0x2A:
    {
        auto it = g_threads.find(a0 == 0 ? g_current : a0);
        if (it == g_threads.end())
            return -1;
        Thread& t = it->second;
        const int old = t.priority;
        if (t.status == kReady)
        {
            Unready(t);
            t.priority = a1;
            MakeReady(t);
        }
        else
            t.priority = a1;
        if (!isr && me)
        {
            if (me->id == t.id && me->status == kRun)
            {
                // a running thread that lowers itself yields to equal priorities too
                MakeReady(*me);
                Reschedule(me->id);
            }
            else
                Reschedule(me->id);
        }
        return old;
    }
    case 0x2B: // RotateThreadReadyQueue(priority)
    case 0x2C:
    {
        auto it = g_ready.find(a0);
        if (it != g_ready.end() && it->second.size() > 1)
        {
            it->second.push_back(it->second.front());
            it->second.pop_front();
        }
        if (!isr && me && me->priority == a0)
        {
            MakeReady(*me);
            Reschedule(me->id);
        }
        return 0;
    }
    case 0x2D: // ReleaseWaitThread
    case 0x2E:
    {
        auto it = g_threads.find(a0);
        if (it == g_threads.end() || it->second.status != kWait)
            return -1;
        Thread& t = it->second;
        if (t.waitType == kWaitSema)
        {
            auto& w = g_semas[t.waitId].waiters;
            for (auto i = w.begin(); i != w.end(); ++i)
                if (*i == t.id)
                {
                    w.erase(i);
                    break;
                }
        }
        Wake(t);
        if (!isr && me)
            Reschedule(me->id);
        return 0;
    }
    case 0x2F: return g_current; // GetThreadId
    case 0x30: // ReferThreadStatus
    case 0x31: return ReferThread(a0, Guest<ThreadParam>(uint32_t(a1)));
    case 0x32: // SleepThread
        if (!me)
            return -1;
        if (me->wakeups > 0)
        {
            me->wakeups--;
            return 0;
        }
        Block(*me, kWaitSleep, 0);
        return 0;
    case 0x33: // WakeupThread
    case 0x34:
    {
        auto it = g_threads.find(a0);
        if (it == g_threads.end())
            return -1;
        Thread& t = it->second;
        if (t.status == kWait && t.waitType == kWaitSleep)
            t.wokeBy = g_inHandler ? g_handlerTag : me ? 1000 + me->id : -2, Wake(t);
        else
            t.wakeups++;
        if (!isr && me)
            Reschedule(me->id);
        return 0;
    }
    case 0x35: // CancelWakeupThread
    case 0x36:
    {
        auto it = g_threads.find(a0 == 0 ? g_current : a0);
        if (it == g_threads.end())
            return -1;
        return std::exchange(it->second.wakeups, 0);
    }
    case 0x37: // SuspendThread
    case 0x38:
    {
        auto it = g_threads.find(a0);
        if (it == g_threads.end())
            return -1;
        Thread& t = it->second;
        t.suspended = true;
        if (t.status == kReady)
        {
            Unready(t);
            t.status = kSuspend;
        }
        if (t.id == g_current && !isr)
        {
            t.status = kSuspend;
            Reschedule(t.id);
        }
        return 0;
    }
    case 0x39: // ResumeThread
    case 0x3A:
    {
        auto it = g_threads.find(a0);
        if (it == g_threads.end())
            return -1;
        Thread& t = it->second;
        t.suspended = false;
        if (t.status == kSuspend)
            Wake(t);
        if (!isr && me)
            Reschedule(me->id);
        return 0;
    }
    case 0x3C: return a1 + a2; // SetupThread(gp, stack, size, args, root): top of stack
    case 0x3D: return a0;      // SetupHeap(start, size)
    case 0x3E: return 0;       // EndOfHeap
    case 0x40: // CreateSema
    {
        const int id = FreeId(g_semas, g_nextSema);
        if (id < 0)
        {
            static bool said = false;
            if (!std::exchange(said, true))
                Log("kernel: no semaphore number is free");
            return -1;
        }
        const SemaParam* p = Guest<SemaParam>(uint32_t(a0));
        Sema s;
        s.count = s.init = p->initCount;
        s.max = p->maxCount;
        s.attr = p->attr;
        s.option = p->option;
        g_semas[id] = s;
        return id;
    }
    case 0x41: // DeleteSema
    {
        auto it = g_semas.find(a0);
        if (it == g_semas.end())
            return -1;
        for (int tid : it->second.waiters)
        {
            g_threads[tid].semaDeleted = true;
            Wake(g_threads[tid]);
        }
        g_semas.erase(it);
        if (me)
            Reschedule(me->id);
        return a0;
    }
    case 0x42: // SignalSema
    case 0x43:
    {
        const int r = SignalSemaK(a0);
        if (!isr && me)
            Reschedule(me->id);
        return r;
    }
    case 0x44: // WaitSema
    {
        auto it = g_semas.find(a0);
        if (it == g_semas.end() || !me)
            return -1;
        if (it->second.count > 0)
        {
            it->second.count--;
            return a0;
        }
        it->second.waiters.push_back(me->id);
        me->semaDeleted = false;
        {
            // GT4_PROF: what each semaphore held each thread up for
            static const bool prof = getenv("GT4_PROF") != nullptr;
            const auto t0 = prof ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
            Block(*me, kWaitSema, a0);
            if (prof)
            {
                static std::map<std::pair<int, int>, std::pair<double, int>> sum;
                static auto since = t0;
                const auto now = std::chrono::steady_clock::now();
                auto& s = sum[{ me->id, a0 }];
                s.first += std::chrono::duration<double, std::milli>(now - t0).count(), s.second++;
                if (now - since > std::chrono::seconds(5))
                {
                    for (auto& [k, v] : sum)
                        if (v.first > 50)
                            Log("semawait: thread %d semaphore %d: %.0f ms, %d times; VIF1 stalls %u, %.0f ms in all so far", k.first, k.second, v.first, v.second, hal::g_vifStalls.load(), double(hal::g_vifStall.load()) / 10000.0);
                    sum.clear(), since = now;
                }
            }
        }
        return me->semaDeleted ? -1 : a0; // (its number may be another semaphore's by now)
    }
    case 0x45: // PollSema
    case 0x46:
    {
        auto it = g_semas.find(a0);
        if (it == g_semas.end() || it->second.count <= 0)
            return -1;
        it->second.count--;
        return a0;
    }
    case 0x47: // ReferSemaStatus
    case 0x48:
    {
        auto it = g_semas.find(a0);
        if (it == g_semas.end())
            return -1;
        SemaParam* p = Guest<SemaParam>(uint32_t(a1));
        p->count = it->second.count;
        p->maxCount = it->second.max;
        p->initCount = it->second.init;
        p->waitThreads = int(it->second.waiters.size());
        p->attr = it->second.attr;
        p->option = it->second.option;
        return a0;
    }
    case 0x4A: return 0; // SetOsdConfigParam
    // GetOsdConfigParam(config): the console's settings. Left unwritten, the game read its stack for them: the
    // dates then moved by any number of hours. An English console, 4:3, 540 minutes ahead of GMT, which is
    // the console clock's own zone: the game adds nothing to the time it is given (see PdiClock)
    case 0x4B:
        *Guest<uint32_t>(uint32_t(a0)) = 1u << 4 | 1u << 13 | 1u << 16 | 540u << 21; // not Japanese, version 1, English
        return 0;
    case 0x6F: // GetOsdConfigParam2(config, size, offset): daylight saving off, 24 hours, year first
        memset(Guest<uint8_t>(uint32_t(a0)), 0, size_t(a1));
        return 0;
    case 0x5C: return SetHandlerEnabled(g_intc, a1, true);  // EnableIntcHandler(cause, id)
    case 0x5D: return SetHandlerEnabled(g_intc, a1, false);
    case 0x5E: return SetHandlerEnabled(g_dmac, a1, true);
    case 0x5F: return SetHandlerEnabled(g_dmac, a1, false);
    case 0x64: case 0x68: return 0; // FlushCache, iFlushCache
    case 0x70: return int(*Guest<uint64_t>(0x12001010));  // GsGetIMR
    case 0x71: // GsPutIMR: the GS interrupt masks, which SIGNAL/FINISH honour (src/hal/gs.cpp)
    {
        const int was = int(*Guest<uint64_t>(0x12001010));
        *Guest<uint64_t>(0x12001010) = uint64_t(uint32_t(a0));
        return was;
    }
    case 0x72: return 0; // SetPgifHandler
    case 0x73: // SetVSyncFlag(flag, csr)
        g_vsyncFlag = uint32_t(a0);
        g_vsyncCsr = uint32_t(a1);
        return 0;
    case 0x74: case 0x75: return 0; // SetSyscall: kernel patches have no meaning here
    case 0x76: return -1; // sceSifDmaStat: every SIF DMA is complete
    case 0x77: // sceSifSetDma(transfers, n): copied into the IOP's RAM at once (the IOP side is native, src/hal/iop*)
        hal::SifSetDma(Guest<uint32_t>(uint32_t(a0)), uint32_t(a1));
        return 1;
    case 0x78: return 0;  // sceSifSetDChain
    case 0x79: return 0; // sceSifSetReg
    case 0x7A: // sceSifGetReg: SMFLAG (4) says the IOP has booted and its SIF and command layers are up
        return a0 == 4 ? 0x70000 : 0;
    case 0x7D: return 0;  // PSMode
    case 0x7E: return 0;  // MachineType
    case 0x7F: return 32 << 20; // GetMemorySize
    case 0x83: // FindAddress(start, end, pattern): libkernl locates a BIOS routine to patch
        // (func_005B7450 searches for two patterns 0x20C and 0x168 bytes into it and loops until
        // both agree). Answer as if the routine started at `start`; the patch is never applied
        // (SetSyscall is a no-op).
        return a0 + (uint32_t(a2) == 0x005B73C8 ? 0x20C : uint32_t(a2) == 0x005B7390 ? 0x168 : 0);
    default:
        if (!g_unknownSeen[n])
        {
            g_unknownSeen[n] = true;
            Log("kernel: syscall %d (0x%02X%s) not implemented, args %08X %08X %08X %08X, returning 0", n, c, isr ? ", interrupt variant" : "",
                a0, a1, a2, a3);
        }
        return 0;
    }
}
}

// A call must find the x87 stack empty (cdecl), so anything held on entry to a syscall was leaked by
// game code that dropped a float return (a float function declared int or void somewhere). Left
// alone, eight leaks fill the stack and every later float load becomes NaN; drop them here.
// GT4_X87_SYSCALL=1 also logs when a thread enters with more registers in use than at its previous
// syscall, so the leak lies between the two calls. GT4_X87_KEEP=1 leaves the stack as it is.
static void X87SyscallProbe(int number)
{
#if defined(_M_X64)
    (void)number; // x64 code returns floats in SSE registers: nothing to leak
#else
    static const bool on = GetEnvironmentVariableA("GT4_X87_SYSCALL", nullptr, 0) != 0;
    static const bool keep = GetEnvironmentVariableA("GT4_X87_KEEP", nullptr, 0) != 0;
    if (!on)
    {
        if (!keep)
            __asm emms
        return;
    }
    static thread_local int last = 0;
    static thread_local uint32_t lastCaller = 0;
    unsigned char env[28];
    __asm fnstenv env
    __asm fldenv env
    const uint16_t tags = uint16_t(env[8] | (env[9] << 8));
    int depth = 0;
    for (int i = 0; i < 8; i++)
        depth += ((tags >> (2 * i)) & 3) != 3;
    const uint32_t caller = uint32_t(uintptr_t(_ReturnAddress()));
    if (depth > last)
    {
        std::string s;
        const DWORD* sp = reinterpret_cast<const DWORD*>(_AddressOfReturnAddress());
        int k = 0;
        for (int j = 0; j < 300 && k < 12 && !IsBadReadPtr(sp + j, 4); j++)
            if (sp[j] >= 0x60001000 && sp[j] < 0x64000000)
            {
                char b[16];
                snprintf(b, sizeof(b), " %08lX", sp[j]);
                s += b;
                k++;
            }
        Log("x87syscall: thread %lu depth %d -> %d at syscall 0x%X, previous syscall from %08X, stack:%s", GetCurrentThreadId(),
            last, depth, number & 0xFF, lastCaller, s.c_str());
    }
    lastCaller = caller;
    if (keep)
        last = depth;
    else
    {
        last = 0;
        __asm emms
    }
#endif
}

// COP0 Status as game code reads it (mfc0, src/game/include/gt4port_prelude.h): IE and EIE on in a
// thread, off while interrupt handlers run
extern "C" unsigned GT4_GAME_ABI gt4_cop0_status() { return g_inHandler ? 0 : 0x10001; }

extern "C" int GT4_GAME_ABI gt4_syscall(int number, int a0, int a1, int a2, int a3)
{
    X87SyscallProbe(number);
    g_syscallCount[number & 0xFF]++;
    g_lastCaller[number & 0xFF] = uint32_t(uintptr_t(_ReturnAddress()));
    KLock lock;
    const bool deliver = !g_inHandler && !InterruptsOff();
    if (g_pendingIntc && deliver)
    {
        const uint32_t c = std::exchange(g_pendingIntc, 0);
        RunHandlers(c & 0x7FFFFFFF);
        if (c & 0x80000000u)
            RunAlarms();
    }
    if (g_pendingDmac && deliver)
        RunDmacHandlers(std::exchange(g_pendingDmac, 0));
    if (!g_sifDone.empty() && deliver)
        RunSifCallbacks();
    const int r = Dispatch(number, a0, a1, a2, a3);
    if (g_needResched && !g_inHandler && g_current)
    {
        g_needResched = false;
        Reschedule(g_current);
    }
    return r;
}

extern "C" void GT4_GAME_ABI gt4_sif_complete(uint32_t fn, uint32_t arg)
{
    KLock lock;
    g_sifDone.emplace_back(fn, arg);
}

#if !GT4_SPECII
extern "C" int GT4_GAME_ABI func_004AB548(void);   // the game's VIF1 interrupt handler
extern "C" int GT4_GAME_ABI func_004AB6D8(int ch); // and its DMA channel one (src/game/runtime/gfx_dma.c)
#endif
// The interrupts a picture's display list stops for: VIF1's (a texture comes next), the GS's and the
// transfers' ends of VIF1 and the GIF. A race picture has some 170 such stops. With the CPU idle the
// raising thread runs the handler at once, but a game thread that was computing took them at its next
// kernel call only: half a millisecond to 5 ms each time, about 4 ms a picture with 16 cars, all of it
// with VIF1 stopped (and the game then waiting for VIF1). So the game's code looks at gt4_irq_gfx in
// its divisions and square roots (src/game/runtime/ee_float.c) and model drawing, and takes them
// there, as the EE would at any instruction. Only these, and no thread switch: a thread one of them
// wakes still waits for the next kernel call. GT4_IRQ_POLL=0: the old way.
extern "C" volatile unsigned gt4_irq_gfx = 0;
constexpr uint32_t kGfxIntc = 1u << hal::kIntcGs | 1u << hal::kIntcVif1, kGfxDmac = 1u << 1 | 1u << 2;
static const bool g_irqPoll = !getenv("GT4_IRQ_POLL") || atoi(getenv("GT4_IRQ_POLL")) != 0;
extern "C" void GT4_GAME_ABI gt4_irq_take(void)
{
    KLock lock;
    if (!g_current || g_inHandler || g_threads[g_current].hostTid != GetCurrentThreadId() || InterruptsOff())
    {
        gt4_irq_gfx = 0; // (not here: the next kernel call has them)
        return;
    }
    gt4_irq_gfx = 0;
    if (const uint32_t c = g_pendingIntc & kGfxIntc)
    {
        g_pendingIntc &= ~c;
        RunHandlers(c);
    }
    if (const uint32_t c = g_pendingDmac & kGfxDmac)
    {
        g_pendingDmac &= ~c;
        RunDmacHandlers(c);
    }
}

namespace hal
{
namespace
{
// GT4 streams a picture's textures in step with its VIF1 drawing: some 100 times a picture one of the two
// chains stops at a tag and raises an interrupt, whose handler counts it (three counters of the graphics
// library's at 0x70002066) and lets the one or the other go on. On the EE that breaks into whatever runs;
// here a handler waits for the running thread's next kernel call, and VIF1 stood still for 16 us each time,
// 70% of an uncapped race. Those two handlers touch nothing but the counters and the DMA registers (the
// counters are reset only with both chains stopped, func_004A11F8), so the thread that raises them runs
// them at once, whatever the game's thread does. GT4_IRQ_DIRECT=0: as before.
bool DirectIrq()
{
#if GT4_SPECII
    return false;
#else
    static const int on = getenv("GT4_IRQ_DIRECT") ? atoi(getenv("GT4_IRQ_DIRECT")) : 1; // (2: every other second, tests)
    return on && !g_inHandler && (on != 2 || (int(GameSeconds()) & 1));
#endif
}
bool OnlyHandler(const std::vector<Handler>& list, int cause, uint32_t func)
{
    int n = 0;
    for (const Handler& h : list)
        if (h.cause == cause && h.enabled)
        {
            if (h.func != func)
                return false;
            n++;
        }
    return n == 1;
}
}
void RaiseDmac(int channel)
{
    KLock lock;
#if !GT4_SPECII
    if (channel == 2 && !(g_pendingDmac & 4) && DirectIrq())
    {
        // the GIF's chain stopped at a tag with its IRQ bit, not at its end: the counting case
        const uint32_t t = *reinterpret_cast<volatile uint32_t*>(uintptr_t(0x1000A000)), id = t >> 28 & 7;
        if ((t >> 2 & 3) == 1 && id != 7 && !(id == 6 && (t >> 4 & 3)) && (t & 0x80000000u) && ((g_dmacMask | (DmacStatus() >> 16)) & 4) &&
            OnlyHandler(g_dmac, 2, uint32_t(uintptr_t(&func_004AB6D8))))
        {
            func_004AB6D8(2);
            return;
        }
    }
#endif
    g_pendingDmac |= 1u << channel;
    if (g_current == 0 && g_irqPoll && !g_inHandler && (kGfxDmac >> channel & 1))
    {
        // idle CPU: here and now, as RaiseIntc does VIF1's
        RunDmacHandlers(std::exchange(g_pendingDmac, 0));
        if (g_current == 0 && PickReady())
            Reschedule(0);
    }
    else if (g_current == 0)
        SetEvent(g_idleEvent); // idle CPU: let the timer thread run the handler now
    else if (g_irqPoll && (kGfxDmac >> channel & 1))
        gt4_irq_gfx = 1;
}

void KernelBarrier() { KLock lock; }
bool DmacPending()
{
    KLock lock;
    return g_pendingDmac != 0 || g_inHandler;
}
bool IntcEnabled(int cause) { return (g_intcMask >> cause) & 1; }

uint32_t ThreadFuncOfHost(unsigned long tid)
{
    for (const auto& [id, t] : g_threads) // unlocked: a diagnostic (crash report, watchpoints)
        if (t.host && t.hostTid == tid)
            return t.func;
    return 0;
}

// On the EE an interrupt preempts the running thread at any instruction; here handlers run at the
// running thread's next kernel call. A thread that polls a device for a long time without one
// (the movie decoder issues an IPU command per macroblock and spins on IPU_CTRL: a whole picture,
// some 20 ms) would hold every interrupt off, VBLANK included, so the device read polls here.
void KernelPoll()
{
    if (!(g_pendingIntc | g_pendingDmac) && !g_needResched)
        return; // unlocked peek: a miss is caught by the next poll
    KLock lock;
    if (g_inHandler || !g_current)
        return;
    const Thread& me = g_threads[g_current];
    if (!me.host || me.hostTid != GetCurrentThreadId())
        return; // not the running game thread (a device thread, or a thread waiting its turn)
    if (InterruptsOff())
        return;
    if (g_pendingIntc)
    {
        const uint32_t c = std::exchange(g_pendingIntc, 0);
        RunHandlers(c & 0x7FFFFFFF);
        if (c & 0x80000000u)
            RunAlarms();
    }
    if (g_pendingDmac)
        RunDmacHandlers(std::exchange(g_pendingDmac, 0));
    if (!g_sifDone.empty())
        RunSifCallbacks();
    if (g_needResched && g_current)
    {
        g_needResched = false;
        Reschedule(g_current);
    }
}

void RaiseIntc(int cause)
{
    KLock lock;
#if !GT4_SPECII
    if (cause == kIntcVif1 && !(g_pendingIntc & (1u << kIntcVif1)) && (g_intcMask & (1u << kIntcVif1)) && DirectIrq() &&
        OnlyHandler(g_intc, kIntcVif1, uint32_t(uintptr_t(&func_004AB548))))
    {
        func_004AB548();
        return;
    }
#endif
    g_pendingIntc |= 1u << cause;
    if (g_current != 0)
    {
        if (g_irqPoll && (kGfxIntc >> cause & 1))
            gt4_irq_gfx = 1;
        return;
    }
    // idle CPU: the raising thread runs the handlers as the timer thread would (VIF1's come some
    // 80 times a picture, its DMA waiting on each: a wake-up of the timer thread for every one
    // was a tenth of the VIF1 thread's time); others go to the timer thread
    if (cause == kIntcVif1 && !g_inHandler)
    {
        RunHandlers(std::exchange(g_pendingIntc, 0));
        if (g_current == 0 && PickReady())
            Reschedule(0);
        return;
    }
    SetEvent(g_idleEvent); // let the timer thread run the handler now
}

VideoMode GetVideoMode() { return g_video; }
void SetVideoMode(int interlace, int mode, int field) { g_video = { interlace, mode, field }; }
uint64_t VsyncCount() { return g_vsyncs; }
std::chrono::steady_clock::time_point LastVblankTime()
{
    KLock lock;
    return g_vblankAt;
}
double GameSeconds() { return double(g_vsyncs) / 59.94; }

void BusyThread()
{
    static const std::vector<ULONG> first = [] {
        std::vector<ULONG> ids;
        if (const char* e = getenv("GT4_SPREAD"), *w = getenv("GT4_VU_WORKERS"); (e && !atoi(e)) || (!e && w && atoi(w) == 2)) // (two more busy threads: they need the cores' second halves)
            return ids;
        ULONG len = 0;
        GetSystemCpuSetInformation(nullptr, 0, &len, GetCurrentProcess(), 0);
        std::vector<uint8_t> buf(len);
        if (!len || !GetSystemCpuSetInformation(reinterpret_cast<SYSTEM_CPU_SET_INFORMATION*>(buf.data()), len, &len, GetCurrentProcess(), 0))
            return ids;
        struct Core { ULONG id; BYTE core, cls; };
        std::vector<Core> cores;
        BYTE best = 0;
        size_t logical = 0;
        for (ULONG at = 0; at < len;)
        {
            const auto* i = reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION*>(buf.data() + at);
            at += i->Size;
            if (i->Type != CpuSetInformation || i->CpuSet.Group != 0 || (i->CpuSet.Allocated && !i->CpuSet.AllocatedToTargetProcess))
                continue;
            logical++;
            best = std::max(best, i->CpuSet.EfficiencyClass);
            if (std::find_if(cores.begin(), cores.end(), [&](const Core& c) { return c.core == i->CpuSet.CoreIndex; }) == cores.end())
                cores.push_back({ i->CpuSet.Id, i->CpuSet.CoreIndex, i->CpuSet.EfficiencyClass });
        }
        // (a processor with slower cores too: the fast ones alone when there are enough)
        const size_t fast = size_t(std::count_if(cores.begin(), cores.end(), [&](const Core& c) { return c.cls == best; }));
        for (const Core& c : cores)
            if (fast < 6 || c.cls == best)
                ids.push_back(c.id);
        if (const char* e = getenv("GT4_OWN_CORES"); e && ids.size() > 6)
            ids.resize(ids.size() - std::min<size_t>(ids.size() - 5, size_t(atoi(e)))); // (OwnCore takes the last ones)
        // GT4_SPREAD=n (test): as on a processor with n cores (run it with their affinity)
        if (const char* e = getenv("GT4_SPREAD"); e && atoi(e) > 1 && ids.size() > size_t(atoi(e)))
            ids.resize(size_t(atoi(e)));
        if (ids.size() < 6 || logical == cores.size()) // (too few, or no SMT to keep apart)
            ids.clear();
        Log("cores: %zu, %zu logical; the busy threads each on a core of %zu", cores.size(), logical, ids.size());
        return ids;
    }();
    if (!first.empty())
        SetThreadSelectedCpuSets(GetCurrentThread(), first.data(), ULONG(first.size()));
}

void OwnCore(int rank)
{
    struct Cpu { ULONG id; BYTE core; };
    static std::mutex m;
    static std::vector<Cpu> cpus;
    static std::vector<BYTE> cores; // core indices, last first
    static std::vector<int> taken;  // ranks given a core
    static const int want = [] { const char* e = getenv("GT4_OWN_CORES"); return e ? atoi(e) : 0; }();
    std::lock_guard lock(m);
    if (rank >= want)
        return;
    if (cpus.empty())
    {
        ULONG len = 0;
        GetSystemCpuSetInformation(nullptr, 0, &len, GetCurrentProcess(), 0);
        std::vector<uint8_t> buf(len);
        if (!len || !GetSystemCpuSetInformation(reinterpret_cast<SYSTEM_CPU_SET_INFORMATION*>(buf.data()), len, &len, GetCurrentProcess(), 0))
            return;
        for (ULONG at = 0; at < len;)
        {
            const auto* i = reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION*>(buf.data() + at);
            if (i->Type == CpuSetInformation && i->CpuSet.Group == 0)
            {
                cpus.push_back({ i->CpuSet.Id, i->CpuSet.CoreIndex });
                if (std::find(cores.begin(), cores.end(), i->CpuSet.CoreIndex) == cores.end())
                    cores.push_back(i->CpuSet.CoreIndex);
            }
            at += i->Size;
        }
        std::sort(cores.rbegin(), cores.rend());
    }
    if (size_t(rank) >= cores.size() || cores.size() < size_t(want) + 4 || std::find(taken.begin(), taken.end(), rank) != taken.end())
        return;
    taken.push_back(rank);
    const BYTE core = cores[size_t(rank)];
    std::vector<ULONG> others;
    ULONG mine = 0;
    for (const Cpu& c : cpus)
    {
        bool reserved = false;
        for (const int r : taken)
            reserved |= c.core == cores[size_t(r)];
        if (!reserved)
            others.push_back(c.id);
        else if (c.core == core && !mine)
            mine = c.id;
    }
    SetProcessDefaultCpuSets(GetCurrentProcess(), others.data(), ULONG(others.size()));
    SetThreadSelectedCpuSets(GetCurrentThread(), &mine, 1);
    Log("cores: rank %d thread on core %u (cpu set %lu), %zu sets left for the other threads", rank, unsigned(core), mine, others.size());
}

static std::atomic<double> g_mark{ -1.0 };
void NoteCodePointer(uint32_t pc)
{
    static const uint32_t at = getenv("GT4_SPEED_PC") ? uint32_t(strtoul(getenv("GT4_SPEED_PC"), nullptr, 16)) : 0;
    if (at && pc == at && g_mark.load() < 0.0)
        g_mark = GameSeconds();
}
double MarkSeconds() { return g_mark.load(); }
void ClockWaitBegin()
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    if (g_clockWaits.load(std::memory_order_relaxed) == 0)
        g_clockWaitSince.store(t.QuadPart, std::memory_order_release);
    g_clockWaits.fetch_add(1, std::memory_order_acq_rel);
}
void ClockWaitEnd() { g_clockWaits.fetch_sub(1, std::memory_order_acq_rel); }

void KernelInit()
{
    g_idleEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    // the main thread (the one that runs the start-up sequence) is thread 1, running
    KLock lock;
    Thread t;
    t.id = g_nextThread++;
    t.status = kRun;
    t.priority = t.initPriority = 1;
    t.event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &t.host, 0, FALSE, DUPLICATE_SAME_ACCESS);
    g_threads[t.id] = t;
    g_current = t.id;
    CloseHandle(hal::CreateGameThread(1u << 20, TimerThread, nullptr));
    DmacStart();
}

void KernelDescribe()
{
    Log("kernel: lock held by host thread %lu for %llu ms (describing from %lu)", DWORD(g_owner), g_owner ? GetTickCount64() - g_ownerSince : 0ull,
        GetCurrentThreadId());
    for (int n = 0; n < 256; n++)
        if (g_syscallCount[n] > 1000)
            Log("kernel: syscall %d (0x%02X) called %u times, last from %08X", n, n, uint32_t(g_syscallCount[n]), g_lastCaller[n]);
    KLock lock;
    Log("kernel: current thread %d, %zu threads, %zu semaphores, intc mask %08X", g_current, g_threads.size(), g_semas.size(), g_intcMask);
    for (auto& [id, t] : g_threads)
    {
        Log("kernel:   thread %d (host %lu) status %d prio %d wait %d/%d func %08X", id, t.host ? GetThreadId(t.host) : 0ul, t.status, t.priority, t.waitType, t.waitId, t.func);
        if (!t.host || SuspendThread(t.host) == DWORD(-1))
            continue;
        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        if (GetThreadContext(t.host, &ctx))
        {
            // eip, then words on the stack that look like return addresses into the executable
            char line[1400];
            int n = snprintf(line, sizeof line, "eip %08lX stack", DWORD(CtxIp(ctx)));
            const uint32_t* sp = reinterpret_cast<const uint32_t*>(uintptr_t(CtxSp(ctx)));
            MEMORY_BASIC_INFORMATION mbi;
            VirtualQuery(sp, &mbi, sizeof mbi);
            const uint32_t* top = reinterpret_cast<const uint32_t*>(static_cast<const char*>(mbi.BaseAddress) + mbi.RegionSize);
            for (int found = 0; sp < top && found < 120 && n < int(sizeof line) - 12; sp++)
                if (*sp >= 0x60001000 && *sp < 0x64000000)
                {
                    n += snprintf(line + n, sizeof line - n, " %08X", *sp);
                    found++;
                }
            Log("kernel:     %s", line);
        }
        ResumeThread(t.host);
#if GT4_SPECII
        gt4s_describe_host(GetThreadId(t.host));
#endif
    }
}

KernelSnapshot GetKernelSnapshot()
{
    KernelSnapshot s{};
    s.vsyncs = g_vsyncs.load(std::memory_order_relaxed);
    s.clockWaits = uint64_t(std::max(0, g_clockWaits.load(std::memory_order_relaxed)));
    s.clockHolds = g_clockHoldCount.load(std::memory_order_relaxed);
    s.dmacPending = DmacPending();
    KLock lock;
    s.currentTid = g_current;
    s.intcMask = g_intcMask;
    s.pendingIntc = g_pendingIntc;
    s.semaCount = g_semas.size();
    s.threads.reserve(g_threads.size());
    for (const auto& [id, t] : g_threads)
    {
        ThreadSnapshot ts{};
        ts.id = id;
        ts.status = t.status;
        ts.priority = t.priority;
        ts.waitType = t.waitType;
        ts.waitId = t.waitId;
        ts.func = t.func;
        ts.hostTid = t.host ? uint32_t(GetThreadId(t.host)) : 0u;
        s.threads.push_back(ts);
    }
    return s;
}
}
