/* The graphics library's DMA engine (asm-only in the decomp), from m2c drafts (tools/m2c.py)
 * and the asm. State block at scratchpad 0x70002050 (st): +0x00 frame count (64-bit), +0x10
 * VBLANK callback, +0x14 field, +0x15..+0x18 readback/GIF counters, +0x40 VBLANK waiter list,
 * +0x44 readback descriptor; per DMA channel ch (0 VIF0, 1 VIF1, 2 GIF) at st + 0x10 + ch*0xC:
 * +0xC "stopped at a tag", +0xD busy, +0x10 waiter list (nodes { next, thread id }).
 * D_00629DC8[ch] points at the channel's CHCR. */
#define ST ((unsigned char *)0x70002050)
#define CH_CHCR(ch) (((volatile unsigned **)0x00629DC8)[ch])

#if GT4_X64
int gt4_host_sprintf(char *out, const char *fmt, ...); /* src/hal/game_host.cpp */
unsigned strlen(const char *s);
#define wsprintfA gt4_host_sprintf
#define lstrlenA strlen
#else
#include <windows.h>
#endif
#include <string.h>
void gt4_tty(const char *s, int n);
int gt4_syscall(int number, int a0, int a1, int a2, int a3);
void func_005A48D8(int dst, int v, int n); /* memset */
int func_004A5DA0(float x);
int func_005ADB90(void);  /* GetThreadId */
void func_005ADBC0(void); /* SleepThread */
void gt4_dma_nudge(void); /* src/hal/dmac.cpp: the DMA thread looks for started transfers now */
int func_005ADBF0(int tid);
signed char func_004AA858(unsigned char *st, int pages);
void func_004AAAF0(unsigned char *st);
unsigned *func_004A1FA8(void *c, unsigned mode);

/* 0x005AEB68 iWakeupThread (the SDK wrapper defers a thread's wake-up of itself; the kernel's
 * wakeup count does the same) */
int game_5AEB68(int tid) __asm__("_func_005AEB68");
int game_5AEB68(int tid) { return gt4_syscall(0x34, tid, 0, 0, 0); }

/* Wake every waiter on a list of nodes { next, thread id } (on the waiters' stacks). On the EE
 * the handler is atomic; here waking a thread can let it run at once, unlink its node and reuse
 * that stack slot, so the whole list is read first and the threads are woken after. */
static void WakeListAt(unsigned **head)
{
    int ids[64], n = 0;
    /* nodes live on host thread stacks, which can sit anywhere in the 32-bit address space */
    for (unsigned *node = *head; node && n < 64; node = (unsigned *)node[0])
        ids[n++] = (int)node[1];
    for (int i = 0; i < n; i++)
        game_5AEB68(ids[i]);
}
#define WakeList(head_value_expr) WakeListAt((unsigned **)&(head_value_expr))

/* 0x004A0080: view/light defaults (f21 is the 0.0f just stored at +0x4A8) */
void game_4A0080(unsigned char *c) __asm__("_func_004A0080");
void game_4A0080(unsigned char *c)
{
    static const int ones[] = { 0x3FC, 0x400, 0x404, 0x408, 0x40C, 0x420, 0x424, 0x428, 0x42C, 0x448, 0x4A4, 0x4AC };
    func_005A48D8((int)(c + 0x3E0), 0, 0x680);
    *(int *)(c + 0x4A8) = 0;
    const float z = 0.0f;
    *(float *)(c + 0x478) = -1.0f;
    *(float *)(c + 0x49C) = 180.0f;
    for (unsigned i = 0; i < sizeof ones / sizeof *ones; i++)
        *(float *)(c + ones[i]) = 1.0f;
    const int r = func_004A5DA0(z);
    *(float *)(c + 0xAB8) = z;
    *(float *)(c + 0xABC) = 1.0f;
    *(float *)(c + 0xAEC) = 1.0f;
    *(float *)(c + 0xAB0) = z;
    *(float *)(c + 0xAB4) = z;
    c[2] = 2;
    *(int *)(c + 0x3EC) = r;
    *(float *)(c + 0xAE8) = 0.2f;
    *(short *)(c + 0x48) = 7;
    *(float *)(c + 0xAE0) = 0.2f;
    *(float *)(c + 0xAE4) = 0.2f;
}

/* 0x004A0F68: wait for channel ch's transfer to finish: sleep on its waiter list, woken by the
 * DMA and VBLANK handlers; after 120 wake-ups give up, stop the channel and return -1. */
