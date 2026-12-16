// GIF and VIF1, natively: the paths that carry GS packets (docs/ARCHITECTURE.md, "Graphics").
//
// GIF PATH3 (DMA channel 2) carries GIF packets straight from memory; VIF1 (channel 1) carries
// VIFcodes, whose DIRECT/DIRECTHL payloads are GIF packets (PATH2) and whose UNPACK/MSCAL feed VU1
// (its microprograms are translated ahead of time, M4; until then they are counted and skipped).
// A GIF packet is a GIFtag and its data in PACKED, REGLIST or IMAGE form; each becomes GS register
// writes or a local-memory upload for the GS back end (src/hal/gs.cpp).
#include "hal/low_memory.h"
#include "hal/game_abi.h"
#include "hal/gif.h"
#include "native/shape.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "hal/bytes.h"
#include "hal/dmac.h"
#include "hal/gs.h"
#include "hal/kernel.h"
#include "hal/vu1.h"
#include "host/log.h"

// GT4_WAIT_SUM=1: every hal::WaitLog wait summed by its kind, logged each 5 s (and the DMA thread's lock takes)
static const bool g_waitSum = getenv("GT4_WAIT_SUM") != nullptr;
#include "host/settings.h"

namespace
{
struct GifState
{
    // a packet can span transfers: the current tag and how far into it we are
    bool inPacket = false;
    uint32_t nloop = 0, nreg = 0, flg = 0, loop = 0, reg = 0;
    uint64_t regs = 0;
    bool eop = false;
};
GifState g_path[3]; // PATH1 (unused), PATH2, PATH3

}
namespace
{
void Packed(int reg, const uint8_t* q)
{
    uint64_t lo, hi;
    memcpy(&lo, q, 8);
    memcpy(&hi, q + 8, 8);
    hal::GsPacked(reg, lo, hi);
}

// Feed `qwc` quadwords of GIF data into a path.
// toEop: stop after the packet with EOP (an XGKICK's copy, which holds exactly that)
void GifData(GifState& s, const uint8_t* data, uint32_t qwc, bool toEop = false)
{
    const uint8_t* q = data;
    const uint8_t* end = data + size_t(qwc) * 16;
    while (q < end)
    {
        if (!s.inPacket)
        {
            uint64_t tag, regs;
            memcpy(&tag, q, 8);
            memcpy(&regs, q + 8, 8);
            q += 16;
            s.nloop = uint32_t(tag & 0x7FFF);
            s.eop = (tag >> 15) & 1;
            const bool pre = (tag >> 46) & 1;
            s.flg = uint32_t((tag >> 58) & 3);
            s.nreg = uint32_t((tag >> 60) & 0xF);
            if (s.nreg == 0)
                s.nreg = 16;
            s.regs = regs;
            s.loop = 0;
            s.reg = 0;
            if (pre && s.flg != 2)
                hal::GsWrite(0x00, (tag >> 47) & 0x7FF); // PRIM
            s.inPacket = s.nloop != 0;
            if (s.flg == 2 || s.flg == 3)
                s.nreg = 1;
            if (toEop && !s.inPacket && s.eop)
                return;
            continue;
        }
        switch (s.flg)
        {
        case 0: // PACKED: one quadword per register, the packet's quadwords in one go
        {
            uint8_t code[16];
            for (uint32_t r = 0; r < s.nreg; r++)
                code[r] = uint8_t((s.regs >> (4 * r)) & 0xF);
            uint32_t reg = s.reg, loop = s.loop;
            const uint32_t nreg = s.nreg, nloop = s.nloop;
            for (; q < end && loop < nloop; q += 16)
            {
                Packed(code[reg], q);
                if (++reg == nreg)
                    reg = 0, loop++;
            }
            s.reg = reg, s.loop = loop;
            break;
        }
        case 1: // REGLIST: two 64-bit register writes per quadword
            for (int half = 0; half < 2 && s.loop < s.nloop; half++)
            {
                uint64_t v;
                memcpy(&v, q + half * 8, 8);
                const int r = int((s.regs >> (4 * s.reg)) & 0xF);
                if (r != 0xE) // NOP
                    hal::GsRegisterList(r, v);
                if (++s.reg == s.nreg)
                {
                    s.reg = 0;
                    s.loop++;
                }
            }
            q += 16;
            break;
        default: // IMAGE: nloop quadwords of local-memory upload (HWREG)
        {
            const uint32_t n = std::min<uint32_t>(s.nloop - s.loop, uint32_t((end - q) / 16));
            hal::GsImage(q, n);
            q += size_t(n) * 16;
            s.loop += n;
            break;
        }
        }
        if (s.loop >= s.nloop)
        {
            s.inPacket = false;
            if (toEop && s.eop)
                return;
        }
    }
}

// The GS thread. The GIF paths and VBLANK queue their data here, copied, in order; one thread
// feeds it to the GS back end (src/hal/gs.cpp), which then has a single owner. The DMA thread
// goes on with VIF1/VU1 meanwhile (the GS used to be half its time).
enum : uint32_t { kRecPath1, kRecPath2, kRecPath3, kRecEndFrame, kRecPresentTick, kRecPresentMid, kRecShape, kRecTiles, kRecLamp };
// kind | kRecRef: the record's 16 bytes hold a pointer to its data instead of the data (the VU1
// thread's PATH2/PATH3 records, left in the ring buffer they came in: GsQueue::holds)
constexpr uint32_t kRecRef = 0x100;
using hal::Bytes;
// The queue is whole buffers in order (`chunks`: the VU1 thread's staged batches, handed over
// without a copy), then `buf`, where the other threads write their records in place. The GS thread
// takes them all and gives the emptied buffers back (`spare`) for reuse.
struct GsQueue
{
    std::mutex m;
    std::condition_variable work, space, idle;
    std::deque<Bytes> chunks;
    size_t chunkBytes = 0;
    Bytes buf;
    std::vector<Bytes> spare;
    // the VU1 thread's ring buffers that kRecRef records point into, kept until the GS thread has
    // run every record queued before them, then given back (vuSpare)
    std::vector<Bytes> holds, vuSpare;
    std::vector<std::shared_ptr<Bytes>> sholds; // (GT4_VU_WORKERS: ring batches the workers' segments point into)
    bool busy = false, started = false;
    std::atomic<uint32_t> queued{ 0 }; // Size(), to look at without the lock (WatchFor)
    size_t Size() const { return chunkBytes + buf.size(); }
    bool Empty() const { return chunks.empty() && buf.empty(); }
    Bytes Spare()
    {
        Bytes b;
        if (!spare.empty())
            b = std::move(spare.back()), spare.pop_back();
        return b;
    }
} g_gsq;
std::atomic<size_t> g_spareCap{ 8 }; // (GT4_VU_WORKERS: more, the workers' stages come back through it)
constexpr size_t kQueueLimit = 48u << 20; // the GS thread takes it all at once: room for a picture or two of bursts (16 MB held the VIF1 thread back a tenth of its time in the high frame rate loop)

void RunRecords(const uint8_t* p, const uint8_t* end)
{
    while (p < end)
    {
        uint32_t kind, qwc;
        memcpy(&kind, p, 4);
        memcpy(&qwc, p + 4, 4);
        const uint8_t* data = p + 16;
        if (kind & kRecRef)
        {
            memcpy(&data, p + 16, sizeof data);
            kind &= ~kRecRef;
            p += 32;
        }
        else
            p = data + size_t(qwc) * 16;
        if (kind == kRecEndFrame || kind == kRecPresentTick || kind == kRecPresentMid)
        {
            uint64_t priv[4];
            memcpy(priv, data, sizeof priv);
            int64_t presentAt;
            memcpy(&presentAt, data - 8, 8); // the record's tag (GsEndFrame)
            uint64_t view = 0; // (a third quadword: the view + 1, and the pose snapshot above it)
            if (qwc >= 3)
                memcpy(&view, data + 32, 8);
            hal::GsCloseFrame(priv, kind == kRecEndFrame ? hal::GsClose::Vblank : kind == kRecPresentTick ? hal::GsClose::Tick : hal::GsClose::Mid, presentAt, int(view & 0xFF) - 1,
                uint32_t(view >> 8));
        }
        else if (kind == kRecTiles)
        {
            uint64_t h[2];
            memcpy(h, data, 16);
            if (h[1] >> 32) // (the first tile alone: the registers are left as the last one sets them)
            {
                hal::GsTilesQuiet(true);
                GifState& s = g_path[0];
                s.inPacket = false;
                GifData(s, data + 16, qwc - 1, true);
                hal::GsTilesQuiet(false);
            }
            hal::GsTiles(h[0], uint32_t(h[1]), (h[1] >> 32) != 0);
        }
        else if (kind == kRecShape)
        {
            uint64_t tag;
            memcpy(&tag, data - 8, 8);
            hal::GsBatch(tag);
            hal::GsShape(data);
        }
        else if (kind == kRecLamp)
            hal::GsLampRecord();
        else if (kind == kRecPath1)
        {
            uint64_t tag;
            memcpy(&tag, data - 8, 8); // the record header's second half (Queue)
            hal::GsBatch(tag);
            // XGKICK: through the packet with EOP (the copy holds exactly that)
            GifState& s = g_path[0];
            s.inPacket = false;
            GifData(s, data, qwc, true);
        }
        else
        {
            hal::GsBatch(0);
            GifData(g_path[kind], data, qwc);
        }
    }
}

// The render threads' busy time (QPC ticks, waits left out), for the high frame rate loop's
// GT4_PROF line (gt4_hfr_load_us)
struct BusyClock
{
    std::atomic<int64_t> total{ 0 };
    int64_t from = 0;
    void Start()
    {
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        from = t.QuadPart;
    }
    void Stop()
    {
        if (!from)
            return;
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        total.fetch_add(t.QuadPart - from, std::memory_order_relaxed);
        from = 0;
    }
} g_busyGs, g_busyVu, g_busyBack;
thread_local BusyClock* t_busy = nullptr;
thread_local bool t_vuThread = false; // the VU1 thread (GT4_MTVU)

DWORD WINAPI GsThread(void*)
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    hal::BusyThread();
    hal::OwnCore(2);
    t_busy = &g_busyGs;
    std::deque<Bytes> local;
    std::vector<Bytes> held;
    std::vector<std::shared_ptr<Bytes>> sheld;
    Bytes tail;
    for (;;)
    {
        if (g_gsq.queued.load(std::memory_order_relaxed) < 4096)
        {
            g_busyGs.Stop();
            {
                std::lock_guard lock(g_gsq.m); // (who waits for it to be done need not wait for the watch too)
                g_gsq.busy = false;
                if (g_gsq.Empty())
                    g_gsq.idle.notify_all();
            }
            hal::WatchFor(g_gsq.queued, 4096);
            g_busyGs.Start();
        }
        {
            std::unique_lock lock(g_gsq.m);
            for (Bytes& b : local) // the buffers run last time, for the writers to reuse
                if (g_gsq.spare.size() < g_spareCap.load(std::memory_order_relaxed))
                    b.clear(), g_gsq.spare.push_back(std::move(b));
            local.clear();
            for (Bytes& b : held) // (the VU1 thread's ring buffers: its records here have all run)
                if (g_gsq.vuSpare.size() < 4)
                    b.clear(), g_gsq.vuSpare.push_back(std::move(b));
            held.clear();
            sheld.clear();
            g_gsq.busy = false;
            if (g_gsq.Empty())
                g_gsq.idle.notify_all();
            g_busyGs.Stop();
            g_gsq.work.wait(lock, [] { return !g_gsq.Empty(); });
            g_busyGs.Start();
            std::swap(local, g_gsq.chunks);
            std::swap(held, g_gsq.holds);
            std::swap(sheld, g_gsq.sholds);
            g_gsq.chunkBytes = 0;
            tail.clear();
            std::swap(tail, g_gsq.buf);
            g_gsq.queued.store(0, std::memory_order_relaxed);
            g_gsq.busy = true;
            g_gsq.space.notify_all();
        }
        for (const Bytes& b : local)
            RunRecords(b.data(), b.data() + b.size());
        RunRecords(tail.data(), tail.data() + tail.size());
        hal::GsFlushFront();
    }
}

