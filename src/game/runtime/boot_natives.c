/* Native versions of boot-path game/SDK functions with no decomp source, written from their
 * disassembly (tools/ee_dis.py). Unset arg registers are forwarded as the callee would see them. */
#include <string.h>

typedef unsigned char u8;
#define W(p, o) (*(int *)((char *)(p) + (o)))
#define H(p, o) (*(short *)((char *)(p) + (o)))
#define B(p, o) (*(u8 *)((char *)(p) + (o)))
#define D(p, o) (*(long long *)((char *)(p) + (o)))

int func_005AE770(void);
void gt4_tty(const char *s, int n);
#include <stdio.h>
#include <string.h>
int func_005B72A8(void); /* DI, returns whether interrupts were on */
int func_005B72F8(void); /* EI */
int func_005ADBA0(int tid, void *status); /* ReferThreadStatus */
int func_005ADAC0(int tid, int arg);      /* StartThread */
void gt4_dmac_wait_refs(unsigned lo, unsigned hi); /* src/hal/dmac.cpp */
int func_005B1028(int a0);
int func_005B0BB0(int cmd, int handler, int data);
int func_005B17D0(int client, int rpcno, int mode);
int func_005B20E0(void);
int func_005ADCE0(int sema);
int func_005ADCC0(int sema);
int func_005B2258(int a0, int a1, int a2, int a3, int t0, int t1, int t2, int t3, int s0, int s1);
void func_005B23B8(void);
void func_005B28A8(void);
int func_005659D8(int, int, int, int);
int func_0055F4B0(int, int, int, int);
int func_0055D408(int);
int func_005A48D8(int, int, int);
int func_0055AD88(int);
int func_0055B320(int);
int func_005563F0(int, int, int, int);
int func_00610AC8(int, int);
int func_00574D78(int);
int func_00551C98(int);
int func_00578048(int, int, int, int);
int func_005782E8(int, int);
int func_004AF6D0(int, int, int, int);
void func_004AFA88(void);
int func_0060A738(int, int);
int func_0060A480(int);
int func_00462500(int, int, int, int);
int func_00345AE8(int);
int func_0039A480(int, int, int, int);
int func_00577478(int);

/* 0x005AEDE0: StartThread wrapper; clears the dormant thread's initial context frame first */
int boot_5AEDE0(int tid, int arg) __asm__("_func_005AEDE0");
int boot_5AEDE0(int tid, int arg)
{
    int st[16];
    if (func_005AE770() != 0)
        return -1;
    /* The stack may be memory the VIF1 chain in flight still REFs (GT Auto's loader thread got a
       stack where the map's model packets were): the console's DMA is long done by now, the walker
       here may not be (src/hal/dmac.cpp). Wait before clearing it, and before DI, so the VIF1
       interrupt the walker may be stalled on can still be served. */
    if (func_005ADBA0(tid, st) >= 0 && st[0] == 0x10)
        gt4_dmac_wait_refs((unsigned)st[2], (unsigned)(st[2] + st[3]));
    if (func_005B72A8() == 0)
        return -1;
    int r = func_005ADBA0(tid, st);
    if (r < 0)
    {
        func_005B72F8();
        return r;
    }
    if (st[0] != 0x10)
    {
        func_005B72F8();
        return -1;
    }
    char *f = (char *)(st[2] + st[3] - 0x2A0);
    memset(f, 0, 0x1C0);
    memset(f + 0x200, 0, 0x80);
    D(f, 0x40) = (long long)arg;
    for (int o = 0x1C0; o <= 0x1F0; o += 0x10)
    {
        D(f, o) = (long long)W(f, o);
        D(f, o + 8) = 0;
    }
    func_005B72F8();
    return func_005ADAC0(tid, arg);
}

/* 0x005B28F0: SIF RPC client init: cmd handlers, bind IOP server 0x80000001, set up buffers */
int boot_5B28F0(void) __asm__("_func_005B28F0");
int boot_5B28F0(void)
{
    func_005B1028(0);
    W(0x00889A40, 0) = 0;
    W(0x00889A40, 4) = 0;
    int ie = func_005B72A8();
    func_005B0BB0(0x80000011, (int)func_005B23B8, 0x00889A00);
    func_005B0BB0(0x80000013, (int)func_005B28A8, 0x00889A40);
    if (ie)
        func_005B72F8();
    for (;;)
    {
        if (func_005B17D0(0x008899C0, 0x80000001, 0) < 0)
            return -0x16;
        if (W(0x008899C0, 0x24) != 0)
            break;
        for (volatile int i = 0x100000; i != -1; i--)
            ;
    }
    func_005B20E0();
    func_005ADCE0(W(0x00658348, 0));
    for (int p = 0x008897C0; p < 0x008899C0; p += 0x10)
        W(p, 4) = 0;
    func_005ADCC0(W(0x00658348, 0));
    W(0x00888280, 0) = 0x00888F40;
    W(0x00888280, 4) = 0x00888F40 + 0x440;
    if (func_005B2258(0x008899C0, 0xFF, 0, 0x00888280, 8, 0x00888F00, 8, 0, 0, 0) < 0)
        return (int)0xFFFEFFFF;
    /* the EE reads these through the uncached mirror (|0x20000000) */
    W(0x008899E8, 0) = W(0x00888F00, 0);
    int v = W(0x00888F04, 0);
    W(0x0065833C, 0) = 1;
    W(0x00658340, 0) = (v == 2);
    return 0;
}

/* 0x00565D60: ctor: base 0x005659D8, vtable 0x00689C88, +0x18 = 4, registers global 0x008A1AFC */
void boot_565D60(int a0, int a1, int a2, int a3) __asm__("_func_00565D60");
void boot_565D60(int a0, int a1, int a2, int a3)
{
    func_005659D8(a0, a1, a2, a3);
    W(a0, 0x18) = 4;
    W(a0, 0x68) = 0x00689C88;
    W(0x008A1AFC, 0) = a0;
}

