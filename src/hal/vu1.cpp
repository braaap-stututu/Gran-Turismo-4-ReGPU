// VU1 as VIF1 drives it: data memory filled by UNPACK (with STCYCL/STMASK/STMOD/ROW/COL and
// BASE/OFFSET double buffering) and microprograms started by MSCAL. The programs are the image
// func_004A0540 uploads at boot (0x3FF0 bytes from EE 0x00624DD0, build/vu1_micro.bin),
// translated ahead of time by tools/vu1_translate.py into vu1_gen.cpp.
#include "hal/vu1.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>

#include <smmintrin.h>

#include "hal/gif.h"
#include "hal/kernel.h"
#include "hal/vu1_rt.h"
#include "host/log.h"
#include "native/shape.h"

namespace
{
alignas(16) uint8_t g_micro[0x4000];

struct Vif1Regs
{
    uint32_t cl = 1, wl = 1;   // STCYCL
    uint32_t mode = 0;         // STMOD: 0 normal, 1 offset, 2 difference
    uint32_t mask = 0;         // STMASK
    uint32_t row[4] = {}, col[4] = {};
    uint32_t base = 0, ofst = 0, tops = 0, top = 0, dbf = 0;
    uint32_t itops = 0, itop = 0;
};

// The VU1 state a thread works on: the one VU1 thread's, or with GT4_VU_WORKERS one per worker
// plus the dispatcher's shadow (VIF1 registers only: no programs run, unpacks only where they
// change ROW). src/hal/gif.cpp hands race pictures to the workers in turn.
struct VuCtx
{
    alignas(16) uint8_t data[0x4000];
    Vif1Regs r;
    hal::Vu1 vu;
    uint32_t endPc = 0; // where the last program stopped (MSCNT continues there)
    bool exec = true;   // false: the shadow
    bool worker = false;
};
VuCtx g_ctx0;
thread_local VuCtx* t_vc = &g_ctx0;
#define g_data (t_vc->data)
#define g_r (t_vc->r)
#define g_vu (t_vc->vu)
#define g_endPc (t_vc->endPc)
std::set<uint32_t> g_missing;

// GT4_VU1_STATS
double g_statsAt = getenv("GT4_VU1_STATS") ? atof(getenv("GT4_VU1_STATS")) : -1;
std::map<uint32_t, std::pair<unsigned, unsigned>> g_statsHist; // program: runs, XGKICKs
ULONGLONG g_statsFrom = 0;

void MsCal(uint32_t entry)
{
    double& at = g_statsAt;
    auto& hist = g_statsHist;
    ULONGLONG& from = g_statsFrom;
    // double buffering: the program sees TOP = TOPS, then the buffers swap
    g_r.top = g_r.tops;
    g_r.itop = g_r.itops;
    g_r.dbf ^= 1;
    g_r.tops = g_r.base + (g_r.dbf ? g_r.ofst : 0);
    if (!t_vc->exec)
        return;
    if (!g_vu.mem)
    {
        g_vu.mem = g_data;
        g_vu.vf[0].f[3] = 1.0f;
    }
    g_vu.top = g_r.top;
    g_vu.itop = g_r.itop;
    const uint32_t pc = entry == 0xFFFFFFFFu ? g_endPc : entry * 8;
    // one of the shape programs: drawn natively (src/native), nothing to run
    if (native::On() && native::TryShape(g_data, g_vu, pc / 8))
        return;
    struct Tiles // (the colour curves' tiles: src/hal/gif.cpp)
    {
        const bool on;
        Tiles(bool o) : on(o) { if (on) hal::TilesBegin(); }
        ~Tiles() { if (on) hal::TilesEnd(); }
    } tiles{ pc / 8 == 0x7AA };
    {
        // GT4_VU1_STATS=t: the programs started during 70 ms, t seconds in, go to the log
        static const ULONGLONG start = GetTickCount64();
        static bool dumped = false;
        if (!dumped && g_micro[0x1B08] | g_micro[0x1B0C])
            dumped = [] { // GT4_VU1_MICRO=file: the decoded programs, for tools/vudis.py
            if (const char* e = getenv("GT4_VU1_MICRO"))
                if (FILE* f = fopen(e, "wb"))
                    fwrite(g_micro, 1, sizeof g_micro, f), fclose(f);
            return true;
        }();
        (void)dumped;
        if (at >= 0)
        {
            const ULONGLONG now = GetTickCount64();
            if ((now - start) / 1000.0 >= at)
            {
                if (!from)
                    from = now;
                hist[pc | g_r.itop << 16].first++;
                if (now - from > 70)
                {
                    for (const auto& [p, n] : hist)
                        Log("vu1stats: program %03X itop %03X x%u, %u kicks", (p & 0xFFFF) / 8, p >> 16, n.first, n.second);
                    at = -1;
                }
            }
        }
    }
    // GT4_PROF: VU1 programs run, their cycles and wall time, every 5 s
    static const bool rate = getenv("GT4_PROF") != nullptr;
    LARGE_INTEGER t0 = {}, t1 = {};
    hal::VuRebase(g_vu);
    const uint32_t c0 = g_vu.cyc;
    if (rate)
        QueryPerformanceCounter(&t0);
    const uint32_t k0 = hal::g_path1Kicks;
    // the translated code leaves denormal operands and results to the SSE unit (DAZ, FTZ: the VU
    // has none; src/hal/vu1_rt.h VU_DAZ), for this thread only and only while it runs
    {
        // GT4_VU1_RECORD=file,from,every,count: from `from` game seconds, every `every`th program's
        // start (pc, registers, data memory) appended to file, `count` of them: test input for
        // a build of vu1_gen.cpp against another (scratch replay tool)
        static HANDLE file = [] {
            const char* e = getenv("GT4_VU1_RECORD");
            if (!e)
                return INVALID_HANDLE_VALUE;
            char name[260] = {};
            const char* c = strchr(e, ',');
            memcpy(name, e, c ? std::min<size_t>(size_t(c - e), 259) : std::min<size_t>(strlen(e), 259));
            return CreateFileA(name, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, 0, nullptr);
        }();
        if (file != INVALID_HANDLE_VALUE)
        {
            static double from = 0;
            static unsigned every = 1, left = 0, seen = 0;
            static const bool parsed = [] {
                const char* c = strchr(getenv("GT4_VU1_RECORD"), ',');
                if (c) from = atof(c + 1), c = strchr(c + 1, ',');
                if (c) every = std::max(1, atoi(c + 1)), c = strchr(c + 1, ',');
                left = c ? unsigned(atoi(c + 1)) : 1000;
                return true;
            }();
            (void)parsed;
            if (left && hal::GameSeconds() >= from && seen++ % every == 0)
            {
                DWORD w = 0;
                const uint32_t head[2] = { pc, uint32_t(sizeof g_vu) };
                WriteFile(file, head, sizeof head, &w, nullptr);
                WriteFile(file, &g_vu, sizeof g_vu, &w, nullptr);
                WriteFile(file, g_data, sizeof g_data, &w, nullptr);
                if (!--left)
                {
                    CloseHandle(file);
                    file = INVALID_HANDLE_VALUE;
                    Log("vu1: GT4_VU1_RECORD done");
                }
            }
        }
    }
    const unsigned csr = _mm_getcsr();
    _mm_setcsr(csr | 0x8040u);
    const uint32_t end = hal::Vu1Exec(g_vu, pc);
    _mm_setcsr(csr);
    if (at >= 0 && from)
        hist[pc | g_r.itop << 16].second += hal::g_path1Kicks - k0;
    if (rate)
    {
        static uint64_t calls = 0, cycles = 0, ticks = 0;
        static ULONGLONG next = GetTickCount64() + 5000;
        QueryPerformanceCounter(&t1);
        calls++, cycles += uint32_t(g_vu.cyc - c0), ticks += uint64_t(t1.QuadPart - t0.QuadPart);
        if (GetTickCount64() >= next)
        {
            LARGE_INTEGER f;
            QueryPerformanceFrequency(&f);
            Log("vu1rate: %llu programs, %llu cycles, %.0f ms in Vu1Exec (%.1f ns/cycle) over 5 s", calls, cycles,
                ticks * 1000.0 / f.QuadPart, cycles ? ticks * 1e9 / f.QuadPart / cycles : 0.0);
            calls = cycles = ticks = 0;
            next += 5000;
        }
    }
    if (end == 0xFFFFFFFFu)
    {
        if (g_missing.insert(g_vu.bad).second)
            Log("vu1: no translated code at %04X (program %04X)", g_vu.bad, pc);
        return;
    }
    g_endPc = end;
}

// one 32-bit field of an UNPACK element
uint32_t Field(const uint8_t* src, uint32_t vl, uint32_t idx, bool usn)
{
    switch (vl)
    {
    case 0: { uint32_t v; memcpy(&v, src + idx * 4, 4); return v; }
    case 1: { uint16_t v; memcpy(&v, src + idx * 2, 2); return usn ? v : uint32_t(int32_t(int16_t(v))); }
    default: { const uint8_t v = src[idx]; return usn ? v : uint32_t(int32_t(int8_t(v))); }
    }
}

// one element of an UNPACK as the four words it writes (no mask, normal mode), in an SSE register:
// V1 repeats x, V2 is xyxy, V3 leaves w zero (as Field's loop did)
template <uint32_t VN, uint32_t VL, bool USN>
__m128i UnpackElement(const uint8_t* src)
{
    constexpr uint32_t bytes = (4u >> VL) * (VN + 1);
    // (loads of the element's own width: bytes stored into a zeroed buffer then loaded as one
    // quadword stalled store forwarding on every element)
    const auto u32 = [](const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return int(v); };
    const auto u16 = [](const uint8_t* p) { uint16_t v; memcpy(&v, p, 2); return int(v); };
    __m128i x;
    if constexpr (bytes == 16)
        x = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src));
    else if constexpr (bytes == 12)
        x = _mm_insert_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(src)), u32(src + 8), 2);
    else if constexpr (bytes == 8)
        x = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(src));
    else if constexpr (bytes == 6)
        x = _mm_insert_epi16(_mm_cvtsi32_si128(u32(src)), u16(src + 4), 2);
    else if constexpr (bytes == 4)
        x = _mm_cvtsi32_si128(u32(src));
    else if constexpr (bytes == 3)
        x = _mm_cvtsi32_si128(u16(src) | int(src[2]) << 16);
    else if constexpr (bytes == 2)
        x = _mm_cvtsi32_si128(u16(src));
    else
        x = _mm_cvtsi32_si128(int(src[0]));
    if constexpr (VL == 1)
        x = USN ? _mm_cvtepu16_epi32(x) : _mm_cvtepi16_epi32(x);
    else if constexpr (VL == 2)
        x = USN ? _mm_cvtepu8_epi32(x) : _mm_cvtepi8_epi32(x);
    if constexpr (VN == 0)
        x = _mm_shuffle_epi32(x, _MM_SHUFFLE(0, 0, 0, 0));
    else if constexpr (VN == 1)
        x = _mm_shuffle_epi32(x, _MM_SHUFFLE(1, 0, 1, 0));
    else if constexpr (VN == 2)
        x = _mm_insert_epi32(x, 0, 3);
    return x;
}

