/* The EE FPU's single-precision arithmetic, bit for bit, on raw float bits.
 *
 * GT4's replays (the Replay Theater demos, saved races) store only the drivers' inputs and run
 * the physics again, so the car must follow the same path to the last bit as on a PS2: a
 * one-ulp difference grows until a car misses its braking point. The EE is not IEEE: there is
 * no infinity or NaN (exponent 255 is an ordinary number, overflow saturates to +-0x7FFFFFFF),
 * exponent 0 is zero, and every operation truncates. Written from the hardware description in
 * PCSX2's soft-float work (PR 12001, PS2Float.cpp; GPL, reimplemented here, not copied):
 *  - add/sub: the smaller operand's raw bits below the alignment are cleared first, then the
 *    mantissas are added in two's complement with 6 guard bits (the smaller one shifted right
 *    arithmetically, low bits dropped) and the sum is truncated;
 *  - mul: the exact 24x24 product less a Booth-tree correction at bit 15, truncated
 *    (game_native.c has the tree; here a fast path skips it when it cannot reach the kept bits);
 *  - div and sqrt: 25 digits of radix-2 SRT with no remainder fix;
 *  - compares order every bit pattern (no NaN), and cvt.w.s saturates.
 * PCSX2 gets the Bentley of DEMO_000 (George V Paris) past its first hard braking only with FPU
 * clamping on "Full":
 * the replays need the overflow rules as much as the rounding.
 * tools/port_build.py routes the float arithmetic of the EE-exact game sources here
 * (GT4_EE_FLOAT_DIRS); the functions take and return raw bits in integer registers. */

typedef unsigned u32;
typedef int s32;
typedef unsigned long long u64;

#define EXP(x) (((x) >> 23) & 0xFFu)
#define MANT(x) (((x) & 0x7FFFFFu) | 0x800000u)

/* Works on a<<1 and b<<1 (sign dropped, exponent in the top byte): the order of those is the order of
   the magnitudes. The mantissas stay doubled (tx = 2 * 24-bit mantissa) and the sum keeps that scale:
   the old code's sum was this one times 32, which only moves the leading-zero count by 5. */
u32 gt4_ee_add(u32 a, u32 b)
{
    const u32 A = a << 1, B = b << 1;
    const int sw = A < B; /* b is the larger */
    const u32 xs = sw ? B : A, ys = sw ? A : B;
    const u32 x = sw ? b : a;
    if (__builtin_expect(ys < 0x01000000u, 0)) /* the smaller has exponent 0: it is zero */
        return xs >= 0x01000000u ? x : (a & b) & 0x80000000u;
    const u32 ex = xs >> 24;
    u32 r = ex - (ys >> 24); /* the gap; 25 and up shift all of y out and x comes back as it is */
    r = r > 31 ? 31 : r;
    const u32 tx = (xs & 0xFFFFFFu) | 0x1000000u, ty = (ys & 0xFFFFFFu) | 0x1000000u;
    /* y's bits below the alignment are dropped (the shift), the rest added or subtracted exactly */
    const u32 neg = (u32)((s32)(a ^ b) >> 31); /* signs differ: subtract */
    const u32 am = (tx - neg) + ((ty >> r) ^ neg);
    if (__builtin_expect(am == 0, 0)) return 0;
    const u32 lz = (u32)__builtin_clz(am);
    const u32 e = ex + 6 - lz; /* the mantissa's top bit adds one */
    const u32 sign = x & 0x80000000u;
    if (__builtin_expect(e > 254u, 0)) return (s32)e < 0 ? sign : sign | 0x7FFFFFFFu;
    return sign + (e << 23) + ((am << lz) >> 8);
}

u32 gt4_ee_sub(u32 a, u32 b) { return gt4_ee_add(a, b ^ 0x80000000u); }

/* game_native.c: the Booth-tree mantissa product */
u64 gt4_ee_mul_mant(u32 a, u32 b);

/* the rare case (bits 15..22 of the product clear, so the tree's correction may borrow into the kept
   bits), out of line so the fast path needs no frame */
