// The EE DMA controller, natively (docs/ARCHITECTURE.md, "HAL").
//
// The game starts a transfer by writing a channel's CHCR with STR set (into the register window,
// src/hal/memory.h) and then polls CHCR or waits for the DMAC interrupt. Like the hardware, a
// device thread here runs beside the CPU: it watches the channels, walks each started transfer
// (normal or source-chain mode), hands the data to the device on that channel (the GIF path to
// the GS back end; VIF1 to the VIF unpacker) and completes it: STR clear, D_STAT CIS set, DMAC
// handlers run.
#include "hal/low_memory.h"
#include "hal/game_abi.h"
#include "hal/dmac.h"

#include <windows.h>

#include <atomic>
#include <mutex>
#include <cstdio>
#include <cstring>
#include <vector>

#include "hal/gif.h"
#include "hal/vu0.h"
#include "hal/gs.h"
#include "hal/kernel.h"
#include "hal/memory.h"
#include "host/log.h"

#if GT4_SPECII
extern "C" uint8_t* gt4s_low_ram(uint32_t pa); // src/specii/rt/interp.c
#endif

namespace
{
constexpr uint32_t kChannelBase[10] = { 0x10008000, 0x10009000, 0x1000A000, 0x1000B000, 0x1000B400,
                                        0x1000C000, 0x1000C400, 0x1000C800, 0x1000D000, 0x1000D400 };
constexpr uint32_t CHCR = 0x00, MADR = 0x10, QWC = 0x20, TADR = 0x30;

volatile uint32_t& Reg(uint32_t address) { return *reinterpret_cast<volatile uint32_t*>(uintptr_t(address)); }

// A DMA address: main RAM (any mirror), or scratchpad when bit 31 (SPR) is set.
const uint8_t* Source(uint32_t address, bool spr)
{
    if (spr || (address & 0x70000000) == 0x70000000)
        return reinterpret_cast<const uint8_t*>(uintptr_t(hal::kScratchpad + (address & 0x3FF0)));
    address = hal::RamPhys(address) & ~15u;
#if GT4_SPECII
    // The RAM below the executable (0x80000-0xFFFFF), which Spec II leaves free: the Rygar Edition's
    // headlights keep their GIF packets there. The interpreter, which runs a mod's code, holds it.
    if (const uint8_t* low = gt4s_low_ram(address))
        return low;
#endif
    if (address < hal::kRamFirst)
        return nullptr; // the code region: never a DMA source in this build
    return reinterpret_cast<const uint8_t*>(uintptr_t(address));
}

// A chain's tag. At start-up the game sends channels 0 and 1 a packet it built on its stack, here a host thread's and
// outside the game's RAM: wrapped at 32 MB like other addresses it named some other place each start, mostly below the RAM
// (the chain stops, which does no harm), but at times the heap, whose bytes then ran as DMA tags and VIF commands: a start
// in some dozens stayed black. So a tag outside the RAM is none.
const uint8_t* TagSource(uint32_t address)
{
    if ((address & 0x70000000) != 0x70000000 && (address & 0x0FFFFFFF) >= hal::GuestRamSize())
        return nullptr;
    return Source(address, false);
}

// The data a tag refers to. The EE code region is not mapped in this build, so a transfer from
// below it (GT4 uploads a movie texture from a null frame pointer while no movie plays) reads as
// zeros: the quadwords still go out, which keeps the GIF packet stream in step as on hardware.
const uint8_t* DataSource(uint32_t address, bool spr)
{
    if (const uint8_t* p = Source(address, spr))
        return p;
    static const uint8_t zeros[0x10000 * 16] = {};
    static bool told;
    if (!told)
    {
        told = true;
        Log("dmac: transfer from unmapped %08X reads as zeros", address);
    }
    return zeros;
}

// The REF'd blocks of the VIF1 chain in flight, in walk order, and how many the walker has passed.
// The hardware consumes a chain within a few milliseconds; the walker here runs the VU1 programs
// as it goes and can lag tens of milliseconds behind the kick. On the way from the GT Mode map to
// Home or GT Auto the game inflates the next screen's data over model packets the last chain still
// REFs (fine on the console, where that chain is long done), and VIF1 decoded the new bytes as
// VIFcodes: garbage draws, then a 20-second stall on interrupts nobody acknowledged. Loads that
// would overwrite a block the walker has yet to reach wait for it (gt4_dmac_wait_refs).
struct RefRange { uint32_t lo, hi; };
constexpr int kMaxRefs = 16384;
RefRange g_refs[kMaxRefs];
std::atomic<int> g_refCount{ 0 }, g_refDone{ 0 };
// The last local -> host transfers (GS readbacks) written to memory, by sequence number, for
// gt4_dmac_wait_readback: a game that reads back in one frame's display list and uses the bytes a
// frame later relies on the PS2's DMA having run by then, which this DMA thread need not have.
struct ReadbackDone { uint32_t lo, hi; };
ReadbackDone g_rbDone[16];
std::atomic<uint32_t> g_rbSeq{ 0 };

// The REF / REFS / REFE blocks of the chain at tadr, in the order RunChannelLocked walks them.
void CollectRefs(uint32_t tadr, int sp, bool tie)
{
    uint32_t stack[2];
    int n = 0;
    for (int guard = 0; guard < 1 << 20 && n < kMaxRefs; guard++)
    {
        const uint8_t* tagp = TagSource(tadr);
        if (!tagp)
            break;
        uint64_t tag;
        memcpy(&tag, tagp, 8);
        const uint32_t qwc = uint32_t(tag & 0xFFFF), addr = uint32_t((tag >> 32) & 0x7FFFFFF0);
        bool end = false;
        switch (int((tag >> 28) & 7))
        {
        case 0: g_refs[n++] = { addr, addr + qwc * 16 }; end = true; break;
        case 1: tadr += 16 + qwc * 16; break;
        case 2: tadr = addr; break;
        case 3: case 4: g_refs[n++] = { addr, addr + qwc * 16 }; tadr += 16; break;
        case 5: if (sp < 2) stack[sp++] = tadr + 16 + qwc * 16; tadr = addr; break;
        case 6: if (sp > 0) tadr = stack[--sp]; else end = true; break;
        case 7: end = true; break;
        }
        if (end || (((tag >> 31) & 1) && tie))
            break;
    }
    g_refDone.store(0, std::memory_order_relaxed);
    g_refCount.store(n, std::memory_order_release);
}

std::atomic<bool> g_run{ true };
std::atomic<uint64_t> g_transfers{ 0 };
std::atomic<bool> g_vif1AtIrq{ false }; // VIF1's chain stopped at an interrupt tag: before a readback (GsLampFinish)

// GIF arbitration between PATH2 (VIF1 DIRECT) and PATH3 (channel 2). PATH2 has priority at packet
// boundaries, and GT4 leans on it: a VIF1 interrupt (FLUSH with the i bit) has the handler send
// the next texture through PATH3, and once it lands the game resumes VIF1, whose draws use it. The
// completion handler may already start the following texture's transfer before that resume; on the
// hardware the resumed draws win the GIF, so here a PATH3 transfer started after the awaited one
// completed is held until VIF1 stalls again or its transfer ends.
std::atomic<bool> g_vifStalled{ false }, g_path3Held{ false };
// GT4_LAZY_FLUSH=0: what the DMA thread has staged goes to the VU1 thread at every channel's end
// and VIF1 interrupt. In a race VIF1 stops at some 65,000 interrupts a second, a GIF upload runs
// in each, and every one was a hand-over of its own (the lock, often a wake-up): 11% of a VIF1
// chain's walk, which the game waits for. Now the GIF's ends inside a VIF1 stall leave it staged,
// the stall does not hand over at once, and DmacIdle does after 64 idle rounds. Order is kept:
// one stage, one ring.
const bool g_lazyFlush = !(getenv("GT4_LAZY_FLUSH") && atoi(getenv("GT4_LAZY_FLUSH")) == 0);

void Deliver(int channel, const uint8_t* data, uint32_t qwc)
{
    if (!data || !qwc)
        return;
    switch (channel)
    {
    case 0: hal::Vif0Data(data, qwc); break;
    case 1: hal::Vif1Data(data, qwc); break;
    case 2: hal::GifPath3(data, qwc); break;
    default: break; // IPU, SIF, SPR: not yet
    }
}

void RunChannelLocked(int ch);
std::atomic<bool> g_chBusy[10];
#if GT4_SPECII
void Ch0Service();
#endif
// One walker per channel: the DMA thread and a stalled channel's service loop both start
// transfers, and two of them on one chain would interleave its packets.
void RunChannel(int ch)
{
#if GT4_SPECII
    if (ch == 0)
    {
        Ch0Service();
        return;
    }
#endif
    if (g_chBusy[ch].exchange(true))
        return;
    if (Reg(kChannelBase[ch] + CHCR) & 0x100)
    {
        static const bool sum = getenv("GT4_WAIT_SUM") != nullptr;
        if (sum && ch == 1)
        {
            hal::WaitLog walk("VIF1 transfer walked (all of it)", false);
            RunChannelLocked(ch);
        }
        else
            RunChannelLocked(ch);
    }
    g_chBusy[ch] = false;
}

void RunChannelLocked(int ch)
{
    const uint32_t base = kChannelBase[ch];
    const uint32_t chcr = Reg(base + CHCR);
    if (ch == 1)
        g_vif1AtIrq = false;
    const int mode = (chcr >> 2) & 3;
    const bool tte = (chcr >> 6) & 1;
    // whether this PATH3 transfer uploads a texture: GifPath3 counts its IMAGE data as it queues it
    bool atIrq = false;
    const bool watchUploads = ch == 2 && g_vifStalled;
    const uint64_t uploadsBefore = watchUploads ? hal::GifPath3Images() : 0;
    if (ch == 1 && (Reg(0x10003C00) & 0x800000)) // VIF1 STAT.FDR: the GS's local -> host data comes back to memory
    {
        const uint32_t qwc = Reg(base + QWC) & 0xFFFF;
        uint8_t* dst = const_cast<uint8_t*>(Source(Reg(base + MADR), false));
        // GT4_RB_FAST: a rectangle read before, all of which the renderer has drawn, is served from that with the DMA
        // thread's own copy of the transfer registers, without waiting for the VU1 and GS threads to drain (Hong Kong's
        // lights, some 600 a second, 0.1 ms each). 0: always drained; 2: both, compared (logged when they differ).
        static const int fastMode = getenv("GT4_RB_FAST") ? atoi(getenv("GT4_RB_FAST")) : 1;
        uint64_t trx[3];
        bool done = false;
        std::vector<uint8_t> fast;
        const bool known = fastMode && dst && hal::GifTrxRegs(trx);
        static unsigned unknown = 0;
        unknown += fastMode == 2 && !known;
        if (known)
        {
            if (fastMode == 2)
                fast.resize(size_t(qwc) * 16), fast.resize(hal::GsReadbackDrawnOnly(trx, fast.data(), qwc) ? fast.size() : 0);
            else
                done = hal::GsReadbackDrawnOnly(trx, dst, qwc);
        }
        static const bool rbLog = getenv("GT4_RB_LOG") != nullptr;
        if (!done)
        {
            LARGE_INTEGER d0{}, d1{};
            if (rbLog)
                QueryPerformanceCounter(&d0);
            // (GsReadback drains the GS queues itself, or answers the light flares' test ahead: LampTest)
            if (rbLog)
            {
                // GT4_RB_LOG: the time the DMA thread waits for the VU1 and GS queues to drain before a readback
                static LARGE_INTEGER f{};
                static double ms = 0;
                static unsigned n = 0;
                static ULONGLONG next = GetTickCount64() + 5000;
                if (!f.QuadPart)
                    QueryPerformanceFrequency(&f);
                QueryPerformanceCounter(&d1);
                ms += double(d1.QuadPart - d0.QuadPart) * 1000.0 / double(f.QuadPart), n++;
                if (GetTickCount64() >= next)
                    next += 5000, Log("rblog: %u drains before readbacks, %.0f ms in 5 s", n, ms), ms = 0, n = 0;
            }
            if (dst)
                hal::GsReadback(dst, qwc);
            if (fastMode == 2 && dst)
            {
                static unsigned same = 0, differ = 0, none = 0;
                static ULONGLONG next = GetTickCount64() + 5000;
                if (fast.empty())
                {
                    if (static int told = 0; known && (told++ % 300) == 0)
                        Log("rbfast: not served: bitbltbuf %llX trxpos %llX trxreg %llX", (unsigned long long)trx[0], (unsigned long long)trx[1], (unsigned long long)trx[2]);
                    none++;
                }
                else if (memcmp(fast.data(), dst, fast.size()) == 0)
                    same++;
                else if (differ++ < 10)
                    Log("rbfast: DIFFERS (bitbltbuf %llX trxpos %llX trxreg %llX, qwc %u)", (unsigned long long)trx[0], (unsigned long long)trx[1], (unsigned long long)trx[2], qwc);
                if (GetTickCount64() >= next)
                    next += 5000, Log("rbfast: %u the same, %u differ, %u not served fast (5 s; %u with the registers unknown)", same, differ, none, unknown), same = differ = none = unknown = 0;
            }
        }
        if (dst)
        {
            const uint32_t seq = g_rbSeq.load(std::memory_order_relaxed);
            g_rbDone[seq & 15] = { hal::RamPhys(Reg(base + MADR)) & ~15u, (hal::RamPhys(Reg(base + MADR)) & ~15u) + qwc * 16 };
            g_rbSeq.store(seq + 1, std::memory_order_release);
        }
        Reg(base + MADR) += qwc * 16;
        Reg(base + QWC) = 0;
    }
    else if (mode == 0) // normal
    {
        Deliver(ch, DataSource(Reg(base + MADR), false), Reg(base + QWC) & 0xFFFF);
        Reg(base + MADR) += (Reg(base + QWC) & 0xFFFF) * 16;
        Reg(base + QWC) = 0;
    }
    else if (mode == 1) // source chain
    {
        uint32_t tadr = Reg(base + TADR);
        uint32_t stack[2];
        int sp = (chcr >> 4) & 3;
        if (Reg(base + QWC) & 0xFFFF) // a transfer left over before the first tag
        {
            Deliver(ch, Source(Reg(base + MADR), false), Reg(base + QWC) & 0xFFFF);
            Reg(base + QWC) = 0;
        }
        if (ch == 1)
            CollectRefs(tadr, sp, (chcr >> 7) & 1), hal::Vif1Chain(true);
        for (int guard = 0; guard < 1 << 20; guard++)
        {
            const uint8_t* tagp = TagSource(tadr);
            if (!tagp)
            {
                Log("dmac: channel %d tag address %08X outside RAM, stopping", ch, tadr);
                break;
            }
            uint64_t tag;
            memcpy(&tag, tagp, 8);
            const uint32_t qwc = uint32_t(tag & 0xFFFF);
            const int id = int((tag >> 28) & 7);
            const bool irq = (tag >> 31) & 1;
            const uint32_t addr = uint32_t((tag >> 32) & 0x7FFFFFF0);
            const bool spr = (tag >> 63) & 1;
            Reg(base + CHCR) = (Reg(base + CHCR) & 0xFFFF) | uint32_t(tag & 0xFFFF0000);
            if (tte && ch == 1)
                hal::Vif1Tag(tagp + 8); // the tag's upper half goes to the VIF as two VIFcodes
#if GT4_SPECII
            if (tte && ch == 0)
                hal::Vif0Words(reinterpret_cast<const uint32_t*>(tagp + 8), 2);
#endif
            bool end = false;
            const bool isRef = id == 0 || id == 3 || id == 4;
            if (ch == 1 && isRef)
                hal::Vif1RefSource(addr, qwc); // a model's data: the identity of the VU1 batches it feeds
            switch (id)
            {
            case 0: Deliver(ch, DataSource(addr, spr), qwc); end = true; break;                  // refe
            case 1: Deliver(ch, tagp + 16, qwc); tadr += 16 + qwc * 16; break;               // cnt
            case 2: Deliver(ch, tagp + 16, qwc); tadr = addr; break;                         // next
            case 3: case 4: Deliver(ch, DataSource(addr, spr), qwc); tadr += 16; break;          // ref, refs
            case 5: // call
                Deliver(ch, tagp + 16, qwc);
                if (sp < 2)
                    stack[sp++] = tadr + 16 + qwc * 16;
                tadr = addr;
                break;
            case 6: // ret
                Deliver(ch, tagp + 16, qwc);
                if (sp > 0)
                    tadr = stack[--sp];
                else
                    end = true;
                break;
            case 7: Deliver(ch, tagp + 16, qwc); end = true; break;                          // end
            }
            if (ch == 1 && isRef)
                g_refDone.fetch_add(1, std::memory_order_release);
            if (end || (irq && ((chcr >> 7) & 1)))
            {
                atIrq = ch == 1 && !end;
                break;
            }
        }
        if (ch == 1)
            g_refCount.store(0, std::memory_order_release), hal::Vif1Chain(false);
        Reg(base + TADR) = tadr;
        Reg(base + QWC) = 0;
    }
    else
    {
        Log("dmac: channel %d interleave mode not supported, completing", ch);
    }
    if (watchUploads && hal::GifPath3Images() != uploadsBefore)
        g_path3Held = true; // a texture landed: the stalled draws come first
    if (ch == 1)
        g_path3Held = false;
    // (a GIF transfer run while VIF1 waits at an interrupt: VIF1's own end hands it over, or DmacIdle)
    if (!(g_lazyFlush && ch == 2 && g_vifStalled))
        hal::VuStageFlush();
    Reg(base + CHCR) &= ~0x100u; // STR off: the game's polls see it done
    hal::DmacStatusRaise(1u << ch);     // CIS
    g_transfers++;
    hal::RaiseDmac(ch);
    if (atIrq)
        g_vif1AtIrq = true;
}

DWORD WINAPI DmacThread(void*)
{
    hal::DmaThreadHere();
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    hal::BusyThread();
    unsigned idle = 0;
    while (g_run)
    {
        bool any = false;
        for (int ch = 0; ch < 10; ch++)
        {
            if (ch == 2 && (g_path3Held || (Reg(kChannelBase[1] + CHCR) & 0x100)))
                continue; // PATH2 first: a VIF1 transfer started meanwhile runs before this one
            if (ch == 3 || ch == 4)
                continue; // fromIPU / toIPU: src/hal/ipu.cpp moves their data as the IPU consumes and produces it
            if (Reg(kChannelBase[ch] + CHCR) & 0x100)
            {
                RunChannel(ch);
                any = true;
            }
        }
        // a chain stopped for the light flares' test, its handler and PATH3's run: no wait for the GS
        if (!any && g_vif1AtIrq && !hal::DmacPending() && !(Reg(kChannelBase[2] + CHCR) & 0x100))
        {
            g_vif1AtIrq = false;
            hal::GsLampFinish();
        }
        // spin briefly after activity, then sleep: transfers come in bursts each frame
        if (any)
            idle = 0;
        else
            hal::DmacIdle(idle);
    }
    return 0;
}
}