// a record: kind and size in a quadword, then the data; `wait` false never blocks (VBLANK, which
// holds the kernel lock the GS thread may need for an interrupt)
// The VU1 thread's records gather here and go to the GS queue a batch at a time (FlushStage):
// one lock and wake-up per XGKICK was a twentieth of its time
thread_local Bytes g_vuStage;
// a GT4_VU_WORKERS worker's GS records, gathered until its segment's turn (CommitSegment)
thread_local std::vector<Bytes>* t_collect = nullptr;
thread_local std::vector<Bytes> t_stageSpare; // (a worker's: emptied stages from the GS thread)
constexpr size_t kStage = 256u << 10;
void FlushStage()
{
    if (g_vuStage.empty())
        return;
    if (t_collect)
    {
        t_collect->push_back(std::move(g_vuStage));
        g_vuStage = Bytes();
        if (!t_stageSpare.empty())
            g_vuStage = std::move(t_stageSpare.back()), t_stageSpare.pop_back();
        g_vuStage.reserve(kStage + (64u << 10));
        return;
    }
    std::unique_lock lock(g_gsq.m);
    if (!g_gsq.started)
    {
        g_gsq.started = true;
        CloseHandle(hal::CreateGameThread(1u << 20, GsThread, nullptr));
    }
    if (g_gsq.Size() >= kQueueLimit)
    {
        if (t_busy)
            t_busy->Stop();
        g_gsq.space.wait(lock, [] { return g_gsq.Size() < kQueueLimit; });
        if (t_busy)
            t_busy->Start();
    }
    // the batch goes over whole, after what the other threads queued before it (appending it to
    // `buf` copied it: vector::insert with hal::NoInit's construct byte by byte, 44% of the VU1
    // thread in races, and a memcpy still 30%)
    if (!g_gsq.buf.empty())
    {
        g_gsq.chunkBytes += g_gsq.buf.size();
        g_gsq.chunks.push_back(std::move(g_gsq.buf));
        g_gsq.buf = g_gsq.Spare();
    }
    g_gsq.chunkBytes += g_vuStage.size();
    g_gsq.chunks.push_back(std::move(g_vuStage));
    g_vuStage = g_gsq.Spare();
    g_vuStage.clear();
    g_gsq.queued.store(uint32_t(g_gsq.Size()), std::memory_order_release);
    g_gsq.work.notify_one();
}

// `fill` writes the record's qwc quadwords in place
template <class F>
void QueueGsWith(uint32_t kind, uint32_t qwc, bool wait, uint64_t tag, F&& fill)
{
    if (t_vuThread)
    {
        const size_t at = g_vuStage.size();
        g_vuStage.resize(at + 16 + size_t(qwc) * 16);
        uint8_t* r = g_vuStage.data() + at;
        memcpy(r, &kind, 4);
        memcpy(r + 4, &qwc, 4);
        memcpy(r + 8, &tag, 8);
        fill(r + 16);
        if (g_vuStage.size() >= kStage)
            FlushStage();
        return;
    }
    std::unique_lock lock(g_gsq.m, std::defer_lock);
    if (g_waitSum)
    {
        hal::WaitLog w("lock: GS queue (QueueGsWith)", false);
        lock.lock();
    }
    else
        lock.lock();
    if (!g_gsq.started)
    {
        g_gsq.started = true;
        CloseHandle(hal::CreateGameThread(1u << 20, GsThread, nullptr));
    }
    if (wait)
    {
        // GT4_PROF: time the EE spends waiting on the GS thread, every 5 s
        static const bool prof = getenv("GT4_PROF") != nullptr;
        if (prof && g_gsq.Size() >= kQueueLimit)
        {
            static LONGLONG waited = 0;
            static ULONGLONG next = GetTickCount64() + 5000;
            LARGE_INTEGER a, b, f;
            QueryPerformanceCounter(&a);
            g_gsq.space.wait(lock, [] { return g_gsq.Size() < kQueueLimit; });
            QueryPerformanceCounter(&b);
            waited += b.QuadPart - a.QuadPart;
            if (GetTickCount64() >= next)
            {
                QueryPerformanceFrequency(&f);
                Log("gswait: %.0f ms waiting on the GS thread over 5 s", waited * 1000.0 / f.QuadPart);
                waited = 0;
                next += 5000;
            }
        }
        if (g_gsq.Size() >= kQueueLimit && t_busy)
        {
            t_busy->Stop();
            g_gsq.space.wait(lock, [] { return g_gsq.Size() < kQueueLimit; });
            t_busy->Start();
        }
    }
    const size_t at = g_gsq.buf.size();
    g_gsq.buf.resize(at + 16 + size_t(qwc) * 16);
    uint8_t* r = g_gsq.buf.data() + at;
    memset(r, 0, 16);
    memcpy(r, &kind, 4);
    memcpy(r + 4, &qwc, 4);
    memcpy(r + 8, &tag, 8);
    fill(r + 16);
    g_gsq.queued.store(uint32_t(g_gsq.Size()), std::memory_order_release);
    g_gsq.work.notify_one();
}
void QueueGs(uint32_t kind, const uint8_t* data, uint32_t qwc, bool wait, uint64_t tag)
{
    QueueGsWith(kind, qwc, wait, tag, [&](uint8_t* d) { memcpy(d, data, size_t(qwc) * 16); });
}

