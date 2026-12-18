/* Native versions of PS2 SDK routines the decomp has no C for (config/asm_functions.txt or not
 * yet matched): written from their disassembly (tools/ee_dis.py). Built into the game library by
 * tools/port_link.py; their PS2 addresses resolve here instead of to stubs. */
#if GT4_X64
long long gt4_host_ticks(void); /* src/hal/game_host.cpp */
long long gt4_host_tick_rate(void);
#else
#include <windows.h>
#endif

/* 0x005B72A8 DIntr / 0x005B72F8 EIntr: interrupts reach the game only at kernel calls
 * (src/hal/kernel.cpp), so nothing is masked. DIntr reports "they were on", as a thread sees;
 * callers branch on it (StartThread refuses otherwise). Inline `ei`s elsewhere are no-ops, so
 * tracking a disabled state would stick. */
int sdk_DIntr(void) __asm__("_func_005B72A8");
int sdk_DIntr(void) { return 1; }
void sdk_EIntr(void) __asm__("_func_005B72F8");
void sdk_EIntr(void) {}

/* 0x005AE770: "in an exception handler" (Status.IE clear). Game threads always run with IE set. */
int sdk_InException(void) __asm__("_func_005AE770");
int sdk_InException(void) { return 0; }

/* 0x005B8400: the system time in bus cycles (147.456 MHz), from timer 2 and its overflow count. */
unsigned long long sdk_GetSystemTime(void) __asm__("_func_005B8400");
unsigned long long sdk_GetSystemTime(void)
{
#if GT4_X64
    static long long rate;
    if (!rate)
        rate = gt4_host_tick_rate();
    return (unsigned long long)((double)gt4_host_ticks() * (147456000.0 / (double)rate));
#else
    static LARGE_INTEGER freq;
    LARGE_INTEGER now;
    if (!freq.QuadPart)
        QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    return (unsigned long long)((double)now.QuadPart * (147456000.0 / (double)freq.QuadPart));
#endif
}

/* 0x0057F188 memcmp (hand-written, unrolled by four). */
int sdk_memcmp(const unsigned char *a, const unsigned char *b, int n) __asm__("_func_0057F188");
int sdk_memcmp(const unsigned char *a, const unsigned char *b, int n)
{
    for (; n > 0; n--, a++, b++)
        if (*a != *b)
            return *a - *b;
    return 0;
}

/* 0x0058D140: BCD byte to binary (the RTC's clock fields). */
int sdk_bcd2bin(int v) __asm__("_func_0058D140");
int sdk_bcd2bin(int v)
{
    v &= 0xFF;
    return (v - (v >> 4) * 6) & 0xFF;
}

/* 0x005B8450: the system time like 0x005B8400, read with interrupts disabled */
unsigned long long sdk_GetSystemTime2(void) __asm__("_func_005B8450");
unsigned long long sdk_GetSystemTime2(void) { return sdk_GetSystemTime(); }

/* 0x005AF1C0: the TTY over DECI2 (printf's sink). Native: the text goes to gt4.log a line at a
 * time; returns the bytes taken. */
void gt4_tty(const char *s, int len);
int sdk_tty_write(const char *s, int len) __asm__("_func_005AF1C0");
int sdk_tty_write(const char *s, int len)
{
    if (len > 0)
        gt4_tty(s, len);
    return len;
}

/* 0x00580CD8 sceCdInit(mode): the native CD/DVD server (src/hal/iop_cdvd.cpp) is always ready */
int sdk_cd_init(int mode) __asm__("_func_00580CD8");
int sdk_cd_init(int mode) { (void)mode; return 1; }

/* 0x00548640 (buf, lsn, bytes): read disc sectors for the game's ISO 9660 reader; 1 on success */
int gt4_cd_read_sectors(void *buf, unsigned lsn, unsigned bytes);
int sdk_cd_sectors(void *buf, unsigned lsn, unsigned bytes) __asm__("_func_00548640");
int sdk_cd_sectors(void *buf, unsigned lsn, unsigned bytes) { return gt4_cd_read_sectors(buf, lsn, bytes); }

/* 0x5AE630: data cache invalidate over a range: nothing to do natively. */
void sdk_5AE630(unsigned a, unsigned b) __asm__("_func_005AE630");
void sdk_5AE630(unsigned a, unsigned b) { (void)a; (void)b; }
/* 0x5AE598: SyncDCache over a range (write back): nothing to do natively. */
void sdk_5AE598(unsigned a, unsigned b) __asm__("_func_005AE598");
void sdk_5AE598(unsigned a, unsigned b) { (void)a; (void)b; }