namespace
{
// GT4_DMA_NUDGE=0: the DMA thread, idle, finds a transfer the game started at its next 100 us
// timer only. Hong Kong's game thread waited for VIF1 0.63 ms a view (Capri 0.42): its lights'
// readbacks each start and end a transfer of their own.
const bool g_nudgeOn = !(getenv("GT4_DMA_NUDGE") && atoi(getenv("GT4_DMA_NUDGE")) == 0);
const HANDLE g_nudge = CreateEventW(nullptr, FALSE, FALSE, nullptr);
std::atomic<bool> g_dmaAsleep{ false };
}
extern "C" void GT4_GAME_ABI gt4_dma_nudge(void) { hal::DmacNudge(); }
namespace hal
{
bool DmacLazyFlush() { return g_lazyFlush; }
void DmacNudge()
{
    if (g_nudgeOn && g_dmaAsleep.load(std::memory_order_seq_cst))
        SetEvent(g_nudge);
}
void DmacStart()
{
    CloseHandle(hal::CreateGameThread(1u << 20, DmacThread, nullptr));
}
void DmacIdle(unsigned& spins)
{
    // (some 0.3 ms: past it the timer below oversleeps, half a millisecond and more on a race picture that takes
    // two; at 2000 uncapped races at scale 1 lost a fifth of their pictures to it)
    static const unsigned most = getenv("GT4_DMA_SPINS") ? unsigned(atoi(getenv("GT4_DMA_SPINS"))) : 20000;
    if (g_lazyFlush && spins == 64)
        hal::VuStageFlush(); // (some microseconds with nothing to do: what is staged goes to the VU1 thread)
    // in a race: awake for up to a millisecond. The "100 us" timer below wakes after some 0.6 ms, and a
    // picture's display list stops some 170 times for a texture: each wait past the first spins cost that
    static const int64_t awake = int64_t((getenv("GT4_DMA_AWAKE") ? atof(getenv("GT4_DMA_AWAKE")) : 1.0) * 1e6);
    thread_local int64_t since = 0;
    if (++spins <= most)
    {
        since = 0;
        YieldProcessor();
        return;
    }
    if (const int64_t now = std::chrono::steady_clock::now().time_since_epoch().count(); awake && now - HfrRaceAt() < 100000000)
    {
        if (!since)
            since = now;
        if (now - since < awake)
        {
            for (int i = 0; i < 8; i++)
                YieldProcessor();
            return;
        }
    }
    if (g_lazyFlush)
        hal::VuStageFlush(); // (never asleep with something staged, whatever GT4_DMA_SPINS is)
    thread_local HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    LARGE_INTEGER due;
    due.QuadPart = -1000; // 100 us, relative
    if (timer && SetWaitableTimerEx(timer, &due, 0, nullptr, nullptr, nullptr, 0))
    {
        // or at once when the game waits for a transfer or a handler restarts one (DmacNudge)
        if (g_nudgeOn)
        {
            const HANDLE both[2] = { g_nudge, timer };
            g_dmaAsleep.store(true, std::memory_order_seq_cst);
            WaitForMultipleObjects(2, both, FALSE, INFINITE);
            g_dmaAsleep.store(false, std::memory_order_relaxed);
            CancelWaitableTimer(timer);
        }
        else
            WaitForSingleObject(timer, INFINITE);
    }
    else
        Sleep(0);
}
uint64_t DmacTransfers() { return g_transfers; }
bool DmacPath3Held() { return g_path3Held; }
void DmacVif1Stall(bool stalled)
{
    if (stalled)
        g_path3Held = false; // VIF1 waits for PATH3 again
    g_vifStalled = stalled;
}
bool DmacServiceOthers(int stalled)
{
    bool ran = false;
    for (int ch = 0; ch < 10; ch++)
    {
        if (ch == stalled || ch == 3 || ch == 4 || !(Reg(kChannelBase[ch] + CHCR) & 0x100))
            continue;
        if (ch == 2 && g_path3Held)
        {
            // The handler that restarted the GIF may be about to resume VIF1 as well (it does
            // both under the kernel lock): once it has finished, a VIF1 still stalled is waiting
            // for this very transfer (its IRQ tag is what resumes VIF1), so it must run.
            hal::KernelBarrier();
            if (Reg(0x10003C10) & 8u)
                continue;
            g_path3Held = false;
        }
        RunChannel(ch);
        ran = true;
    }
    return ran;
}
void DmacComplete(int ch)
{
    if (ch != 3 && ch != 4) // the IPU module keeps those channels' registers (src/hal/ipu.cpp) and has cleared STR
        Reg(kChannelBase[ch] + CHCR) &= ~0x100u;
    hal::DmacStatusRaise(1u << ch);
    g_transfers++;
    RaiseDmac(ch);
}
}

