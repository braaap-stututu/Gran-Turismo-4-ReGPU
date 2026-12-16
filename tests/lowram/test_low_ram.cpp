// The PS2's free RAM below the executable (0x80000-0xFFFFF), where a mod keeps data and GIF packets: the
// real interpreter (src/specii/rt/interp.c) writes and reads it, the real DMAC (src/hal/dmac.cpp) sends it.
// Windows puts a 32-bit process's first stacks at those addresses, so nothing may go there directly: the
// free pages of the range are blocked first (no access), and a direct access to them is a failure.
// build_low_ram.sh builds and runs it. Exit code 0: all passed.
#include "../../src/hal/dmac.cpp"
#define restrict __restrict
#include "specii/ee_ctx.h"
#undef restrict

#include <cstdarg>
#include <cstdio>

extern "C" void gt4s_code_put(uint32_t addr, const void* src, uint32_t bytes);

namespace
{
int g_failed = 0, g_checks = 0;
void Check(bool ok, const char* fmt, ...)
{
    g_checks++;
    if (ok)
        return;
    g_failed++;
    va_list a;
    va_start(a, fmt);
    printf("FAIL: ");
    vprintf(fmt, a);
    printf("\n");
    va_end(a);
}

// what the devices received
std::vector<uint8_t> g_gif, g_vif0, g_vif1;
void Take(std::vector<uint8_t>& v, const uint8_t* p, uint32_t qwc) { v.insert(v.end(), p, p + size_t(qwc) * 16); }
std::atomic<int> g_interrupts{ 0 };
uint32_t g_readback = 0;
}

// ---- what dmac.cpp needs of the rest of the HAL
void Log(const char* fmt, ...)
{
    va_list a;
    va_start(a, fmt);
    printf("  log: ");
    vprintf(fmt, a);
    printf("\n");
    va_end(a);
}
namespace hal
{
uint32_t GuestRamSize() { return kRamSize; }
void Vif0Data(const uint8_t* p, uint32_t qwc) { Take(g_vif0, p, qwc); }
void Vif0Words(const uint32_t*, uint32_t) {}
bool Vif0Stalled() { return false; }
void Vif0Resume() {}
unsigned Vif0Stops() { return 0; }
void Vif1Data(const uint8_t* p, uint32_t qwc) { Take(g_vif1, p, qwc); }
void Vif1Tag(const uint8_t*) {}
void Vif1Chain(bool) {}
void Vif1RefSource(uint32_t, uint32_t) {}
void GifPath3(const uint8_t* p, uint32_t qwc) { Take(g_gif, p, qwc); }
uint64_t GifPath3Images() { return 0; }
void GsReadback(uint8_t* dst, uint32_t qwc) { memset(dst, 0x5A, size_t(qwc) * 16), g_readback += qwc; }
bool GsLampFinish() { return false; }
void RaiseDmac(int) { g_interrupts++; }
void RaiseIntc(int) {}
void KernelPoll() {}
void KernelBarrier() {}
bool DmacPending() { return false; }
void BusyThread() {}
int64_t HfrRaceAt() { return 0; }
void DmacStatusRaise(uint32_t) {}
}