// The VU1 thread (GT4_MTVU, on unless 0), as PCSX2's MTVU: VIF1's VU1 commands (UNPACK, MSCAL,
// MPG, the register setters) and everything bound for the GS queue go to it in order, copied, and
// it runs them there, so VU1 programs overlap the DMA side's chain walking and its waits on VIF1
// interrupts. The order the GS sees is the DMA side's, as before; only the VIF1 parse (which needs
// STCYCL for the payload sizes, src/hal/vu1.cpp) and the interrupts stay on the DMA side.
enum : uint32_t { kVuCommand, kVuGs, kVuRef };
struct VuRing
{
    std::mutex m;
    std::condition_variable work, space, idle;
    Bytes buf;
    bool busy = false, started = false, waiting = false;
    std::atomic<uint32_t> queued{ 0 }; // buf.size(), to look at without the lock (WatchFor)
} g_vr;
constexpr size_t kRingLimit = 16u << 20;
// A picture's chain is thousands of small records: the thread that walks it gathers them in a buffer of its
// own and hands them over this much at a time, when VIF1 stays stopped and at the chain's end (RingKick).
// A lock and, with the VU1 side waiting, a wake-up for each was much of its time.
constexpr size_t kRingBatch = 64u << 10;
thread_local bool t_ringLazy = false;
thread_local Bytes t_ring;
const bool g_mtvu = !getenv("GT4_MTVU") || atoi(getenv("GT4_MTVU")) != 0;

DWORD WINAPI VuThread(void*);

// a record: type, two values and the payload size in bytes, a tag, then the payload (to 16 bytes)
thread_local bool t_dmaThread = false; // (the thread that walks the DMA chains: its packets snooped, TrxSnoop)

// The DMA thread's own copy of BITBLTBUF, TRXPOS and TRXREG as PATH2 and PATH3 packets pass it
// (PACKED A+D: the only way a GIF packet names them), for a readback served without the GS thread
// (GT4_RB_FAST, dmac.cpp). A packet can span transfers: each path keeps its place.
struct TrxSnoop
{
    bool inPacket = false;
    uint32_t flg = 0, nreg = 0, nloop = 0, loop = 0, reg = 0, skipQw = 0;
    uint64_t regs = 0;
};
TrxSnoop t_snoop[2]; // (PATH2, PATH3; the DMA thread's)
uint64_t g_trxRegs[3]; // BITBLTBUF, TRXPOS, TRXREG
unsigned g_trxSeen = 0; // bits: which of them came by
void SnoopTrx(TrxSnoop& s, const uint8_t* q, uint32_t qwc)
{
    const uint8_t* end = q + size_t(qwc) * 16;
    while (q < end)
    {
        if (!s.inPacket)
        {
            uint64_t tag;
            memcpy(&tag, q, 8);
            memcpy(&s.regs, q + 8, 8);
            q += 16;
            s.nloop = uint32_t(tag & 0x7FFF), s.flg = uint32_t((tag >> 58) & 3), s.nreg = uint32_t((tag >> 60) & 0xF);
            if (!s.nreg)
                s.nreg = 16;
            s.loop = s.reg = 0;
            s.skipQw = s.flg == 1 ? (s.nloop * s.nreg + 1) / 2 : s.flg >= 2 ? s.nloop : 0;
            s.inPacket = s.nloop != 0;
            continue;
        }
        if (s.flg != 0)
        {
            const uint32_t n = std::min<uint32_t>(s.skipQw, uint32_t((end - q) / 16));
            q += size_t(n) * 16, s.skipQw -= n;
            if (!s.skipQw)
                s.inPacket = false;
            continue;
        }
        if (((s.regs >> (4 * s.reg)) & 0xF) == 0xE)
        {
            uint64_t lo, hi;
            memcpy(&lo, q, 8);
            memcpy(&hi, q + 8, 8);
            const uint32_t a = uint32_t(hi & 0xFF);
            if (a >= 0x50 && a <= 0x52)
                g_trxRegs[a - 0x50] = lo, g_trxSeen |= 1u << (a - 0x50);
        }
        q += 16;
        if (++s.reg == s.nreg)
            s.reg = 0, s.loop++;
        if (s.loop >= s.nloop)
            s.inPacket = false;
    }
}