// The GS readbacks written to memory so far (a count), and a wait (at most a second) until one
// since that count has written the byte at addr. GT4's race loading screen reads its two field
// buffers back in two frames' display lists and hands them to its converter thread the frame after:
// the second readback could land just after the hand-off, and the picture came out as noise.
extern "C" uint32_t GT4_GAME_ABI gt4_dmac_readback_seq()
{
    return g_rbSeq.load(std::memory_order_acquire);
}
extern "C" void GT4_GAME_ABI gt4_dmac_wait_readback(uint32_t since, uint32_t addr)
{
    addr = hal::RamPhys(addr);
    const ULONGLONG start = GetTickCount64();
    for (unsigned spins = 0;;)
    {
        hal::KernelPoll();
        const uint32_t n = g_rbSeq.load(std::memory_order_acquire);
        for (uint32_t k = n - since > 16 ? n - 16 : since; k != n; k++)
            if (addr >= g_rbDone[k & 15].lo && addr < g_rbDone[k & 15].hi)
                return;
        if (GetTickCount64() - start > 1000)
        {
            static bool logged = false;
            if (!logged)
                Log("dmac: waited a second for a readback into %08X; going ahead (%u since)", addr, n - since);
            logged = true;
            return;
        }
        hal::DmacIdle(spins);
    }
}

