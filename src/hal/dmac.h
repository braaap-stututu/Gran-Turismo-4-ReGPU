// The EE DMA controller (src/hal/dmac.cpp).
#pragma once
#include <cstdint>

namespace hal
{
void DmacStart();
uint64_t DmacTransfers();
bool DmacServiceOthers(int stalled); // on the DMA thread, while `stalled` waits: run any other started channel (true: one ran)
void DmacVif1Stall(bool stalled);
// A DMA-side poll loop's backoff: spins (PAUSE) for its first 2000 rounds, then waits 100 us on
// a high-resolution timer (Sleep(0) returned at once at the DMA thread's priority: a core spent
// in syscalls). Reset `spins` to 0 after activity.
void DmacIdle(unsigned& spins);
void DmacNudge();
bool DmacLazyFlush(); // GT4_LAZY_FLUSH (dmac.cpp) // the DMA thread, asleep in DmacIdle, looks again now (GT4_DMA_NUDGE)
bool DmacPath3Held(); // VIF1 entered/left an interrupt stall (PATH3 arbitration)
void DmacComplete(int channel); // STR off, D_STAT CIS, the game's handlers: for channels other modules drive (IPU)
uint32_t DmacStatus();             // D_STAT (src/hal/ipu.cpp traps the DMAC control page)
void DmacStatusRaise(uint32_t bits); // sets D_STAT interrupt status bits
void RaiseDmac(int channel); // src/hal/kernel.cpp: runs the game's DMAC handlers for the channel
}
