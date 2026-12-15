/* Compiler runtime for the game objects (built for i686-w64-windows-gnu, which calls libgcc-style
 * helpers that the MSVC-ABI side of the executable has no library for). Compiled for
 * i686-pc-windows-msvc by tools/port_link.py without any C runtime, so nothing here may use 64-bit
 * `/` or `%` (that would call MSVC's _alldiv family, which is not linked): division is done by
 * hand below. */
typedef long long di;
typedef unsigned long long udi;

/* _fltused comes from the host CRT */

udi __udivmoddi4(udi a, udi b, udi *rem)
{
    if (b == 0)
        __builtin_trap(); /* the EE's div by zero leaves garbage; a trap is easier to find */
    udi q = 0, r = 0;
    if ((b >> 32) == 0 && (a >> 32) == 0)
    {
        unsigned qa = (unsigned)a / (unsigned)b; /* 32-bit: a native div */
        if (rem)
            *rem = (unsigned)a - qa * (unsigned)b;
        return qa;
    }
    for (int i = 63; i >= 0; i--)
    {
        r = (r << 1) | ((a >> i) & 1);
        if (r >= b)
        {
            r -= b;
            q |= 1ull << i;
        }
    }
    if (rem)
        *rem = r;
    return q;
}
/* libgcc's own went through umul_ppmm, MIPS assembly the port has no body for: the low half came out 0 */
udi __muldi3(udi a, udi b) { return a * b; }
udi __udivdi3(udi a, udi b) { return __udivmoddi4(a, b, 0); }
udi __umoddi3(udi a, udi b)
{
    udi r;
    __udivmoddi4(a, b, &r);
    return r;
}
di __divmoddi4(di a, di b, di *rem)
{
    const int na = a < 0, nb = b < 0;
    udi r, q = __udivmoddi4(na ? 0 - (udi)a : (udi)a, nb ? 0 - (udi)b : (udi)b, &r);
    if (rem)
        *rem = na ? -(di)r : (di)r; /* remainder takes the dividend's sign (C, and the EE) */
    return (na ^ nb) ? -(di)q : (di)q;
}
di __divdi3(di a, di b) { return __divmoddi4(a, b, 0); }
di __moddi3(di a, di b)
{
    di r;
    __divmoddi4(a, b, &r);
    return r;
}

/* float <-> 64-bit integer (no x87 path in the game objects: -mfpmath=sse) */
di __fixsfdi(float f) { return (di)f; }
di __fixdfdi(double d) { return (di)d; }
udi __fixunssfdi(float f) { return (udi)f; }
udi __fixunsdfdi(double d) { return (udi)d; }
float __floatdisf(di i) { return (float)i; }
double __floatdidf(di i) { return (double)i; }
float __floatundisf(udi i) { return (float)i; }
double __floatundidf(udi i) { return (double)i; }

/* libc pieces the game calls by name but whose PS2 code is not in the executable (the EE compiler
 * inlined them or they came from the SDK's libm). */
/* Their symbols are the game's (tools/port_link.py redirects `_sqrtf`/`_wcslen` references from
 * game objects here), never the C runtime's: the host's CRT keeps its own, and the game's wchar_t
 * is a 4-byte int (EE ABI) where the CRT's is 2 bytes. */
#include <emmintrin.h>
float gt4rt_sqrtf(float x) { return _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(x))); }
unsigned gt4rt_wcslen(const int *s)
{
    unsigned n = 0;
    while (s[n])
        n++;
    return n;
}

#if !GT4_X64 /* (x64 objects move the stack pointer themselves; game threads have their whole stack committed) */
/* MinGW's alloca: eax = size; probes the pages, moves esp down by it (rounded to 16) and returns
 * with eax pointing at the block. The return address travels with it. */
void gt4_alloca(void) __asm__("__alloca");
__declspec(naked) void gt4_alloca(void)
{
    __asm {
        pop edx             ; return address
        add eax, 15
        and eax, -16
    probe:
        cmp eax, 0x1000
        jb last
        sub esp, 0x1000
        or dword ptr [esp], 0
        sub eax, 0x1000
        jmp probe
    last:
        sub esp, eax
        or dword ptr [esp], 0
        mov eax, esp
        jmp edx
    }
}

/* MinGW's stack probe: touch each 4 KB page of a large frame, top down (size in eax; it must
 * preserve every register). Windows only grows the stack through its guard page in order. */
void gt4_chkstk_ms(void) __asm__("___chkstk_ms"); /* the exact symbol the GNU-target objects call */
__declspec(naked) void gt4_chkstk_ms(void)
{
    __asm {
        push ecx
        push eax
        cmp eax, 0x1000
        lea ecx, [esp + 12]
        jb done
    probe:
        sub ecx, 0x1000
        or dword ptr [ecx], 0
        sub eax, 0x1000
        cmp eax, 0x1000
        ja probe
    done:
        sub ecx, eax
        or dword ptr [ecx], 0
        pop eax
        pop ecx
        ret
    }
}

#endif /* !GT4_X64 */

/* newlib's lrand48: 48-bit LCG, top 31 bits */
static unsigned long long gt4_rand48_state = 0x1234ABCD330EULL;
long lrand48(void)
{
    gt4_rand48_state = (gt4_rand48_state * 0x5DEECE66DULL + 0xB) & 0xFFFFFFFFFFFFULL;
    return (long)(gt4_rand48_state >> 17);
}
