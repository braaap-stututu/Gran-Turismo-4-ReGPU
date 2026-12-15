// GIF and VIF1 paths (src/hal/gif.cpp), the DMA controller (src/hal/dmac.cpp).
#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <emmintrin.h>

namespace hal
{
void GifPath1(const uint8_t* mem, uint32_t qaddr); // XGKICK from VU1 data memory
void GifPath3(const uint8_t* data, uint32_t qwc);
uint64_t GifPath3Images();
// VU1 batch identity (frame interpolation): every XGKICK's GS packet carries a key made of the
// program's entry, the EE address and size of the last REF'd data before its MSCAL (a model's
// mesh, the same every frame) and the kick's ordinal since the MSCAL. DMA thread only.
void Vif1RefSource(uint32_t addr, uint32_t qwc);
void Vif1RefSourceNow(uint32_t addr, uint32_t qwc); // on the VU1 thread (src/hal/gif.cpp VuThread)
void Vif1RefSourceGet(uint32_t& addr, uint32_t& qwc); // this thread's (GT4_VU_WORKERS)
void TilesBegin(); // around the VU1 program that sends the colour curves' tiles
void TilesEnd();
void DmaThreadHere();  // this thread walks the DMA chains (gif.cpp, RingPush)
void VuStageFlush();   // what it has staged to the VU1 thread
bool GifTrxRegs(uint64_t out[3]); // the DMA thread's copy of BITBLTBUF, TRXPOS, TRXREG (false: not sure of them)
void Vif1BatchStart(uint32_t entry); // MSCAL (not MSCNT) // IMAGE-mode chunks PATH3 has carried so far (counted as queued)
void Vif1Chain(bool on); // the DMA thread starts (ends) a VIF1 chain: its data goes to the VU1 side in batches
void Vif1Data(const uint8_t* data, uint32_t qwc);
void Vif1Tag(const uint8_t* upper); // the upper 64 bits of a DMA tag with TTE set
// A wait of the emulated side on the host (scope object): with GT4_WAIT_LOG=<ms>, logged when it
// lasts longer; `holdClock`: the host renderer holding the DMA side back, past a quarter second of
// which the game clock stands still (src/hal/kernel.cpp)
// Before a render thread sleeps for more work: it watches for some a while first (200 us at most). With the shapes
// drawn natively the VU1 and GS threads run dry many times a picture, and each wake-up cost the thread that
// feeds them (the EE's) more than the work. `queued`: what waits, in bytes; less than `enough` gets a few
// microseconds to grow, so that the two threads don't meet at the lock for every record.
inline void WatchFor(const std::atomic<uint32_t>& queued, uint32_t enough)
{
    static const int us = getenv("GT4_WATCH_US") ? atoi(getenv("GT4_WATCH_US")) : 200;
    if (us <= 0)
        return;
    const auto now = [] { return std::chrono::steady_clock::now(); };
    const auto until = now() + std::chrono::microseconds(us);
    std::chrono::steady_clock::time_point some{};
    for (;;)
    {
        const uint32_t n = queued.load(std::memory_order_acquire);
        if (n >= enough)
            return;
        const auto t = now();
        if (n)
        {
            if (some.time_since_epoch().count() == 0)
                some = t;
            else if (t - some > std::chrono::microseconds(10))
                return;
        }
        else if (t >= until)
            return;
        for (int k = 0; k < 16; k++)
            _mm_pause();
    }
}
extern std::atomic<int64_t> g_vifStall;
extern std::atomic<uint32_t> g_vifStalls;
struct WaitLog
{
    WaitLog(const char* what, bool holdClock);
    ~WaitLog();
    WaitLog(const WaitLog&) = delete;
    WaitLog& operator=(const WaitLog&) = delete;
    const char* what;
    int64_t from = 0;
    bool hold;
};
}