static __attribute__((noinline)) u32 ee_mul_tree(u32 x, u32 y)
{
    const u32 ex = EXP(x), ey = EXP(y), sign = (x ^ y) & 0x80000000u;
    const u64 p = gt4_ee_mul_mant(MANT(x), MANT(y));
    const u32 top = (u32)(p >> 47);
    const u32 e = ex + ey + top - 128;
    if (e > 254u) return (s32)e < 0 ? sign : sign | 0x7FFFFFFFu;
    return sign | ((e << 23) + (u32)(p >> (23 + top)));
}

u32 gt4_ee_mul(u32 x, u32 y)
{
    const u32 X = x << 1, Y = y << 1, sign = (x ^ y) & 0x80000000u;
    if (__builtin_expect((X < 0x01000000u) | (Y < 0x01000000u), 0)) return sign; /* an exponent 0 */
    const u32 b = MANT(y);
    const u64 p = (u64)MANT(x) * b;
    /* the tree's correction takes 2^15 off at most: it reaches the kept bits (23 up) only through a borrow,
       when bits 15..22 are all clear; b's low 16 bits zero: no correction */
    if (__builtin_expect(!((u32)p & 0x7F8000u), 0) && (b & 0xFFFFu)) return ee_mul_tree(x, y);
    const u32 top = (u32)(p >> 47);
    const u32 e = (X >> 24) + (Y >> 24) + top - 128;
    if (__builtin_expect(e > 254u, 0)) return (s32)e < 0 ? sign : sign | 0x7FFFFFFFu;
    return sign | ((e << 23) + (u32)(p >> (23 + top)));
}

/* GT4_EE_INLINE_ONLY: the bitcode tools/port_build.py links into each EE-exact source, so the short
   operations inline there; div and sqrt (25-step loops) stay calls into this file's object */
#ifndef GT4_EE_INLINE_ONLY
/* An interrupt of the picture being sent (VIF1 stopped at a texture, the GIF's transfer done) is taken
 * here too: src/hal/kernel.cpp gt4_irq_take. (GT4_EE_SCRATCH: a test build of this file alone) */
#ifdef GT4_EE_SCRATCH
#define IRQ_POLL() ((void)0)
#else
extern volatile unsigned gt4_irq_gfx;
void gt4_irq_take(void);
#define IRQ_POLL() do { if (gt4_irq_gfx) gt4_irq_take(); } while (0)
#endif

/* div.s: 25 digits of SRT, bit for bit as before (checked on about 1e10 pairs, 64- and 32-bit).
   State (cs,cc) is the carry-save remainder; each step subtracts digit*divisor, reads the new
   digit from the top 9 bits of the result and shifts.  What changed:
   - the +1 carry-in of a +1 digit sits in bit 0 of cc (always clear after the shift);
   - the digit stays in r = t - 2^23 (t = the old ee_digit's sum): +1 if r < 0x7F800000, nonzero if
     r < 0xFE800000, so the compares feed cmovs directly and no digit masks are built;
   - the quotient is q = 2(q + pos) - nz, digit by digit; the 25th digit needs no step;
   - on a zero digit the estimate reads the old (cs,cc), otherwise the new remainder (lo,hi). */
#define EE_EST(s_, c_) ((((s_) & 0xFF000000u) + (c_)) | ((s_) & 0x800000u))

#if __SIZEOF_POINTER__ >= 8
/* 64-bit: more registers, so the step is computed for -1, 0 and +1 at once (u, g: sum and carry
   words of cs+cc; the -1/+1 candidates add bm/~bm) with the estimate of each, and the digit just
   picks.  Only bits 23..31 of the estimate inputs count (2 * the carry word is the shifted hi). */