// Unpack without mask, offset/difference mode or filling writes (nearly every UNPACK GT4 sends):
// the generic loop's mask-0 mode-0 stores, with the element format fixed at compile time
template <uint32_t VN, uint32_t VL, bool USN>
void UnpackPlain(const uint8_t* src, uint32_t addr, uint32_t num, uint32_t cl, uint32_t wl)
{
    constexpr uint32_t bytesPer = (4u >> VL) * (VN + 1);
    if constexpr (VN == 3 && VL == 0)
        if (cl == wl) // V4-32 with no skipping: the quadwords as they are, at consecutive addresses (wrapping at 0x400)
        {
            for (uint32_t a = addr & 0x3FF, n = num; n;)
            {
                const uint32_t span = n < 0x400 - a ? n : 0x400 - a;
                memcpy(g_data + size_t(a) * 16, src, size_t(span) * 16);
                src += size_t(span) * 16, n -= span, a = 0;
            }
            return;
        }
    uint32_t cycle = 0;
    for (uint32_t n = 0; n < num; n++, src += bytesPer)
    {
        _mm_store_si128(reinterpret_cast<__m128i*>(g_data + (addr & 0x3FF) * 16), UnpackElement<VN, VL, USN>(src));
        addr++;
        if (++cycle == wl)
        {
            if (cl > wl)
                addr += cl - wl;
            cycle = 0;
        }
    }
}