int game_4A0F68(int ch) __asm__("_func_004A0F68");
int game_4A0F68(int ch)
{
    volatile unsigned char *busy = ST + 0x10 + ch * 0xC + 0xD;
    unsigned **list = (unsigned **)(ST + 0x10 + ch * 0xC + 0x10);
    if (!*busy)
        return 0;
    int result = 0;
    unsigned node[2];
    node[1] = (unsigned)func_005ADB90();
    node[0] = (unsigned)*list;
    *list = node;
    gt4_dma_nudge();
    for (int tries = 0x77; *busy; tries--)
    {
        if (tries < 0)
        {
            {
                char m[200];
                volatile unsigned *r = (volatile unsigned *)(0x10008000 + ch * 0x1000);
                wsprintfA(m, "[dmac] timeout ch %d table %08X %08X %08X chcr %08X madr %08X qwc %08X tadr %08X rb %d desc %08X\n", ch,
                          (unsigned)CH_CHCR(0), (unsigned)CH_CHCR(1), (unsigned)CH_CHCR(2), r[0], r[4], r[8], r[12], ST[0x15], *(unsigned *)(ST + 0x44));
                gt4_tty(m, lstrlenA(m));
            }
            volatile unsigned *chcr = CH_CHCR(ch);
            *busy = 0;
            *list = 0;
            while (*chcr & 0x100)
                *chcr &= ~0x100u;
            result = -1;
            break;
        }
        func_005ADBC0();
    }
    for (unsigned **p = list; *p; p = (unsigned **)&(*p)[0]) /* unlink (a timeout cleared the list) */
        if (*p == node)
        {
            *p = (unsigned *)node[0];
            break;
        }
    func_005ADBF0((int)node[1]);
    return result;
}

/* 0x004AB930: start a GS -> EE readback over VIF1 from the descriptor at VIF1 TADR
 * { qwc, madr, last, ... } (BUSDIR, VIF1 STAT.FDR, CHCR direction to memory) */
static void Readback(unsigned char *st)
{
    volatile unsigned *vif1 = (volatile unsigned *)0x10009000;
    const unsigned chcr = vif1[0];
    unsigned tadr = vif1[0x30 / 4];
    unsigned *d = (unsigned *)((tadr & 0x0FFFFFFF) | 0x20000000);
    tadr += 0x10;
    *(unsigned **)(st + 0x44) = d;
    *(volatile unsigned *)0x10003C00 = 0x800000;
    *(volatile unsigned long long *)0x12001040 = 1;
    vif1[0x10 / 4] = d[1];
    vif1[0x20 / 4] = d[0];
    vif1[0x30 / 4] = tadr;
    vif1[0] = (chcr & ~0x10Fu) | 0x100; /* normal mode, to memory */
    if (d[2] != 1)
        st[0x15] = 0;
}

/* 0x004AB9C0: readback done: the descriptor's callback, BUSDIR back, VIF1 to VIF again (chain
 * mode), GIF restarted */
static void ReadbackDone(unsigned char *st)
{
    unsigned *d = *(unsigned **)(st + 0x44);
    volatile unsigned *vif1 = (volatile unsigned *)0x10009000, *gif = (volatile unsigned *)0x1000A000;
    if (d[2])
        ((void (*)(unsigned, unsigned))d[2])(d[1], d[3]);
    *(volatile unsigned long long *)0x12001040 = 0;
    *(volatile unsigned *)0x10003C00 = 0;
    vif1[0x20 / 4] = 0;
    vif1[0] = (vif1[0] & 0xFEF0) | 0x10000105;
    gif[0x20 / 4] = 0;
    gif[0] |= 0x100;
}

/* 0x004AB6D8: DMAC channel handler (VIF0/VIF1/GIF). On the GIF, a chain that stopped at an IRQ
 * tag counts its sync bits (16-18) and restarts; VIF1 steps the readback; a finished transfer
 * clears the busy flag and wakes the channel's waiters. */
int game_4AB6D8(int ch) __asm__("_func_004AB6D8");
int game_4AB6D8(int ch)
{
    unsigned char *st = ST;
    const unsigned t = *CH_CHCR(ch);
    unsigned char *rec = st + 0x10 + ch * 0xC;
    int wake = 0;
    if (((t >> 2) & 3) == 1) /* chain mode */
    {
        const unsigned id = (t >> 28) & 7;
        if (id == 7 || (id == 6 && ((t >> 4) & 3)))
            wake = 1;
        else if ((int)t >= 0)
        {
            rec[0xC] = 1;
            wake = 1;
        }
        else if (ch == 1)
        {
            st[0x15]++;
            if ((signed char)st[0x15] == 2)
                Readback(st);
        }
        else if (ch == 2)
        {
            unsigned char v = 1;
            int check = 0;
            if (t & 0x40000)
            {
                v = ++st[0x18];
                check = 1;
            }
            else
            {
                int restart = 1;
                if (t & 0x10000)
                {
                    st[0x17]--;
                    restart = (signed char)st[0x17] >= 0;
                }
                if (restart)
                {
                    volatile unsigned *gif = (volatile unsigned *)0x1000A000;
                    gif[0x20 / 4] = 0;
                    gif[0] |= 0x100;
                }
                if (t & 0x20000)
                {
                    v = ++st[0x16];
                    check = 1;
                }
            }
            if (check && v == 0)
                *(volatile unsigned *)0x10003C10 = 8;
        }
    }
    else if ((signed char)st[0x15] == 2)
        Readback(st);
    else if (*(int *)(st + 0x44) != 0 && st[0x15] == 0)
        ReadbackDone(st);
    else
        wake = 1;
    if (wake)
    {
        if ((unsigned)*(unsigned **)(rec + 0x10) - 1u < 0xFFFu)
        {
            char m[128];
            wsprintfA(m, "[dmac] ch %d chcr %08X list %08X\n", ch, t, *(unsigned *)(rec + 0x10));
            gt4_tty(m, lstrlenA(m));
        }
        rec[0xD] = 0;
        WakeList(*(unsigned **)(rec + 0x10));
    }
    return 1;
}