/* 0x00564B18: ctor(index): vtable 0x00689C38, table pointers 0x0064C728+168*i, 0x006551B8+108*i */
void boot_564B18(int a0, int a1, int a2, int a3) __asm__("_func_00564B18");
void boot_564B18(int a0, int a1, int a2, int a3)
{
    func_0055F4B0(a0, a1, a2, a3);
    W(a0, 4) = 0x0064C728 + a1 * 168;
    W(a0, 8) = 0x006551B8 + a1 * 108;
    W(a0, 0x10) = 0;
    W(a0, 0) = 0x00689C38;
    W(a0, 0xC) = 0;
}

/* 0x0055D778: init(a1): default field values, three 0x0055D408 sub-inits */
void boot_55D778(int a0, int a1) __asm__("_func_0055D778");
void boot_55D778(int a0, int a1)
{
    W(a0, 0x30) = a1;
    W(a0, 0x34) = (int)0x80000000;
    W(a0, 0x40) = -1;
    W(a0, 0x60) = 0x7F;
    H(a0, 0x66) = 0x3FFF;
    W(a0, 0x3C) = -1;
    W(a0, 0x44) = -1;
    W(a0, 0x4C) = 0x3FFF;
    W(a0, 0x50) = 0x7F;
    W(a0, 0x54) = 0x3FFF;
    W(a0, 0x58) = 0x7F;
    W(a0, 0x5C) = 0x7F;
    H(a0, 0x64) = 0x3FFF;
    H(a0, 0x1A) = 0;
    for (int o = 0x1D; o <= 0x2E; o++)
        B(a0, o) = 0;
    W(a0, 0x68) = 0x40;
    W(a0, 0x74) = 0x1000;
    W(a0, 0x88) = 0x40;
    W(a0, 0x6C) = 0x40;
    W(a0, 0x70) = 0x40;
    W(a0, 0x10) = 0;
    W(a0, 0x78) = 0;
    W(a0, 0x7C) = 0;
    W(a0, 0x80) = 0;
    W(a0, 0x84) = 0;
    H(a0, 0x96) = 0;
    H(a0, 0x98) = 0;
    func_0055D408(a0 + 0x9C);
    func_0055D408(a0 + 0xAC);
    func_0055D408(a0 + 0xBC);
    W(a0, 0xCC) = 0;
    W(a0, 0xD0) = 0;
    W(a0, 0xD4) = 0;
    W(a0, 0xDC) = 0;
    W(a0, 0xD8) = 0;
}

/* 0x0055E948: clear 0x3B8 bytes, then fill two 0x1D0-byte blocks with defaults */
void boot_55E948(int a0) __asm__("_func_0055E948");
void boot_55E948(int a0)
{
    func_005A48D8(a0, 0, 0x3B8);
    for (int i = 0; i < 2; i++)
    {
        int v = a0 + i * 0x1D0;
        for (int j = 0; j < 24; j++)
        {
            W(v, 0x10 + j * 16) = 0x5000;
            H(v, 0x14 + j * 16) = 0xF;
            H(v, 0x16 + j * 16) = 0x2000;
        }
        W(v, 0x1A0) = 0x00FFFFFF;
        W(v, 0x1A8) = 0x00FFFFFF;
        H(v, 0x188) = 0x3FFF;
        H(v, 0x18A) = 0x3FFF;
        H(v, 0x18C) = 0x7FFF;
        H(v, 0x18E) = 0x7FFF;
        B(v, 0x1C1) = 1;
        B(v, 0x1C3) = 4;
        if (i == 0)
        {
            W(v, 0x1CC) = 0x001DFFFF;
            W(v, 0x1B0) = 0xFC0;
        }
        else
        {
            H(v, 0x192) = 0x7FFF;
            W(v, 0x1CC) = 0x001FFFFF;
            W(v, 0x1B0) = 0xFCC;
        }
        H(v, 0x190) = 0x7FFF;
    }
}

/* 0x0055C0B8: init 12 0x70-byte entries (0x0055AD88) and two 0x0055B320 members */
void boot_55C0B8(int a0) __asm__("_func_0055C0B8");
void boot_55C0B8(int a0)
{
    for (int i = 0; i < 12; i++)
        func_0055AD88(a0 + i * 0x70);
    func_0055B320(a0 + 0x540);
    func_0055B320(a0 + 0x7A0);
}

/* 0x00556578: ctor: base 0x005563F0, vtable 0x006899C0, registers global 0x008A1A54 */
void boot_556578(int a0, int a1, int a2, int a3) __asm__("_func_00556578");
void boot_556578(int a0, int a1, int a2, int a3)
{
    func_005563F0(a0, a1, a2, a3);
    W(a0, 0x60) = 0x006899C0;
    W(0x008A1A54, 0) = a0;
}

/* 0x00556838: ctor: base 0x005563F0, vtable 0x00689970, registers global 0x008A1A58 */
void boot_556838(int a0, int a1, int a2, int a3) __asm__("_func_00556838");
void boot_556838(int a0, int a1, int a2, int a3)
{
    func_005563F0(a0, a1, a2, a3);
    W(a0, 0x60) = 0x00689970;
    W(0x008A1A58, 0) = a0;
}

/* 0x00551DD8: ctor(a1): base 0x0055F4B0, vtable 0x006898A8, members, then 0x00551C98(+4) */
int boot_551DD8(int a0, int a1, int a2, int a3) __asm__("_func_00551DD8");
int boot_551DD8(int a0, int a1, int a2, int a3)
{
    func_0055F4B0(a0, a1, a2, a3);
    W(a0, 0) = 0x006898A8;
    func_00610AC8(a0 + 4, a0);
    func_00574D78(a0 + 0x10);
    W(a0, 0x40) = a1;
    W(a0, 0x94) = 0;
    W(a0, 0x80) = 0;
    return func_00551C98(a0 + 4);
}