template <uint32_t VN, uint32_t VL>
void UnpackPlainU(bool usn, const uint8_t* src, uint32_t addr, uint32_t num, uint32_t cl, uint32_t wl)
{
    usn ? UnpackPlain<VN, VL, true>(src, addr, num, cl, wl) : UnpackPlain<VN, VL, false>(src, addr, num, cl, wl);
}

// Unpack with a write mask or offset/difference mode (no filling writes): each mask row's lanes
// as SSE selects, ROW kept in a register. The generic loop below took 7 % of the VU1 thread.
template <uint32_t VN, uint32_t VL, bool USN>
void UnpackRows(const uint8_t* src, uint32_t addr, uint32_t num, uint32_t cl, uint32_t wl, bool masked)
{
    constexpr uint32_t bytesPer = (4u >> VL) * (VN + 1);
    __m128i takeData[4], takeRow[4], takeCol[4];
    for (uint32_t r = 0; r < 4; r++)
    {
        alignas(16) uint32_t d[4], w[4], c[4];
        for (uint32_t j = 0; j < 4; j++)
        {
            const uint32_t m = masked ? (g_r.mask >> (r * 8 + j * 2) & 3) : 0;
            d[j] = m == 0 ? ~0u : 0, w[j] = m == 1 ? ~0u : 0, c[j] = m == 2 ? g_r.col[r] : 0;
        }
        takeData[r] = _mm_load_si128(reinterpret_cast<const __m128i*>(d));
        takeRow[r] = _mm_load_si128(reinterpret_cast<const __m128i*>(w));
        takeCol[r] = _mm_load_si128(reinterpret_cast<const __m128i*>(c)); // COL[r] itself in its lanes
    }
    // lanes kept: mask 3 (neither data, ROW nor COL)
    __m128i keep[4];
    for (uint32_t r = 0; r < 4; r++)
    {
        alignas(16) uint32_t k[4];
        for (uint32_t j = 0; j < 4; j++)
            k[j] = masked && (g_r.mask >> (r * 8 + j * 2) & 3) == 3 ? ~0u : 0;
        keep[r] = _mm_load_si128(reinterpret_cast<const __m128i*>(k));
    }
    __m128i row = _mm_loadu_si128(reinterpret_cast<const __m128i*>(g_r.row));
    const uint32_t mode = g_r.mode;
    uint32_t cycle = 0;
    for (uint32_t n = 0; n < num; n++, src += bytesPer)
    {
        const uint32_t r = cycle < 3 ? cycle : 3;
        __m128i v = UnpackElement<VN, VL, USN>(src);
        if (mode == 1)
            v = _mm_add_epi32(v, row);
        else if (mode == 2)
            v = _mm_add_epi32(v, row), row = _mm_blendv_epi8(row, v, takeData[r]);
        __m128i* dst = reinterpret_cast<__m128i*>(g_data + (addr & 0x3FF) * 16);
        __m128i out = _mm_or_si128(_mm_or_si128(_mm_and_si128(v, takeData[r]), _mm_and_si128(row, takeRow[r])), takeCol[r]);
        out = _mm_or_si128(out, _mm_and_si128(_mm_load_si128(dst), keep[r]));
        _mm_store_si128(dst, out);
        addr++;
        if (++cycle == wl)
        {
            if (cl > wl)
                addr += cl - wl;
            cycle = 0;
        }
    }
    _mm_storeu_si128(reinterpret_cast<__m128i*>(g_r.row), row);
}