/* 0x004AAA20: allocate 2 KB pages in the scratchpad packet buffer for `bytes`; when full, retire
 * the oldest blocks until it fits, and flag the last retired block's packet. */
int game_4AAA20(unsigned char *s, int bytes) __asm__("_func_004AAA20");
int game_4AAA20(unsigned char *s, int bytes) /* int: callers read the whole register */
{
    const int pages = (bytes + 0x7FF) >> 11;
    signed char r = func_004AA858(s, pages);
    if (r >= 0)
        return r;
    unsigned *last = 0;
    signed char i = (signed char)s[0xEBC];
    while (i >= 0)
    {
        last = *(unsigned **)(s + i * 0x14 + 0x14 + 0xC30);
        func_004AAAF0(s);
        i = func_004AA858(s, pages);
        if (i >= 0)
            break;
        i = (signed char)s[0xEBC];
    }
    if (last)
    {
        *last = 0x91020000;
        func_004A1FA8(s, 0x10000);
    }
    return i;
}

/* 0x004AB430: VBLANK-start handler: frame count, field, the frame callback, then wakes the
 * VBLANK waiters and every channel's waiters. (The COP0 performance counter sums are left out.) */
int game_4AB430(int cause) __asm__("_func_004AB430");
int game_4AB430(int cause)
{
    unsigned char *st = ST;
    void (*cb)(int) = *(void (**)(int))(st + 0x10);
    st[0x14] = (unsigned char)((*(volatile unsigned long long *)0x12001000 >> 13) & 1);
    *(long long *)st += 1;
    if (cb)
        cb((int)*(long long *)st);
    WakeList(*(unsigned **)(st + 0x40));
    for (int ch = 0; ch < 3; ch++)
        WakeList(*(unsigned **)(st + 0x20 + ch * 0xC));
    return 1;
}

/* ---- gcc 2.9 RTTI (tinfo.cc, old ABI) ----
 * 0x005BFC20 __user_type_info::dyncast(boff, target, objptr, subtype, subptr): asm-only in the
 * decomp; the libsupc++ source, with the gcc 2.9 virtual calls (vptr at +4, entries
 * { short delta, short index, fn }): do_dyncast at +0x18, find_public_subobj at +0x20.
 * sub_kind: unknown 0, not_contained 1, contained_public 6 (the "public" test is >= 6). */
struct Vent { short delta, index; void *fn; };
#define VSLOT(obj, off) ((const struct Vent *)(*(const char **)((const char *)(obj) + 4) + (off)))
typedef void (*DoDyncast)(void *self, int boff, int access, void *target, void *objptr, void *subtype, void *subptr, int *result);
typedef int (*FindPublic)(void *self, int boff, void *subtype, void *objptr, void *subptr);
void *game_5BFC20(void *self, int boff, void *target, void *objptr, void *subtype, void *subptr) __asm__("_func_005BFC20");
void *game_5BFC20(void *self, int boff, void *target, void *objptr, void *subtype, void *subptr)
{
    int r[4] = { 0, 0, 0, 0 }; /* target_obj, whole2target, whole2sub, target2sub */
    const struct Vent *e = VSLOT(self, 0x18);
    ((DoDyncast)e->fn)((char *)self + e->delta, boff, 6, target, objptr, subtype, subptr, r);
    void *obj = (void *)r[0];
    if (!obj)
        return 0;
    if (r[3] >= 6)
        return obj;
    if ((r[2] & r[1]) >= 6)
        return obj;
    if (((r[2] & 5) ^ 4) == 0) /* contained_nonvirtual_p(whole2sub) */
        return 0;
    if (r[3] == 0)
    {
        if (boff >= 0)
            r[3] = ((char *)subptr - (char *)obj) == boff ? 6 : 1;
        else if (boff == -2)
            r[3] = 1;
        else
        {
            const struct Vent *f = VSLOT(target, 0x20);
            r[3] = ((FindPublic)f->fn)((char *)target + f->delta, boff, subtype, obj, subptr);
        }
    }
    return r[3] >= 6 ? obj : 0;
}