// ---- what interp.c needs of the runtime
namespace
{
constexpr uint32_t kRanges = 36482; // as many translated functions as the game has
int g_unhandled = 0;
}
extern "C" gt4s_fn_range* test_ranges(void); // test_tables.c: interp.c's table is const, the test fills it
extern "C"
{
extern const uint32_t gt4s_fnrange_count = kRanges;
extern const uint32_t gt4s_code_hi = 0x0065FBBC, gt4s_setjmp_addr = 0;
extern const uint32_t gt4s_functable_count = 0;
uint8_t gt4s_dirty[kRanges];
int gt4s_phys_div = 1;
uint32_t gt4s_wheel_acc = 0;
gt4s_fn gt4s_find(uint32_t) { return nullptr; }
void gt4s_call(EeCtx*, uint32_t) {}
void gt4s_call_miss(EeCtx*, uint32_t) { g_unhandled++; }
void gt4s_spin(EeCtx*) {}
void gt4s_syscall(EeCtx*, uint32_t) { g_unhandled++; }
void gt4s_trap(EeCtx*, uint32_t, uint32_t) { g_unhandled++; }
void gt4s_unhandled(EeCtx*, uint32_t pc, uint32_t w) { g_unhandled++, printf("  unhandled %08X at %08X\n", w, pc); }
void gt4s_fatal(const char* what, uint32_t a, uint32_t b) { printf("FAIL: fatal %s %08X %08X\n", what, a, b), fflush(stdout), ExitProcess(1); }
uint32_t gt4s_mfc0(EeCtx*, uint32_t) { return 0; }
void gt4s_mtc0(EeCtx*, uint32_t, uint32_t) {}
void gt4s_cop0(EeCtx*, uint32_t, uint32_t) {}
void gt4s_vcallms(EeCtx*, uint32_t) {}
void gt4s_io_store(EeCtx*, uint32_t) {}
void** gt4s_sj_buf(uint32_t) { return nullptr; }
void gt4_dbg(const char*, ...) {}
}

namespace
{
// ---- a few R5900 instructions
enum { zero = 0, v0 = 2, a0 = 4, t0 = 8, t1, t2, t3, t4, t5, t6, t7, ra = 31 };
uint32_t I(uint32_t op, int rt, int imm, int rs) { return op << 26 | uint32_t(rs) << 21 | uint32_t(rt) << 16 | (uint32_t(imm) & 0xFFFF); }
enum : uint32_t { ADDIU = 9, ORI = 13, LUI = 15, LDL = 26, LDR = 27, LQ = 30, SQ = 31, LB = 32, LH = 33, LWL = 34, LW = 35, LBU = 36, LHU = 37, LWR = 38,
                  LWU = 39, SB = 40, SH = 41, SWL = 42, SW = 43, SDL = 44, SDR = 45, SWR = 46, LWC1 = 49, LQC2 = 54, LD = 55, SWC1 = 57, SQC2 = 62, SD = 63, BNE = 5 };
struct Code
{
    std::vector<uint32_t> w;
    Code& op(uint32_t o, int rt, int imm, int rs) { return w.push_back(I(o, rt, imm, rs)), *this; }
    Code& li(int r, uint32_t v) { return op(LUI, r, int(v >> 16), 0).op(ORI, r, int(v & 0xFFFF), r); }
};
constexpr uint32_t kCode = 0x00110000;
EeCtx g_ctx;
void Run(Code& c)
{
    c.w.push_back(0x03E00008); // jr ra
    c.w.push_back(0);
    gt4s_code_put(kCode, c.w.data(), uint32_t(c.w.size() * 4));
    g_ctx.gpr[ra].d[0] = 0x00100000;
    gt4s_interp(&g_ctx, kCode);
}
uint64_t R(int r) { return g_ctx.gpr[r].d[0]; }

uint32_t g_ram = 0; // a block of ordinary guest RAM
void Kick(uint32_t base, uint32_t chcr)
{
    const int before = g_interrupts;
    Reg(base + CHCR) = chcr;
    const ULONGLONG t = GetTickCount64();
    while (g_interrupts == before && GetTickCount64() - t < 5000)
        Sleep(0);
    Check(g_interrupts != before && !(Reg(base + CHCR) & 0x100), "channel %08X did not finish", base);
}

void Layout()
{
    printf("host memory at 0x00080000-0x00100000 (blocked where free):\n");
    for (uint32_t a = 0x80000; a < 0x100000; a += 0x10000)
        VirtualAlloc(hal::Ptr(a), 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_NOACCESS);
    MEMORY_BASIC_INFORMATION m{};
    for (uintptr_t a = 0x80000; a < 0x100000 && VirtualQuery(reinterpret_cast<void*>(a), &m, sizeof m); a = uintptr_t(m.BaseAddress) + m.RegionSize)
        printf("  %p-%p allocation %p state %lX protect %lX type %lX\n", m.BaseAddress, reinterpret_cast<void*>(uintptr_t(m.BaseAddress) + m.RegionSize),
               m.AllocationBase, m.State, m.Protect, m.Type);
}

LONG WINAPI Fault(EXCEPTION_POINTERS* e)
{
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION)
        return EXCEPTION_CONTINUE_SEARCH;
    printf("FAIL: access violation %s %08X at eip %08X\n", e->ExceptionRecord->ExceptionInformation[0] ? "writing" : "reading",
           unsigned(e->ExceptionRecord->ExceptionInformation[1]), unsigned(e->ContextRecord->Eip));
    fflush(stdout);
    ExitProcess(1);
}