void RingRecord(Bytes& buf, uint32_t type, uint32_t a, uint32_t b, uint64_t tag, const void* data, uint32_t bytes)
{
    const size_t at = buf.size();
    buf.resize(at + 32 + ((size_t(bytes) + 15) & ~size_t(15)));
    uint8_t* r = buf.data() + at;
    const uint32_t head[4] = { type, a, b, bytes };
    memcpy(r, head, 16);
    memcpy(r + 16, &tag, 8);
    memset(r + 24, 0, 8);
    if (bytes)
        memcpy(r + 32, data, bytes);
}
void RingStart() // (g_vr.m held)
{
    if (g_vr.started)
        return;
    g_vr.started = true;
    CloseHandle(hal::CreateGameThread(1u << 20, VuThread, nullptr));
}
// the VIF1 walker's own records to the ring
void RingKick()
{
    if (t_ring.empty())
        return;
    std::unique_lock lock(g_vr.m);
    RingStart();
    if (g_vr.buf.size() >= kRingLimit)
    {
        hal::WaitLog waited("VU1 ring full", true);
        g_vr.space.wait(lock, [] { return g_vr.buf.size() < kRingLimit; });
    }
    if (g_vr.buf.empty())
        std::swap(g_vr.buf, t_ring);
    else
    {
        const size_t at = g_vr.buf.size();
        g_vr.buf.resize(at + t_ring.size());
        memcpy(g_vr.buf.data() + at, t_ring.data(), t_ring.size());
    }
    t_ring.clear();
    g_vr.queued.store(uint32_t(g_vr.buf.size()), std::memory_order_release);
    if (g_vr.waiting)
        g_vr.work.notify_one();
}
void RingPush(uint32_t type, uint32_t a, uint32_t b, uint64_t tag, const void* data, uint32_t bytes, bool wait)
{
    if (t_ringLazy)
    {
        RingRecord(t_ring, type, a, b, tag, data, bytes);
        if (t_ring.size() >= kRingBatch)
            RingKick();
        return;
    }
    std::unique_lock lock(g_vr.m);
    RingStart();
    if (wait && g_vr.buf.size() >= kRingLimit)
    {
        hal::WaitLog waited("VU1 ring full", true);
        g_vr.space.wait(lock, [] { return g_vr.buf.size() < kRingLimit; });
    }
    RingRecord(g_vr.buf, type, a, b, tag, data, bytes);
    g_vr.queued.store(uint32_t(g_vr.buf.size()), std::memory_order_release);
    if (g_vr.waiting)
        g_vr.work.notify_one();
}

}
void hal::DmaThreadHere() { t_dmaThread = true; }
bool hal::GifTrxRegs(uint64_t out[3])
{
    if (!t_dmaThread || g_trxSeen != 7 || t_snoop[0].inPacket || t_snoop[1].inPacket)
        return false;
    memcpy(out, g_trxRegs, sizeof g_trxRegs);
    return true;
}
void hal::VuStageFlush()
{
    RingKick(); // (upstream's batching: what the chain walker holds goes to the VU1 thread)
}
namespace
{
constexpr uint32_t kRefQwc = 64; // smaller records are copied (1 KB: a reference costs a record of its own)
// The VU1 thread's records from `p` to `end`, in order (`referenced`: a PATH2/PATH3 record was
// left where it is, pointing into that buffer)
void RunVuRecords(const uint8_t* p, const uint8_t* end, bool& referenced)
{
    while (p < end)
    {
        uint32_t head[4];
        uint64_t tag;
        memcpy(head, p, 16);
        memcpy(&tag, p + 16, 8);
        const uint8_t* data = p + 32;
        p = data + ((size_t(head[3]) + 15) & ~size_t(15));
        if (head[0] == kVuCommand)
            hal::Vu1Command(head[1], reinterpret_cast<const uint32_t*>(data), head[2]);
        else if (head[0] == kVuGs && head[2] >= kRefQwc && head[1] != kRecPath1)
        {
            // PATH2/PATH3 data stays where it is (no copy: a fifth of this thread in races)
            // (a record of its own: header with the data's size, then the pointer)
            const size_t at = g_vuStage.size();
            g_vuStage.resize(at + 32);
            uint8_t* r = g_vuStage.data() + at;
            const uint32_t kind = head[1] | kRecRef;
            memcpy(r, &kind, 4);
            memcpy(r + 4, &head[2], 4);
            memcpy(r + 8, &tag, 8);
            memset(r + 16, 0, 16);
            memcpy(r + 16, &data, sizeof data);
            referenced = true;
            if (g_vuStage.size() >= kStage)
                FlushStage();
        }
        else if (head[0] == kVuGs)
            QueueGs(head[1], data, head[2], true, tag);
        else
            hal::Vif1RefSourceNow(head[1], head[2]);
    }
}

// GT4_VU_WORKERS=2: race pictures on two VU1 workers in turn. Each picture of the race (from the
// first MSCAL 1C48 after the HUD's 3D50 to the next) builds everything it reads from its own
// UNPACKs and programs: run from the state the picture before last left (the same worker's), it
// gives the same kicks, registers and data memory as run after the picture before (checked over
// race recordings). The VIF1 registers do carry over (double buffering, ROW): the dispatcher
// follows them in a shadow and hands each picture its own. A worker whose last picture was not the
// one before last takes the other's state first, and the picture after that one waits for it.
// Each segment's GS records go to the GS queue in order (CommitSegment).
// Off by default. Offline (a prototype over race recordings) two workers ran 1.7-2.0x the one thread with
// no kick different. In game they were slower until 2026-12-14: each waited for its turn to commit after
// every segment, so they never overlapped (g_vuDone), and VIF1's stops waited for the game thread
// (kernel.cpp gt4_irq_take). Now, 16 cars at 3440x1440: up to a fifth more pictures where VU1 is the limit
// (looking at the pack), but longer slowest frames elsewhere (p99 15-20 ms for 10-12).
const int g_vuWorkers = [] {
    const char* e = getenv("GT4_VU_WORKERS");
    return e && atoi(e) == 2 && g_mtvu ? 2 : 0;
}();
struct VuSeg
{
    std::shared_ptr<Bytes> batch; // the ring batch its records are in, [from, to)
    size_t from = 0, to = 0;
    uint64_t seq = 0, picture = 0;
    bool first = false, copy = false, barrier = false;
    uint32_t refAddr = 0, refQwc = 0;
    alignas(16) uint8_t vif[128] = {};
};
struct VuWorker
{
    std::mutex m;
    std::condition_variable cv;
    std::deque<VuSeg> q;
    void* ctx = nullptr;
    BusyClock busy;
} g_vw[2];
std::mutex g_commitM;
std::condition_variable g_commitCv;
uint64_t g_commitSeq = 0, g_segSeq = 0; // the next segment to commit, to hand out (g_commitM)
size_t g_segBytes = 0; // handed out, not yet committed (g_commitM): the dispatcher waits over kRingLimit

// ring batches: back to the VU1 thread for reuse once nothing points into them (a fresh buffer
// grew page by page in RingPush)
std::mutex g_batchPoolM;
std::vector<Bytes> g_batchPool;
std::shared_ptr<Bytes> WrapBatch(Bytes& b)
{
    return std::shared_ptr<Bytes>(new Bytes(std::move(b)), [](Bytes* x) {
        {
            std::lock_guard lock(g_batchPoolM);
            if (g_batchPool.size() < 8)
            {
                x->clear();
                g_batchPool.push_back(std::move(*x));
            }
        }
        delete x;
    });
}
Bytes TakeBatchBuffer()
{
    std::lock_guard lock(g_batchPoolM);
    if (g_batchPool.empty())
        return Bytes();
    Bytes b = std::move(g_batchPool.back());
    g_batchPool.pop_back();
    return b;
}

// a segment's GS records to the GS queue, then its ring batch (PATH2/PATH3 data left in place
// points into it) until the GS thread has run them
void CommitSegment(std::vector<Bytes>& out, const VuSeg& seg)
{
    std::unique_lock lock(g_gsq.m);
    if (!g_gsq.started)
    {
        g_gsq.started = true;
        CloseHandle(hal::CreateGameThread(1u << 20, GsThread, nullptr));
    }
    if (g_gsq.Size() >= kQueueLimit)
    {
        if (t_busy)
            t_busy->Stop();
        g_gsq.space.wait(lock, [] { return g_gsq.Size() < kQueueLimit; });
        if (t_busy)
            t_busy->Start();
    }
    if (!g_gsq.buf.empty())
    {
        g_gsq.chunkBytes += g_gsq.buf.size();
        g_gsq.chunks.push_back(std::move(g_gsq.buf));
        g_gsq.buf = g_gsq.Spare();
    }
    for (Bytes& b : out)
        if (!b.empty())
            g_gsq.chunkBytes += b.size(), g_gsq.chunks.push_back(std::move(b));
    out.clear();
    g_gsq.chunkBytes += seg.to - seg.from;
    g_gsq.sholds.push_back(seg.batch);
    while (t_stageSpare.size() < 16 && !g_gsq.spare.empty())
        t_stageSpare.push_back(g_gsq.Spare());
    g_gsq.work.notify_one();
}

// Segments run and not committed yet: whichever worker finishes one commits all whose turn has come,
// and goes on with its next. (Each worker used to wait for its own turn after every segment, and a
// picture is many: the second picture's worker ran one segment and slept until the first was through.)
struct VuDone
{
    std::vector<Bytes> out;
    VuSeg seg;
    VuDone(std::vector<Bytes>&& o, VuSeg&& s) : out(std::move(o)), seg(std::move(s)) {}
    VuDone(VuDone&&) = default;
};
std::map<uint64_t, VuDone> g_vuDone; // by sequence number (g_commitM)

DWORD WINAPI VuWorkerThread(void* arg)
{
    hal::BusyThread();
    const int w = int(reinterpret_cast<intptr_t>(arg));
    VuWorker& me = g_vw[w];
    t_vuThread = true;
    t_busy = &me.busy;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    hal::Vu1CtxUse(me.ctx);
    std::vector<Bytes> out;
    t_collect = &out;
    g_vuStage.reserve(kStage + (64u << 10));
    for (;;)
    {
        VuSeg s;
        {
            std::unique_lock lock(me.m);
            me.cv.wait(lock, [&] { return !me.q.empty(); });
            s = std::move(me.q.front());
            me.q.pop_front();
        }
        if (s.barrier || s.copy)
        {
            std::unique_lock lock(g_commitM);
            g_commitCv.wait(lock, [&] { return g_commitSeq == s.seq; });
        }
        me.busy.Start();
        if (s.copy)
            hal::Vu1CtxCopyState(me.ctx, g_vw[1 - w].ctx);
        if (s.first)
        {
            hal::Vu1CtxSetVif(me.ctx, s.vif);
            hal::Vif1RefSourceNow(s.refAddr, s.refQwc);
        }
        bool referenced = false;
        RunVuRecords(s.batch->data() + s.from, s.batch->data() + s.to, referenced);
        FlushStage();
        me.busy.Stop();
        {
            std::lock_guard lock(g_commitM);
            const uint64_t seq = s.seq;
            g_vuDone.emplace(std::piecewise_construct, std::forward_as_tuple(seq), std::forward_as_tuple(std::move(out), std::move(s)));
            out.clear();
            for (auto it = g_vuDone.begin(); it != g_vuDone.end() && it->first == g_commitSeq; it = g_vuDone.erase(it))
            {
                CommitSegment(it->second.out, it->second.seg);
                g_segBytes -= it->second.seg.to - it->second.seg.from;
                g_commitSeq++;
            }
        }
        g_commitCv.notify_all();
    }
}

// The dispatcher (the VU1 thread with GT4_VU_WORKERS): the ring's records cut into segments, the
// VIF1 registers followed in its shadow
void VuDispatch(const std::shared_ptr<Bytes>& batch)
{
    const uint8_t* const base = batch->data();
    const uint8_t* p = base;
    const uint8_t* const end = base + batch->size();
    static void* shadow = nullptr;
    static VuSeg cur;
    static uint64_t picture = 0, lastPic[2] = { 0, 1ull << 62 }; // (worker 1 has run none: it copies first)
    static bool sawHud = false, nextBarrier = false;
    if (!shadow)
    {
        shadow = hal::Vu1CtxNew(false, false);
        hal::Vu1CtxUse(shadow);
        for (int w = 0; w < 2; w++)
        {
            g_vw[w].ctx = hal::Vu1CtxNew(true, true);
            CloseHandle(hal::CreateGameThread(1u << 20, VuWorkerThread, reinterpret_cast<void*>(intptr_t(w))));
        }
        g_spareCap = 48;
        Log("vu1: GT4_VU_WORKERS=2, race pictures on two workers");
    }
    size_t segFrom = 0;
    auto submit = [&] {
        cur.batch = batch, cur.from = segFrom, cur.to = size_t(p - base);
        segFrom = cur.to;
        if (cur.to == cur.from)
            return;
        VuWorker& w = g_vw[cur.picture & 1];
        {
            // (as the ring's own limit: the DMA side waits when the workers are behind)
            std::unique_lock lock(g_commitM);
            if (g_segBytes > kRingLimit)
            {
                g_busyVu.Stop();
                g_commitCv.wait(lock, [] { return g_segBytes <= kRingLimit; });
                g_busyVu.Start();
            }
            cur.seq = g_segSeq++;
            g_segBytes += cur.to - cur.from;
        }
        {
            std::lock_guard lock(w.m);
            w.q.push_back(std::move(cur));
        }
        w.cv.notify_one();
        cur = VuSeg();
        cur.picture = picture;
    };
    while (p < end)
    {
        uint32_t head[4];
        memcpy(head, p, 16);
        const uint8_t* data = p + 32;
        const uint8_t* next = data + ((size_t(head[3]) + 15) & ~size_t(15));
        const uint32_t cmd = head[1] >> 24 & 0x7F, entry = (head[1] & 0xFFFF) * 8;
        const bool mscal = head[0] == kVuCommand && (cmd == 0x14 || cmd == 0x15);
        if (mscal && entry == 0x1C48 && sawHud)
        {
            // a race picture starts
            submit();
            sawHud = false;
            picture++;
            const int w = int(picture & 1);
            cur.picture = picture;
            cur.first = true;
            cur.barrier = nextBarrier;
            nextBarrier = false;
            cur.copy = lastPic[w] + 2 != picture;
            if (cur.copy)
                nextBarrier = true;
            lastPic[w] = picture;
            hal::Vu1CtxGetVif(shadow, cur.vif);
            hal::Vif1RefSourceGet(cur.refAddr, cur.refQwc);
        }
        if (mscal && entry == 0x3D50)
            sawHud = true;
        if (head[0] == kVuCommand)
            hal::Vu1Command(head[1], reinterpret_cast<const uint32_t*>(data), head[2]);
        else if (head[0] == kVuRef)
            hal::Vif1RefSourceNow(head[1], head[2]);
        p = next;
    }
    submit(); // (the picture goes on in its next segment, on the same worker)
}

DWORD WINAPI VuThread(void*)
{
    t_vuThread = true;
    t_busy = &g_busyVu;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    if (!g_vuWorkers) // (else it only hands out the work)
        hal::BusyThread();
    hal::OwnCore(0);
    Bytes local;
    for (;;)
    {
        if (g_vr.queued.load(std::memory_order_relaxed) < 16384)
        {
            g_busyVu.Stop();
            {
                std::lock_guard lock(g_vr.m); // (who waits for it to be done need not wait for the watch too)
                g_vr.busy = false;
                if (g_vr.buf.empty())
                    g_vr.idle.notify_all();
            }
            hal::WatchFor(g_vr.queued, 16384);
            g_busyVu.Start();
        }
        {
            std::unique_lock lock(g_vr.m);
            g_vr.busy = false;
            if (g_vr.buf.empty())
                g_vr.idle.notify_all();
            g_vr.waiting = true;
            g_busyVu.Stop();
            g_vr.work.wait(lock, [] { return !g_vr.buf.empty(); });
            g_busyVu.Start();
            g_vr.waiting = false;
            local.clear();
            std::swap(local, g_vr.buf);
            g_vr.queued.store(0, std::memory_order_relaxed);
            g_vr.busy = true;
            g_vr.space.notify_all();
        }
        const uint8_t* p = local.data();
        const uint8_t* end = p + local.size();
        bool referenced = false; // (records in the stage point into `local`)
        struct Flush
        {
            Bytes& local;
            bool& referenced;
            ~Flush()
            {
                FlushStage();
                if (!referenced)
                    return;
                // `local` goes with the queue until the GS thread has run it; a spare comes back
                std::lock_guard lock(g_gsq.m);
                g_gsq.chunkBytes += local.size();
                g_gsq.holds.push_back(std::move(local));
                local = Bytes();
                if (!g_gsq.vuSpare.empty())
                    local = std::move(g_gsq.vuSpare.back()), g_gsq.vuSpare.pop_back();
            }
        } flush{ local, referenced }; // (before it waits for more)
        if (g_vuWorkers)
        {
            // (no copies: the workers' segments point into the batch)
            VuDispatch(WrapBatch(local));
            local = TakeBatchBuffer();
            continue;
        }
        RunVuRecords(p, end, referenced);
    }
}

// everything bound for the GS goes through the VU1 thread when there is one (it keeps the order)
void Queue(uint32_t kind, const uint8_t* data, uint32_t qwc, bool wait = true, uint64_t tag = 0)
{
    // GT4_QUEUE_LOG=seconds: what goes to the GS by PATH2 and PATH3 from then on, 3000 packets
    if (static const double from = getenv("GT4_QUEUE_LOG") ? atof(getenv("GT4_QUEUE_LOG")) : -1; from >= 0 && hal::GameSeconds() > from && (kind == kRecPath2 || kind == kRecPath3))
    {
        static int told = 0;
        if (told++ < 3000)
        {
            uint64_t t[2];
            memcpy(t, data, 16);
            uint32_t h = 0;
            for (uint32_t k = 0; k < qwc * 4; k++)
                h = (h ^ reinterpret_cast<const uint32_t*>(data)[k]) * 0x01000193u;
            Log("queue: path %u qwc %u from %08X tag %016llX %016llX hash %08X", kind == kRecPath2 ? 2 : 3, qwc, unsigned(uintptr_t(data)), (unsigned long long)t[0], (unsigned long long)t[1], h);
        }
    }
    if (t_dmaThread && (kind == kRecPath2 || kind == kRecPath3))
        SnoopTrx(t_snoop[kind == kRecPath3], data, qwc);
    if (g_mtvu && !t_vuThread)
        RingPush(kVuGs, kind, qwc, tag, data, qwc * 16, wait);
    else
        QueueGs(kind, data, qwc, wait, tag);
}

void Vu1Issue(uint32_t code, const uint32_t* p, uint32_t words)
{
    if (g_mtvu)
        RingPush(kVuCommand, code, words, 0, p, words * 4, true);
    else
        hal::Vu1Command(code, p, words);
}

// VIF1
struct VifState
{
    uint32_t pendingDirect = 0; // quadwords of DIRECT data still to come
    uint32_t skipWords = 0;     // words of a VU1 command's payload still to gather
    uint32_t vuCode = 0;        // that command
    std::vector<uint32_t> vuData;
    uint32_t irqCode = 0;       // a VIFcode with the interrupt bit, raised once its data is through
    std::map<uint32_t, uint32_t> mscalSeen;
};
VifState g_vif1;
bool g_vifLogged = false;

volatile uint32_t& IoReg(uint32_t address) { return *reinterpret_cast<volatile uint32_t*>(uintptr_t(address)); }
constexpr uint32_t kVif1Stat = 0x10003C00, kVif1Fbrst = 0x10003C10, kVif1Code = 0x10003C80;

// A VIFcode with bit 31 set: VIF1 stops after it (STAT.VIS, STAT.INT, CODE = the VIFcode) and
// raises the VIF1 interrupt; the game's handler reads CODE and resumes it with FBRST.STC, now or
// later (GT4 holds VIF1 there until the previous frame's FINISH). The registers are plain memory
// here, so the stall polls for the STC write; PATH3 and the other channels keep running meanwhile.
void Vif1Interrupt(uint32_t code)
{
    if (!hal::DmacLazyFlush())
        hal::VuStageFlush(); // (lazy: DmacIdle hands it over once the handler is a little late)
    hal::WaitLog waited("VIF1 interrupt stall", false); // (the game's own wait for its handler)
    IoReg(kVif1Fbrst) = 0;
    IoReg(kVif1Code) = code;
    IoReg(kVif1Stat) |= 0xC00u; // VIS, INT
    hal::DmacVif1Stall(true);
    hal::RaiseIntc(hal::kIntcVif1);
    const ULONGLONG start = GetTickCount64();
    LARGE_INTEGER stall0;
    QueryPerformanceCounter(&stall0);
    unsigned spins = 0;
    while (!(IoReg(kVif1Fbrst) & 8u))
    {
        if (hal::DmacServiceOthers(1))
            spins = 0; // (more may follow at once: spin, not sleep)
        if (GetTickCount64() - start > 3000)
        {
            Log("vif1: interrupt %08X not acknowledged in 3 s, resuming (ch2 chcr %08X tadr %08X, %s)", code, IoReg(0x1000A000), IoReg(0x1000A030), hal::DmacPath3Held() ? "held" : "free");
            break;
        }
        if (spins == 400)
            RingKick();
        hal::DmacIdle(spins);
    }
    LARGE_INTEGER stall1;
    QueryPerformanceCounter(&stall1);
    hal::g_vifStall += stall1.QuadPart - stall0.QuadPart, hal::g_vifStalls++;
    hal::DmacVif1Stall(false);
    IoReg(kVif1Fbrst) = 0;
    IoReg(kVif1Stat) &= ~0xC00u;
}

void VifWords(const uint32_t* w, uint32_t count)
{
    uint32_t i = 0;
    while (i < count)
    {
        if (g_vif1.irqCode && !g_vif1.pendingDirect && !g_vif1.skipWords)
            Vif1Interrupt(std::exchange(g_vif1.irqCode, 0u));
        if (g_vif1.pendingDirect)
        {
            const uint32_t avail = (count - i) / 4;
            const uint32_t n = std::min(avail, g_vif1.pendingDirect);
            if (n == 0)
                return; // DIRECT data is quadword aligned; a partial quadword cannot happen
            Queue(kRecPath2, reinterpret_cast<const uint8_t*>(w + i), n);
            g_vif1.pendingDirect -= n;
            i += n * 4;
            continue;
        }
        if (g_vif1.skipWords)
        {
            const uint32_t n = std::min(count - i, g_vif1.skipWords);
            g_vif1.vuData.insert(g_vif1.vuData.end(), w + i, w + i + n);
            g_vif1.skipWords -= n;
            i += n;
            if (!g_vif1.skipWords)
                Vu1Issue(g_vif1.vuCode, g_vif1.vuData.data(), uint32_t(g_vif1.vuData.size()));
            continue;
        }
        const uint32_t code = w[i++];
        const uint32_t cmd = (code >> 24) & 0x7F;
        const uint32_t imm = code & 0xFFFF;
        if (code & 0x80000000u)
            g_vif1.irqCode = code;
        const uint32_t num = (code >> 16) & 0xFF;
        if (cmd == 0x50 || cmd == 0x51) // DIRECT, DIRECTHL: imm quadwords of GIF data, after aligning to a quadword
        {
            while (i & 3)
                i++;
            g_vif1.pendingDirect = imm ? imm : 65536;
            continue;
        }
        if (const uint32_t words = hal::Vu1PayloadWords(code))
        {
            if (count - i >= words) // (all of it here: from where it lies)
            {
                Vu1Issue(code, w + i, words);
                i += words;
                continue;
            }
            g_vif1.vuCode = code;
            g_vif1.vuData.clear();
            g_vif1.skipWords = words;
            continue;
        }
        if (cmd == 0x14 || cmd == 0x15)
        {
            if (g_vif1.mscalSeen[imm]++ == 0 && getenv("GT4_TRACE_RACE"))
                Log("trace: vif1 cmd %02X imm %04X first seen (vu1 pc %04X)", unsigned(cmd), unsigned(imm), unsigned(imm) * 8);
        }
        const bool known = hal::Vu1Handles(code);
        if (known)
            Vu1Issue(code, nullptr, 0);
        if (!known && cmd != 0x00 && cmd != 0x06 && cmd != 0x07 && (cmd < 0x10 || cmd > 0x13) && !g_vifLogged)
        {
            g_vifLogged = true;
            Log("vif1: unknown VIFcode %08X", code);
        }
        (void)num;
    }
    if (g_vif1.irqCode && !g_vif1.pendingDirect && !g_vif1.skipWords)
        Vif1Interrupt(std::exchange(g_vif1.irqCode, 0u));
}
}