/* std::type_info::operator== (gcc 2.9 old ABI, tinfo.cc): same object, or the same name
 * (type_info is { const char *_name; vptr }). No decomp source defines it. */
int gt4_strcmp_tinfo(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return (unsigned char)*a - (unsigned char)*b;
}
int game_type_info_eq(const char *const *self, const char *const *other) __asm__("__ZNKSt9type_infoeqERKS_");
int game_type_info_eq(const char *const *self, const char *const *other)
{
    return self == other || gt4_strcmp_tinfo(self[0], other[0]) == 0;
}

/* 0x004AA0D0: RGBA8 from floats: r, g, b * scale and a * 128, rounded and clamped to 0..255 */
static unsigned Chan(float v)
{
    v = v > 0.0f ? v : 0.0f;
    v += 0.5f;
    v = v < 255.0f ? v : 255.0f;
    return (unsigned)(int)v;
}
unsigned game_4AA0D0(float r, float g, float b, float a, float scale) __asm__("_func_004AA0D0");
unsigned game_4AA0D0(float r, float g, float b, float a, float scale)
{
    return Chan(r * scale) | Chan(g * scale) << 8 | Chan(b * scale) << 16 | Chan(a * 128.0f) << 24;
}
unsigned gt4_func_004AA0D0_after_2_ptrs(void *a0, void *a1, float r, float g, float b, float a, float scale)
{
    return game_4AA0D0(r, g, b, a, scale);
}

/* 0x004AB318: A+D GIF pairs { value, register } for each set bit of mask; values and register
 * numbers advance for every bit. Returns the end of the written packet. */
unsigned long long *game_4AB318(unsigned long long *dst, unsigned long long mask, const unsigned char *regs, const unsigned long long *vals)
    __asm__("_func_004AB318");
unsigned long long *game_4AB318(unsigned long long *dst, unsigned long long mask, const unsigned char *regs, const unsigned long long *vals)
{
    do
    {
        if (mask & 1)
        {
            dst[0] = *vals;
            dst[1] = *regs;
            dst += 2;
        }
        vals++;
        regs++;
        mask >>= 1;
    } while (mask);
    return dst;
}

/* 0x00548E20: find the primary volume descriptor from LSN base+16 (the game's own ISO 9660
 * reader): copies the volume size and the 34-byte root directory record, notes the
 * descriptor's LSN, and starts the path table read. 0 when there is none. */
int func_00548A80(int lsn, int a1);
int func_00594470(const unsigned char *a, const unsigned char *b, int n);
int func_00548D20(int sector);
void func_005485D8(int lsn, int a1);
int game_548E20(unsigned *size, unsigned char *root, int base) __asm__("_func_00548E20");
int game_548E20(unsigned *size, unsigned char *root, int base)
{
    for (int lsn = base + 0x10;; lsn++)
    {
        unsigned char *s = (unsigned char *)func_00548A80(lsn, 0);
        if (!s)
            return 0;
        if (func_00594470(s + 1, (const unsigned char *)0x006C83D8, 5) != 0)
            return 0;
        const int type = s[0];
        if (type == 0 || type == 2 || type == 3)
            continue;
        if (type != 1)
            return 0;
        memcpy(size, s + 0x50, 4);
        memcpy(root, s + 0x9C, 0x20);
        root[0x20] = s[0xBC];
        root[0x21] = s[0xBD];
        *(int *)0x0086CD40 = lsn;
        const int r = func_00548D20((int)s);
        *(int *)0x0086CD44 = r;
        if (base == 0)
            func_005485D8(*(int *)0x0086CD40, r);
        return 1;
    }
}

/* 0x5A5930 longjmp: pairs with the compiler's setjmp, which tools/port_import.py substitutes
 * for the game's 0x5A58D8 (the callers only test for a non-zero return). */
void game_5A5930(void *buf, int val) __asm__("_func_005A5930");
void game_5A5930(void *buf, int val)
{
    (void)val;
    __builtin_longjmp((void **)buf, 1);
}

/* 0x4B01F8: the inflate stream's input-exhausted virtual: abandons the decode (setjmp in
 * 0x4B0120). */
void game_4B01F8(char *self) __asm__("_func_004B01F8");
void game_4B01F8(char *self)
{
    { static int n; if (n++ < 4) { char m[160]; unsigned *w = (unsigned *)self; int k = wsprintfA(m, "[inflate] exhausted self %08X in %08X end %08X out %08X/%08X%c", (unsigned)self, w[3], w[4], w[8], w[9], 10); gt4_tty(m, k); } }
    game_5A5930(self + 0x50, 1);
}
