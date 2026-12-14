// The EE's IPU (MPEG-2 macroblock decoder) as a device: its registers (0x10002000-0x1000203F) and
// FIFOs (out 0x10007000, in 0x10007010), DMA channels 3 (fromIPU) and 4 (toIPU), and a thread that
// runs each command on the decoder core (src/hal/ipu_core.cpp) while the game polls BUSY.
//
// The game's code reads and writes those addresses directly, so the two pages are mapped no-access
// and a vectored exception handler performs each access: it decodes the faulting instruction (the
// few forms compiled code uses on them: mov, cmp, test, and, movzx, SSE moves), does the register
// access, sets the result register or flags, and steps past it. clang splits a 128-bit FIFO store
// into four 32-bit ones in any lane order, so a FIFO qword moves once all four lanes have.
#include "hal/low_memory.h"
#include "hal/game_abi.h"
#include <algorithm>
#include <vector>
#include "hal/ipu.h"

#include <windows.h>
#include <tlhelp32.h>
#include <map>
#include <intrin.h>

#include <atomic>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <utility>

#include "hal/dmac.h"
#include "hal/ipu_core.h"
#include "hal/kernel.h"
#include "hal/memory.h"
#include "host/log.h"

namespace
{
constexpr uint32_t kRegs = 0x10002000, kFifo = 0x10007000, kDmacCtl = 0x1000E000, kChanPage = 0x1000B000;
constexpr uint32_t kCh3 = 0x1000B000, kCh4 = 0x1000B400;
constexpr uint32_t CHCR = 0x00, MADR = 0x10, QWC = 0x20, TADR = 0x30;

struct Qword
{
    uint8_t b[16];
};

std::mutex g_mutex; // FIFOs, channel state, register shadows
std::condition_variable g_cv;    // the IPU thread, mid-command, waiting for input or for room
std::condition_variable g_cmdCv; // the IPU thread, idle, waiting for a command
int g_cvWaiters = 0;             // under g_mutex
void Notify()
{
    if (g_cvWaiters)
        g_cv.notify_all();
}
std::deque<Qword> g_in, g_out; // 8 qwords each on the hardware
std::atomic<bool> g_busy{ false };
uint32_t g_execCmd = 0;       // the command running, and since when: the stall warnings
extern std::atomic<uint32_t> g_dmacCtl[0x1000 / 4];
uint64_t g_execStart = 0;
std::atomic<bool> g_run{ true };
uint32_t g_cmdPending = 0;
std::atomic<bool> g_hasCmd{ false };
uint32_t g_result = 0;   // IPU_CMD data after VDEC/FDEC
uint32_t g_ctrlSet = 0;  // the game's IPU_CTRL bits (modes)
uint32_t g_ctrlCore = 0; // the core's status bits, refreshed after each command
uint32_t g_bp = 0, g_top = 0, g_fp = 0;
Qword g_inLatch{}, g_outLatch{};
unsigned g_inLanes = 0, g_outLanes = 0;
hal::ipu::Core* g_core = nullptr;

// Completions (DMA channel ends, the IPU interrupt) go to the kernel from a thread of their own:
// the kernel lock must never be taken while g_mutex is held, since the game's interrupt handlers
// run under the kernel lock and read IPU registers (which take g_mutex)
std::atomic<uint32_t> g_signals{ 0 }; // bit n: DMA channel n ended; bit 31: INTC_IPU
HANDLE g_signalEvent = nullptr;
// A command run inline (on the game's thread, under g_mutex) keeps its completions here; the
// thread hands them to the kernel itself once g_mutex is released, with no other thread woken
thread_local bool t_held = false; // this thread runs a command inline under g_mutex (WriteReg)
thread_local uint32_t t_deferred = 0;
void Signal(uint32_t bits)
{
    // INTC_IPU while the game keeps it masked (libmpeg polls IPU_CTRL instead) would be dropped
    // by the kernel anyway: raising it for each of the 100,000 commands a second costs a thread
    // wake-up apiece
    if ((bits & (1u << 31)) && !hal::IntcEnabled(8))
        bits &= ~(1u << 31);
    if (!bits)
        return;
    if (t_held)
    {
        t_deferred |= bits;
        return;
    }
    g_signals |= bits;
    SetEvent(g_signalEvent);
}
void FlushDeferred() // with g_mutex released
{
    if (const uint32_t bits = std::exchange(t_deferred, 0))
    {
        for (int ch = 3; ch <= 4; ch++)
            if (bits & (1u << ch))
                hal::DmacComplete(ch);
        if (bits & (1u << 31))
            hal::RaiseIntc(8);
    }
}
DWORD WINAPI SignalThread(void*)
{
    for (;;)
    {
        WaitForSingleObject(g_signalEvent, INFINITE);
        const uint32_t bits = g_signals.exchange(0);
        for (int ch = 3; ch <= 4; ch++)
            if (bits & (1u << ch))
                hal::DmacComplete(ch);
        if (bits & (1u << 31))
            hal::RaiseIntc(8);
    }
}

// Channels 3 and 4 share one page (0x1000B000), trapped like the IPU's: their registers live in
// this shadow, so a CHCR write is seen as it happens (a stop and a restart between two looks
// would otherwise go unnoticed)
volatile uint32_t g_chan[0x1000 / 4];
volatile uint32_t& Reg(uint32_t a)
{
    if ((a & 0xFFFFF000u) == kChanPage)
        return g_chan[(a & 0xFFF) / 4];
    return *reinterpret_cast<volatile uint32_t*>(uintptr_t(a));
}

uint8_t* Mem(uint32_t address)
{
    if ((address & 0x70000000) == 0x70000000 || (address & 0x80000000))
        return hal::Ptr(hal::kScratchpad + (address & 0x3FF0));
    return hal::Ptr(hal::RamPhys(address) & ~15u);
}

// --- channel 4 (toIPU), stepped a qword at a time as the input FIFO has room ---
struct Ch4
{
    bool active = false, chain = false, end = false;
    uint32_t madr = 0, qwc = 0, tadr = 0;
} g_ch4;

bool Ch4Next(Qword& q)
{
    for (int guard = 0; guard < 64; guard++)
    {
        // the game stops the channel by clearing STR (libmpeg does, to switch the IPU between the
        // bitstream chain and a colour conversion): drop the cached transfer, and on the next start
        // resume from the registers, which hold where it stopped
        if (g_ch4.active && !(Reg(kCh4 + CHCR) & 0x100))
            g_ch4.active = false;
        if (!g_ch4.active)
        {
            if (!(Reg(kCh4 + CHCR) & 0x100))
                return false;
            const uint32_t chcr = Reg(kCh4 + CHCR);
            g_ch4 = {};
            g_ch4.active = true;
            g_ch4.chain = ((chcr >> 2) & 3) == 1;
            g_ch4.madr = Reg(kCh4 + MADR);
            g_ch4.qwc = Reg(kCh4 + QWC) & 0xFFFF;
            g_ch4.tadr = Reg(kCh4 + TADR);
            // resuming inside a block: the CHCR TAG field holds the tag it came from, and a refe or
            // end block finishes the chain
            const uint32_t lastId = (chcr >> 28) & 7;
            g_ch4.end = !g_ch4.chain || (g_ch4.qwc && (lastId == 0 || lastId == 7));
        }
        if (g_ch4.qwc)
        {
            memcpy(q.b, Mem(g_ch4.madr), 16);
            g_ch4.madr += 16;
            g_ch4.qwc--;
            Reg(kCh4 + MADR) = g_ch4.madr;
            Reg(kCh4 + QWC) = g_ch4.qwc;
            return true;
        }
        if (g_ch4.end)
        {
            g_ch4.active = false;
            Reg(kCh4 + CHCR) &= ~0x100u;
            Signal(1u << 4);
            return false;
        }
        // source chain: next tag (refe/cnt/next/ref/end; call/ret are not used toward the IPU)
        uint64_t tag;
        memcpy(&tag, Mem(g_ch4.tadr), 8);
        const uint32_t qwc = uint32_t(tag & 0xFFFF), id = uint32_t((tag >> 28) & 7), addr = uint32_t((tag >> 32) & 0x7FFFFFF0);
        switch (id)
        {
        case 0: g_ch4.madr = addr; g_ch4.tadr += 16; g_ch4.end = true; break;                  // refe (TADR moves on: a restart reads the next tag)
        case 1: g_ch4.madr = g_ch4.tadr + 16; g_ch4.tadr += 16 + qwc * 16; break;              // cnt
        case 2: g_ch4.madr = g_ch4.tadr + 16; g_ch4.tadr = addr; break;                        // next
        case 3: case 4: g_ch4.madr = addr; g_ch4.tadr += 16; break;                            // ref, refs
        default: g_ch4.madr = g_ch4.tadr + 16; g_ch4.tadr += 16 + qwc * 16; g_ch4.end = true; break; // end (and the rest)
        }
        if ((tag >> 31) & 1 && (Reg(kCh4 + CHCR) >> 7) & 1)
            g_ch4.end = true; // tag IRQ with TIE: stop after this block
        g_ch4.qwc = qwc;
        Reg(kCh4 + TADR) = g_ch4.tadr;
        Reg(kCh4 + MADR) = g_ch4.madr;
        Reg(kCh4 + QWC) = qwc;
        Reg(kCh4 + CHCR) = (Reg(kCh4 + CHCR) & 0xFFFFu) | uint32_t(tag >> 16 & 0xFFFF) << 16;
    }
    return false;
}

// Bits channel 4 can still deliver without the game's help: the rest of the current block, then
// the blocks of the tags ahead, up to the chain's end (walked without moving the channel). An
// inline command must not start unless its data is all here: starved, it would read zeros.
int64_t Ch4Bits(int64_t enough)
{
    if (!g_ch4.active)
    {
        if (!(Reg(kCh4 + CHCR) & 0x100))
            return 0;
        // not loaded yet: what the registers say (Ch4Next loads it the same way)
        const uint32_t chcr = Reg(kCh4 + CHCR);
        int64_t bits = int64_t(Reg(kCh4 + QWC) & 0xFFFF) * 128;
        const uint32_t lastId = (chcr >> 28) & 7;
        if (((chcr >> 2) & 3) != 1 || (bits && (lastId == 0 || lastId == 7)))
            return bits;
        return bits + enough; // rare (just restarted mid-chain): Fetch loads it on demand
    }
    int64_t bits = int64_t(g_ch4.qwc) * 128;
    if (g_ch4.end)
        return bits;
    uint32_t tadr = g_ch4.tadr;
    for (int i = 0; i < 256 && bits < enough; i++)
    {
        uint64_t tag;
        memcpy(&tag, Mem(tadr), 8);
        const uint32_t qwc = uint32_t(tag & 0xFFFF), id = uint32_t((tag >> 28) & 7);
        bits += int64_t(qwc) * 128;
        if (id == 0 || id >= 5 || ((tag >> 31) & 1 && (Reg(kCh4 + CHCR) >> 7) & 1))
            break; // refe/end (or an IRQ tag that stops it)
        switch (id)
        {
        case 1: tadr += 16 + qwc * 16; break;
        case 2: tadr = uint32_t(tag >> 32) & 0x7FFFFFF0; break;
        default: tadr += 16; break;
        }
    }
    return bits;
}

// Moves DMA input into the FIFO while it has room (the hardware DMAC keeps it topped up)
void PumpIn()
{
    Qword q;
    while (g_in.size() < 8 && Ch4Next(q))
        g_in.push_back(q);
}

// --- channel 3 (fromIPU): drains the output FIFO to memory ---
// The transfer's end is signalled only once the command producing it has finished: the hardware's
// IPU goes idle before its last output leaves the FIFO, and libmpeg's next command polls BUSY right
// after the end interrupt (seeing it still set with no input, it would restart the bitstream DMA)
bool g_ch3Pending = false;
void Ch3Done()
{
    Reg(kCh3 + CHCR) &= ~0x100u;
    if (g_busy)
        g_ch3Pending = true;
    else
        Signal(1u << 3);
}
void PumpOut()
{
    while (!g_out.empty() && (Reg(kCh3 + CHCR) & 0x100))
    {
        uint32_t qwc = Reg(kCh3 + QWC) & 0xFFFF;
        if (!qwc)
        {
            Ch3Done();
            break;
        }
        const uint32_t madr = Reg(kCh3 + MADR);
        memcpy(Mem(madr), g_out.front().b, 16);
        g_out.pop_front();
        Reg(kCh3 + MADR) = madr + 16;
        Reg(kCh3 + QWC) = --qwc;
        if (!qwc)
            Ch3Done();
    }
}

bool Fetch(uint8_t out[16])
{
    std::unique_lock lock(g_mutex, std::defer_lock);
    if (!t_held)
        lock.lock();
    for (;;)
    {
        PumpIn();
        if (!g_in.empty())
        {
            memcpy(out, g_in.front().b, 16);
            g_in.pop_front();
            if (!t_held)
                Notify();
            return true;
        }
        { // a stall of over 2 s is worth a warning
            static uint64_t reported;
            if (GetTickCount64() - g_execStart > 2000 && reported != g_execStart)
            {
                reported = g_execStart;
                Log("ipu: %s stalled on %08X: in %u out %u ch4 chcr %08X qwc %u tadr %08X active %d; ch3 chcr %08X qwc %u madr %08X; dstat %08X",
                    "fetch", g_execCmd, unsigned(g_in.size()), unsigned(g_out.size()), Reg(kCh4 + CHCR), Reg(kCh4 + QWC), Reg(kCh4 + TADR),
                    int(g_ch4.active), Reg(kCh3 + CHCR), Reg(kCh3 + QWC), Reg(kCh3 + MADR), uint32_t(g_dmacCtl[4]));
            }
        }
        if (!g_run || t_held)
        {
            return false;
        } // inline: the data was checked beforehand, so this is the end of the stream
        // the game feeds the FIFO by stores or starts channel 4 by writing CHCR (not trapped):
        // look again shortly
        g_cvWaiters++;
        g_cv.wait_for(lock, std::chrono::microseconds(200));
        g_cvWaiters--;
    }
}

void Put(const uint8_t q[16])
{
    std::unique_lock lock(g_mutex, std::defer_lock);
    if (!t_held)
        lock.lock();
    // the usual case (a BDEC's macroblock, a CSC's picture): channel 3 is running with room and
    // nothing is queued ahead, so the qword goes straight to memory
    if (g_out.empty() && (Reg(kCh3 + CHCR) & 0x100))
    {
        uint32_t qwc = Reg(kCh3 + QWC) & 0xFFFF;
        if (qwc)
        {
            const uint32_t madr = Reg(kCh3 + MADR);
            memcpy(Mem(madr), q, 16);
            Reg(kCh3 + MADR) = madr + 16;
            Reg(kCh3 + QWC) = --qwc;
            if (!qwc)
                Ch3Done();
            return;
        }
    }
    for (;;)
    {
        PumpOut();
        if (g_out.size() < 8)
        {
            Qword v;
            memcpy(v.b, q, 16);
            g_out.push_back(v);
            PumpOut();
            if (!t_held)
                Notify();
            return;
        }
        { // a stall of over 2 s is worth a warning
            static uint64_t reported;
            if (GetTickCount64() - g_execStart > 2000 && reported != g_execStart)
            {
                reported = g_execStart;
                Log("ipu: %s stalled on %08X: in %u out %u ch4 chcr %08X qwc %u tadr %08X active %d; ch3 chcr %08X qwc %u madr %08X; dstat %08X",
                    "put", g_execCmd, unsigned(g_in.size()), unsigned(g_out.size()), Reg(kCh4 + CHCR), Reg(kCh4 + QWC), Reg(kCh4 + TADR),
                    int(g_ch4.active), Reg(kCh3 + CHCR), Reg(kCh3 + QWC), Reg(kCh3 + MADR), uint32_t(g_dmacCtl[4]));
            }
        }
        if (!g_run)
            return;
        // the command needs more room than the transfer had: its end can't wait for the command
        // (IDEC's reader restarts channel 3 from the end interrupt, a chunk of the picture at a time)
        if (std::exchange(g_ch3Pending, false))
            Signal(1u << 3);
        g_cvWaiters++;
        g_cv.wait_for(lock, std::chrono::microseconds(200));
        g_cvWaiters--;
    }
}

void Refresh()
{
    g_ctrlCore = g_core->ctrlBits();
    g_bp = g_core->BitPos();
    g_fp = uint32_t(g_core->HeldQwords());
}

DWORD WINAPI IpuThread(void*)
{
    for (;;)
    {
        uint32_t cmd;
        // libmpeg issues commands back to back and polls for each: spin a little before sleeping,
        // since waking a sleeping thread costs more than most commands take
        for (int spin = 0; spin < 20000 && !g_hasCmd; spin++)
            _mm_pause();
        {
            std::unique_lock lock(g_mutex);
            while (g_run && !g_hasCmd)
            {
                PumpOut(); // channel 3 started after output was produced
                g_cmdCv.wait_for(lock, std::chrono::microseconds(500));
            }
            if (!g_run)
                return 0;
            cmd = g_cmdPending;
            g_hasCmd = false;
        }
        g_execCmd = cmd;
        g_execStart = GetTickCount64();
        const uint32_t r = g_core->Execute(cmd); // blocks in Fetch/Put as the hardware stalls
        {
            std::lock_guard lock(g_mutex);
            g_result = r;
            Refresh();
            PumpOut();
        }
        {
            std::lock_guard lock(g_mutex);
            g_busy = false;
            if (std::exchange(g_ch3Pending, false))
                Signal(1u << 3);
        }
        Signal(1u << 31); // INTC_IPU: the command finished
    }
}

// --- register semantics ---
uint32_t ReadReg(uint32_t a)
{
    std::lock_guard lock(g_mutex);
    PumpIn();
    PumpOut();
    { // a command that stays busy for 2 s
        static uint64_t reported;
        if (g_busy && GetTickCount64() - g_execStart > 2000 && reported != g_execStart)
        {
            reported = g_execStart;
            Log("ipu: stuck on %08X: in %u out %u bp %u ch4 chcr %08X qwc %u madr %08X tadr %08X active %d; ch3 chcr %08X qwc %u madr %08X",
                g_execCmd, unsigned(g_in.size()), unsigned(g_out.size()), g_core->BitPos(), Reg(kCh4 + CHCR), Reg(kCh4 + QWC), Reg(kCh4 + MADR),
                Reg(kCh4 + TADR), int(g_ch4.active), Reg(kCh3 + CHCR), Reg(kCh3 + QWC), Reg(kCh3 + MADR));
        }
    }
    const uint32_t busy = g_busy ? 0x80000000u : 0;
    switch (a & 0x3C)
    {
    case 0x00: return g_result;                 // IPU_CMD data
    case 0x04: return busy;                      // IPU_CMD upper word: BUSY
    case 0x10:                                   // IPU_CTRL
        return busy | (g_ctrlSet & 0x00F30000u) | (g_ctrlCore & ~0x80F3000Fu & ~0xF0u) | uint32_t(g_in.size() & 0xF) |
               uint32_t((g_out.size() & 0xF) << 4);
    case 0x20:                                   // IPU_BP: BP, IFC, FP
        return (g_bp & 0x7F) | uint32_t((g_in.size() & 0xF) << 8) | (std::min(g_fp, 2u) << 16);
    case 0x30:                                   // IPU_TOP data (valid when idle)
        if (!g_busy)
            g_top = g_core->Top();
        return g_top;
    case 0x34: return busy;                      // IPU_TOP upper word: BUSY
    default: return 0;
    }
}

void WriteReg(uint32_t a, uint32_t v)
{
    std::lock_guard lock(g_mutex);
    switch (a & 0x3C)
    {
    case 0x00: // IPU_CMD
        if (g_busy)
        {
            Log("ipu: command %08X while busy, dropped", v);
            return;
        }
        if ((v >> 28) == 0 || (v >> 28) == 9)
        {
            // BCLR (which also empties the input FIFO) and SETTH take no time on the hardware: do
            // them here, so BUSY never shows for them. libmpeg polls BUSY right after a BCLR, and
            // BUSY with an empty FIFO is its cue to restart the bitstream DMA.
            if ((v >> 28) == 0)
            {
                g_in.clear();
                g_inLanes = 0;
            }
            g_result = g_core->Execute(v);
            Refresh();
            return;
        }
        if ((v >> 28) == 3 || (v >> 28) == 4 ||
            ((v >> 28) == 2 && (Reg(kCh3 + CHCR) & 0x100) && (Reg(kCh3 + QWC) & 0xFFFF) >= 48 && g_out.empty()))
        {
            // VDEC and FDEC read a few dozen bits and produce no output; BDEC writes one macroblock
            // (48 qwords), run inline only when channel 3 is running with room for all of it. libmpeg issues them by the
            // thousand (FDEC steps through skipped pictures a byte at a time), so a round trip to the
            // IPU thread each would dominate decoding: run them here when the bits are on hand.
            PumpIn();
            // bits on hand: the core's, the FIFO's and what channel 4 can still deliver without the
            // game's help (the rest of its block, and more blocks while the chain has not ended)
            const int64_t need = (v >> 28) == 2 ? 8192 : 1024;
            const int64_t avail = g_core->Buffered() + int64_t(g_in.size()) * 128 + Ch4Bits(need);
            if (avail >= need)
            {
                t_held = true;
                g_result = g_core->Execute(v);
                Refresh();
                Signal(1u << 31); // INTC_IPU: the command finished
                t_held = false;
                return;
            }
        }
        g_busy = true;
        g_cmdPending = v;
        g_hasCmd = true;
        g_cmdCv.notify_all();
        return;
    case 0x10: // IPU_CTRL
        if (v & 0x40000000u) // RST
        {
            g_in.clear();
            g_out.clear();
            g_inLanes = g_outLanes = 0;
            if (!g_busy)
                g_core->Reset();
            Refresh();
        }
        g_ctrlSet = v & 0x0FF30000u;
        if (!g_busy)
            g_core->SetCtrl(v);
        return;
    default:
        return; // BP and TOP are read-only
    }
}

// a 32-bit lane of a FIFO qword
uint32_t ReadFifo(uint32_t a)
{
    std::lock_guard lock(g_mutex);
    const unsigned lane = (a >> 2) & 3;
    if (!(a & 0x10)) // output FIFO: pop on the first lane of a qword, the rest from the latch
    {
        if (g_outLanes == 0)
        {
            if (g_out.empty())
                memset(g_outLatch.b, 0, 16);
            else
            {
                g_outLatch = g_out.front();
                g_out.pop_front();
                Notify();
            }
        }
        g_outLanes |= 1u << lane;
        if (g_outLanes == 0xF)
            g_outLanes = 0;
        uint32_t v;
        memcpy(&v, g_outLatch.b + lane * 4, 4);
        return v;
    }
    return 0; // the input FIFO is write-only
}

void WriteFifo(uint32_t a, uint32_t v)
{
    std::lock_guard lock(g_mutex);
    if (!(a & 0x10))
        return; // the output FIFO is read-only
    const unsigned lane = (a >> 2) & 3;
    memcpy(g_inLatch.b + lane * 4, &v, 4);
    g_inLanes |= 1u << lane;
    if (g_inLanes == 0xF)
    {
        g_in.push_back(g_inLatch);
        g_inLanes = 0;
        Notify();
    }
}

// The DMAC control page (D_CTRL, D_STAT, D_PCR, ...): a shadow, since D_STAT's interrupt bits are
// write-one-to-clear (CIS, bits 0-15) and write-one-to-toggle (CIM, bits 16-31)
std::atomic<uint32_t> g_dmacCtl[0x1000 / 4];

uint32_t Read32(uint32_t a)
{
    switch (a & 0xFFFFF000u)
    {
    case kRegs: hal::KernelPoll(); return ReadReg(a);
    case kFifo: return ReadFifo(a);
    case kChanPage:
    {
        std::lock_guard lock(g_mutex);
        return g_chan[(a & 0xFFF) / 4];
    }
    default: return g_dmacCtl[(a & 0xFFF) / 4];
    }
}

void Write32(uint32_t a, uint32_t v)
{
    switch (a & 0xFFFFF000u)
    {
    case kRegs:
        WriteReg(a, v);
        FlushDeferred();
        return;
    case kFifo: return WriteFifo(a, v);
    case kChanPage:
    {
        std::lock_guard lock(g_mutex);
        g_chan[(a & 0xFFF) / 4] = v;
        if ((a & 0xFFF) == 0x400) // ch4 CHCR: a start, stop or restart; the next step reloads from the registers
            g_ch4.active = false;
        Notify();
        return;
    }
    default:
        if ((a & 0xFFF) == 0x010)
        {
            uint32_t old = g_dmacCtl[4], next;
            do
                next = (old & ~(v & 0xFFFFu)) ^ (v & 0xFFFF0000u);
            while (!g_dmacCtl[4].compare_exchange_weak(old, next));
        }
        else
            g_dmacCtl[(a & 0xFFF) / 4] = v;
    }
}

// --- the faulting instruction ---
#if defined(_M_X64)
using GpReg = DWORD64; // a 32-bit write clears the upper half, as the processor does
GpReg* Gpr(CONTEXT* c, int r) { return &c->Rax + (r & 15); } // CONTEXT keeps them in encoding order
uint8_t* Xmm(CONTEXT* c, int r) { return reinterpret_cast<uint8_t*>(&c->FltSave.XmmRegisters[r & 15]); }
DWORD64& Ip(CONTEXT* c) { return c->Rip; }
#else
using GpReg = DWORD;
DWORD& Ip(CONTEXT* c) { return c->Eip; }
DWORD* Gpr(CONTEXT* c, int r)
{
    switch (r & 7)
    {
    case 0: return &c->Eax;
    case 1: return &c->Ecx;
    case 2: return &c->Edx;
    case 3: return &c->Ebx;
    case 4: return &c->Esp;
    case 5: return &c->Ebp;
    case 6: return &c->Esi;
    default: return &c->Edi;
    }
}

uint8_t* Xmm(CONTEXT* c, int r) { return reinterpret_cast<uint8_t*>(c->ExtendedRegisters) + 160 + (r & 7) * 16; }
#endif

// length of the ModRM memory operand bytes (ModRM, SIB, displacement) at p
int ModrmLength(const uint8_t* p)
{
    const int mod = p[0] >> 6, rm = p[0] & 7;
    int n = 1;
    if (mod == 3)
        return n;
    if (rm == 4)
    {
        n++;
        if (mod == 0 && (p[1] & 7) == 5)
            n += 4;
    }
    else if (mod == 0 && rm == 5)
        n += 4;
    if (mod == 1)
        n += 1;
    else if (mod == 2)
        n += 4;
    return n;
}

int Parity(uint32_t v)
{
    v &= 0xFF;
    v ^= v >> 4;
    v ^= v >> 2;
    v ^= v >> 1;
    return !(v & 1);
}

void SetLogicFlags(CONTEXT* c, uint32_t r, uint32_t mask)
{
    uint32_t f = c->EFlags & ~0x8D5u; // CF PF AF ZF SF OF
    if (Parity(r)) f |= 0x4;
    if ((r & mask) == 0) f |= 0x40;
    if (r & ((mask >> 1) + 1)) f |= 0x80;
    c->EFlags = f;
}

void SetSubFlags(CONTEXT* c, uint32_t a, uint32_t b, uint32_t mask)
{
    const uint32_t r = (a - b) & mask, sign = (mask >> 1) + 1;
    uint32_t f = c->EFlags & ~0x8D5u;
    if ((a & mask) < (b & mask)) f |= 0x1;
    if (Parity(r)) f |= 0x4;
    if (((a ^ b ^ r) & 0x10)) f |= 0x10;
    if (r == 0) f |= 0x40;
    if (r & sign) f |= 0x80;
    if (((a ^ b) & (a ^ r)) & sign) f |= 0x800;
    c->EFlags = f;
}

bool Emulate(CONTEXT* c, uint32_t addr)
{
    const uint8_t* p = reinterpret_cast<const uint8_t*>(uintptr_t(Ip(c)));
    const uint8_t* start = p;
    bool op16 = false, rep = false;
    for (;; p++)
    {
        if (*p == 0x66) op16 = true;
        else if (*p == 0xF3) rep = true;
        else if (*p == 0x2E || *p == 0x3E || *p == 0x26 || *p == 0x36) continue;
#if defined(_M_X64)
        else if (*p == 0x67) continue; // 4-byte addresses
#endif
        else break;
    }
    // REX (x64): W, an 8-byte operand; R, registers 8-15. The address is the fault's, so X and B don't matter.
    bool wide = false;
    int high = 0;
#if defined(_M_X64)
    const bool rex = (*p & 0xF0) == 0x40;
    if (rex)
    {
        wide = (*p & 8) != 0;
        high = (*p & 4) << 1;
        p++;
    }
    const int byteRegs = rex ? 16 : 4; // without REX, 4-7 are ah-bh
#else
    const int byteRegs = 4;
#endif
    const uint32_t mask = op16 ? 0xFFFFu : 0xFFFFFFFFu;
    const uint8_t op = *p++;
    auto load = [&](int bytes) -> uint32_t {
        const uint32_t base = addr & ~3u, sh = (addr & 3) * 8;
        uint32_t v = Read32(base) >> sh;
        return bytes == 4 ? v : v & ((1u << (bytes * 8)) - 1);
    };
    auto store = [&](uint32_t v, int bytes) {
        if (bytes == 4 && !(addr & 3))
            return Write32(addr, v);
        // narrow store: merge into the lane as last seen (registers are only ever written whole)
        const uint32_t base = addr & ~3u, sh = (addr & 3) * 8, m = (bytes == 4 ? ~0u : (1u << (bytes * 8)) - 1) << sh;
        Write32(base, (Read32(base) & ~m) | ((v << sh) & m));
    };
    const int size = op16 ? 2 : 4;
    if (op == 0x0F)
    {
        const uint8_t op2 = *p++;
        const int reg = ((*p >> 3) & 7) | high;
        const int len = ModrmLength(p);
        switch (op2)
        {
        case 0xB6: *Gpr(c, reg) = load(1); break; // movzx r32, m8
        case 0xB7: *Gpr(c, reg) = load(2); break; // movzx r32, m16
        case 0xBE: *Gpr(c, reg) = wide ? GpReg(int64_t(int8_t(load(1)))) : uint32_t(int32_t(int8_t(load(1)))); break;
        case 0xBF: *Gpr(c, reg) = wide ? GpReg(int64_t(int16_t(load(2)))) : uint32_t(int32_t(int16_t(load(2)))); break;
        case 0x10: case 0x28: case 0x6F: // movups/movaps/movdqa/movdqu xmm, m128
            for (int i = 0; i < 4; i++)
            {
                const uint32_t v = Read32((addr & ~15u) + i * 4);
                memcpy(Xmm(c, reg) + i * 4, &v, 4);
            }
            break;
        case 0x11: case 0x29: case 0x7F: // m128, xmm
            for (int i = 0; i < 4; i++)
            {
                uint32_t v;
                memcpy(&v, Xmm(c, reg) + i * 4, 4);
                Write32((addr & ~15u) + i * 4, v);
            }
            break;
        case 0xD6: // movq m64, xmm (66 0F D6)
            for (int i = 0; i < 2; i++)
            {
                uint32_t v;
                memcpy(&v, Xmm(c, reg) + i * 4, 4);
                Write32(addr + i * 4, v);
            }
            break;
        case 0x7E: // movq xmm, m64 (F3 0F 7E) / movd r/m32, xmm (66 0F 7E)
            if (rep)
            {
                memset(Xmm(c, reg), 0, 16);
                for (int i = 0; i < 2; i++)
                {
                    const uint32_t v = Read32(addr + i * 4);
                    memcpy(Xmm(c, reg) + i * 4, &v, 4);
                }
            }
            else
            {
                uint32_t v;
                memcpy(&v, Xmm(c, reg), 4);
                store(v, 4);
                if (wide) // movq m64, xmm
                {
                    memcpy(&v, Xmm(c, reg) + 4, 4);
                    Write32(addr + 4, v);
                }
            }
            break;
        case 0x6E: // movd xmm, m32
        {
            memset(Xmm(c, reg), 0, 16);
            const uint32_t v = load(4);
            memcpy(Xmm(c, reg), &v, 4);
            if (wide) // movq xmm, m64
            {
                const uint32_t hi = Read32(addr + 4);
                memcpy(Xmm(c, reg) + 4, &hi, 4);
            }
            break;
        }
        default:
            return false;
        }
        Ip(c) = decltype(+Ip(c))(uintptr_t(p + len));
        return true;
    }
#if !defined(_M_X64) // (x64 moffs takes 8 address bytes; compilers use ModRM)
    if (op >= 0xA0 && op <= 0xA3) // mov al/eax, moffs and back: a 4-byte absolute address, no ModRM
    {
        const int bytes = (op & 1) ? size : 1;
        const uint32_t m = bytes == 1 ? 0xFFu : mask;
        if (op <= 0xA1)
            c->Eax = (c->Eax & ~m) | load(bytes);
        else
            store(c->Eax & m, bytes);
        c->Eip = DWORD(uintptr_t(p + 4));
        return true;
    }
#endif
    const int op3 = (*p >> 3) & 7, reg = op3 | high;
    const int len = ModrmLength(p);
    const uint8_t* next = p + len;
    if (wide) // 64-bit registers are two lanes: plain moves only
    {
        if (op == 0x8B)
        {
            const uint64_t lo = Read32(addr);
            *Gpr(c, reg) = GpReg(lo | uint64_t(Read32(addr + 4)) << 32);
        }
        else if (op == 0x63) // movslq
            *Gpr(c, reg) = GpReg(int64_t(int32_t(Read32(addr))));
        else if (op == 0x89 || (op == 0xC7 && op3 == 0))
        {
            int32_t imm = 0;
            if (op == 0xC7)
                memcpy(&imm, next, 4), next += 4;
            const uint64_t v = op == 0xC7 ? uint64_t(int64_t(imm)) : uint64_t(*Gpr(c, reg));
            Write32(addr, uint32_t(v));
            Write32(addr + 4, uint32_t(v >> 32));
        }
        else
            return false;
        Ip(c) = uintptr_t(next);
        return true;
    }
    switch (op)
    {
    case 0x8B: *Gpr(c, reg) = op16 ? (*Gpr(c, reg) & ~GpReg(0xFFFF)) | load(2) : load(4); break; // mov r, m
    case 0x89: store(*Gpr(c, reg) & mask, size); break;                                    // mov m, r
    case 0x8A: // mov r8, m8 (al/cl/dl/bl only)
        if (reg >= byteRegs) return false;
        *Gpr(c, reg) = (*Gpr(c, reg) & ~GpReg(0xFF)) | load(1);
        break;
    case 0x88: if (reg >= byteRegs) return false; store(*Gpr(c, reg) & 0xFF, 1); break;
    case 0xC7: // mov m, imm
    {
        uint32_t imm = 0;
        memcpy(&imm, next, size);
        store(imm, size);
        next += size;
        break;
    }
    case 0xC6: store(*next, 1); next += 1; break;
    case 0x83: case 0x81: case 0x80: // grp1 m, imm
    {
        const int bytes = op == 0x80 ? 1 : size;
        uint32_t imm;
        if (op == 0x81) { imm = 0; memcpy(&imm, next, size); next += size; }
        else { imm = uint32_t(int32_t(int8_t(*next))); next += 1; }
        const uint32_t m = bytes == 1 ? 0xFFu : mask, a = load(bytes);
        switch (op3)
        {
        case 7: SetSubFlags(c, a, imm & m, m); break; // cmp
        case 4: { const uint32_t r = a & imm & m; store(r, bytes); SetLogicFlags(c, r, m); break; } // and
        case 1: { const uint32_t r = (a | imm) & m; store(r, bytes); SetLogicFlags(c, r, m); break; } // or
        default: return false;
        }
        break;
    }
    case 0xF7: case 0xF6: // test m, imm
    {
        if (op3 != 0) return false;
        const int bytes = op == 0xF6 ? 1 : size;
        uint32_t imm = 0;
        memcpy(&imm, next, bytes);
        next += bytes;
        const uint32_t m = bytes == 1 ? 0xFFu : mask;
        SetLogicFlags(c, load(bytes) & imm & m, m);
        break;
    }
    case 0x85: SetLogicFlags(c, load(size) & *Gpr(c, reg) & mask, mask); break;                 // test m, r
    case 0x84: if (reg >= byteRegs) return false; SetLogicFlags(c, load(1) & *Gpr(c, reg) & 0xFF, 0xFF); break;
    case 0x23: { const uint32_t r = *Gpr(c, reg) & load(size); *Gpr(c, reg) = r; SetLogicFlags(c, r, mask); break; } // and r, m
    case 0x0B: { const uint32_t r = *Gpr(c, reg) | load(size); *Gpr(c, reg) = r; SetLogicFlags(c, r, mask); break; } // or r, m
    case 0x3B: SetSubFlags(c, *Gpr(c, reg), load(size), mask); break;                            // cmp r, m
    case 0x39: SetSubFlags(c, load(size), *Gpr(c, reg), mask); break;                            // cmp m, r
    case 0x09: { const uint32_t r = (load(size) | *Gpr(c, reg)) & mask; store(r, size); SetLogicFlags(c, r, mask); break; } // or m, r
    case 0x21: { const uint32_t r = (load(size) & *Gpr(c, reg)) & mask; store(r, size); SetLogicFlags(c, r, mask); break; } // and m, r
    case 0xFF: // push m32 (grp5 /6)
#if defined(_M_X64)
        return false; // x64 pushes 8 bytes: not used on these registers
#else
        if (reg != 6) return false;
        c->Esp -= 4;
        *reinterpret_cast<uint32_t*>(uintptr_t(c->Esp)) = load(4);
#endif
        break;
    default:
        return false;
    }
    (void)start;
    Ip(c) = decltype(+Ip(c))(uintptr_t(next));
    return true;
}

LONG CALLBACK IpuTrap(EXCEPTION_POINTERS* e)
{
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION)
        return EXCEPTION_CONTINUE_SEARCH;
    const uint32_t addr = uint32_t(e->ExceptionRecord->ExceptionInformation[1]);
    const uint32_t page = addr & 0xFFFFF000u;
    if (page != kRegs && page != kFifo && page != kDmacCtl && page != kChanPage)
        return EXCEPTION_CONTINUE_SEARCH;
    if (Emulate(e->ContextRecord, addr))
        return EXCEPTION_CONTINUE_EXECUTION;
    const uint8_t* p = reinterpret_cast<const uint8_t*>(uintptr_t(Ip(e->ContextRecord)));
    Log("ipu: unhandled access to %08X at eip %08llX: %02X %02X %02X %02X %02X %02X", addr, (unsigned long long)Ip(e->ContextRecord), p[0], p[1], p[2], p[3], p[4], p[5]);
    return EXCEPTION_CONTINUE_SEARCH;
}
}