namespace hal
{
// XGKICK: GIF packets from VU1 data memory starting at quadword `qaddr`, through the one with EOP
uint32_t g_path1Kicks = 0;
// (per thread: with GT4_VU_WORKERS each worker and the dispatcher follow the stream themselves)
thread_local uint32_t g_refAddr = 0, g_refQwc = 0, g_batchEntry = 0, g_batchRef = 0, g_batchRefQwc = 0, g_kickOrd = 0;
std::atomic<int64_t> g_vifStall{ 0 }; // QPC ticks VIF1 stood still for the game's handler (GT4_PROF: freewait)
std::atomic<uint32_t> g_vifStalls{ 0 };
void Vif1RefSourceNow(uint32_t addr, uint32_t qwc) { g_refAddr = addr, g_refQwc = qwc; }
void Vif1RefSourceGet(uint32_t& addr, uint32_t& qwc) { addr = g_refAddr, qwc = g_refQwc; }
const int g_waitLogMs = [] { const char* e = getenv("GT4_WAIT_LOG"); return e ? atoi(e) : 0; }();
WaitLog::WaitLog(const char* w, bool holdClock) : what(w), hold(holdClock)
{
    if (hold)
        ClockWaitBegin();
    if (g_waitLogMs > 0 || g_waitSum)
    {
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        from = t.QuadPart;
    }
}
WaitLog::~WaitLog()
{
    if (hold)
        ClockWaitEnd();
    if (!from)
        return;
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    const double ms = double(t.QuadPart - from) * 1000.0 / double(f.QuadPart);
    if (g_waitSum)
    {
        static std::mutex m;
        static std::map<std::string, std::pair<double, unsigned>> sum;
        static ULONGLONG next = GetTickCount64() + 5000;
        std::lock_guard l(m);
        auto& e = sum[what];
        e.first += ms, e.second++;
        if (GetTickCount64() >= next)
        {
            next += 5000;
            for (auto& [k, v] : sum)
                Log("waitsum: %s %.0f ms in 5 s, %u times", k.c_str(), v.first, v.second);
            sum.clear();
        }
    }
    static std::atomic<int> told{ 0 };
    static const int told_max = getenv("GT4_WAIT_LOG_MAX") ? atoi(getenv("GT4_WAIT_LOG_MAX")) : 500;
    if (ms >= g_waitLogMs && told.fetch_add(1) < told_max)
        Log("wait: %s %.2f ms", what, ms);
}
void Vif1RefSource(uint32_t addr, uint32_t qwc)
{
    if (g_mtvu)
        RingPush(kVuRef, addr, qwc, 0, nullptr, 0, true);
    else
        Vif1RefSourceNow(addr, qwc);
}
void Vif1BatchStart(uint32_t entry) { g_batchEntry = entry, g_batchRef = g_refAddr, g_batchRefQwc = g_refQwc, g_kickOrd = 0; }
// A shape drawn natively, in PATH1's order (src/native/shape.cpp)
void GifShape(const native::ShapeDraw& s)
{
    uint64_t key = 0x9E3779B97F4A7C15ull;
    for (const uint64_t x : { uint64_t(g_batchEntry), uint64_t(g_batchRef), uint64_t(g_batchRefQwc), uint64_t(g_kickOrd++) })
        key = (key ^ x) * 0xFF51AFD7ED558CCDull, key ^= key >> 29;
    Queue(kRecShape, reinterpret_cast<const uint8_t*>(&s), uint32_t(sizeof s / 16), true, key | 1);
}
// GT4's colour curves: one VU1 program (7AA) sends the whole picture through them in 70 tiles of 56 sprites, a packet each,
// the same ones picture after picture. The renderer does it in the pass that puts the scene into the display buffer
// (FoldCurves), but the 3900 sprites went through every thread on the way there, half of what the GS threads had to do.
// The first tile is sent on as it comes; the others wait, and when the whole set is one the renderer knows (by the hash of
// its packets) a note goes in their place: should it need them after all it makes them from those it kept
// (gs_renderer.cpp, TileSets). GT4_TILE_SETS=0: always all of them.
struct TileRun
{
    bool on = false;
    uint32_t count = 0;
    uint64_t h[2] = {};
    std::vector<uint8_t> packets;                          // after the first, one after another
    std::vector<std::pair<uint32_t, uint64_t>> each;       // their quadwords and tags
    // (where the game has its CLUT with the scratch buffer beside it, and the picture, changes from one picture to the next:
    // TEX0 counts by how far its addresses are from the first ones; TEX0_2 reads the scratch buffer)
    uint32_t tbp0 = ~0u, cbp0 = ~0u;
    uint64_t Placed(uint64_t v, bool second)
    {
        const uint32_t tbp = uint32_t(v & 0x3FFF), cbp = uint32_t((v >> 37) & 0x3FFF);
        if (cbp0 == ~0u)
            cbp0 = cbp;
        if (!second && tbp0 == ~0u)
            tbp0 = tbp;
        v &= ~(0x3FFFull << 37 | 0x3FFFull);
        return v | ((tbp - (second ? cbp0 : tbp0)) & 0x3FFF) | uint64_t((cbp - cbp0) & 0x3FFF) << 37;
    }
    void Hash(const uint8_t* d, uint32_t qwc)
    {
        uint64_t a = h[0], b = h[1];
        uint32_t packed = 0, skip = 0, reg = 0, nreg = 0; // quadwords of a PACKED tag, of any other kind, still to come
        uint64_t regs = 0;
        bool list = false; // (that other kind REGLIST)
        for (uint32_t k = 0; k < qwc; k++)
        {
            uint64_t x[2];
            memcpy(x, d + size_t(k) * 16, 16);
            if (packed)
            {
                packed--;
                if (((regs >> (reg * 4)) & 0xF) == 0xE) // A+D
                    if (const uint32_t to = uint32_t(x[1] & 0xFF); to == 0x06 || to == 0x07)
                        x[0] = Placed(x[0], to == 0x07);
                reg = reg + 1 == nreg ? 0 : reg + 1;
            }
            else if (skip)
            {
                skip--;
                for (int e = 0; e < 2 && list; e++)
                {
                    if (const uint32_t to = uint32_t(regs >> (reg * 4)) & 0xF; to == 0x06 || to == 0x07)
                        x[e] = Placed(x[e], to == 0x07);
                    reg = reg + 1 == nreg ? 0 : reg + 1;
                }
            }
            else
            {
                const uint32_t nloop = uint32_t(x[0] & 0x7FFF), flg = uint32_t(x[0] >> 58) & 3;
                nreg = uint32_t(x[0] >> 60) ? uint32_t(x[0] >> 60) : 16, regs = x[1], reg = 0, list = flg == 1;
                (flg == 0 ? packed : skip) = flg == 0 ? nloop * nreg : flg == 1 ? (nloop * nreg + 1) / 2 : nloop;
            }
            a ^= x[0], b ^= x[1];
            // (two 32 x 32 products a quadword: 64-bit ones are library calls here)
            a = uint64_t(uint32_t(a)) * 0x9E3779B1u + (a >> 32), b = uint64_t(uint32_t(b)) * 0x85EBCA77u + (b >> 32);
            const uint64_t t = a;
            a = b + 0x165667B19E3779F9ull, b = t ^ (t >> 15);
        }
        h[0] = a, h[1] = b;
    }
};
thread_local TileRun t_tiles;
std::atomic<uint64_t> g_tilesKnown[8]{};
void TilesLearned(uint64_t hash)
{
    static uint32_t next = 0;
    for (const auto& k : g_tilesKnown)
        if (k.load(std::memory_order_relaxed) == hash)
            return;
    g_tilesKnown[next++ % 8].store(hash, std::memory_order_release);
}
static void TilesSay(uint64_t hash, uint32_t count, const uint8_t* last, uint32_t qwc)
{
    const uint64_t h[2] = { hash, uint64_t(count) | uint64_t(last != nullptr) << 32 };
    QueueGsWith(kRecTiles, 1 + qwc, true, 0, [&](uint8_t* d) {
        memcpy(d, h, 16);
        if (qwc)
            memcpy(d + 16, last, size_t(qwc) * 16);
    });
}
void TilesBegin()
{
    static const bool on = !getenv("GT4_TILE_SETS") || atoi(getenv("GT4_TILE_SETS")) != 0;
    TileRun& t = t_tiles;
    if (!on || !g_mtvu || !t_vuThread || g_vuWorkers)
        return;
    t.on = true, t.count = 0, t.h[0] = 0x27D4EB2F165667C5ull, t.h[1] = 0x9E3779B97F4A7C15ull, t.packets.clear(), t.each.clear(), t.tbp0 = t.cbp0 = ~0u;
    TilesSay(0, 0, nullptr, 0);
}
void TilesEnd()
{
    TileRun& t = t_tiles;
    if (!t.on)
        return;
    t.on = false;
    const uint64_t hash = (t.h[0] ^ (t.h[1] << 1 | t.h[1] >> 63)) | 1;
    bool known = t.count > 1 && !GetSettings().frameInterpolation;
    if (known)
    {
        known = false;
        for (const auto& k : g_tilesKnown)
            known = known || k.load(std::memory_order_acquire) == hash;
    }
    static const bool turns = getenv("GT4_TILE_SETS") && atoi(getenv("GT4_TILE_SETS")) == 3; // (every other second, to compare)
    known = known && !(turns && (int(GameSeconds()) & 1));
    if (known)
    {
        const uint32_t qwc = t.each.back().first;
        TilesSay(hash, t.count, t.packets.data() + t.packets.size() - size_t(qwc) * 16, qwc);
        return;
    }
    const uint8_t* p = t.packets.data();
    for (const auto& [qwc, tag] : t.each)
    {
        QueueGsWith(kRecPath1, qwc, true, tag, [&, n = qwc](uint8_t* d) { memcpy(d, p, size_t(n) * 16); });
        p += size_t(qwc) * 16;
    }
    if (t.count)
        TilesSay(hash, t.count, nullptr, 0);
}
void GifPath1(const uint8_t* mem, uint32_t qaddr)
{
    g_path1Kicks++;
    // the packets' extent from their tags, then copied out of the (wrapping) data memory straight
    // into the GS queue
    uint32_t n = 0;
    while (n < 0x400)
    {
        const uint8_t* q = mem + ((qaddr + n) & 0x3FF) * 16;
        uint64_t tag;
        memcpy(&tag, q, 8);
        const uint32_t nloop = uint32_t(tag & 0x7FFF), flg = uint32_t((tag >> 58) & 3);
        uint32_t nreg = uint32_t((tag >> 60) & 0xF);
        if (nreg == 0)
            nreg = 16;
        const uint32_t body = flg == 0 ? nloop * nreg : flg == 1 ? (nloop * nreg + 1) / 2 : nloop;
        const bool eop = (tag >> 15) & 1;
        n = std::min<uint32_t>(n + body + 1, 0x400);
        if (eop)
            break;
    }
    uint64_t key = 0x9E3779B97F4A7C15ull;
    for (const uint64_t x : { uint64_t(g_batchEntry), uint64_t(g_batchRef), uint64_t(g_batchRefQwc), uint64_t(g_kickOrd++) })
        key = (key ^ x) * 0xFF51AFD7ED558CCDull, key ^= key >> 29;
    const uint32_t q0 = qaddr & 0x3FF, first = std::min<uint32_t>(n, 0x400 - q0);
    auto fill = [&](uint8_t* d) {
        memcpy(d, mem + size_t(q0) * 16, size_t(first) * 16);
        memcpy(d + size_t(first) * 16, mem, size_t(n - first) * 16);
    };
    if (g_mtvu && !t_vuThread)
    {
        // (not the VU1 thread: through it, in order)
        uint8_t copy[0x400 * 16];
        fill(copy);
        Queue(kRecPath1, copy, n, true, key | 1);
    }
    else if (TileRun& t = t_tiles; t.on)
    {
        const size_t at = t.packets.size();
        t.packets.resize(at + size_t(n) * 16);
        fill(t.packets.data() + at);
        t.Hash(t.packets.data() + at, n);
        if (t.count++ == 0)
        {
            QueueGsWith(kRecPath1, n, true, key | 1, fill);
            t.packets.clear();
        }
        else
            t.each.push_back({ n, key | 1 });
    }
    else
        QueueGsWith(kRecPath1, n, true, key | 1, fill); // never 0 (0: not a VU1 batch)
}
// The DMA side's own walk of PATH3's GIFtags, the way GifData steps through them: whether a
// transfer carries IMAGE data (a local-memory upload) is known here at once, where counting the
// GS thread's uploads meant waiting for it to catch up (src/hal/dmac.cpp, a stalled VIF1).
GifState g_path3Scan;
uint64_t g_path3Images = 0;
void ScanPath3(GifState& s, const uint8_t* q, uint32_t qwc)
{
    const uint8_t* end = q + size_t(qwc) * 16;
    while (q < end)
    {
        if (!s.inPacket)
        {
            uint64_t tag;
            memcpy(&tag, q, 8);
            q += 16;
            s.nloop = uint32_t(tag & 0x7FFF);
            s.flg = uint32_t((tag >> 58) & 3);
            s.nreg = uint32_t((tag >> 60) & 0xF);
            if (s.nreg == 0)
                s.nreg = 16;
            s.loop = 0;
            s.reg = 0;
            s.inPacket = s.nloop != 0;
            if (s.flg == 2 || s.flg == 3)
                s.nreg = 1;
            continue;
        }
        switch (s.flg)
        {
        case 0:
            q += 16;
            if (++s.reg == s.nreg)
                s.reg = 0, s.loop++;
            break;
        case 1:
            for (int half = 0; half < 2 && s.loop < s.nloop; half++)
                if (++s.reg == s.nreg)
                    s.reg = 0, s.loop++;
            q += 16;
            break;
        default:
        {
            const uint32_t n = std::min<uint32_t>(s.nloop - s.loop, uint32_t((end - q) / 16));
            g_path3Images++;
            q += size_t(n) * 16;
            s.loop += n;
            break;
        }
        }
        if (s.loop >= s.nloop)
            s.inPacket = false;
    }
}
void GifPath3(const uint8_t* data, uint32_t qwc)
{
    ScanPath3(g_path3Scan, data, qwc);
    Queue(kRecPath3, data, qwc);
}
uint64_t GifPath3Images() { return g_path3Images; }
void GsEndFrame(GsClose why, int64_t afterVblankNs, int view, uint32_t pose)
{
    const volatile uint64_t* priv = reinterpret_cast<const volatile uint64_t*>(uintptr_t(0x12000000));
    // PMODE, SMODE2, DISPFB2, DISPLAY2 now; the frame closes after the data queued before it
    // (a triple screen pass's view goes in a third quadword: GsFrame::view)
    const uint64_t regs[6] = { priv[0], priv[0x20 / 8], priv[0x90 / 8], priv[0xA0 / 8], uint64_t(view + 1) | uint64_t(pose) << 8, 0 };
    // a Mid picture is shown afterVblankNs past the VBLANK it follows (the presenter waits)
    // (a VBLANK's own close carries when the VBLANK was due instead: GsFrame::vblankAt)
    int64_t presentAt = 0;
    if (why == GsClose::Mid)
        presentAt = std::chrono::duration_cast<std::chrono::nanoseconds>((LastVblankTime() + std::chrono::nanoseconds(afterVblankNs)).time_since_epoch()).count();
    else if (why == GsClose::Vblank)
        presentAt = std::chrono::duration_cast<std::chrono::nanoseconds>(LastVblankTime().time_since_epoch()).count();
    Queue(why == GsClose::Vblank ? kRecEndFrame : why == GsClose::Tick ? kRecPresentTick : kRecPresentMid, reinterpret_cast<const uint8_t*>(regs), view >= 0 ? 3 : 2, false, uint64_t(presentAt));
}
void GifLampRecord()
{
    static const uint8_t none[16] = {};
    Queue(kRecLamp, none, 1);
}
void GsDrain()
{
    // GT4_PROF: how often the DMA side waits for the GS thread to catch up, and for how long
    static const bool prof = getenv("GT4_PROF") != nullptr;
    LARGE_INTEGER a = {}, b, f;
    if (prof)
        QueryPerformanceCounter(&a);
    hal::WaitLog waited("GS drain", true);
    if (g_mtvu)
    {
        RingKick(); // (called by the walker itself: what it holds comes first)
        std::unique_lock vl(g_vr.m);
        g_vr.idle.wait(vl, [] { return g_vr.buf.empty() && !g_vr.busy; });
    }
    if (g_vuWorkers)
    {
        std::unique_lock lock(g_commitM);
        g_commitCv.wait(lock, [] { return g_commitSeq == g_segSeq; });
    }
    {
        std::unique_lock lock(g_gsq.m);
        g_gsq.idle.wait(lock, [] { return g_gsq.Empty() && !g_gsq.busy; });
    }
    GsBackDrain();
    if (prof)
    {
        static LONGLONG waited = 0;
        static unsigned calls = 0;
        static ULONGLONG next = GetTickCount64() + 5000;
        QueryPerformanceCounter(&b);
        waited += b.QuadPart - a.QuadPart, calls++;
        if (GetTickCount64() >= next)
        {
            QueryPerformanceFrequency(&f);
            Log("gsdrain: %u drains, %.0f ms waiting on the GS thread over 5 s", calls, waited * 1000.0 / f.QuadPart);
            waited = 0, calls = 0;
            next += 5000;
        }
    }
}
void GsBusyThread(int which) { t_busy = which == 2 ? &g_busyBack : which == 1 ? &g_busyVu : &g_busyGs; }
void GsBusyPause()
{
    if (t_busy)
        t_busy->Stop();
}
void GsBusyResume()
{
    if (t_busy)
        t_busy->Start();
}
void Vif1Chain(bool on)
{
    static const bool off = getenv("GT4_RING_BATCH") && !atoi(getenv("GT4_RING_BATCH")); // (test: the old way)
    if (!g_mtvu || off)
        return;
    t_ringLazy = on;
    if (!on)
        RingKick();
}
void Vif1Data(const uint8_t* data, uint32_t qwc) { VifWords(reinterpret_cast<const uint32_t*>(data), qwc * 4); }
void Vif1Tag(const uint8_t* upper) { VifWords(reinterpret_cast<const uint32_t*>(upper), 2); }
}