/* 0x00578048-based ctors: buffer size +0x30, vtable +0x38, buffer pointer +0x2C */
#define BASE578_CTOR(addr, name, size, vt, bufoff)                    \
    void name(int a0, int a1, int a2, int a3) __asm__("_func_" addr); \
    void name(int a0, int a1, int a2, int a3)                         \
    {                                                                 \
        func_00578048(a0, a1, a2, a3);                                \
        W(a0, 0x30) = size;                                           \
        W(a0, 0x38) = vt;                                             \
        W(a0, 0x2C) = a0 + bufoff;                                    \
    }
/* 0x00551170: ctor, vtable 0x00689870, 0x40-byte inline buffer */
BASE578_CTOR("00551170", boot_551170, 0x40, 0x00689870, 0x40)
/* 0x00550AE0: ctor, vtable 0x00689850, 0x80-byte inline buffer */
BASE578_CTOR("00550AE0", boot_550AE0, 0x80, 0x00689850, 0x40)
/* 0x0054F218: ctor, vtable 0x00689830, 0x80-byte inline buffer */
BASE578_CTOR("0054F218", boot_54F218, 0x80, 0x00689830, 0x40)
/* 0x00548458: ctor, vtable 0x006897D8, 0x40-byte inline buffer */
BASE578_CTOR("00548458", boot_548458, 0x40, 0x006897D8, 0x40)
/* 0x00547CE0: ctor, vtable 0x006897B8, 0x80-byte inline buffer */
BASE578_CTOR("00547CE0", boot_547CE0, 0x80, 0x006897B8, 0x40)

/* 0x00548368: ctor, vtable 0x006897F8, 0x40 buffer at +0x80, +0x40 = 0x005782E8(0, 0xFF) */
void boot_548368(int a0, int a1, int a2, int a3) __asm__("_func_00548368");
void boot_548368(int a0, int a1, int a2, int a3)
{
    func_00578048(a0, a1, a2, a3);
    W(a0, 0x38) = 0x006897F8;
    W(a0, 0x30) = 0x40;
    W(a0, 0x2C) = a0 + 0x80;
    W(a0, 0x3C) = 0;
    W(a0, 0x40) = func_005782E8(0, 0xFF);
}

/* 0x0055FC10: store {a1,a2,a3,t0}; a3[k].+2 = start index of k-th zero-terminated run of 8-byte entries in t0 */
void boot_55FC10(int a0, int a1, int a2, int a3, int t0) __asm__("_func_0055FC10");
void boot_55FC10(int a0, int a1, int a2, int a3, int t0)
{
    W(a0, 0) = a1;
    W(a0, 4) = a2;
    W(a0, 0xC) = t0;
    W(a0, 8) = a3;
    int idx = 0;
    for (int k = 0;; k++)
    {
        int start = idx;
        H(a3, k * 4 + 2) = (short)idx;
        while ((H(t0, idx * 8) | H(t0, idx * 8 + 2) | H(t0, idx * 8 + 4) | H(t0, idx * 8 + 6)) != 0)
            idx++;
        idx++;
        if (idx == start + 1)
            break;
    }
}

/* 0x0057FBEC: copy the 64-byte default blocks at 0x00655DF0 / 0x00655E30 to a0 / a1 */
int boot_57FBEC(int a0, int a1) __asm__("_func_0057FBEC");
int boot_57FBEC(int a0, int a1)
{
    memcpy((void *)a0, (void *)0x00655DF0, 64);
    memcpy((void *)a1, (void *)0x00655E30, 64);
    return 0;
}

/* 0x004AFBF8: ctor: base 0x004AF6D0, vtable 0x00688FA0, +0x18 = {0x004AFA88, 0} */
void boot_4AFBF8(int a0, int a1, int a2, int a3) __asm__("_func_004AFBF8");
void boot_4AFBF8(int a0, int a1, int a2, int a3)
{
    func_004AF6D0(a0, a1, a2, a3);
    W(a0, 0x20) = 0x00688FA0;
    D(a0, 0x28) = 0;
    W(a0, 0x34) = 0;
    W(a0, 0x30) = 0;
    W(a0, 0x38) = 0;
    W(a0, 0x18) = (int)func_004AFA88; /* immediate code address on the EE: use the native one */
    W(a0, 0x1C) = 0;
}

/* 0x004AD1C8: ctor: vtable 0x00688D48 at +0xA4, member inits */
void boot_4AD1C8(int a0) __asm__("_func_004AD1C8");
void boot_4AD1C8(int a0)
{
    W(a0, 0xA4) = 0x00688D48;
    func_0060A738(a0, a0);
    W(a0, 0xC) = 0;
    func_00574D78(a0 + 0x10);
    func_0060A480(a0 + 0x40);
    func_0060A480(a0 + 0x4C);
    func_0060A480(a0 + 0x58);
    func_00574D78(a0 + 0x64);
    W(a0, 0x94) = 0;
    W(a0, 0x9C) = 0;
    W(a0, 0x98) = 0;
    W(a0, 0xA0) = 0;
}

/* 0x004628C8: ctor: base 0x00462500, vtable 0x00688868 at +0x1C */
void boot_4628C8(int a0, int a1, int a2, int a3) __asm__("_func_004628C8");
void boot_4628C8(int a0, int a1, int a2, int a3)
{
    func_00462500(a0, a1, a2, a3);
    W(a0, 0x20) = 0;
    W(a0, 0x1C) = 0x00688868;
}

/* 0x00346758: ctor: vtable 0x00679958 at +0x6C, member 0x00345AE8 at +8 */
void boot_346758(int a0) __asm__("_func_00346758");
void boot_346758(int a0)
{
    W(a0, 0x6C) = 0x00679958;
    func_00345AE8(a0 + 8);
    W(a0, 0) = 0;
    W(a0, 0x68) = 0;
    W(a0, 4) = 0;
    W(a0, 0x60) = 0;
    W(a0, 0x64) = 0;
}