namespace hal
{
uint32_t DmacStatus() { return g_dmacCtl[4]; }
void DmacStatusRaise(uint32_t bits) { g_dmacCtl[4] |= bits; }

void IpuInit()
{
    static hal::ipu::Core core(Fetch, Put);
    g_core = &core;
    core.Reset();
    Refresh();
    for (int i = 0; i < 0x400; i++)
    {
        g_dmacCtl[i] = reinterpret_cast<const uint32_t*>(Ptr(kDmacCtl))[i];
        g_chan[i] = reinterpret_cast<const uint32_t*>(Ptr(kChanPage))[i];
    }
    AddVectoredExceptionHandler(1, IpuTrap);
    DWORD old;
    if (!VirtualProtect(Ptr(kRegs), 0x1000, PAGE_NOACCESS, &old) || !VirtualProtect(Ptr(kFifo), 0x1000, PAGE_NOACCESS, &old) ||
        !VirtualProtect(Ptr(kDmacCtl), 0x1000, PAGE_NOACCESS, &old) || !VirtualProtect(Ptr(kChanPage), 0x1000, PAGE_NOACCESS, &old))
        Log("ipu: cannot protect the register pages (error %lu): the IPU will not work", GetLastError());
    g_signalEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    CloseHandle(hal::CreateGameThread(1u << 20, SignalThread, nullptr));
    CloseHandle(hal::CreateGameThread(1u << 20, IpuThread, nullptr));
}
}

