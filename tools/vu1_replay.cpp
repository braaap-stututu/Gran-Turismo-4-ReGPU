// VU1 replay: runs GT4_VU1_RECORD programs (src/hal/vu1.cpp) through src/hal/vu1_gen.cpp and writes
// one line per program (pc, end, a hash of the registers, flags and data memory after it, a hash of
// its PATH1 kicks, cycles). Two builds of vu1_gen.cpp give the same lines when they agree bit for bit.
// Build and compare MSVC against clang-cl: tools/vu1_replay.cmd REC. A third argument ("fast") hashes
// only the kick addresses, for timing Vu1Exec (ns per VU cycle).
#include "hal/vu1_rt.h"
#include <windows.h>
#include <timeapi.h>
#pragma comment(lib, "winmm.lib")
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <vector>
namespace hal
{
uint32_t Vu1Exec(Vu1& v, uint32_t pc);
uint32_t g_path1Kicks = 0;
static uint64_t g_kickHash = 1469598103934665603ull;
static bool g_fast = false;
static void Mix(uint64_t& h, const void* p, size_t n)
{
    const uint8_t* b = static_cast<const uint8_t*>(p);
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 1099511628211ull;
}
void GifPath1(const uint8_t* mem, uint32_t qaddr)
{
    g_path1Kicks++;
    Mix(g_kickHash, &qaddr, 4);
    if (g_fast) return;
    Mix(g_kickHash, mem, 0x4000); // (the packet and everything around it, as at the kick)
}
}
using namespace hal;
// VU1_REPLAY_PROF=n: the records n times over, the main thread's EIP sampled by a second thread
// (counts per address to prof.txt; llvm-objdump the exe there)
static HANDLE g_main;
static volatile bool g_stop = false;
static DWORD WINAPI Sampler(void* out)
{
    static uint32_t hist[1 << 20];
    static uint32_t base = 0x400000;
    for (; !g_stop;)
    {
        SuspendThread(g_main);
        CONTEXT c{};
        c.ContextFlags = CONTEXT_CONTROL;
        if (GetThreadContext(g_main, &c) && c.Eip >= base && c.Eip < base + (1u << 20))
            hist[c.Eip - base]++;
        ResumeThread(g_main);
        LARGE_INTEGER q0, q, fq;
        QueryPerformanceCounter(&q0);
        QueryPerformanceFrequency(&fq);
        do
            QueryPerformanceCounter(&q);
        while (q.QuadPart - q0.QuadPart < fq.QuadPart / 20000); // (50 us apart)
    }
    FILE* f = fopen(static_cast<const char*>(out), "w");
    for (uint32_t i = 0; i < (1u << 20); i++)
        if (hist[i])
            fprintf(f, "%u %08X\n", hist[i], base + i);
    fclose(f);
    return 0;
}
int main(int argc, char** argv)
{
    FILE* f = fopen(argv[1], "rb");
    g_fast = argc > 3;
    FILE* o = fopen(argv[2], "w");
    static uint8_t mem[0x4000];
    int n = 0;
    long long ticks = 0, cycles = 0;
    uint32_t head[2];
    static uint64_t byPc[0x4000][3]; // VU cycles, programs, ticks by entry
    const int passes = getenv("VU1_REPLAY_PROF") ? atoi(getenv("VU1_REPLAY_PROF")) : 0;
    HANDLE sampler = nullptr;
    if (passes && timeBeginPeriod(1) == 0)
    {
        DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_main, 0, FALSE, DUPLICATE_SAME_ACCESS);
        sampler = CreateThread(nullptr, 0, Sampler, (void*)"prof.txt", 0, nullptr);
    }
    for (int pass = 0; pass <= passes; pass++, fseek(f, 0, SEEK_SET))
    while (fread(head, 8, 1, f) == 1)
    {
        if (head[1] != sizeof(Vu1)) { printf("size %u vs %u\n", head[1], unsigned(sizeof(Vu1))); return 1; }
        Vu1 v;
        fread(&v, sizeof v, 1, f);
        fread(mem, sizeof mem, 1, f);
        v.mem = mem;
        g_kickHash = 1469598103934665603ull;
        const unsigned csr = _mm_getcsr();
        _mm_setcsr(csr | 0x8040u);
        const uint32_t c0 = v.cyc;
        LARGE_INTEGER t0, t1;
        QueryPerformanceCounter(&t0);
        const uint32_t end = Vu1Exec(v, head[0]);
        QueryPerformanceCounter(&t1);
        ticks += t1.QuadPart - t0.QuadPart;
        cycles += v.cyc - c0;
        byPc[head[0] & 0x3FFF][0] += v.cyc - c0, byPc[head[0] & 0x3FFF][1]++, byPc[head[0] & 0x3FFF][2] += uint64_t(t1.QuadPart - t0.QuadPart);
        _mm_setcsr(csr);
        if (passes)
        {
            n++;
            continue;
        }
        uint64_t h = 1469598103934665603ull;
        Mix(h, v.vf, sizeof v.vf); Mix(h, &v.acc, 16); Mix(h, v.vi, sizeof v.vi);
        Mix(h, &v.q, 4); Mix(h, &v.qNew, 4); Mix(h, &v.i, 4); Mix(h, &v.p, 4);
        // the times and flags as code after it would see them: a time past is past whichever it is, and of the MAC
        // history only what can still be read counts (tools/vu1_optimize.py leaves out what can't)
        Mix(h, &v.cyc, 4);
        const uint32_t qr = (std::max)(v.qReady, v.cyc);
        Mix(h, &qr, 4);
        for (uint32_t r : v.vfReady)
            r = (std::max)(r, v.cyc), Mix(h, &r, 4);
        for (uint32_t k = 0; k < 5; k++)
        {
            const uint32_t m = v.mac.Read(v.cyc + k), c = v.clip.Read(v.cyc + k);
            Mix(h, &m, 4), Mix(h, &c, 4);
        }
        Mix(h, &v.bad, 4);
        Mix(h, mem, sizeof mem);
        // bk/pbk apart (which vi the last pairs wrote, read only by a branch right after them)
        fprintf(o, "%d %04X %08X %016llX %016llX %u bk %d %u pbk %d %u\n", n, head[0], end, (unsigned long long)h,
                (unsigned long long)g_kickHash, v.cyc, v.bk, unsigned(v.bkv), v.pbk, unsigned(v.pbkv));
        n++;
    }
    if (sampler)
    {
        g_stop = true;
        WaitForSingleObject(sampler, INFINITE);
    }
    LARGE_INTEGER fq;
    QueryPerformanceFrequency(&fq);
    if (getenv("VU1_REPLAY_BYPC")) // the entries by VU cycles (share of all, programs, ns per cycle)
    {
        std::vector<uint32_t> pcs;
        for (uint32_t k = 0; k < 0x4000; k++)
            if (byPc[k][1])
                pcs.push_back(k);
        std::sort(pcs.begin(), pcs.end(), [&](uint32_t a, uint32_t b) { return byPc[a][0] > byPc[b][0]; });
        for (uint32_t k : pcs)
            printf("  %04X: %5.1f%% of cycles, %6llu programs, %7.0f cycles each, %.2f ns/cycle\n", k, 100.0 * byPc[k][0] / double(cycles),
                   (unsigned long long)byPc[k][1], double(byPc[k][0]) / byPc[k][1], byPc[k][2] * 1e9 / fq.QuadPart / double(byPc[k][0]));
    }
    printf("%d programs, %.1f ms in Vu1Exec, %lld cycles, %.2f ns/cycle, %u kicks\n", n, ticks * 1000.0 / fq.QuadPart,
           cycles, ticks * 1e9 / fq.QuadPart / double(cycles), g_path1Kicks);
}
