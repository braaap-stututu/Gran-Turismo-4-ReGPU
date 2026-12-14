// VIF0: the DMA path into VU0 (channel 0). GT4 uploads VU0's micro programs (MPG) and data
// (UNPACK) through it; the programs are then run from the EE with vcallms (the recompiled code
// calls gt4_vu0_callms). VU0's micro and data memory are the mapped guest memory at 0x11000000
// (micro, 4 KB) and 0x11004000 (data, 4 KB), so direct EE accesses see the same bytes.
#include "hal/game_abi.h"
#include "hal/vu0.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "hal/dmac.h"
#include "hal/kernel.h"
#include "hal/memory.h"
#include "host/log.h"

namespace hal
{
namespace
{
constexpr uint32_t kVu0Micro = 0x11000000, kVu0Data = 0x11004000, kVu0Size = 0x1000;

struct Vif0Regs
{
    uint32_t cl = 1, wl = 1, mode = 0, mask = 0;
    uint32_t row[4] = {}, col[4] = {};
} g_v;

uint32_t PayloadWords(uint32_t code)
{
    const uint32_t cmd = code >> 24 & 0x7F, num = code >> 16 & 0xFF;
    if (cmd == 0x20) return 1;
    if (cmd == 0x30 || cmd == 0x31) return 4;
    if (cmd == 0x4A) return (num ? num : 256) * 2;
    if (cmd >= 0x60)
    {
        const uint32_t vn = cmd >> 2 & 3, vl = cmd & 3, n = num ? num : 256;
        const uint32_t cl = g_v.cl, wl = g_v.wl ? g_v.wl : 1;
        const uint32_t data = wl <= cl ? n : (n / wl) * cl + (n % wl < cl ? n % wl : cl);
        const uint32_t bits = vn == 3 && vl == 3 ? 16 : (32u >> vl) * (vn + 1);
        return (data * bits + 31) / 32;
    }
    return 0;
}

// Only the straight forms GT4 is seen to use; anything else is logged once and skipped.
void Unpack(uint32_t code, const uint32_t* p)
{
    const uint32_t cmd = code >> 24 & 0x7F, num = code >> 16 & 0xFF ? code >> 16 & 0xFF : 256;
    const uint32_t addr = (code & 0x3FF) * 16;
    const bool masked = cmd & 0x10;
    if ((cmd & 0xF) == 0xC && !masked && g_v.cl == g_v.wl && g_v.mode == 0) // V4-32, plain copy
    {
        for (uint32_t k = 0; k < num; k++)
            memcpy(Ptr(kVu0Data + ((addr + k * 16) & (kVu0Size - 1))), p + k * 4, 16);
        return;
    }
    static uint32_t warned = 0;
    if (warned != cmd)
    {
        warned = cmd;
        Log("vif0: UNPACK %02X (cl %u wl %u mode %u) not implemented", cmd, g_v.cl, g_v.wl, g_v.mode);
    }
}

#if GT4_SPECII
// Every UNPACK form (Spec II's own VU0 code sends V3-32 with STMASK write protection and more):
// mask, offset/difference modes, skipping and filling writes, as VIF1 does (vu1.cpp UnpackGeneric).
// VIF0 has no double buffer, so FLG adds nothing.
uint32_t Field0(const uint8_t* src, uint32_t vl, uint32_t idx, bool usn)
{
    switch (vl)
    {
    case 0: { uint32_t v; memcpy(&v, src + idx * 4, 4); return v; }
    case 1: { uint16_t v; memcpy(&v, src + idx * 2, 2); return usn ? v : uint32_t(int32_t(int16_t(v))); }
    default: { const uint8_t v = src[idx]; return usn ? v : uint32_t(int32_t(int8_t(v))); }
    }
}
void UnpackAny(uint32_t code, const uint32_t* payload)
{
    const uint32_t cmd = code >> 24 & 0x7F, num = (code >> 16 & 0xFF) ? (code >> 16 & 0xFF) : 256;
    const uint32_t vn = cmd >> 2 & 3, vl = cmd & 3;
    const bool masked = cmd & 0x10, usn = code & 0x4000;
    uint32_t addr = code & 0x3FF;
    const uint8_t* src = reinterpret_cast<const uint8_t*>(payload);
    const uint32_t bytesPer = vn == 3 && vl == 3 ? 2 : (4u >> vl) * (vn + 1);
    const uint32_t cl = g_v.cl, wl = g_v.wl ? g_v.wl : 1;
    uint32_t cycle = 0, consumed = 0;
    for (uint32_t n = 0; n < num; n++)
    {
        uint32_t v[4] = {};
        const bool fill = wl > cl && cycle >= cl;
        if (!fill)
        {
            const uint8_t* e = src + consumed++ * bytesPer;
            if (vn == 3 && vl == 3)
            {
                uint16_t c;
                memcpy(&c, e, 2);
                v[0] = (c & 0x1F) << 3; v[1] = (c >> 5 & 0x1F) << 3; v[2] = (c >> 10 & 0x1F) << 3; v[3] = (c >> 15 & 1) << 7;
            }
            else
            {
                for (uint32_t j = 0; j <= vn; j++)
                    v[j] = Field0(e, vl, j, usn);
                if (vn == 0) v[1] = v[2] = v[3] = v[0];
                else if (vn == 1) { v[2] = v[0]; v[3] = v[1]; }
                else if (vn == 2) v[3] = 0;
            }
        }
        uint32_t* dst = reinterpret_cast<uint32_t*>(Ptr(kVu0Data + (addr & 0xFF) * 16));
        const uint32_t row = cycle < 3 ? cycle : 3;
        for (uint32_t j = 0; j < 4; j++)
        {
            uint32_t m = masked ? (g_v.mask >> (row * 8 + j * 2) & 3) : 0;
            if (fill && m == 0)
                m = 1;
            switch (m)
            {
            case 0:
                if (g_v.mode == 1) dst[j] = v[j] + g_v.row[j];
                else if (g_v.mode == 2) dst[j] = g_v.row[j] = v[j] + g_v.row[j];
                else dst[j] = v[j];
                break;
            case 1: dst[j] = g_v.row[j]; break;
            case 2: dst[j] = g_v.col[row]; break;
            default: break;
            }
        }
        addr++;
        if (++cycle == wl)
        {
            if (cl > wl)
                addr += cl - wl;
            cycle = 0;
        }
    }
}

// A VIFcode with the i bit: VIF0 stops after it (STAT.VIS and INT, CODE = the VIFcode) and raises
// the VIF0 interrupt; it goes on when the game writes FBRST.STC (Vif0Resume). Spec II's VU0
// batches (0x0059A3A0) poll STAT for it, run a VU0 program over the data, then resume VIF0 for the
// next batch. Parsing stops there; the words after it wait in g_vif0Pend (dmac.cpp Ch0Service).
volatile uint32_t& Io0(uint32_t a) { return *reinterpret_cast<volatile uint32_t*>(uintptr_t(a)); }
bool g_vif0Stalled = false;
unsigned g_vif0Stops = 0;
void Vif0Interrupt(uint32_t code)
{
    Io0(0x10003810u) = 0;   // FBRST
    Io0(0x10003880u) = code; // CODE
    Io0(0x10003800u) |= 0xC00u; // STAT: VIS, INT
    g_vif0Stalled = true;
    g_vif0Stops++; // (the caller raises the VIF0 interrupt once it has let go of channel 0)
}
#endif

void DumpMicro()
{
    // GT4_VU0_DUMP=path: write VU0 micro memory there after each upload (tools/vu1_translate.py
    // translates it ahead of time into src/hal/vu0_gen.cpp)
    const char* path = getenv("GT4_VU0_DUMP");
    if (!path)
        return;
    HANDLE f = CreateFileA(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return;
    DWORD n = 0;
    WriteFile(f, Ptr(kVu0Micro), kVu0Size, &n, nullptr);
    CloseHandle(f);
}
}

namespace
{
Vu1 g_vu0 = [] {
    Vu1 v;
    v.vf[0].f[3] = 1.0f; // vf0 = (0, 0, 0, 1)
    v.mem = Ptr(kVu0Data);
    return v;
}();
}

Vu1& Vu0() { return g_vu0; }

void Vu0CallMs(uint32_t pc)
{
    Vu1& v = g_vu0;
    v.mem = Ptr(kVu0Data);
    VuRebase(v);
    Vu0Exec(v, pc & (kVu0Size - 1));
    v.q = v.qNew; // the EE reads Q after the program: every divide has landed
    v.vf[0].f[0] = v.vf[0].f[1] = v.vf[0].f[2] = 0.0f;
    v.vf[0].f[3] = 1.0f;
}

#if GT4_SPECII
// A command's payload may come in a later transfer than its VIFcode (an MPG in a DMA tag's upper
// half, its code in the REF'd block): the words not yet parsed wait here.
std::vector<uint32_t> g_vif0Pend;
#endif

void Vif0Words(const uint32_t* in, uint32_t count)
{
#if GT4_SPECII
    static const bool g_vif0Log = getenv("GT4_VIF0_LOG") != nullptr;
    if (g_vif0Pend.size() > 65536)
    {
        Log("vif0: %u words waiting on one command: dropped", unsigned(g_vif0Pend.size()));
        g_vif0Pend.clear();
    }
    g_vif0Pend.insert(g_vif0Pend.end(), in, in + count);
    if (g_vif0Stalled)
        return;
    const uint32_t* w = g_vif0Pend.data();
    const uint32_t n = uint32_t(g_vif0Pend.size());
    uint32_t done = 0;
#else
    const uint32_t* w = in;
    const uint32_t n = count;
#endif
    for (uint32_t i = 0; i < n;)
    {
        const uint32_t code = w[i++];
        const uint32_t cmd = code >> 24 & 0x7F, imm = code & 0xFFFF;
        const uint32_t len = PayloadWords(code);
        if (i + len > n)
            break; // a command split across transfers (retail GT4 does not; Spec II: kept for the next)
        const uint32_t* p = w + i;
        switch (cmd)
        {
        case 0x00: case 0x07: case 0x10: case 0x11: case 0x13: break; // NOP, MARK, FLUSHE, FLUSH, FLUSHA
        case 0x01: g_v.cl = imm & 0xFF; g_v.wl = imm >> 8 & 0xFF; break;
        case 0x05: g_v.mode = imm & 3; break;
        case 0x14: case 0x15: Vu0CallMs(imm * 8); break; // MSCAL, MSCALF
        case 0x20: g_v.mask = p[0]; break;
        case 0x30: memcpy(g_v.row, p, 16); break;
        case 0x31: memcpy(g_v.col, p, 16); break;
        case 0x4A:
        {
            const uint32_t count = code >> 16 & 0xFF ? code >> 16 & 0xFF : 256;
            for (uint32_t k = 0; k < count; k++)
                memcpy(Ptr(kVu0Micro + ((imm + k) * 8 & (kVu0Size - 1))), p + k * 2, 8);
            Log("vif0: MPG %u pairs at %04X", count, imm * 8);
            DumpMicro();
            break;
        }
        default:
            if (cmd >= 0x60)
#if GT4_SPECII
                UnpackAny(code, p);
#else
                Unpack(code, p);
#endif
            else
            {
                static uint32_t warned = 0;
                if (warned != cmd)
                {
                    warned = cmd;
                    Log("vif0: command %02X not handled", cmd);
                }
            }
        }
        i += len;
#if GT4_SPECII
        done = i;
        if (g_vif0Log)
            Log("vif0: %08X (%u words)", code, len);
        if (code & 0x80000000u)
        {
            Vif0Interrupt(code);
            break;
        }
#endif
    }
#if GT4_SPECII
    g_vif0Pend.erase(g_vif0Pend.begin(), g_vif0Pend.begin() + done);
#endif
}

void Vif0Data(const uint8_t* data, uint32_t qwc) { Vif0Words(reinterpret_cast<const uint32_t*>(data), qwc * 4); }
}

#if GT4_SPECII
namespace hal
{
bool Vif0Stalled() { return g_vif0Stalled; }
bool Vif0Pending() { return !g_vif0Pend.empty(); }
unsigned Vif0Stops() { return g_vif0Stops; }
// FBRST.STC: clear the stall and parse on (to the next i bit, or the end of the words on hand)
void Vif0Resume()
{
    Io0(0x10003800u) &= ~0xC00u;
    Io0(0x10003810u) = 0;
    g_vif0Stalled = false;
    Vif0Words(nullptr, 0);
}
}
#endif

// The recompiled EE code (src/game/runtime/recomp_gen.c) reaches VU0 through these.
extern "C" hal::Vu1* gt4_vu0 = &hal::Vu0();
extern "C" void GT4_GAME_ABI gt4_vu0_callms(unsigned pc) { hal::Vu0CallMs(pc); }

// The C side (src/game/runtime/gt4_vu0.h, tools/gen_recomp.py header) reads hal::Vu1 through struct
// gt4_vu0_regs { vf[32][4]; acc[4]; vi[16]; q, qnew, i }: the offsets must match.
#include <cstddef>
static_assert(sizeof(hal::Vf) == 16, "gt4_vu0_regs vf row is 4 floats");
static_assert(offsetof(hal::Vu1, vf) == 0, "gt4_vu0_regs.vf");
static_assert(offsetof(hal::Vu1, acc) == 512, "gt4_vu0_regs.acc");
static_assert(offsetof(hal::Vu1, vi) == 528, "gt4_vu0_regs.vi");
static_assert(offsetof(hal::Vu1, q) == 560, "gt4_vu0_regs.q");
static_assert(offsetof(hal::Vu1, qNew) == 564, "gt4_vu0_regs.qnew");
static_assert(offsetof(hal::Vu1, i) == 568, "gt4_vu0_regs.i");