template <uint32_t VN, uint32_t VL>
void UnpackRowsU(bool usn, const uint8_t* src, uint32_t addr, uint32_t num, uint32_t cl, uint32_t wl, bool masked)
{
    usn ? UnpackRows<VN, VL, true>(src, addr, num, cl, wl, masked) : UnpackRows<VN, VL, false>(src, addr, num, cl, wl, masked);
}

void UnpackGeneric(uint32_t code, const uint32_t* payload);
// GT4_UNPACK_CHECK=1: each UnpackRows also run through the generic loop, differences logged
const bool g_unpackCheck = getenv("GT4_UNPACK_CHECK") != nullptr;

void Unpack(uint32_t code, const uint32_t* payload)
{
    if (!t_vc->exec && g_r.mode != 2)
        return; // (the shadow: only ROW matters, and only difference mode changes it)
    const uint32_t cmd = code >> 24 & 0x7F, num = (code >> 16 & 0xFF) ? (code >> 16 & 0xFF) : 256;
    const uint32_t vn = cmd >> 2 & 3, vl = cmd & 3;
    const bool masked = cmd & 0x10, usn = code & 0x4000, flg = code & 0x8000;
    uint32_t addr = (code & 0x3FF) + (flg ? g_r.tops : 0);
    const uint8_t* src = reinterpret_cast<const uint8_t*>(payload);
    const uint32_t bytesPer = vn == 3 && vl == 3 ? 2 : (4u >> vl) * (vn + 1);
    const uint32_t cl = g_r.cl, wl = g_r.wl ? g_r.wl : 1;
    if (!masked && g_r.mode == 0 && wl <= cl && !(vn == 3 && vl == 3))
    {
        switch (vn * 4 + vl)
        {
        case 0: return UnpackPlainU<0, 0>(usn, src, addr, num, cl, wl);
        case 1: return UnpackPlainU<0, 1>(usn, src, addr, num, cl, wl);
        case 2: return UnpackPlainU<0, 2>(usn, src, addr, num, cl, wl);
        case 4: return UnpackPlainU<1, 0>(usn, src, addr, num, cl, wl);
        case 5: return UnpackPlainU<1, 1>(usn, src, addr, num, cl, wl);
        case 6: return UnpackPlainU<1, 2>(usn, src, addr, num, cl, wl);
        case 8: return UnpackPlainU<2, 0>(usn, src, addr, num, cl, wl);
        case 9: return UnpackPlainU<2, 1>(usn, src, addr, num, cl, wl);
        case 10: return UnpackPlainU<2, 2>(usn, src, addr, num, cl, wl);
        case 12: return UnpackPlainU<3, 0>(usn, src, addr, num, cl, wl);
        case 13: return UnpackPlainU<3, 1>(usn, src, addr, num, cl, wl);
        case 14: return UnpackPlainU<3, 2>(usn, src, addr, num, cl, wl);
        default: break; // vl 3 (only V4-5 exists): the generic loop
        }
    }
    if (wl <= cl && !(vn == 3 && vl == 3) && g_r.mode <= 2)
    {
        alignas(16) static uint8_t before[0x4000], after[0x4000];
        uint32_t rowBefore[4], rowAfter[4];
        if (g_unpackCheck)
            memcpy(before, g_data, sizeof before), memcpy(rowBefore, g_r.row, 16);
        switch (vn * 4 + vl)
        {
        case 0: UnpackRowsU<0, 0>(usn, src, addr, num, cl, wl, masked); break;
        case 1: UnpackRowsU<0, 1>(usn, src, addr, num, cl, wl, masked); break;
        case 2: UnpackRowsU<0, 2>(usn, src, addr, num, cl, wl, masked); break;
        case 4: UnpackRowsU<1, 0>(usn, src, addr, num, cl, wl, masked); break;
        case 5: UnpackRowsU<1, 1>(usn, src, addr, num, cl, wl, masked); break;
        case 6: UnpackRowsU<1, 2>(usn, src, addr, num, cl, wl, masked); break;
        case 8: UnpackRowsU<2, 0>(usn, src, addr, num, cl, wl, masked); break;
        case 9: UnpackRowsU<2, 1>(usn, src, addr, num, cl, wl, masked); break;
        case 10: UnpackRowsU<2, 2>(usn, src, addr, num, cl, wl, masked); break;
        case 12: UnpackRowsU<3, 0>(usn, src, addr, num, cl, wl, masked); break;
        case 13: UnpackRowsU<3, 1>(usn, src, addr, num, cl, wl, masked); break;
        case 14: UnpackRowsU<3, 2>(usn, src, addr, num, cl, wl, masked); break;
        }
        if (g_unpackCheck)
        {
            memcpy(after, g_data, sizeof after), memcpy(rowAfter, g_r.row, 16);
            memcpy(g_data, before, sizeof before), memcpy(g_r.row, rowBefore, 16);
            UnpackGeneric(code, payload);
            static int told = 0;
            if ((memcmp(after, g_data, sizeof after) || memcmp(rowAfter, g_r.row, 16)) && told < 20)
                told++, Log("vu1: UnpackRows differs from the generic loop (code %08X mode %u mask %08X cl %u wl %u)", code, g_r.mode, g_r.mask, cl, wl);
            static unsigned checked = 0;
            if (++checked % 100000 == 0)
                Log("vu1: %u UnpackRows checked", checked);
        }
        return;
    }
    UnpackGeneric(code, payload);
}