/* 0x0039A6F8: ctor: base 0x0039A480, vtable 0x0067E248 at +0x1C, +0x24 = 1.0f */
void boot_39A6F8(int a0, int a1, int a2, int a3) __asm__("_func_0039A6F8");
void boot_39A6F8(int a0, int a1, int a2, int a3)
{
    func_0039A480(a0, a1, a2, a3);
    W(a0, 0x20) = 0;
    *(float *)(a0 + 0x24) = 1.0f;
    W(a0, 0x1C) = 0x0067E248;
}

/* 0x00577340: ctor(a, b, *p, *q): m0 = D_00655878, m8 = *p, m10 = *q, m20 = func_00577478(b), m24 = 1 */
void boot_577340(int self, int a, int b, int p, int q) __asm__("_func_00577340");
void boot_577340(int self, int a, int b, int p, int q)
{
    D(self, 0) = D(0x00655878, 0);
    D(self, 8) = D(p, 0);
    D(self, 0x10) = D(q, 0);
    W(self, 0x18) = a;
    W(self, 0x1C) = b;
    W(self, 0x20) = func_00577478(b);
    W(self, 0x24) = 1;
}

/* ---- batch 2 ---- */
int func_0055A730(int, int, int, int);
int func_00574DA8(int, int);
void func_00325010(int, int, int, void (*)(void), void (*)(void), void (*)(void));
void func_00203148(int dst, float x, float y, float z, float w);
void func_00203118(int, int);
void func_0039A530(int self, int a1, float f12, float f13, float f14, float f15);
float func_0039A550(int self, float f12);
void func_002A0E68(void);
void func_002A0E90(void);
void func_002A0EB8(void);
void func_002E2128(void);
void func_002E2150(void);
void func_002E2178(void);
void func_002AE8A0(void);
void func_002AE8C8(void);
void func_002AE8F0(void);
int func_005F2690(void);
int func_00326750(int size, int align, int heap);
int func_00326798(int p, int size, int align, int heap);
int func_00576788(int);
int func_005767C0(int);
int func_005C2560(int rep);
int func_0057F260(int s);
int func_005C2630(int str, int pos, int n, int s, int len);
int func_005F1D68(int ret, int map, int key);
int func_005C2A50(int str, int other, int pos, int n);
int func_005F1DE8(int ret, int map, int hint, int value);
int func_005C11A8(void);

/* 0x0055A748: default field values */
void boot_55A748(int a0) __asm__("_func_0055A748");
void boot_55A748(int a0)
{
    W(a0, 0x20) = 0x1000;
    D(a0, 8) = D(0x006C8BD0, 0);
    W(a0, 0x10) = -1;
    H(a0, 0x16) = 0x3FFF;
    W(a0, 0x18) = 0x3FFF;
    W(a0, 0x1C) = 0x40;
    W(a0, 0) = 0;
    W(a0, 0x24) = 0;
    H(a0, 0x14) = 0x3FFF;
}

/* 0x0055A790: ctor: vtable 0x00689AE0 at +0x64, base 0x0055A730, clear +0x28..+0x60 (+0x5C = -1) */
void boot_55A790(int a0, int a1, int a2, int a3) __asm__("_func_0055A790");
void boot_55A790(int a0, int a1, int a2, int a3)
{
    W(a0, 0x64) = 0x00689AE0;
    func_0055A730(a0, a1, a2, a3);
    D(a0, 0x28) = 0;
    W(a0, 0x60) = 0;
    W(a0, 0x5C) = -1;
    for (int o = 0x30; o <= 0x58; o += 4)
        W(a0, o) = 0;
}

/* 0x00462500: ctor: zero +0x00..+0x18, vtable 0x00688888 at +0x1C */
void boot_462500(int a0) __asm__("_func_00462500");
void boot_462500(int a0)
{
    for (int o = 0; o <= 0x18; o += 4)
        W(a0, o) = 0;
    W(a0, 0x1C) = 0x00688888;
}

/* 0x0039A480: ctor: vtable 0x0067E260 at +0x1C, zero fields, set(0, pi/2, 0, 0, 0), +0x10 = 1.0f */
void boot_39A480(int a0) __asm__("_func_0039A480");
void boot_39A480(int a0)
{
    W(a0, 4) = 0;
    W(a0, 0x1C) = 0x0067E260;
    float z = *(float *)(a0 + 4);
    W(a0, 0) = 0;
    for (int o = 8; o <= 0x18; o += 4)
        *(float *)(a0 + o) = z;
    func_0039A530(a0, 0, 1.57079637f, z, z, z);
    func_0039A550(a0, 1.0f);
}

/* 0x00326578: ADHOC PoolAllocator::GetDefault: the default pool allocator singleton */
int boot_326578(void) __asm__("_func_00326578");
int boot_326578(void) { return 0x00841E48; }

/* gcc 2.9 std::string release: rep is data-0x10 {len, cap, refs, leaked} */
static void str_release(int data)
{
    int rep = data - 0x10;
    if (--W(rep, 8) == 0)
    {
        int cap = W(rep, 4);
        int heap = W(func_005C11A8(), 0);
        func_00326798(rep, cap + 0x10, 4, heap);
    }
}

