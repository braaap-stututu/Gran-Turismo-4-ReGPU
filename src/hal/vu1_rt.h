// Runtime for VU1 microcode translated by tools/vu1_translate.py (src/hal/vu1_gen.cpp).
//
// Register values are applied in program order: the VU interlocks on vf/vi data hazards, so a
// read always sees the latest write. Only the things the VU does NOT interlock are timed, with a
// cycle count (one per instruction pair, plus stalls on vf hazards and FDIV):
//   - Q: div/sqrt/rsqrt results appear 7 (13 for rsqrt) cycles after issue; reading Q earlier
//     gets the previous Q (waitq waits).
//   - MAC/status/clip flags: an FMAC result's flags become visible 4 cycles after issue.
//   - a conditional branch reads a vi written by the instruction just before it as the old value.
// Within one pair the lower instruction reads the registers before the upper one writes.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
#include <emmintrin.h>
#include <smmintrin.h>

// MSVC stops inlining inside the huge translated Vu1Exec: force the per-op helpers in
#ifdef _MSC_VER
#define VU_INLINE __forceinline
#else
#define VU_INLINE inline __attribute__((always_inline))
#endif

namespace hal
{
union Vf
{
    float f[4];
    uint32_t u[4];
    int32_t i[4];
};

struct FlagHist
{
    uint32_t ready[8] = {};
    uint32_t val[8] = {};
    uint32_t head = 0;
    VU_INLINE void Push(uint32_t at, uint32_t v)
    {
        head = (head + 1) & 7;
        ready[head] = at;
        val[head] = v;
    }
    VU_INLINE uint32_t Read(uint32_t now) const
    {
        for (uint32_t k = 0; k < 8; k++)
        {
            const uint32_t i = (head - k) & 7;
            if (ready[i] <= now)
                return val[i];
        }
        return val[(head + 1) & 7];
    }
    VU_INLINE uint32_t Latest() const { return val[head]; }
};

struct Vu1
{
    Vf vf[32];
    Vf acc;
    uint16_t vi[16];
    float q = 0, qNew = 0, i = 0;
    float p = 0;
    // 32-bit (64-bit arithmetic is slow in the 32-bit build): VuRebase keeps them clear of the wrap
    uint32_t qReady = 0, cyc = 0;
    uint32_t vfReady[32] = {};
    FlagHist mac, stat, clip;
    int bk = -1, pbk = -1; // vi written by the previous instruction and its old value (branch reads)
    uint16_t bkv = 0, pbkv = 0;
    uint32_t top = 0, itop = 0;
    uint32_t bad = 0; // the jump target Vu1Exec had no code for
    uint8_t* mem = nullptr; // 16 KB data memory
};

// VU_DAZ (src/hal/vu1_gen.cpp): the VU1 thread runs the translated code with MXCSR DAZ and FTZ set
// (src/hal/vu1.cpp), and its copies of the helpers below live in their own namespace, apart from
// VU0's (the EE thread, normal MXCSR).
#ifdef VU_DAZ
inline namespace daz
{
#endif
// the VU has no infinities or NaNs: results saturate at +-max; denormals flush to zero.
// Branch-free in an SSE register (the per-operand clamp is the translated code's hottest path).
VU_INLINE float VuFExact(float x)
{
    const __m128i em = _mm_set1_epi32(0x7F800000), sm = _mm_set1_epi32(int(0x80000000u));
    __m128i u = _mm_castps_si128(_mm_set_ss(x));
    const __m128i e = _mm_and_si128(u, em);
    const __m128i isMax = _mm_cmpeq_epi32(e, em);
    const __m128i isZero = _mm_cmpeq_epi32(e, _mm_setzero_si128());
    const __m128i mx = _mm_or_si128(_mm_and_si128(u, sm), _mm_set1_epi32(0x7F7FFFFF));
    u = _mm_or_si128(_mm_andnot_si128(isMax, u), _mm_and_si128(isMax, mx));
    u = _mm_andnot_si128(_mm_andnot_si128(sm, isZero), u);
    return _mm_cvtss_f32(_mm_castsi128_ps(u));
}
// VuF on four lanes at once (the translated FMAC ops work on whole registers)
VU_INLINE __m128 VuF4Exact(__m128 x)
{
    const __m128i em = _mm_set1_epi32(0x7F800000), sm = _mm_set1_epi32(int(0x80000000u));
    __m128i u = _mm_castps_si128(x);
    const __m128i e = _mm_and_si128(u, em);
    const __m128i isMax = _mm_cmpeq_epi32(e, em);
    const __m128i isZero = _mm_cmpeq_epi32(e, _mm_setzero_si128());
    const __m128i mx = _mm_or_si128(_mm_and_si128(u, sm), _mm_set1_epi32(0x7F7FFFFF));
    u = _mm_or_si128(_mm_andnot_si128(isMax, u), _mm_and_si128(isMax, mx));
    u = _mm_andnot_si128(_mm_andnot_si128(sm, isZero), u);
    return _mm_castsi128_ps(u);
}
#ifdef VU_DAZ
// Under DAZ a denormal operand reads as zero (its sign kept) and under FTZ no result is denormal,
// as VuFExact would make them: only exponent 255 is left, saturated by a signed min against the
// largest finite value of the operand's sign (as integers, both signs grow with the magnitude
// towards their exponent-255 values; the same bits as an unsigned min on |x|, checked over all 2^32)
VU_INLINE __m128 VuF4(__m128 x)
{
    const __m128i u = _mm_castps_si128(x);
    const __m128i limit = _mm_or_si128(_mm_and_si128(u, _mm_set1_epi32(int(0x80000000u))), _mm_set1_epi32(0x7F7FFFFF));
    return _mm_castsi128_ps(_mm_min_epi32(u, limit));
}
VU_INLINE float VuF(float x) { return _mm_cvtss_f32(VuF4(_mm_set_ss(x))); }
#else
VU_INLINE __m128 VuF4(__m128 x) { return VuF4Exact(x); }
VU_INLINE float VuF(float x) { return VuFExact(x); }
#endif
// a value used other than in arithmetic (ABS): flushed by hand
VU_INLINE float VuInExact(float x) { return VuFExact(x); }
VU_INLINE float VuBits(uint32_t u)
{
    float f;
    memcpy(&f, &u, 4);
    return f;
}
// operands: exponent 255 is a large number, not inf/NaN
VU_INLINE float VuIn(float x) { return VuF(x); }

VU_INLINE __m128 VuIn4(const Vf& r) { return VuF4(_mm_loadu_ps(r.f)); }

// At a program's start, once the cycle count is large: move it and every pending time stamp
// down together. Stamps in the past become 0 (still in the past), later ones keep their distance,
// so every comparison the translated code makes comes out as before.
VU_INLINE void VuRebase(Vu1& v)
{
    if (v.cyc < 0x40000000u)
        return;
    const uint32_t b = v.cyc - 0x10000u;
    auto down = [b](uint32_t& s) { s = s > b ? s - b : 0; };
    down(v.qReady);
    for (uint32_t& s : v.vfReady) down(s);
    FlagHist* const flags[3] = { &v.mac, &v.stat, &v.clip };
    for (FlagHist* h : flags)
        for (uint32_t& s : h->ready) down(s);
    v.cyc -= b;
}

// The cycle count the timing helpers below read and move: v.cyc, or (VU_LOCAL_CYC: the translated
// VU1 code) the running program's local copy, passed by reference into the inlined helpers. In
// v.cyc every instruction's count went through memory, a store to load chain the length of a
// program, as the compiler cannot tell the register writes from it.
#ifdef VU_LOCAL_CYC
#define VU_CP , uint32_t& cyc
#define VU_CA , cyc
#define VU_CYC cyc
#else
#define VU_CP
#define VU_CA
#define VU_CYC v.cyc
#endif
VU_INLINE void VuStall(Vu1& v VU_CP, int r)
{
    if (r && v.vfReady[r] > VU_CYC)
        VU_CYC = v.vfReady[r];
}
// two at once (tools/vu1_optimize.py): the count takes one step, not two one after the other
VU_INLINE void VuStall2(Vu1& v VU_CP, int a, int b)
{
    const uint32_t ra = v.vfReady[a], rb = v.vfReady[b], r = ra > rb ? ra : rb;
    if (r > VU_CYC)
        VU_CYC = r;
}
VU_INLINE float VuQ(Vu1& v VU_CP)
{
    if (VU_CYC >= v.qReady)
        v.q = v.qNew;
    return v.q;
}
VU_INLINE void VuWaitQ(Vu1& v VU_CP)
{
    if (VU_CYC < v.qReady)
        VU_CYC = v.qReady;
    v.q = v.qNew;
}
VU_INLINE void VuDiv(Vu1& v VU_CP, float r, int lat)
{
    VuWaitQ(v VU_CA);
    v.qNew = VuF(r);
    v.qReady = VU_CYC + lat;
}

VU_INLINE uint32_t VuU(float x) { return uint32_t(_mm_cvtsi128_si32(_mm_castps_si128(_mm_set_ss(x)))); }
// PCSX2 fp_max / fp_min (VUops.cpp:785-793): float order on the raw sign-magnitude bits
VU_INLINE uint32_t VuFpMax(uint32_t a, uint32_t b)
{
    const int32_t sa = int32_t(a), sb = int32_t(b);
    return (sa < 0 && sb < 0) ? uint32_t(sa < sb ? sa : sb) : uint32_t(sa > sb ? sa : sb);
}
VU_INLINE uint32_t VuFpMin(uint32_t a, uint32_t b)
{
    const int32_t sa = int32_t(a), sb = int32_t(b);
    return (sa < 0 && sb < 0) ? uint32_t(sa > sb ? sa : sb) : uint32_t(sa < sb ? sa : sb);
}
// the same on four lanes: both negative compare the other way round
VU_INLINE __m128i VuFpMax4(__m128i a, __m128i b)
{
    const __m128i neg = _mm_srai_epi32(_mm_and_si128(a, b), 31);
    return _mm_blendv_epi8(_mm_max_epi32(a, b), _mm_min_epi32(a, b), neg);
}
VU_INLINE __m128i VuFpMin4(__m128i a, __m128i b)
{
    const __m128i neg = _mm_srai_epi32(_mm_and_si128(a, b), 31);
    return _mm_blendv_epi8(_mm_min_epi32(a, b), _mm_max_epi32(a, b), neg);
}

// write lanes `dest` of `t` (raw bits) to a register with no MAC/status update (MAX/MINI)
VU_INLINE void VuWriteRaw(Vu1& v VU_CP, Vf* d, int reg, int dest, const uint32_t* t)
{
    if (reg == 0)
        return;
    const __m128i m = _mm_set_epi32(dest & 1 ? -1 : 0, dest & 2 ? -1 : 0, dest & 4 ? -1 : 0, dest & 8 ? -1 : 0);
    const __m128i old = _mm_loadu_si128(reinterpret_cast<const __m128i*>(d->u));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(d->u), _mm_blendv_epi8(old, _mm_loadu_si128(reinterpret_cast<const __m128i*>(t)), m));
    if (reg > 0)
        v.vfReady[reg] = VU_CYC + 4;
}

// write lanes `dest` (x=8,y=4,z=2,w=1) of `t` to a register, with MAC/status flags; M/S false
// (tools/vu1_translate.py: nothing can read that flag's result) skips that flag's update
template <bool M, bool S>
VU_INLINE void VuWriteT(Vu1& v VU_CP, Vf* d, int reg, int dest, const float* t)
{
    uint32_t mac = 0;
    for (int j = 0; j < 4; j++)
    {
        if (!(dest & (8 >> j)))
            continue;
        const float x = VuF(t[j]);
        if (M || S)
        {
            if (x == 0.0f) mac |= 8u >> j;
            if (VuU(x) >> 31) mac |= 0x80u >> j;
        }
        if (reg != 0)
            d->f[j] = x;
    }
    if (S)
    {
        const uint32_t old = v.stat.Latest();
        uint32_t st = (mac & 0xF ? 1u : 0u) | (mac & 0xF0 ? 2u : 0u);
        st |= (old & 0xFC0) | (st << 6);
        v.stat.Push(VU_CYC + 4, st);
    }
    if (M)
        v.mac.Push(VU_CYC + 4, mac);
    if (reg > 0)
        v.vfReady[reg] = VU_CYC + 4;
}
VU_INLINE void VuWrite(Vu1& v VU_CP, Vf* d, int reg, int dest, const float* t) { VuWriteT<true, true>(v VU_CA, d, reg, dest, t); }

// VuWriteT with the lane mask a constant, each lane written out (the translated code's form)
template <bool M, bool S, int D>
VU_INLINE void VuWriteD(Vu1& v VU_CP, Vf* d, int reg, const float* t)
{
    uint32_t mac = 0;
    float x0 = 0, x1 = 0, x2 = 0, x3 = 0;
    if (D & 8) x0 = VuF(t[0]);
    if (D & 4) x1 = VuF(t[1]);
    if (D & 2) x2 = VuF(t[2]);
    if (D & 1) x3 = VuF(t[3]);
    if (M || S)
    {
        if (D & 8) mac |= (x0 == 0.0f ? 8u : 0u) | (VuU(x0) >> 31 << 7);
        if (D & 4) mac |= (x1 == 0.0f ? 4u : 0u) | (VuU(x1) >> 31 << 6);
        if (D & 2) mac |= (x2 == 0.0f ? 2u : 0u) | (VuU(x2) >> 31 << 5);
        if (D & 1) mac |= (x3 == 0.0f ? 1u : 0u) | (VuU(x3) >> 31 << 4);
    }
    if (reg != 0)
    {
        if (D & 8) d->f[0] = x0;
        if (D & 4) d->f[1] = x1;
        if (D & 2) d->f[2] = x2;
        if (D & 1) d->f[3] = x3;
    }
    if (S)
    {
        const uint32_t old = v.stat.Latest();
        uint32_t st = (mac & 0xF ? 1u : 0u) | (mac & 0xF0 ? 2u : 0u);
        st |= (old & 0xFC0) | (st << 6);
        v.stat.Push(VU_CYC + 4, st);
    }
    if (M)
        v.mac.Push(VU_CYC + 4, mac);
    if (reg > 0)
        v.vfReady[reg] = VU_CYC + 4;
}

// VuWriteD on a whole register's result: the same clamp and MAC bits, four lanes at a time
template <bool M, bool S, int D>
VU_INLINE void VuWriteD(Vu1& v VU_CP, Vf* d, int reg, __m128 t)
{
    // movemask puts lane j in bit j; the VU's lane masks put x (lane 0) in bit 3
    static constexpr uint8_t rev[16] = { 0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15 };
    const __m128 x = VuF4(t);
    uint32_t mac = 0;
    if (M || S)
        mac = (rev[_mm_movemask_ps(_mm_cmpeq_ps(x, _mm_setzero_ps()))] & D) | (uint32_t(rev[_mm_movemask_ps(x)] & D) << 4);
    if (reg != 0)
    {
        // (one 16-byte store, the other lanes blended back in: lane stores read back whole by the
        // next instruction stalled store forwarding)
        constexpr int lanes = (D >> 3 & 1) | (D >> 2 & 1) << 1 | (D >> 1 & 1) << 2 | (D & 1) << 3;
        if (D == 15)
            _mm_storeu_ps(d->f, x);
        else
            _mm_storeu_ps(d->f, _mm_blend_ps(_mm_loadu_ps(d->f), x, lanes));
    }
    if (S)
    {
        const uint32_t old = v.stat.Latest();
        uint32_t st = (mac & 0xF ? 1u : 0u) | (mac & 0xF0 ? 2u : 0u);
        st |= (old & 0xFC0) | (st << 6);
        v.stat.Push(VU_CYC + 4, st);
    }
    if (M)
        v.mac.Push(VU_CYC + 4, mac);
    if (reg > 0)
        v.vfReady[reg] = VU_CYC + 4;
}

// OPMULA/OPMSUB: xyz lanes only, dest field ignored; MAC w bits keep their old value (VUops.cpp:841-870)
template <bool M, bool S>
VU_INLINE void VuWriteOpmT(Vu1& v VU_CP, Vf* d, int reg, const float* t)
{
    uint32_t mac = (M || S) ? v.mac.Latest() & 0x11u : 0;
    for (int j = 0; j < 3; j++)
    {
        const float x = VuF(t[j]);
        if (M || S)
        {
            if (x == 0.0f) mac |= 8u >> j;
            if (VuU(x) >> 31) mac |= 0x80u >> j;
        }
        if (reg != 0)
            d->f[j] = x;
    }
    if (S)
    {
        const uint32_t old = v.stat.Latest();
        uint32_t st = (mac & 0xF ? 1u : 0u) | (mac & 0xF0 ? 2u : 0u);
        st |= (old & 0xFC0) | (st << 6);
        v.stat.Push(VU_CYC + 4, st);
    }
    if (M)
        v.mac.Push(VU_CYC + 4, mac);
    if (reg > 0)
        v.vfReady[reg] = VU_CYC + 4;
}
// VuWriteOpmT on a whole register's result (lane w is ignored)
template <bool M, bool S>
VU_INLINE void VuWriteOpmT(Vu1& v VU_CP, Vf* d, int reg, __m128 t)
{
    static constexpr uint8_t rev[16] = { 0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15 };
    const __m128 x = VuF4(t);
    uint32_t mac = 0;
    if (M || S)
        mac = (v.mac.Latest() & 0x11u) | (rev[_mm_movemask_ps(_mm_cmpeq_ps(x, _mm_setzero_ps()))] & 14u) |
              (uint32_t(rev[_mm_movemask_ps(x)] & 14u) << 4);
    if (reg != 0)
        _mm_storeu_ps(d->f, _mm_blend_ps(_mm_loadu_ps(d->f), x, 7));
    if (S)
    {
        const uint32_t old = v.stat.Latest();
        uint32_t st = (mac & 0xF ? 1u : 0u) | (mac & 0xF0 ? 2u : 0u);
        st |= (old & 0xFC0) | (st << 6);
        v.stat.Push(VU_CYC + 4, st);
    }
    if (M)
        v.mac.Push(VU_CYC + 4, mac);
    if (reg > 0)
        v.vfReady[reg] = VU_CYC + 4;
}
// OPMULA/OPMSUB's products: fs.yzx * ft.zxy
VU_INLINE __m128 VuOpm(const Vf& s, const Vf& t)
{
    const __m128 a = VuIn4(s), b = VuIn4(t);
    return _mm_mul_ps(_mm_shuffle_ps(a, a, _MM_SHUFFLE(3, 0, 2, 1)), _mm_shuffle_ps(b, b, _MM_SHUFFLE(3, 1, 0, 2)));
}
VU_INLINE void VuWriteOpm(Vu1& v VU_CP, Vf* d, int reg, const float* t) { VuWriteOpmT<true, true>(v VU_CA, d, reg, t); }

// CLIP: sign-magnitude integer compare, denormal |w| becomes 0x007FFFFF (VUops.cpp:908-925)
VU_INLINE void VuClip(Vu1& v VU_CP, const Vf& s, uint32_t wbits)
{
    const int32_t w = (wbits & 0x7F800000u) ? int32_t(wbits & 0x7FFFFFFFu) : 0x007FFFFF;
    uint32_t c = 0;
    for (int j = 0; j < 3; j++)
    {
        if (int32_t(s.u[j]) > w) c |= 1u << (j * 2);
        if (int32_t(s.u[j] ^ 0x80000000u) > w) c |= 2u << (j * 2);
    }
    v.clip.Push(VU_CYC + 4, ((v.clip.Latest() << 6) | c) & 0xFFFFFF);
}

VU_INLINE void VuSetVi(Vu1& v, int r, uint32_t x)
{
    if (r == 0)
        return;
    v.bk = r;
    v.bkv = v.vi[r];
    v.vi[r] = uint16_t(x);
}
// VuSetVi where no branch can follow (tools/vu1_translate.py BK_RESET): no old value kept
VU_INLINE void VuSetViNb(Vu1& v, int r, uint32_t x)
{
    if (r != 0)
        v.vi[r] = uint16_t(x);
}
// a flag instruction's result (FMAND, FSAND, FCAND, FCGET, ...): a branch right after it reads
// the new value (PCSX2's microVU: no VI backup when the writer reads flags)
VU_INLINE void VuSetViFlag(Vu1& v, int r, uint32_t x)
{
    if (r != 0)
        v.vi[r] = uint16_t(x);
}
// a branch's view of vi r: the value before the previous instruction's write
VU_INLINE int16_t VuBr(const Vu1& v, int r) { return int16_t(r == v.pbk ? v.pbkv : v.vi[r]); }

// a vi as the translated VU1 code reads it: a 16-bit load, kept one (a compiler widens a vi read
// whose high bits go unused to 32 bits, which then overlaps the 16-bit store of the next vi just
// before it: store forwarding fails, the hottest stall of the VU1 thread)
VU_INLINE uint32_t VuVi(const Vu1& v, int r) { return *static_cast<const volatile uint16_t*>(&v.vi[r]); }
VU_INLINE Vf& VuMem(Vu1& v, uint32_t a) { return *reinterpret_cast<Vf*>(v.mem + (a & 0x3FF) * 16); }

VU_INLINE int32_t VuFtoi(float x, float scale)
{
    const double d = double(VuIn(x)) * scale;
    if (d >= 2147483647.0) return 0x7FFFFFFF;
    if (d <= -2147483648.0) return int32_t(0x80000000);
    return int32_t(d);
}
// VuFtoi on four lanes: the scales are powers of two, so the float product is the double's
// exact value (or overflows to an infinity, which saturates the same way); truncation gives
// 0x80000000 for anything out of range, turned into 0x7FFFFFFF where it is positive
VU_INLINE __m128i VuFtoi4(const Vf& s, float scale)
{
    const __m128 x = _mm_mul_ps(VuIn4(s), _mm_set1_ps(scale));
    return _mm_xor_si128(_mm_cvttps_epi32(x), _mm_castps_si128(_mm_cmpge_ps(x, _mm_set1_ps(2147483648.0f))));
}
// ITOF on four lanes: float(i) / scale, as the scalar form
VU_INLINE __m128 VuItof4(const Vf& s, float scale)
{
    return _mm_div_ps(_mm_cvtepi32_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(s.i))), _mm_set1_ps(scale));
}

#ifdef VU_DAZ
}
#endif

void GifPath1(const uint8_t* mem, uint32_t qaddr);
extern uint32_t g_path1Kicks; // XGKICKs so far (GT4_VU1_STATS)

// the translated programs: run from `pc` (byte address) to the end (E bit); returns the address
// after the end, or 0xFFFFFFFF if `pc` isn't a translated entry
uint32_t Vu1Exec(Vu1& v, uint32_t pc);
}
