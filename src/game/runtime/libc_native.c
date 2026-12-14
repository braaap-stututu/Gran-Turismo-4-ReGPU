/* Native replacements for SDK C library routines the decomp has no C for, built into the game
 * library by tools/port_link.py (NATIVE_OVERRIDES there keeps their stubs out). */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#if GT4_X64
int gt4_format_packed(char *out, unsigned size, const char *fmt, const char *args); /* src/hal/packed_args.cpp */
#endif

typedef int (*gt4_sink)(void *ctx, int *left, int c);

/* The SDK's formatter (0x005AF850, the core of its printf family):
 * int format(sink, ctx, max, fmt, ap) calls sink(ctx, &left, c) for every character and a final
 * c = 0 (the sprintf sinks store it as the terminator). The EE's `long` is 64 bits and the port
 * compiles it as long long, so `%ld` becomes `%lld` for the host's vsnprintf. */
int func_005AF850(gt4_sink sink, void *ctx, int max, const char *fmt, va_list ap) __asm__("_func_005AF850");
int func_005AF850(gt4_sink sink, void *ctx, int max, const char *fmt, va_list ap)
{
    char conv[1024], small[1024];
    unsigned o = 0;
    for (const char *p = fmt; *p && o < sizeof conv - 3; p++)
    {
        conv[o++] = *p;
        if (*p != '%')
            continue;
        p++;
        while (*p && strchr("-+ #0123456789.*", *p) && o < sizeof conv - 3)
            conv[o++] = *p++;
        if (*p == 'l' && p[1] != 'l' && strchr("diuxXo", p[1]))
        {
            conv[o++] = 'l';
            conv[o++] = 'l';
            continue; /* the loop copies the conversion letter next */
        }
        if (!*p)
            break;
        conv[o++] = *p;
    }
    conv[o] = 0;
#if GT4_X64
    const int n = gt4_format_packed(small, sizeof small, conv, (const char *)ap);
#else
    const int n = vsnprintf(small, sizeof small, conv, ap);
#endif
    int left = max;
    const int count = n < 0 ? 0 : n < (int)sizeof small ? n : (int)sizeof small - 1;
    for (int i = 0; i < count; i++)
        if (!sink(ctx, &left, (unsigned char)small[i]))
            break;
    sink(ctx, &left, 0);
    return count;
}

/* C++ sources that declare memcpy & co. without extern "C" reference the -D renamed names with
   C++ linkage; forward those to the game's own C routines. */
void *gt4c_memcpy(void *, const void *, unsigned) __asm__("_gt4libc_memcpy");
void *gt4c_memmove(void *, const void *, unsigned) __asm__("_gt4libc_memmove");
void *gt4c_memset(void *, int, unsigned) __asm__("_gt4libc_memset");
void *gt4cxx_memcpy(void *d, const void *s, unsigned n) __asm__("__Z14gt4libc_memcpyPvPKvj");
void *gt4cxx_memmove(void *d, const void *s, unsigned n) __asm__("__Z15gt4libc_memmovePvPKvj");
void *gt4cxx_memset(void *d, int c, unsigned n) __asm__("__Z14gt4libc_memsetPvij");
void *gt4cxx_memcpy(void *d, const void *s, unsigned n) { return gt4c_memcpy(d, s, n); }
void *gt4cxx_memmove(void *d, const void *s, unsigned n) { return gt4c_memmove(d, s, n); }
void *gt4cxx_memset(void *d, int c, unsigned n) { return gt4c_memset(d, c, n); }

/* libgcc fp-bit soft-float entry points (the EE has no double unit; gcc called these for every
 * double operation). The decomp calls them as plain C with real float/double types, so on x86
 * they are the hardware operations. fp-bit semantics: dpcmp gives -1/0/1 and 1 when either side
 * is a NaN; dptoli truncates toward zero, saturates out-of-range values and maps NaN to 0. */
double gt4_fptodp(float a) __asm__("_fptodp");
double gt4_fptodp(float a) { return a; }
float gt4_dptofp(double a) __asm__("_dptofp");
float gt4_dptofp(double a) { return (float)a; }
double gt4_litodp(int a) __asm__("_litodp");
double gt4_litodp(int a) { return a; }
double gt4_dpadd(double a, double b) __asm__("_dpadd");
double gt4_dpadd(double a, double b) { return a + b; }
double gt4_dpsub(double a, double b) __asm__("_dpsub");
double gt4_dpsub(double a, double b) { return a - b; }
double gt4_dpmul(double a, double b) __asm__("_dpmul");
double gt4_dpmul(double a, double b) { return a * b; }
double gt4_dpdiv(double a, double b) __asm__("_dpdiv");
double gt4_dpdiv(double a, double b) { return a / b; }
int gt4_dpcmp(double a, double b) __asm__("_dpcmp");
int gt4_dpcmp(double a, double b) { return a < b ? -1 : a > b ? 1 : a == b ? 0 : 1; }
int gt4_dptoli(double a) __asm__("_dptoli");
int gt4_dptoli(double a)
{
    if (a != a) return 0;
    if (a >= 2147483647.0) return 2147483647;
    if (a <= -2147483648.0) return (int)0x80000000u;
    return (int)a;
}