/* 0x00327578: ctor: name -> int* map (+0x30) filled from the 0x48-entry table at 0x00619EC0 */
void boot_327578(int self) __asm__("_func_00327578");
void boot_327578(int self)
{
    const int map = self + 0x30, empty = 0x00659FA8;
    func_00574D78(self);
    W(map, 4) = 0;
    int heap = W(func_005F2690(), 0);
    int hdr = func_00326750(0x18, 4, heap);
    W(map, 8) = 0;
    W(map, 4) = hdr;
    B(map, 0xC) = 0;
    W(hdr, 0) = 0;
    W(hdr, 4) = 0;
    W(hdr, 8) = hdr;
    W(hdr, 0xC) = hdr;
    W(self, 0x40) = 0;
    func_00576788(self);
    W(self, 0x40) = 0x48;
    int tab = 0x00619EC0;
    for (unsigned i = 0; i < (unsigned)W(self, 0x40); i++, tab += 8)
    {
        int key, it, ret, hint, pair[2];
        int name = W(tab, 0);
        if (W(empty, 0xC) != 0)
            key = func_005C2560(empty);
        else
        {
            W(empty, 8)++;
            key = empty + 0x10;
        }
        func_005C2630((int)&key, 0, -1, name, func_0057F260(name));
        func_005F1D68((int)&it, map, (int)&key);
        int need = 1;
        if (it != W(map, 4))
            need = func_005C2A50((int)&key, it + 0x10, 0, -1) < 0;
        if (need)
        {
            int rep = key - 0x10;
            if (W(rep, 0xC) != 0)
                pair[0] = func_005C2560(rep);
            else
            {
                W(rep, 8)++;
                pair[0] = key;
            }
            pair[1] = 0;
            hint = it;
            func_005F1DE8((int)&ret, map, (int)&hint, (int)pair);
            it = ret;
            str_release(pair[0]);
        }
        W(it, 0x14) = W(W(tab, 4), 0);
        str_release(key);
    }
    func_005767C0(self);
}

/* static-init pattern shared by the next four: 0x48 words at base+8*i = i */
static void seq_init(int base)
{
    for (int i = 0; i < 0x48; i++)
        W(base + i * 8, 0) = i;
}

/* 0x002A3A58: static init/destroy (init, prio): ids at 0x00836B18, registration, object 0x00836D58 */
void boot_2A3A58(int init, int prio) __asm__("_func_002A3A58");
void boot_2A3A58(int init, int prio)
{
    if (prio != 0xFFFF)
        return;
    if (init == 1)
    {
        seq_init(0x00836B18);
        func_00325010(0x00619760, 0x0069B708, 0xF0, func_002A0E68, func_002A0E90, func_002A0EB8);
        func_00574D78(0x00836D58);
    }
    if (init == 0)
        func_00574DA8(0x00836D58, 2);
}

/* 0x002E3100: static init/destroy: ids at 0x0083B3D8, registration, ten Vec4 colour constants */
void boot_2E3100(int init, int prio) __asm__("_func_002E3100");
void boot_2E3100(int init, int prio)
{
    static const unsigned v[10][4] = {
        { 0x3F800000, 0x3F800000, 0x3F800000, 0x3F800000 },
        { 0x3F800000, 0x3F800000, 0x3F800000, 0x3F800000 },
        { 0x3F66E978, 0x3F06809D, 0, 0x3F800000 },
        { 0x3F000000, 0x3F000000, 0x3F000000, 0x3F800000 },
        { 0, 0, 0, 0x3F800000 },
        { 0x3F800000, 0x3F800000, 0x3F800000, 0x3F800000 },
        { 0x3EE6E978, 0x3E86809D, 0, 0x3F800000 },
        { 0x3E800000, 0x3E800000, 0x3E800000, 0x3F800000 },
        { 0, 0, 0, 0x3F800000 },
        { 0x3F000000, 0x3F000000, 0x3F000000, 0x3F800000 },
    };
    if (prio != 0xFFFF)
        return;
    if (init == 1)
    {
        seq_init(0x0083B3D8);
        func_00325010(0x00619A80, 0x0069D0A0, 0x44, func_002E2128, func_002E2150, func_002E2178);
        for (int i = 0; i < 10; i++)
        {
            float f[4];
            memcpy(f, v[i], 16);
            func_00203148(0x0083B618 + i * 0x10, f[0], f[1], f[2], f[3]);
        }
    }
    if (init == 0)
        for (int i = 9; i >= 0; i--)
            func_00203118(0x0083B618 + i * 0x10, 2);
}

/* 0x002B7998: static init/destroy: ids at 0x00838468, object 0x008386A8 */
void boot_2B7998(int init, int prio) __asm__("_func_002B7998");
void boot_2B7998(int init, int prio)
{
    if (prio != 0xFFFF)
        return;
    if (init == 1)
    {
        seq_init(0x00838468);
        func_00574D78(0x008386A8);
    }
    if (init == 0)
        func_00574DA8(0x008386A8, 2);
}

/* 0x002B5678: static init/destroy: ids at 0x00837F88, objects 0x008381C8/0x008381F8, registration */
void boot_2B5678(int init, int prio) __asm__("_func_002B5678");
void boot_2B5678(int init, int prio)
{
    if (prio != 0xFFFF)
        return;
    if (init == 1)
    {
        seq_init(0x00837F88);
        func_00574D78(0x008381C8);
        func_00574D78(0x008381F8);
        func_00325010(0x00619838, 0x0069BDD8, 0x158, func_002AE8A0, func_002AE8C8, func_002AE8F0);
    }
    if (init == 0)
    {
        func_00574DA8(0x008381F8, 2);
        func_00574DA8(0x008381C8, 2);
    }
}

/* fixed-size pool reset: carve [f0, f0+f4) into aligned f8-byte blocks; free list +0xC, count +0x14 */
static void pool_reset(int self, int align)
{
    int m = align - 1;
    int p = (W(self, 0) + m) & ~m;
    int step = (W(self, 8) + m) & ~m;
    unsigned end = (unsigned)(W(self, 0) + W(self, 4));
    int next = p + step, list = 0;
    W(self, 0x10) = 0;
    W(self, 0x14) = 0;
    while (!(end < (unsigned)next))
    {
        W(p, 0) = list;
        list = p;
        p = next;
        next += step;
        W(self, 0x14)++;
    }
    W(self, 0xC) = list;
}

/* 0x0060B548: D_00689158::reset, 16-byte aligned blocks */
void boot_60B548(void *self) __asm__("__ZN10D_006891585resetEv");
void boot_60B548(void *self) { pool_reset((int)self, 0x10); }

/* 0x0060B5C0: D_00689138::reset, 64-byte aligned blocks */
void boot_60B5C0(void *self) __asm__("__ZN10D_006891385resetEv");
void boot_60B5C0(void *self) { pool_reset((int)self, 0x40); }