// Direct accessors for game code that would otherwise reach the IPU pages through the trap (each
// trapped access is an exception round trip): tools/fix_ipu_access.py rewrites the hot libmpeg
// sources to call these.
extern "C" uint32_t GT4_GAME_ABI gt4_ipu_rd(uint32_t address) { return Read32(address); }
extern "C" void GT4_GAME_ABI gt4_ipu_wr(uint32_t address, uint32_t value)
{
    Write32(address, value);
}
extern "C" uint64_t GT4_GAME_ABI gt4_ipu_rd64(uint32_t address) { return Read32(address) | uint64_t(Read32(address + 4)) << 32; }
// a 128-bit FIFO store (sq): the four lanes in order
extern "C" void GT4_GAME_ABI gt4_ipu_wr128(uint32_t address, const void* qword)
{
    for (int i = 0; i < 4; i++)
        Write32(address + i * 4, static_cast<const uint32_t*>(qword)[i]);
}


// libmpeg's next_start_code (func_00563868) steps the bitstream a byte at a time, an FDEC to peek
// at 24 bits and another to skip 8, until it sees 00 00 01. Over a skipped picture that is
// thousands of IPU commands, each with its interrupt; this does the same steps on the core
// directly, with one interrupt at the end. Returns 0 when the data on hand runs out first (the
// position has still advanced; the game's loop carries on from there).
extern "C" int GT4_GAME_ABI gt4_ipu_seek_start_code()
{
    int found = 0;
    {
    std::lock_guard lock(g_mutex);
    if (g_busy)
        return 0;
    t_held = true;
    for (;;)
    {
        PumpIn();
        const int64_t avail = g_core->Buffered() + int64_t(g_in.size()) * 128 + Ch4Bits(64);
        if (avail < 64)
            break;
        const uint32_t r = g_core->Execute(0x40000000);
        g_result = r;
        if ((r >> 8) == 1)
        {
            found = 1;
            break;
        }
        g_core->Execute(0x40000008);
    }
    Refresh();
    Signal(1u << 31);
    t_held = false;
    }
    FlushDeferred();
    return found;
}