// every load and store, at the same place through each segment
void LoadsAndStores()
{
    int seg = 0;
    for (const uint32_t base : { 0x00000000u, 0x20000000u, 0x80000000u, 0xA0000000u })
    {
        const uint32_t pa = 0x84000 + 0x100 * seg++;
        uint8_t* host = gt4s_low_ram(pa);
        Check(host != nullptr, "no host memory for %08X", pa);
        if (!host)
            continue;
        memset(&g_ctx, 0, sizeof g_ctx);
        g_ctx.gpr[t1].d[0] = 0x8899AABBCCDDEEFFull, g_ctx.gpr[t1].d[1] = 0x0011223344556677ull;
        g_ctx.f[1] = 0x3FC00000u;
        for (int k = 0; k < 4; k++)
            g_ctx.vf[5].u[k] = 0x01010101u * uint32_t(k + 1);
        Code c;
        c.li(t0, base + pa).op(SB, t1, 0, t0).op(SH, t1, 2, t0).op(SW, t1, 4, t0).op(SD, t1, 8, t0).op(SQ, t1, 16, t0).op(SWC1, 1, 32, t0).op(SQC2, 5, 48, t0);
        c.op(SWR, t1, 65, t0).op(SWL, t1, 68, t0).op(SDR, t1, 81, t0).op(SDL, t1, 88, t0);
        Run(c);
        Check(host[0] == 0xFF && *reinterpret_cast<uint16_t*>(host + 2) == 0xEEFF && *reinterpret_cast<uint32_t*>(host + 4) == 0xCCDDEEFF, "sb/sh/sw at %08X", base + pa);
        Check(*reinterpret_cast<uint64_t*>(host + 8) == 0x8899AABBCCDDEEFFull && !memcmp(host + 16, &g_ctx.gpr[t1], 16), "sd/sq at %08X", base + pa);
        Check(*reinterpret_cast<uint32_t*>(host + 32) == 0x3FC00000u && !memcmp(host + 48, &g_ctx.vf[5], 16), "swc1/sqc2 at %08X", base + pa);
        Check(*reinterpret_cast<uint32_t*>(host + 65) == 0xCCDDEEFF && *reinterpret_cast<uint64_t*>(host + 81) == 0x8899AABBCCDDEEFFull, "swl/swr/sdl/sdr at %08X", base + pa);
        Code l;
        l.li(t0, base + pa).op(LBU, a0, 0, t0).op(LB, v0, 0, t0).op(LHU, t2, 2, t0).op(LH, t3, 2, t0).op(LW, t4, 4, t0).op(LWU, t5, 4, t0).op(LD, t6, 8, t0).op(LQ, t7, 16, t0);
        l.op(LWC1, 2, 32, t0).op(LQC2, 6, 48, t0).op(LWR, 16, 65, t0).op(LWL, 16, 68, t0).op(LDR, 17, 81, t0).op(LDL, 17, 88, t0);
        Run(l);
        Check(R(a0) == 0xFF && R(v0) == ~0ull && R(t2) == 0xEEFF && R(t3) == 0xFFFFFFFFFFFFEEFFull, "lb/lbu/lh/lhu at %08X", base + pa);
        Check(R(t4) == 0xFFFFFFFFCCDDEEFFull && R(t5) == 0xCCDDEEFFull && R(t6) == 0x8899AABBCCDDEEFFull && !memcmp(&g_ctx.gpr[t7], &g_ctx.gpr[t1], 16), "lw/lwu/ld/lq at %08X", base + pa);
        Check(g_ctx.f[2] == 0x3FC00000u && !memcmp(&g_ctx.vf[6], &g_ctx.vf[5], 16), "lwc1/lqc2 at %08X", base + pa);
        Check(R(16) == 0xFFFFFFFFCCDDEEFFull && R(17) == 0x8899AABBCCDDEEFFull, "lwl/lwr/ldl/ldr at %08X", base + pa);
    }
}