/* ---- batch 3 ---- */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
void func_004AD1C8(int, int, int, int);
int func_005DEB18(int, int, int, int);
int func_005DDCB0(int ret, int map, int key);
int func_005DDD30(int ret, int map, int hint, int value);
void func_001FD2A8(int, int, int);
void func_001FD2F8(int, int, int);
void func_00576090(int, int);
void func_005760A8(int, int);
void func_00101030(int, int, int, int);
void func_00109048(int self, int a1, float f12);
void func_001095E8(int, int, int, int);
void func_004B3790(int);
void func_004B1A98(int);
void func_00232D68(void);
void func_00232D90(void);
void func_00232DB8(void);
void func_0022AC00(void);
void func_0022AC28(void);
void func_0022AC50(void);
void func_00204E78(void);
void func_00204EA0(void);
void func_00204EC8(void);
void func_0012B5E0(void);
void func_0012B608(void);
void func_0012B630(void);
/* calls forwarding the caller's still-live arg registers (decl above has fewer params) */
#define CTOR574_2(obj, a1) ((void (*)(int, int))func_00574D78)((obj), (a1))
#define CTOR574_3(obj, a1, a2) ((void (*)(int, int, int))func_00574D78)((obj), (a1), (a2))

/* 0x004B0960: ctor(name?, a2, a3): base 0x004AD1C8, vtable 0x00689050 at +0xA4; a1 == 0 -> 0x006B02B0 */
void boot_4B0960(int a0, int a1, int a2, int a3) __asm__("_func_004B0960");
void boot_4B0960(int a0, int a1, int a2, int a3)
{
    ((void (*)(int, int, int, int))func_004AD1C8)(a0, a1, a2, a3);
    W(a0, 0xA4) = 0x00689050;
    if (a1 == 0)
        a1 = 0x006B02B0;
    W(a0, 0xC) = a3;
    W(a0, 0xA8) = a1;
    W(a0, 0xAC) = a2;
}

/* 0x004B1600: ctor(a1..t1): base 0x004B0960(a3, a2, t0), vtable 0x00689178 at +0xA4 */
void boot_4B1600(int a0, int a1, int a2, int a3, int t0, int t1) __asm__("_func_004B1600");
void boot_4B1600(int a0, int a1, int a2, int a3, int t0, int t1)
{
    boot_4B0960(a0, a3, a2, t0);
    W(a0, 0xBC) = t1;
    W(a0, 0xB0) = a3 == 0;
    W(a0, 0xB4) = a1;
    W(a0, 0xA4) = 0x00689178;
    W(a0, 0xB8) = 0;
}

/* 0x004B1C10: ctor(all args -> 0x004B1600), vtable 0x00689268, members at +0xC4 / +0xE8 */
void boot_4B1C10(int a0, int a1, int a2, int a3, int t0, int t1) __asm__("_func_004B1C10");
void boot_4B1C10(int a0, int a1, int a2, int a3, int t0, int t1)
{
    boot_4B1600(a0, a1, a2, a3, t0, t1);
    W(a0, 0xA4) = 0x00689268;
    func_004B3790(a0 + 0xC4);
    func_004B1A98(a0 + 0xE8);
    W(a0, 0xEC) = 0;
    W(a0 + 0xC4, 0xC) = a0 + 0xE8;
}

/* 0x0025C560: ctor: map<string, member-fn-ptr> (49 widget property names -> 8-byte handlers) */
void boot_25C560(int self, int a1, int a2, int a3) __asm__("_func_0025C560");
void boot_25C560(int self, int a1, int a2, int a3)
{
    static const int tab[49][2] = {
        { 0x699A00, 0x699C10 }, { 0x6999F0, 0x699C18 }, { 0x6999E0, 0x699C20 }, { 0x699C28, 0x699C38 },
        { 0x699C40, 0x699C50 }, { 0x699C58, 0x699C70 }, { 0x699C78, 0x699C88 }, { 0x699C90, 0x699CA0 },
        { 0x699CA8, 0x699CB8 }, { 0x699CC0, 0x699CD0 }, { 0x699CD8, 0x699CE0 }, { 0x699CE8, 0x699CF8 },
        { 0x699D00, 0x699D10 }, { 0x699D18, 0x699D20 }, { 0x699A08, 0x699D28 }, { 0x6999C0, 0x699D30 },
        { 0x699B50, 0x699D38 }, { 0x699B40, 0x699D40 }, { 0x699D48, 0x699D50 }, { 0x699AA0, 0x699D58 },
        { 0x699A80, 0x699D60 }, { 0x699A90, 0x699D68 }, { 0x699A78, 0x699D70 }, { 0x699AD0, 0x699D78 },
        { 0x699AE0, 0x699D80 }, { 0x699D88, 0x699D98 }, { 0x699B00, 0x699DA0 }, { 0x699B10, 0x699DA8 },
        { 0x699B20, 0x699DB0 }, { 0x699B30, 0x699DB8 }, { 0x699AF0, 0x699DC0 }, { 0x699AC8, 0x699DC8 },
        { 0x699DD0, 0x699DE0 }, { 0x699A58, 0x699DE8 }, { 0x699A50, 0x699DF0 }, { 0x699A70, 0x699DF8 },
        { 0x699AC0, 0x699E00 }, { 0x699AB0, 0x699E08 }, { 0x699A60, 0x699E10 }, { 0x6999D8, 0x699E18 },
        { 0x699E20, 0x699E30 }, { 0x699E38, 0x699E50 }, { 0x699E58, 0x699E60 }, { 0x699A18, 0x699E68 },
        { 0x699E70, 0x699E80 }, { 0x699E88, 0x699E90 }, { 0x699A20, 0x699E98 }, { 0x699EA0, 0x699EB0 },
        { 0x699EB8, 0x699EC0 },
    };
    const int map = self, empty = 0x00659FA8;
    W(map, 4) = 0;
    int heap = W(func_005DEB18(self, a1, a2, a3), 0);
    int hdr = func_00326750(0x1C, 4, heap);
    W(map, 8) = 0;
    W(map, 4) = hdr;
    B(map, 0xC) = 0;
    W(hdr, 0) = 0;
    W(hdr, 4) = 0;
    W(hdr, 8) = hdr;
    W(hdr, 0xC) = hdr;
    for (int i = 0; i < 49; i++)
    {
        int key, it, ret, hint, pair[3];
        int name = tab[i][0];
        if (W(empty, 0xC) != 0)
            key = func_005C2560(empty);
        else
        {
            W(empty, 8)++;
            key = empty + 0x10;
        }
        func_005C2630((int)&key, 0, -1, name, func_0057F260(name));
        func_005DDCB0((int)&it, map, (int)&key);
        int need = 1;
        if (it != W(map, 4))
            need = func_005C2A50((int)&key, it + 0x10, 0, -1) < 0;
        if (need)
        {
            int rep = key - 0x10;
            if (W(rep, 0xC) != 0)
                pair[0] = func_005C2560(rep);
            else
            {
                W(rep, 8)++;
                pair[0] = key;
            }
            pair[1] = pair[2] = 0;
            hint = it;
            func_005DDD30((int)&ret, map, (int)&hint, (int)pair);
            it = ret;
            str_release(pair[0]);
        }
        memcpy((void *)(it + 0x14), (void *)tab[i][1], 8);
        str_release(key);
    }
}