#define EE_STEP() do { \
    const u32 u = cs ^ cc, g = cs & cc, nN = u & bm; \
    const u32 uN = u ^ bm, gN = g | nN; \
    const u32 uP = uN ^ 0xFFFFFFFEu, gP = g | (u ^ nN) | 1u; \
    const u32 tN = EE_EST(uN, gN * 2), tP = EE_EST(uP, gP * 2), tZ = EE_EST(cs, cc); \
    const u32 l1 = r < 0x7F800000u ? uP : uN, g1 = r < 0x7F800000u ? gP : gN; \
    const u32 t1 = r < 0x7F800000u ? tP : tN; \
    const u32 lo = r < 0xFE800000u ? l1 : u, gg = r < 0xFE800000u ? g1 : g; \
    const u32 t = r < 0xFE800000u ? t1 : tZ; \
    q = 2 * (q + (r < 0x7F800000u)) - (r < 0xFE800000u); \
    r = t - 0x800000u; \
    cs = lo << 1; cc = gg << 2; } while (0)
#define EE_DIV_INIT u32 cs = MANT(x) << 2, cc = 0, q = 0, r = 0x800000u /* first digit +1 */
#else
/* 32-bit: too few registers for that, so the digit picks the step first */
#define EE_STEP() do { \
    const u32 add = r < 0xFE800000u ? (r < 0x7F800000u ? ~bm : bm) : 0u, u = cs ^ cc, g = cs & cc; \
    const u32 lo = u ^ add, hi = (g | (u & add)) << 1; \
    const u32 s = r < 0xFE800000u ? lo : cs, c = r < 0xFE800000u ? hi : cc; \
    q = 2 * (q + (r < 0x7F800000u)) - (r < 0xFE800000u); \
    r = (((s & 0xFF000000u) + c) | (s & 0xFFFFFFu)) - 0x800000u; \
    cs = lo << 1; cc = (hi << 1) + (r < 0x7F800000u); } while (0)
#define EE_DIV_INIT u32 cs = MANT(x) << 2, cc = 1, q = 0, r = 0x800000u /* digit +1 and its carry-in */
#endif

u32 gt4_ee_div(u32 x, u32 y)
{
    IRQ_POLL();
    const s32 ea = (s32)EXP(x), eb = (s32)EXP(y);
    const u32 sign = (x ^ y) & 0x80000000u;
    if (__builtin_expect(!ea || !eb, 0)) return !ea && eb ? sign : sign | 0x7FFFFFFFu;
    const u32 bm = MANT(y) << 2;
    EE_DIV_INIT;
    for (int i = 0; i < 24; i++) EE_STEP();
    q = 2 * (q + (r < 0x7F800000u)) - (r < 0xFE800000u);
    s32 e = ea - eb + 126;
    const u32 top = q >> 24;
    e += (s32)top, q >>= top;
    if (e > 255) return sign | 0x7FFFFFFFu;
    if (e < 1) return sign;
    return sign | ((u32)e << 23) | (q & 0x7FFFFFu);
}
#undef EE_STEP
#undef EE_DIV_INIT
#undef EE_EST

/* sqrt.s: the root of |x| (a negative input sets the invalid flag only), +0 for exponent 0.
 * The same 25-digit SRT as before, with the digit kept as two masks (mp = +1, mn = -1) instead of a
 * branch, and fully unrolled so the shifts are constants. The digit is read from the top 9 bits only
 * (the compare thresholds sit at bits 23/24, so the low 23 bits of the estimate never matter): the
 * estimate is taken from the carry-save pair before the add when the digit is 0, after it otherwise
 * (both are computed, one is picked). Step 24 only adds 2*digit to a q that is a multiple of 4, which
 * shows after >> 2 only as a -1, so it is not run. Checked against the old code on all 2^32 inputs. */
#define SQ_EST(s, c) ((((s) & 0xFF000000u) + (c)) | ((s) & 0x800000u))
#define SQ_STEP(i, last) do { \
        const u32 h_ = 1u << (24 - (i)); \
        const u32 any = mp | mn; \
        const u32 add = ((~(q + h_)) & mp) | ((q - h_) & mn); /* ~adjust for +1, adjust for -1 */ \
        q += ((h_ << 1) & mp) - ((h_ << 1) & mn); \
        cc -= mp;                                            /* the +1's carry in */ \
        const u32 u = cs ^ cc, lo = u ^ add, hi = ((cs & cc) | (u & add)) << 1; \
        const u32 t0 = SQ_EST(cs, cc), t1 = SQ_EST(lo, hi), t = any ? t1 : t0;  /* both, then pick */ \
        if (!(last)) mp = (u32)((s32)(0x7FFFFFu - t) >> 31); /* t >= 2^23 */ \
        mn = (u32)((s32)(t + 0x1000000u) >> 31);             /* t < -2^24 */ \
        cs = lo << 1; cc = hi << 1; \
    } while (0)
