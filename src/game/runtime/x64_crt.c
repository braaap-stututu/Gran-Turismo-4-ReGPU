/* C runtime routines by the names the game side's objects call them. In the 32-bit build the host's C runtime
 * answers them; the 64-bit build's speaks another calling convention (docs/X64.md), so the game side has its
 * own. Names carry the 32-bit build's leading underscore and cannot meet the host's. */
#if GT4_X64
float gt4_host_sinf(float x); /* src/hal/game_host.cpp */
float gt4_host_cosf(float x);
float sinf(float x) { return gt4_host_sinf(x); }
float cosf(float x) { return gt4_host_cosf(x); }

float fabsf(float x) { return __builtin_fabsf(x); }
// (__builtin_sqrtf here compiles to a call of this very function)
float sqrtf(float x) { __asm__("sqrtss %0, %0" : "+x"(x)); return x; }

int gt4_format_packed(char *out, unsigned size, const char *fmt, const char *args); /* src/hal/packed_args.cpp */
/* what the Windows headers' snprintf and the like come down to */
int __stdio_common_vsprintf(unsigned long long options, char *out, unsigned size, const char *fmt, void *locale, const char *args)
{
    (void)options, (void)locale;
    return gt4_format_packed(out, size, fmt, args);
}
void *gt4_host_alloc(unsigned n); /* src/hal/game_host.cpp */
void gt4_host_free(void *p);
void *malloc(unsigned n) { return gt4_host_alloc(n); }
void free(void *p) { gt4_host_free(p); }
long strtol(const char *s, char **end, int base)
{
    const char *p = s;
    unsigned long v = 0;
    int neg = 0, any = 0;
    while (*p == ' ' || (*p >= 9 && *p <= 13))
        p++;
    if (*p == '-' || *p == '+')
        neg = *p++ == '-';
    if ((base == 0 || base == 16) && p[0] == '0' && (p[1] | 32) == 'x')
        p += 2, base = 16;
    else if (base == 0)
        base = *p == '0' ? 8 : 10;
    for (;; p++, any = 1) {
        const int c = *p, d = c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'z' ? (c | 32) - 'a' + 10 : 99;
        if (d >= base)
            break;
        v = v * base + d;
    }
    if (end)
        *end = (char *)(any ? p : s);
    return neg ? -(long)v : (long)v;
}

#include <emmintrin.h>
int atoi(const char *s) { return (int)strtol(s, 0, 10); }
const char *gt4_host_getenv(const char *name); /* src/hal/game_host.cpp */
char *getenv(const char *name) { return (char *)gt4_host_getenv(name); }
void *memcpy(void *d, const void *s, unsigned n)
{
    char *a = d;
    const char *b = s;
    if (n >= 256) {
        unsigned long c = n; /* rep movsb: fast on every processor the port runs on, for long copies */
        void *dd = d;
        const void *ss = s;
        __asm__ volatile("rep movsb" : "+D"(dd), "+S"(ss), "+c"(c) : : "memory");
        return d;
    }
    for (; n >= 16; n -= 16, a += 16, b += 16)
        _mm_storeu_si128((__m128i *)a, _mm_loadu_si128((const __m128i *)b));
    for (; n; n--)
        *a++ = *b++;
    return d;
}
void *memmove(void *d, const void *s, unsigned n)
{
    char *a = d;
    const char *b = s;
    if ((unsigned)a - (unsigned)b >= n)
        return memcpy(d, s, n);
    while (n >= 16) {
        n -= 16;
        _mm_storeu_si128((__m128i *)(a + n), _mm_loadu_si128((const __m128i *)(b + n)));
    }
    while (n--)
        a[n] = b[n];
    return d;
}
void *memset(void *d, int c, unsigned n)
{
    char *a = d;
    const __m128i v = _mm_set1_epi8((char)c);
    for (; n >= 16; n -= 16, a += 16)
        _mm_storeu_si128((__m128i *)a, v);
    for (; n; n--)
        *a++ = (char)c;
    return d;
}
int memcmp(const void *a, const void *b, unsigned n)
{
    const unsigned char *p = a, *q = b;
    for (; n; n--, p++, q++)
        if (*p != *q)
            return *p - *q;
    return 0;
}
void *memchr(const void *s, int c, unsigned n)
{
    const unsigned char *p = s;
    for (; n--; p++)
        if (*p == (unsigned char)c)
            return (void *)p;
    return 0;
}
unsigned strlen(const char *s)
{
    unsigned n = 0;
    while (s[n])
        n++;
    return n;
}
int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return (unsigned char)*a - (unsigned char)*b;
}
char *strcpy(char *d, const char *s)
{
    char *r = d;
    while ((*d++ = *s++)) {}
    return r;
}
char *strncpy(char *d, const char *s, unsigned n)
{
    char *r = d;
    while (n && (*d = *s))
        d++, s++, n--;
    while (n--)
        *d++ = 0;
    return r;
}
char *strcat(char *d, const char *s)
{
    strcpy(d + strlen(d), s);
    return d;
}
char *strchr(const char *s, int c)
{
    for (;; s++) {
        if (*s == (char)c)
            return (char *)s;
        if (!*s)
            return 0;
    }
}
#endif