void UnpackGeneric(uint32_t code, const uint32_t* payload)
{
    const uint32_t cmd = code >> 24 & 0x7F, num = (code >> 16 & 0xFF) ? (code >> 16 & 0xFF) : 256;
    const uint32_t vn = cmd >> 2 & 3, vl = cmd & 3;
    const bool masked = cmd & 0x10, usn = code & 0x4000, flg = code & 0x8000;
    uint32_t addr = (code & 0x3FF) + (flg ? g_r.tops : 0);
    const uint8_t* src = reinterpret_cast<const uint8_t*>(payload);
    const uint32_t bytesPer = vn == 3 && vl == 3 ? 2 : (4u >> vl) * (vn + 1);
    const uint32_t cl = g_r.cl, wl = g_r.wl ? g_r.wl : 1;
    uint32_t cycle = 0, consumed = 0;
    for (uint32_t n = 0; n < num; n++)
    {
        uint32_t v[4];
        const bool fill = wl > cl && cycle >= cl; // fill write: no data, use the mask's row/col
        if (!fill)
        {
            const uint8_t* e = src + consumed * bytesPer;
            consumed++;
            if (vn == 3 && vl == 3) // V4-5: 5:5:5:1
            {
                uint16_t c;
                memcpy(&c, e, 2);
                v[0] = (c & 0x1F) << 3; v[1] = (c >> 5 & 0x1F) << 3; v[2] = (c >> 10 & 0x1F) << 3; v[3] = (c >> 15 & 1) << 7;
            }
            else
            {
                for (uint32_t j = 0; j <= vn; j++)
                    v[j] = Field(e, vl, j, usn);
                if (vn == 0) v[1] = v[2] = v[3] = v[0];
                else if (vn == 1) { v[2] = v[0]; v[3] = v[1]; }
                else if (vn == 2) v[3] = 0;
            }
        }
        else
            v[0] = v[1] = v[2] = v[3] = 0;
        uint32_t* dst = reinterpret_cast<uint32_t*>(g_data + (addr & 0x3FF) * 16);
        const uint32_t row = cycle < 3 ? cycle : 3;
        for (uint32_t j = 0; j < 4; j++)
        {
            uint32_t m = masked ? (g_r.mask >> (row * 8 + j * 2) & 3) : 0;
            if (fill && m == 0)
                m = 1;
            switch (m)
            {
            case 0:
                if (g_r.mode == 1) dst[j] = v[j] + g_r.row[j];
                else if (g_r.mode == 2) dst[j] = g_r.row[j] = v[j] + g_r.row[j];
                else dst[j] = v[j];
                break;
            case 1: dst[j] = g_r.row[j]; break;
            case 2: dst[j] = g_r.col[row]; break;
            default: break; // write protect
            }
        }
        // cycle: write wl vectors, then skip cl - wl (skipping write) or wrap (filling write)
        addr++;
        if (++cycle == wl)
        {
            if (cl > wl)
                addr += cl - wl;
            cycle = 0;
        }
    }
}
}