u32 gt4_ee_sqrt(u32 x)
{
    IRQ_POLL();
    if (!(x & 0x7F800000u))
        return 0;
    u32 cs = MANT(x) << 1, cc = 0, q = 0, mp = ~0u, mn = 0;
    if (!(x & 0x800000u))
        cs <<= 1;
    SQ_STEP(0,0);  SQ_STEP(1,0);  SQ_STEP(2,0);  SQ_STEP(3,0);  SQ_STEP(4,0);
    SQ_STEP(5,0);  SQ_STEP(6,0);  SQ_STEP(7,0);  SQ_STEP(8,0);  SQ_STEP(9,0);
    SQ_STEP(10,0); SQ_STEP(11,0); SQ_STEP(12,0); SQ_STEP(13,0); SQ_STEP(14,0);
    SQ_STEP(15,0); SQ_STEP(16,0); SQ_STEP(17,0); SQ_STEP(18,0); SQ_STEP(19,0);
    SQ_STEP(20,0); SQ_STEP(21,0); SQ_STEP(22,0); SQ_STEP(23,1);  /* 23 leaves only mn (digit 24 == -1) */
    const u32 e = (EXP(x) + 127) >> 1;
    return (((q >> 2) + mn) & 0x7FFFFFu) | (e << 23);
}
#undef SQ_STEP
#undef SQ_EST

/* rsqrt.s fd, fs, ft: fs / sqrt(|ft|) */
u32 gt4_ee_rsqrt(u32 s, u32 t) { return gt4_ee_div(s, gt4_ee_sqrt(t & 0x7FFFFFFFu)); }

#endif

/* cvt.s.w: exact below 2^24; above, the EE truncates (round toward zero) */
u32 gt4_ee_cvtsw(s32 v)
{
    if (!v) return 0;
    const u32 sign = v < 0 ? 0x80000000u : 0;
    u32 m = v < 0 ? (u32)-v : (u32)v;
    const int top = 31 - __builtin_clz(m);
    if (top > 23) m >>= top - 23;
    else m <<= 23 - top;
    return sign | ((u32)(127 + top) << 23) | (m & 0x7FFFFFu);
}

#ifndef GT4_EE_INLINE_ONLY
/* sqrtf in the EE-exact sources (the game's sqrtf is sqrt.s) */
float gt4_ee_sqrtf(float x)
{
    union { float f; u32 u; } v;
    v.f = x;
    v.u = gt4_ee_sqrt(v.u);
    return v.f;
}

#endif

/* c.eq.s / c.lt.s / c.le.s: exponent 0 is zero, and with no NaN every pattern is ordered, so the
   floats compare as sign-magnitude integers. A host fcmp would read 0x7FFFFFFF (an overflow's
   result) as NaN and take the other branch. -1, 0 or 1. */
s32 gt4_ee_cmp(u32 a, u32 b)
{
    s32 x = (a & 0x7F800000u) ? (s32)((a >> 31) ? a ^ 0x7FFFFFFFu : a) : 0;
    s32 y = (b & 0x7F800000u) ? (s32)((b >> 31) ? b ^ 0x7FFFFFFFu : b) : 0;
    return (x > y) - (x < y);
}

/* cvt.w.s: truncates; from 2^31 up it saturates by sign (x86 gives 0x80000000 for both) */
s32 gt4_ee_cvtws(u32 a)
{
    if ((a & 0x7F800000u) > 0x4E800000u)
        return (a >> 31) ? (s32)0x80000000u : 0x7FFFFFFF;
    const s32 e = (s32)EXP(a) - 150;
    if (e < -23)
        return 0;
    const u32 m = MANT(a);
    const s32 v = e >= 0 ? (s32)(m << e) : (s32)(m >> -e);
    return (a >> 31) ? -v : v;
}