// Waits (at most a second) while the VIF1 chain in flight still has to read a block in [lo, hi).
// The walker may be stalled on a VIF1 interrupt whose handler only runs at this game thread's next
// kernel call, so the wait takes pending interrupts as it goes.
extern "C" void GT4_GAME_ABI gt4_dmac_wait_refs(uint32_t lo, uint32_t hi)
{
    const ULONGLONG start = GetTickCount64();
    for (unsigned spins = 0;;)
    {
        hal::KernelPoll();
        const int n = g_refCount.load(std::memory_order_acquire);
        bool pending = false;
        for (int k = g_refDone.load(std::memory_order_acquire); k < n && !pending; k++)
            pending = g_refs[k].lo < hi && g_refs[k].hi > lo;
        if (!pending)
            return;
        if (GetTickCount64() - start > 1000)
        {
            static bool logged = false;
            if (!logged)
                Log("dmac: a load into %08X-%08X waited a second for the VIF1 chain to pass it; going ahead (ref %d of %d, vif1 stat %08X stalled %d, ch1 chcr %08X, tid %lu)", lo, hi, g_refDone.load(), n, Reg(0x10003C00), int(g_vifStalled.load()), Reg(0x10009000), GetCurrentThreadId());
            logged = true;
            return;
        }
        hal::DmacIdle(spins);
    }
}