static uint64_t g_hfrParts[5]; // gt4_hfr_load_parts
void PresenterGpuBusy(uint64_t& us, uint64_t& pictures); // (src/host/presenter.cpp)
// the busiest render thread's (VU1, GS, GS back) busy time since the last call, or the GPU's time on
// the pictures it finished since, if more, in microseconds (the high frame rate loop's load and its
// GT4_PROF stats, once a step: func_001016E8 override). Without the GPU's, pictures the GPU had no
// time for were merged into later ones (all of them still drawn) and fewer were shown.
extern "C" unsigned GT4_GAME_ABI gt4_hfr_load_us(void)
{
    static int64_t lastGs = 0, lastVu = 0;
    static LARGE_INTEGER f{};
    if (!f.QuadPart)
        QueryPerformanceFrequency(&f);
    static int64_t lastBack = 0;
    const int64_t gs = g_busyGs.total.load(std::memory_order_relaxed), vu = g_busyVu.total.load(std::memory_order_relaxed);
    const int64_t back = g_busyBack.total.load(std::memory_order_relaxed);
    int64_t d = std::max(std::max(gs - lastGs, vu - lastVu), back - lastBack);
    if (g_vuWorkers)
    {
        // (the workers' busier one stands for VU1)
        static int64_t lastW[2] = {};
        int64_t wd = 0;
        for (int w = 0; w < 2; w++)
        {
            const int64_t t = g_vw[w].busy.total.load(std::memory_order_relaxed);
            wd = std::max(wd, t - lastW[w]);
            lastW[w] = t;
        }
        d = std::max(d, wd);
        g_hfrParts[0] += uint64_t(wd) * 1000000 / f.QuadPart;
    }
    static uint64_t lastGpu = 0, lastShown = 0;
    uint64_t gpu = 0, shown = 0;
    PresenterGpuBusy(gpu, shown);
    const uint64_t gpuUs = gpu - lastGpu;
    g_hfrParts[3] += gpuUs, g_hfrParts[4] += shown - lastShown;
    lastGpu = gpu, lastShown = shown;
    d = std::max(d, int64_t(gpuUs * uint64_t(f.QuadPart) / 1000000));
    g_hfrParts[0] += uint64_t(vu - lastVu) * 1000000 / f.QuadPart, g_hfrParts[1] += uint64_t(gs - lastGs) * 1000000 / f.QuadPart;
    g_hfrParts[2] += uint64_t(back - lastBack) * 1000000 / f.QuadPart;
    lastGs = gs, lastVu = vu, lastBack = back;
    return unsigned(d * 1000000 / f.QuadPart);
}
// each render thread's busy time so far over the steps gt4_hfr_load_us measured (VU1, GS, GS back), in us
// (and the GPU's time, then the pictures it finished)
extern "C" void gt4_hfr_load_parts(uint64_t us[5]) { memcpy(us, g_hfrParts, sizeof g_hfrParts); }