/* 0x00235ED0: static init/destroy: ids at 0x0082E580, object 0x0082E7C0, registration */
void boot_235ED0(int init, int prio) __asm__("_func_00235ED0");
void boot_235ED0(int init, int prio)
{
    if (prio != 0xFFFF)
        return;
    if (init == 1)
    {
        seq_init(0x0082E580);
        CTOR574_2(0x0082E7C0, prio);
        func_00325010(0x00619150, 0x00698878, 0xF0, func_00232D68, func_00232D90, func_00232DB8);
    }
    if (init == 0)
        func_00574DA8(0x0082E7C0, 2);
}

/* 0x00232470: static init/destroy: ids at 0x0082E310, object 0x0082E550, registration */
void boot_232470(int init, int prio) __asm__("_func_00232470");
void boot_232470(int init, int prio)
{
    if (prio != 0xFFFF)
        return;
    if (init == 1)
    {
        seq_init(0x0082E310);
        CTOR574_2(0x0082E550, prio);
        func_00325010(0x00619138, 0x006984B0, 0x1D5C, func_0022AC00, func_0022AC28, func_0022AC50);
    }
    if (init == 0)
        func_00574DA8(0x0082E550, 2);
}

/* 0x00208760: static init/destroy: ids at 0x0082A7C0, registration, object 0x0082AA00 */
void boot_208760(int init, int prio) __asm__("_func_00208760");
void boot_208760(int init, int prio)
{
    if (prio != 0xFFFF)
        return;
    if (init == 1)
    {
        seq_init(0x0082A7C0);
        func_00325010(0x00618F90, 0x00697348, 0xB0, func_00204E78, func_00204EA0, func_00204EC8);
        func_00574D78(0x0082AA00);
    }
    if (init == 0)
        func_00574DA8(0x0082AA00, 2);
}

/* 0x001FE7E0: static init/destroy: ids at 0x00829A40, object 0x00618E40 (0x001FD2A8 / 0x001FD2F8) */
void boot_1FE7E0(int init, int prio, int a2) __asm__("_func_001FE7E0");
void boot_1FE7E0(int init, int prio, int a2)
{
    if (prio != 0xFFFF)
        return;
    if (init == 1)
    {
        seq_init(0x00829A40);
        func_001FD2A8(0x00618E40, prio, a2);
    }
    if (init == 0)
        func_001FD2F8(0x00618E40, 2, a2);
}

/* 0x0012C250: static init/destroy: ids at 0x00821AD8, object 0x00821D18, registration */
void boot_12C250(int init, int prio) __asm__("_func_0012C250");
void boot_12C250(int init, int prio)
{
    if (prio != 0xFFFF)
        return;
    if (init == 1)
    {
        seq_init(0x00821AD8);
        func_00576090(0x00821D18, prio);
        func_00325010(0x00618830, 0x0068E788, 0xC0, func_0012B5E0, func_0012B608, func_0012B630);
    }
    if (init == 0)
        func_005760A8(0x00821D18, 2);
}

/* 0x00108F78: D_00659E80 ctor(args): base 0x00101030, func_00109048(*args, 3.0f), args++, global 0x006186F8 */
void boot_108F78(int a0, int a1, int a2, int a3) __asm__("_func_00108F78");
void boot_108F78(int a0, int a1, int a2, int a3)
{
    func_00101030(a0, a1, a2, a3);
    W(a0, 0x6C) = a1;
    W(a0, 0x64) = 0x00659E80;
    func_00109048(a0, W(a1, 0), 3.0f);
    W(a0, 0x6C) += 4;
    W(0x006186F8, 0) = a0;
}

/* 0x00109658: ctor(a1, a2): vtable 0x00659F18 at +0x64, two 0x001095E8 members (+0x30, +0x44) */
void boot_109658(int a0, int a1, int a2, int a3) __asm__("_func_00109658");
void boot_109658(int a0, int a1, int a2, int a3)
{
    W(a0, 0x64) = 0x00659F18;
    ((void (*)(int, int, int, int))func_00574D78)(a0, a1, a2, a3);
    func_001095E8(a0 + 0x30, a0, a1, 0);
    func_001095E8(a0 + 0x44, a0, a2, 0);
    W(a0, 0x58) = 0;
    W(a0, 0x60) = 0;
    W(a0, 0x5C) = 0;
}

