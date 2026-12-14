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

/* add with the masking done; both exponents nonzero */
static u32 ee_doadd(u32 a, u32 b)
{
    s32 ea = (s32)EXP(a), eb = (s32)EXP(b);
    if (ea < eb)
    {
        u32 t = a; a = b; b = t;
        s32 te = ea; ea = eb; eb = te;
    }
    const s32 r = ea - eb;
    if (r >= 25)
        return a;
    s32 ma = (s32)MANT(a), mb = (s32)MANT(b);
    if (a >> 31) ma = -ma;
    if (b >> 31) mb = -mb;
    const s32 man = (s32)((u32)ma << 6) + ((s32)((u32)mb << 6) >> r);
    if (man == 0)
        return 0;
    const u32 sign = (u32)man & 0x80000000u;
    u32 am = man < 0 ? (u32)-man : (u32)man;
    s32 e = ea - 6;
    const int lz = __builtin_clz(am); /* the sign bit counts: 1.. for a positive value */
    const int amount = lz <= 8 ? 0 : lz <= 16 ? 8 : lz <= 24 ? 16 : 24;
    e -= amount;
    am <<= amount;
    const int msb = 31 - __builtin_clz(am >> 23);
    e += msb;
    am >>= msb;
    if (e > 255)
        return sign | 0x7FFFFFFFu;
    if (e < 1)
        return sign;
    return sign | ((u32)e << 23) | (am & 0x7FFFFFu);
}

u32 gt4_ee_add(u32 a, u32 b)
{
    const u32 ea = EXP(a), eb = EXP(b);
    if (!ea || !eb)
    {
        if (ea) return a;
        if (eb) return b;
        return (a & b) & 0x80000000u; /* -0 only when both are negative */
    }
    const s32 d = (s32)ea - (s32)eb;
    if (d >= 1 && d <= 24)
        b &= 0xFFFFFFFFu << (d - 1);
    else if (d <= -1 && d >= -24)
        a &= 0xFFFFFFFFu << (-d - 1);
    return ee_doadd(a, b);
}

u32 gt4_ee_sub(u32 a, u32 b) { return gt4_ee_add(a, b ^ 0x80000000u); }

/* game_native.c: the Booth-tree mantissa product */
u64 gt4_ee_mul_mant(u32 a, u32 b);

u32 gt4_ee_mul(u32 x, u32 y)
{
    const u32 ex = EXP(x), ey = EXP(y);
    const u32 sign = (x ^ y) & 0x80000000u;
    if (!ex || !ey)
        return sign;
    s32 e = (s32)(ex + ey) - 127;
    const u32 a = MANT(x), b = MANT(y);
    u64 p = (u64)a * b;
    /* the tree's correction takes 2^15 off at most: it reaches the kept bits (23 up) only
       through a borrow, when bits 15..22 are all clear */
    if (!(p & 0x7F8000u) && (b & 0xFFFFu)) /* (b's low 16 bits clear: no digit in the tree, no correction) */
        p = gt4_ee_mul_mant(a, b);
    u32 m = (u32)(p >> 23);
    if (m > 0xFFFFFFu)
        m >>= 1, e++;
    if (e > 255)
        return sign | 0x7FFFFFFFu;
    if (e < 1)
        return sign;
    return sign | ((u32)e << 23) | (m & 0x7FFFFFu);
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

/* SRT digit from the carry-save remainder: +1 at >= 1/4, -1 below -1/2, else 0 */
static int ee_sel(u32 sum, u32 carry)
{
    const s32 t = (s32)(((sum & ~0xFFFFFFu) + carry) | (sum & 0xFFFFFFu));
    return t >= (1 << 23) ? 1 : t < -(1 << 24) ? -1 : 0;
}

u32 gt4_ee_div(u32 x, u32 y)
{
    IRQ_POLL();
    const s32 ea = (s32)EXP(x), eb = (s32)EXP(y);
    const u32 sign = (x ^ y) & 0x80000000u;
    if (!ea) return eb ? sign : sign | 0x7FFFFFFFu;
    if (!eb) return sign | 0x7FFFFFFFu;
    /* the digit as two masks (+1: pos, -1: neg): no branches, a fifth faster than the plain loop and
       checked against it (60 million pairs). A zero digit picks from the remainder as it stands. */
    const u32 bm = MANT(y) << 2;
    u32 cs = MANT(x) << 2, cc = 0, q = 0, pos = ~0u, neg = 0;
    for (int i = 0; i < 25; i++)
    {
        q = q + q - pos + neg;
        const u32 add = (bm ^ pos) & (pos | neg);
        cc -= pos;
        const u32 u = cs ^ cc, lo = u ^ add, hi = ((cs & cc) | (u & add)) << 1, z = ~(pos | neg);
        const u32 s = lo ^ ((lo ^ cs) & z), c = hi ^ ((hi ^ cc) & z);
        const s32 t = (s32)(((s & ~0xFFFFFFu) + c) | (s & 0xFFFFFFu));
        pos = (u32)-(s32)(t >= (1 << 23));
        neg = (u32)-(s32)(t < -(1 << 24));
        cs = lo << 1;
        cc = hi << 1;
    }
    s32 e = ea - eb + 126;
    if (q >= (1u << 24))
        e++, q >>= 1;
    if (e > 255) return sign | 0x7FFFFFFFu;
    if (e < 1) return sign;
    return sign | ((u32)e << 23) | (q & 0x7FFFFFu);
}

/* sqrt.s: the root of |x| (a negative input sets the invalid flag only), +0 for exponent 0 */
u32 gt4_ee_sqrt(u32 x)
{
    IRQ_POLL();
    if (!(x & 0x7F800000u))
        return 0;
    u32 cs = MANT(x) << 1, cc = 0, q = 0;
    if (!(x & 0x800000u))
        cs <<= 1;
    int qb = 1;
    for (int i = 0; i < 25; i++)
    {
        const u32 adjust = q + (u32)(qb * (1 << (24 - i)));
        q += (u32)(qb * (1 << (25 - i)));
        const u32 add = qb > 0 ? ~adjust : qb < 0 ? adjust : 0;
        if (qb > 0) cc++;
        const u32 u = cs ^ cc, lo = u ^ add, hi = ((cs & cc) | (u & add)) << 1;
        qb = qb ? ee_sel(lo, hi) : ee_sel(cs, cc);
        cs = lo << 1;
        cc = hi << 1;
    }
    const u32 e = (EXP(x) + 127) >> 1;
    return ((q >> 2) & 0x7FFFFFu) | (e << 23);
}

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