void Edges()
{
    Check(!gt4s_low_ram(0x7FFFF) && gt4s_low_ram(0x80000) && gt4s_low_ram(0xFFFFF) && !gt4s_low_ram(0x100000), "the range is not 0x80000-0xFFFFF");
    Check(gt4s_low_ram(0xFFFFF) - gt4s_low_ram(0x80000) == 0x7FFFF, "the range is not contiguous");
    Code c; // the first and last quadwords, and the code next to them stays as loaded
    const uint32_t code[4] = { 0x11111111, 0x22222222, 0x33333333, 0x44444444 };
    gt4s_code_put(0x100000, code, 16);
    g_ctx.gpr[t1].d[0] = 0xA1A2A3A4A5A6A7A8ull, g_ctx.gpr[t1].d[1] = 0xB1B2B3B4B5B6B7B8ull;
    c.li(t0, 0x80000).op(SQ, t1, 0, t0).li(t0, 0xFFFF0).op(SQ, t1, 0, t0).op(LQ, t2, 16, t0);
    Run(c);
    Check(!memcmp(gt4s_low_ram(0x80000), &g_ctx.gpr[t1], 16) && !memcmp(gt4s_low_ram(0xFFFF0), &g_ctx.gpr[t1], 16), "the first and last quadwords");
    Check(!memcmp(&g_ctx.gpr[t2], code, 16), "the code at 0x100000 changed");
}

// a store there is data: no translated function is checked for it (36,482 of them, for every store)
void NoCodeCheck()
{
    gt4s_fn_range* r = test_ranges();
    for (uint32_t i = 0; i < kRanges; i++)
        r[i] = { 0x100000 + i * 16, 0x100000 + i * 16, 0x100000 + i * 16 + 16, 1, 0 };
    memset(gt4s_dirty, 0, sizeof gt4s_dirty);
    auto loop = [](uint32_t at, int n) {
        Code c;
        c.li(t0, at).li(t1, uint32_t(n)).op(SW, t1, 0, t0).op(ADDIU, t1, -1, t1).op(BNE, 0, -3, t1).op(0, 0, 0, 0);
        LARGE_INTEGER a, b, f;
        QueryPerformanceCounter(&a);
        Run(c);
        QueryPerformanceCounter(&b), QueryPerformanceFrequency(&f);
        return double(b.QuadPart - a.QuadPart) * 1e9 / double(f.QuadPart) / n;
    };
    const double low = loop(0x90000, 200000), ram = loop(g_ram, 200000), code = loop(0x120000, 200);
    printf("a store and its loop: %.0f ns in the low RAM, %.0f ns in RAM, %.0f ns in the code\n", low, ram, code);
    bool any = false;
    for (uint32_t i = 0; i < kRanges; i++)
        any |= gt4s_dirty[i] && r[i].lo != 0x120000;
    Check(!any, "a store in the low RAM marked a function");
    Check(gt4s_dirty[(0x120000 - 0x100000) / 16] == 1, "a store in the code is no longer seen");
    Check(low < ram * 3 + 100, "stores in the low RAM are slow: the functions are checked for them");
}