/* 0x005B94A0: run the registered callbacks (a0 ? 32 at 0x0088C348 : list at 0x00659310) as fn(a1, arg) */
int boot_5B94A0(int a0, int a1) __asm__("_func_005B94A0");
int boot_5B94A0(int a0, int a1)
{
    int tab, n;
    if (a0)
    {
        tab = 0x0088C348;
        n = 0x20;
    }
    else
    {
        tab = W(0x00659310, 0);
        n = W(0x00659314, 0);
    }
    for (; n > 0; n--, tab += 0x10)
        if (W(tab, 0) != 0)
            ((void (*)(int, int))W(tab, 0))(a1, W(tab, 4)); /* gp = entry +8 on the EE */
    return 0;
}

/* 0x0057DE48: stream vprintf(stream, fmt, ap): formats natively, emits each char via vtable slot +0x18;
 * returns the count written, -1 on a put error. (Unknown conversions went to vtable +0x10 on the EE; not handled.) */
int boot_57DE48(int stream, const char *fmt, va_list ap) __asm__("_func_0057DE48");
int boot_57DE48(int stream, const char *fmt, va_list ap)
{
    char conv[1024];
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
            continue;
        }
        if (!*p)
            break;
        conv[o++] = *p;
    }
    conv[o] = 0;
    va_list aq;
    va_copy(aq, ap);
    int n = vsnprintf(NULL, 0, conv, aq);
    va_end(aq);
    if (n <= 0)
        return 0;
    char *buf = (char *)malloc(n + 1);
    if (!buf)
        return 0;
    vsnprintf(buf, n + 1, conv, ap);
    int count = 0;
    const char *ve = (const char *)W(stream, 0) + 0x18;
    int (*put)(int, int) = (int (*)(int, int))W(ve, 4);
    for (int i = 0; i < n; i++)
    {
        if (put(stream + *(const short *)ve, (unsigned char)buf[i]) == -1)
        {
            count = -1;
            break;
        }
        count++;
    }
    free(buf);
    return count;
}

/* ---- batch 4 ---- */
int func_00548E20(int out_size, int rec, int lba_base);
int func_00548FA8(int name, int dir_lba);
int func_00548DA0(int path);
int func_005A6AB0(int dst, int src, int n); /* strncpy */
int func_005A5DC8(int dst, int src);        /* strcat */
void func_00548A70(void);
void func_005485B0(void);
int func_00548640(int buf, int lba, int size); /* read sectors (the decomp's C drops the result) */

/* 0x00548A80: ISO sector cache (state at 0x0064C3D0: cap, count, clock, entries{stamp, lba, buf}[], buffers):
 * returns the 2048-byte buffer holding sector lba, reading it on a miss. Written as the intended
 * sorted LRU; the EE's shift loops drop an entry per insert/evict (lost entries just miss again). */
int boot_548A80(int lba, int a1) __asm__("_func_00548A80");
int boot_548A80(int lba, int a1)
{
    (void)a1;
    const int c = 0x0064C3D0;
    int n = W(c, 4), *e = (int *)W(c, 0xC);
    int lo = 0, hi = n;
    while (lo < hi)
    {
        int mid = (lo + hi) >> 1;
        int *m = e + mid * 3;
        if ((unsigned)m[1] == (unsigned)lba)
        {
            m[0] = W(c, 8)++;
            return m[2];
        }
        if ((unsigned)lba < (unsigned)m[1])
            hi = mid;
        else
            lo = mid + 1;
    }
    int t[3] = { W(c, 8)++, lba, 0 };
    if (W(c, 0) != n)
        t[2] = W(c, 0x10) + n * 0x800;
    else
    {
        unsigned best = 0;
        int victim = 0;
        for (int i = 0; i < n; i++)
        {
            unsigned age = (unsigned)(W(c, 8) - e[i * 3]);
            if (best < age)
            {
                best = age;
                victim = i;
                t[2] = e[i * 3 + 2];
            }
        }
        if (n > 0)
        {
            memmove(e + victim * 3, e + (victim + 1) * 3, (n - 1 - victim) * 12);
            n--;
        }
    }
    int p = 0;
    while (p < n && !((unsigned)lba < (unsigned)e[p * 3 + 1]))
        p++;
    memmove(e + (p + 1) * 3, e + p * 3, (n - p) * 12);
    int *s = e + p * 3;
    s[0] = t[0];
    s[1] = t[1];
    s[2] = t[2];
    W(c, 4) = n + 1;
    if (func_00548640(s[2], lba, 0x800) == 0)
    {
        s[1] = -1;
        s[0] = W(c, 8) + 1;
    }
    return s[2];
}

/* 0x00549130: ISO9660 path lookup (path, lba_base, out_size): walks the directories from the PVD root;
 * returns the file's directory record (in the sector cache) or 0. *out = the PVD word at +0x50. */
int boot_549130(int path, int lba_base, int *out) __asm__("_func_00549130");
int boot_549130(int path, int lba_base, int *out)
{
    char name[0x110];
    int size;
    unsigned char rec[0x30];
    if (func_00548E20((int)&size, (int)rec, lba_base) == 0)
    {
        func_00548A70();
        func_005485B0();
        return 0;
    }
    int dir;
    memcpy(&dir, rec + 2, 4);
    if (out)
        *out = size;
    dir += lba_base;
    for (;;)
    {
        int end = func_00548DA0(path);
        int len = end - path;
        func_005A6AB0((int)name, path, len);
        int more = *(signed char *)end != 0;
        path = end;
        name[len] = 0;
        if (!more)
            func_005A5DC8((int)name, 0x006C8420); /* ";1" */
        int r = func_00548FA8((int)name, dir);
        if (r == 0)
            break;
        if (!more)
            return r;
        if (!(B(r, 0x19) & 2))
            break;
        int ext;
        memcpy(&ext, (void *)(r + 2), 4);
        dir = ext + lba_base;
    }
    { static int n; if (n++ < 8) { char m[64]; snprintf(m, sizeof m, "[iso] not found\n"); gt4_tty(m, (int)strlen(m)); } }
    func_005485B0();
    return 0;
}