#if GT4_SPECII
// Channel 0 (VIF0) in the Spec II build. Spec II's own VU0 code sends chains whose UNPACKs carry
// the i bit: VIF0 stops at each, the game polls STAT, runs a VU0 program over the data and writes
// FBRST.STC, then polls again for the next batch, and after the last starts the next chain at once.
// On the hardware the chain runs to the next stop as fast as the EE can look, so here it runs on
// whichever thread moves it: the game's own stores to CHCR and FBRST (src/specii E_SW_IO,
// gt4_vif0_store), or this DMA thread for a start or resume it sees first. VIF0 only writes VU0
// memory, so running it on the game's thread is safe; the lock keeps one walker.
namespace
{
std::recursive_mutex g_ch0m;
struct Ch0Walk
{
    bool active = false, done = false;
    uint32_t tadr = 0, stack[2] = {};
    int sp = 0;
    bool tte = false, tie = false;
} g_c0;

bool g_c0Ended = false; // (raised once the lock is let go: RaiseDmac takes the kernel's)
void Ch0Finish()
{
    constexpr uint32_t base = 0x10008000u;
    Reg(base + TADR) = g_c0.tadr;
    Reg(base + QWC) = 0;
    Reg(base + CHCR) &= ~0x100u;
    g_c0.active = false;
    g_c0Ended = true;
}

// on to the next stop: an i bit, or the end of the chain
void Ch0Step()
{
    constexpr uint32_t base = 0x10008000u;
    if (hal::Vif0Stalled())
        return;
    for (int guard = 0; g_c0.active && !g_c0.done && guard < 1 << 16; guard++)
    {
        const uint8_t* tagp = Source(g_c0.tadr, false);
        if (!tagp)
        {
            Log("dmac: channel 0 tag address %08X outside RAM, stopping", g_c0.tadr);
            g_c0.done = true;
            break;
        }
        uint64_t tag;
        memcpy(&tag, tagp, 8);
        const uint32_t qwc = uint32_t(tag & 0xFFFF), addr = uint32_t((tag >> 32) & 0x7FFFFFF0);
        const int id = int((tag >> 28) & 7);
        const bool irq = (tag >> 31) & 1, spr = (tag >> 63) & 1;
        Reg(base + CHCR) = (Reg(base + CHCR) & 0xFFFF) | uint32_t(tag & 0xFFFF0000);
        if (g_c0.tte)
            hal::Vif0Words(reinterpret_cast<const uint32_t*>(tagp + 8), 2);
        switch (id)
        {
        case 0: hal::Vif0Data(DataSource(addr, spr), qwc); g_c0.done = true; break;
        case 1: hal::Vif0Data(tagp + 16, qwc); g_c0.tadr += 16 + qwc * 16; break;
        case 2: hal::Vif0Data(tagp + 16, qwc); g_c0.tadr = addr; break;
        case 3: case 4: hal::Vif0Data(DataSource(addr, spr), qwc); g_c0.tadr += 16; break;
        case 5:
            hal::Vif0Data(tagp + 16, qwc);
            if (g_c0.sp < 2)
                g_c0.stack[g_c0.sp++] = g_c0.tadr + 16 + qwc * 16;
            g_c0.tadr = addr;
            break;
        case 6:
            hal::Vif0Data(tagp + 16, qwc);
            if (g_c0.sp > 0)
                g_c0.tadr = g_c0.stack[--g_c0.sp];
            else
                g_c0.done = true;
            break;
        default: hal::Vif0Data(tagp + 16, qwc); g_c0.done = true; break;
        }
        if (irq && g_c0.tie)
            g_c0.done = true;
        if (hal::Vif0Stalled())
            return;
    }
    if (g_c0.active && g_c0.done && !hal::Vif0Stalled())
        Ch0Finish();
}

void Ch0Run();
// Interrupts are raised after the lock is let go: the kernel's lock is taken there, and a handler
// running under it may itself store to FBRST. The DMA thread only tries the lock (the game's
// thread is moving channel 0 then).
void Ch0Service(bool wait)
{
    std::unique_lock lock(g_ch0m, std::defer_lock);
    if (wait)
        lock.lock();
    else if (!lock.try_lock())
        return;
    const unsigned stops = hal::Vif0Stops();
    g_c0Ended = false;
    Ch0Run();
    const bool ended = g_c0Ended, stopped = hal::Vif0Stops() != stops;
    lock.unlock();
    if (stopped)
        hal::RaiseIntc(hal::kIntcVif0);
    if (ended)
    {
        hal::DmacStatusRaise(1u << 0);
        g_transfers++;
        hal::RaiseDmac(0);
    }
}
void Ch0Service() { Ch0Service(false); }

void Ch0Run()
{
    constexpr uint32_t base = 0x10008000u;
    if (g_c0.active)
    {
        if (hal::Vif0Stalled() && (Reg(0x10003810u) & 8u))
            hal::Vif0Resume();
        Ch0Step();
        return;
    }
    const uint32_t chcr = Reg(base + CHCR);
    if (!(chcr & 0x100u))
        return;
    if (hal::Vif0Stalled() && (Reg(0x10003810u) & 8u))
        hal::Vif0Resume(); // (a stop left from a transfer that ended at its i bit)
    static const bool vif0Log = getenv("GT4_VIF0_LOG") != nullptr;
    if (vif0Log)
        Log("dmac: channel 0 chcr %08X madr %08X qwc %u tadr %08X", chcr, Reg(base + MADR), Reg(base + QWC) & 0xFFFF, Reg(base + TADR));
    g_c0 = {};
    g_c0.active = true;
    const uint32_t qwc = Reg(base + QWC) & 0xFFFF;
    if (((chcr >> 2) & 3) == 1) // chain
    {
        g_c0.tadr = Reg(base + TADR);
        g_c0.sp = (chcr >> 4) & 3;
        g_c0.tte = (chcr >> 6) & 1;
        g_c0.tie = (chcr >> 7) & 1;
        if (qwc)
            hal::Vif0Data(Source(Reg(base + MADR), false), qwc);
    }
    else
    {
        hal::Vif0Data(DataSource(Reg(base + MADR), false), qwc);
        Reg(base + MADR) += qwc * 16;
        g_c0.tadr = Reg(base + TADR);
        g_c0.done = true;
    }
    Reg(base + QWC) = 0;
    Ch0Step();
}
}

// The game stored to a VIF0 register or to channel 0's CHCR (src/specii E_SW_IO)
extern "C" void GT4_GAME_ABI gt4_vif0_store(uint32_t addr)
{
    if (addr == 0x10003810u || addr == 0x10008000u)
        Ch0Service(true);
}
#endif