// the headlights' chains: REF, and CALL to a list of REFs with its RET, all in the low RAM; written by the
// interpreter, walked by the DMAC
void Chains()
{
    auto tag = [](Code& c, uint32_t at, uint32_t w0, uint32_t w1) { c.li(t0, at).li(t1, w0).li(t2, w1).op(SW, t1, 0, t0).op(SW, t2, 4, t0).op(SD, 0, 8, t0); };
    std::vector<uint8_t> expect;
    Code c;
    for (int k = 0; k < 3; k++) // three packets of two quadwords
        for (int j = 0; j < 2; j++)
        {
            const uint32_t v = 0xC0000000u + k * 16 + j;
            c.li(t0, 0xD2000 + k * 0x1000 + j * 16).li(t1, v).op(SW, t1, 0, t0).op(SW, t1, 4, t0).op(SW, t1, 8, t0).op(SW, t1, 12, t0);
            for (int i = 0; i < 4; i++)
                expect.insert(expect.end(), reinterpret_cast<const uint8_t*>(&v), reinterpret_cast<const uint8_t*>(&v) + 4);
        }
    tag(c, g_ram, 0x30000002, 0xD2000);          // ref: the first packet
    tag(c, g_ram + 16, 0x50000000, 0x90000);     // call the list in the low RAM
    tag(c, 0x90000, 0x30000002, 0xD3000);        // its refs
    tag(c, 0x90010, 0x30000002, 0xD4000);
    tag(c, 0x90020, 0x60000000, 0);              // ret
    tag(c, g_ram + 32, 0x70000000, 0);           // end
    Run(c);
    for (const int ch : { 1, 2, 0 })
    {
        std::vector<uint8_t>& got = ch == 0 ? g_vif0 : ch == 1 ? g_vif1 : g_gif;
        got.clear();
        Reg(kChannelBase[ch] + QWC) = 0;
        Reg(kChannelBase[ch] + TADR) = g_ram;
        Kick(kChannelBase[ch], 0x105);
        Check(got == expect, "channel %d sent %u bytes, not the packets in the low RAM", ch, unsigned(got.size()));
    }
}

// transfers that start in the low RAM and run on past its end (GT4 sends a movie picture from a null pointer:
// 0xD2000 and on), up to the longest there is
void PastTheEnd()
{
    for (const auto& [at, qwc] : { std::pair{ 0xD2000u, 0x3100u }, std::pair{ 0xFFFF0u, 0xFFFFu }, std::pair{ 0x80000u, 0xFFFFu } })
    {
        g_gif.clear();
        Reg(kChannelBase[2] + MADR) = at;
        Reg(kChannelBase[2] + QWC) = qwc;
        Kick(kChannelBase[2], 0x101);
        Check(g_gif.size() == size_t(qwc) * 16, "%u quadwords from %08X: %u bytes came", qwc, at, unsigned(g_gif.size()));
        const size_t low = std::min<size_t>(0x100000 - at, g_gif.size());
        Check(!memcmp(g_gif.data(), gt4s_low_ram(at), low), "from %08X: not the low RAM's bytes", at);
        if (g_gif.size() >= low + 16)
            Check(*reinterpret_cast<const uint32_t*>(g_gif.data() + low) == 0x11111111, "from %08X: the code does not follow", at);
    }
    for (const uint32_t at : { 0u, 0x7FFF0u, 0x100000u, 0x5FFFF0u }) // as before: zeros
    {
        g_gif.clear();
        Reg(kChannelBase[2] + MADR) = at;
        Reg(kChannelBase[2] + QWC) = 0x2000;
        Kick(kChannelBase[2], 0x101);
        Check(g_gif.size() == 0x20000 && std::all_of(g_gif.begin(), g_gif.end(), [](uint8_t b) { return !b; }), "from %08X: not zeros", at);
    }
}
}

int main()
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    AddVectoredExceptionHandler(1, Fault);
    Layout();
    Check(VirtualAlloc(hal::Ptr(0x10000000), 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) == hal::Ptr(0x10000000), "no register window");
    for (uint32_t a = 0x01000000; a < 0x02000000 && !g_ram; a += 0x10000)
        if (VirtualAlloc(hal::Ptr(a), 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) == hal::Ptr(a))
            g_ram = a;
    Check(g_ram != 0, "no guest RAM");
    if (g_failed)
        return 1;
    hal::DmacStart();
    LoadsAndStores();
    Edges();
    NoCodeCheck();
    Chains();
    PastTheEnd();
    Check(g_unhandled == 0, "%d instructions unhandled", g_unhandled);
    printf("%s: %d checks, %d failed\n", g_failed ? "RESULT: FAIL" : "RESULT: PASS", g_checks, g_failed);
    return g_failed != 0;
}
