// The EE kernel, natively (src/hal/kernel.cpp).
#pragma once
#include <chrono>
#include <cstdint>
#include <vector>

namespace hal
{
// INTC causes
constexpr int kIntcGs = 0, kIntcSbus = 1, kIntcVblankStart = 2, kIntcVblankEnd = 3, kIntcVif0 = 4, kIntcVif1 = 5;
// The calling render thread gets a physical core to itself (rank 0 VU1, 1 GS back, 2 GS front): the
// rank-th core from the last, its first logical processor for this thread, and both kept from the
// process's other threads (CPU sets), so no busy thread of ours shares it through SMT (VU1 ran ~40%
// slower beside one). GT4_OWN_CORES=n gives ranks below n one (default 0: off), only while that
// leaves the others at least 4 cores. Off by default: the render thread then fell behind the
// pictures VU1 made, and fewer were shown (GPU "pictures in 5 s"), not more.
void OwnCore(int rank);
// One of the threads a race keeps busy (the game's, VIF1's, VU1's, the two GS ones, the renderer's) calls this:
// it then runs on the first logical processor of any core, so no two of them share a core through SMT.
// Windows mostly spreads them by itself, and then nothing changes; at times it keeps four of them on two
// cores for a whole run with the rest idle (a Ryzen 5800X: 145 pictures a second for 206). They stay free to
// move, so another program's busy core is left alone. With fewer than 6 cores nothing is set. GT4_SPREAD=0: off.
void BusyThread();
void KernelPoll(); // a game thread busy on a device: take pending interrupts now, as the EE would
bool IntcEnabled(int cause); // the cause's INTC mask bit (EnableIntc / DisableIntc)
bool DmacPending(); // a DMAC interrupt raised and not handled yet
void KernelBarrier(); // returns once no interrupt handler or kernel call is in progress
void RaiseIntc(int cause); // from a device thread: the game's INTC handlers run at the next kernel entry or tick

struct VideoMode
{
    int interlace = 1, mode = 2 /* NTSC */, field = 1;
};
VideoMode GetVideoMode();
void SetVideoMode(int interlace, int mode, int field);

void KernelInit();      // before the game's start-up sequence, on the thread that runs it
void KernelDescribe();  // log the threads (watchdog)
uint64_t VsyncCount();
std::chrono::steady_clock::time_point LastVblankTime(); // when the last VBLANK was due
// Game time in seconds: vsyncs / 59.94. The test aids (GT4_INPUT, GT4_SHOT, GT4_RUN_SECONDS)
// run on it, so a scripted route lands on the same frames whatever the speed or host load.
double GameSeconds();
// GT4_SPEED_PC=<hex PS2 address> (test runs): the first native call through that code pointer
// marks the game time and ends GT4_SPEED there; MarkSeconds is that time, or -1 before it
void NoteCodePointer(uint32_t pc);
double MarkSeconds();
// The DMA side held back by the host renderer (src/hal/gif.cpp WaitLog): past GT4_CLOCK_HOLD_MS
// of it the game clock stands still (TimerThread). Pairs may nest.
void ClockWaitBegin();
void ClockWaitEnd();
uint32_t ThreadFuncOfHost(unsigned long tid); // the entry of the game thread a host thread runs (0: none)

struct ThreadSnapshot
{
    int id = 0;
    int status = 0;
    int priority = 0;
    int waitType = 0;
    int waitId = 0;
    uint32_t func = 0;
    uint32_t hostTid = 0;
};
struct KernelSnapshot
{
    int currentTid = 0;
    uint32_t intcMask = 0;
    uint32_t pendingIntc = 0;
    bool dmacPending = false;
    uint64_t vsyncs = 0;
    uint64_t clockWaits = 0;
    uint64_t clockHolds = 0;
    size_t semaCount = 0;
    std::vector<ThreadSnapshot> threads;
};
KernelSnapshot GetKernelSnapshot();
void PhysStepStats(double& lastUs, double& meanUs, double& maxUs, uint64_t& samples);
}