namespace hal
{
uint8_t* Vu1Data() { return g_data; }
// GT4_VU_WORKERS contexts (src/hal/gif.cpp)
void* Vu1CtxNew(bool exec, bool worker)
{
    VuCtx* c = new VuCtx;
    c->exec = exec, c->worker = worker;
    return c;
}
void Vu1CtxUse(void* c) { t_vc = c ? static_cast<VuCtx*>(c) : &g_ctx0; }
// registers, flags and data memory (not the VIF1 registers)
void Vu1CtxCopyState(void* dst, const void* src)
{
    VuCtx* d = static_cast<VuCtx*>(dst);
    const VuCtx* s = static_cast<const VuCtx*>(src);
    memcpy(d->data, s->data, sizeof d->data);
    d->vu = s->vu;
    d->vu.mem = s->vu.mem ? d->data : nullptr;
    d->endPc = s->endPc;
}
static_assert(sizeof(Vif1Regs) <= 128, "Vu1CtxGetVif buffers are 128 bytes");
void Vu1CtxGetVif(const void* ctx, void* out) { memcpy(out, &static_cast<const VuCtx*>(ctx)->r, sizeof(Vif1Regs)); }
void Vu1CtxSetVif(void* ctx, const void* in) { memcpy(&static_cast<VuCtx*>(ctx)->r, in, sizeof(Vif1Regs)); }
uint8_t* Vu1Micro() { return g_micro; }

uint32_t g_parseCl = 1, g_parseWl = 1; // STCYCL as the VIF1 parse has seen it (the VU1 thread may lag)
uint32_t Vu1PayloadWords(uint32_t code)
{
    const uint32_t cmd = code >> 24 & 0x7F, num = code >> 16 & 0xFF;
    if (cmd == 0x01)
        g_parseCl = code & 0xFF, g_parseWl = code >> 8 & 0xFF;
    if (cmd == 0x20) return 1;
    if (cmd == 0x30 || cmd == 0x31) return 4;
    if (cmd == 0x4A) return (num ? num : 256) * 2;
    if (cmd >= 0x60)
    {
        const uint32_t vn = cmd >> 2 & 3, vl = cmd & 3, n = num ? num : 256;
        const uint32_t cl = g_parseCl, wl = g_parseWl ? g_parseWl : 1;
        const uint32_t data = wl <= cl ? n : (n / wl) * cl + (n % wl < cl ? n % wl : cl);
        const uint32_t bits = vn == 3 && vl == 3 ? 16 : (32u >> vl) * (vn + 1);
        return (data * bits + 31) / 32;
    }
    return 0;
}

bool Vu1Handles(uint32_t code)
{
    const uint32_t cmd = code >> 24 & 0x7F;
    return (cmd >= 0x01 && cmd <= 0x05) || cmd == 0x14 || cmd == 0x15 || cmd == 0x17 || cmd == 0x20 || cmd == 0x30 || cmd == 0x31 || cmd == 0x4A || cmd >= 0x60;
}

bool Vu1Command(uint32_t code, const uint32_t* p, uint32_t)
{
    const uint32_t cmd = code >> 24 & 0x7F, imm = code & 0xFFFF;
    switch (cmd)
    {
    case 0x01: g_r.cl = imm & 0xFF; g_r.wl = imm >> 8 & 0xFF; return true;
    case 0x02: g_r.ofst = imm & 0x3FF; g_r.dbf = 0; g_r.tops = g_r.base; return true;
    case 0x03: g_r.base = imm & 0x3FF; return true;
    case 0x04: g_r.itops = imm & 0x3FF; return true;
    case 0x05: g_r.mode = imm & 3; return true;
    case 0x14: case 0x15: hal::Vif1BatchStart(imm); MsCal(imm); return true;
    case 0x17: MsCal(0xFFFFFFFF); return true; // MSCNT: continue where the last program stopped
    case 0x20: g_r.mask = p[0]; return true;
    case 0x30: memcpy(g_r.row, p, 16); return true;
    case 0x31: memcpy(g_r.col, p, 16); return true;
    case 0x4A:
    {
        if (t_vc->worker)
            return true; // (the dispatcher's shadow keeps the micro memory)
        const uint32_t num = code >> 16 & 0xFF ? code >> 16 & 0xFF : 256;
        // the translated code is the boot image's (vu1_gen.cpp): an upload that changes it is logged
        static std::set<uint64_t> told;
        bool changed = false;
        for (uint32_t k = 0; k < num; k++)
        {
            uint8_t* d = g_micro + ((imm + k) & 0x7FF) * 8;
            changed |= memcmp(d, p + k * 2, 8) != 0;
            memcpy(d, p + k * 2, 8);
        }
        if (changed)
        {
            uint64_t h = 0xCBF29CE484222325ull;
            for (uint32_t k = 0; k < num * 2; k++)
                h = (h ^ p[k]) * 0x100000001B3ull;
            if (told.insert(h ^ imm).second)
                Log("vu1: MPG at %04X, %u instructions, changes micro memory (hash %016llX)", imm * 8, num, (unsigned long long)h);
        }
        return true;
    }
    default:
        if (cmd >= 0x60)
        {
            Unpack(code, p);
            return true;
        }
        return false;
    }
}
}

// GT4_VUF_TEST: check hal::VuF / VuU against the plain bit-twiddling definitions over a sweep of
// 32-bit patterns (exits with the mismatch count)
extern "C" int gt4_vuf_selftest()
{
    auto ref = [](uint32_t u) {
        if ((u & 0x7F800000) == 0x7F800000)
            u = (u & 0x80000000) | 0x7F7FFFFF;
        else if ((u & 0x7F800000) == 0)
            u &= 0x80000000;
        return u;
    };
    unsigned bad = 0;
    for (uint64_t i = 0; i < 0x100000000ull; i += 0x101)
    {
        const uint32_t u = uint32_t(i);
        float f;
        memcpy(&f, &u, 4);
        const float r = hal::VuF(f);
        uint32_t ur;
        memcpy(&ur, &r, 4);
        if (ur != ref(u) || hal::VuU(f) != u)
            if (bad++ < 5)
                Log("vuftest: %08X -> %08X, want %08X", u, ur, ref(u));
    }
    Log("vuftest: %u mismatches", bad);
    return int(bad);
}
