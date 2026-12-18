/* Native versions of game functions the decomp has no source for yet, written from their
 * disassembly (tools/ee_dis.py). Arguments still live in $a0-$a3 at a call are forwarded; after a
 * call they are clobbered on the EE, so later calls get only what the code sets. */
void func_00578928(int, int);
void func_00102308(int, int);
void func_004AE1B8(void);
void func_00108BF8(void);
void func_0044CB80(int, int, int, int);
void func_0044CB58(void);
void func_00576418(int, int);

/* 0x00107E88: game start-up, main's first call (argc, argv) */
void game_107E88(int a0, int a1) __asm__("_func_00107E88");
void game_107E88(int a0, int a1)
{
    func_00578928(a0, a1);
    func_00102308(a0, a1);
    func_004AE1B8();
    func_00108BF8();
}

/* 0x0010C0C0 */
void game_10C0C0(int a0, int a1, int a2, int a3) __asm__("_func_0010C0C0");
void game_10C0C0(int a0, int a1, int a2, int a3)
{
    func_0044CB80(a0, a1, a2, a3);
    func_0044CB58();
}

/* 0x00576788: func_00576418(a0, 0) */
void game_576788(int a0) __asm__("_func_00576788");
void game_576788(int a0) { func_00576418(a0, 0); }

/* 0x00577C98: an object constructor: base init (func_00577DF0 with args 2-3), then field +0xC =
 * arg 1 and the vtable at +4 (0x00689E00) */
void func_00577DF0(int self, int a, int b);
void game_577C98(int *self, int a1, int a2, int a3) __asm__("_func_00577C98");
void game_577C98(int *self, int a1, int a2, int a3)
{
    func_00577DF0((int)self, a2, a3);
    self[3] = a1;
    self[1] = 0x00689E00;
}

/* 0x00578968: create a game thread object. params = { stack (0: allocate), size (0: 0x2000) };
 * a2 is passed to func_005785F0 for the priority. The object lives at the top of the stack block,
 * above a 0x50 reserve; the EE thread runs func_005786F0 with gp 0x006DDDF0. Returns the object. */
int func_00578CF0(int align, int size);
void func_00579CB8(int *out, const int *in, int align);
int func_005785F0(int a);
void func_00574FC8(int obj, int a);
void func_00577F80(void);
int func_005ADAA0(void *threadParam); /* CreateThread */
struct GameThreadParam { int status, func, stack, stackSize, gp, initPriority, currentPriority, attr, option, waitType, waitId, wakeupCount; };
/* 0x005786F0: game thread entry (reached only through the thread parameter, so no decomp
 * source; from m2c's draft). Runs obj->{fn, arg} at +0x38, then hands the thread back. */
void func_005ADB30(int tid, int a);
int func_00578618(int v);
void func_005786A8(int obj, int a);
void func_00574EE8(int obj, int a);
void func_00575DA0(int v);
void func_005ADAE0(void);
void game_5786F0(int obj) __asm__("_func_005786F0");
void game_5786F0(int obj)
{
    unsigned char *o = (unsigned char *)obj;
    int pending = 0;
    ((void (*)(int))*(int *)(o + 0x38))(*(int *)(o + 0x3C));
    func_005ADB30(func_00578618(*(int *)(o + 0x30)), 1);
    if (*(int *)(o + 0x40) != 0)
    {
        if (*(int *)(o + 0x44) != 0)
        {
            *(int *)(o + 0x44) = 0;
            pending = *(int *)(o + 0x48);
        }
        func_005786A8(obj, 1);
    }
    else
        func_00574EE8(obj, 1);
    if (pending)
        func_00575DA0(pending);
    func_005ADAE0();
}

int game_578968(const unsigned char *name8, const int *params, int a2) __asm__("_func_00578968");
int game_578968(const unsigned char *name8, const int *params, int a2)
{
    int stack = params[0], size = params[1], owns = 0;
    if (size == 0)
        size = 0x2000;
    if (stack == 0)
    {
        stack = func_00578CF0(0x10, size);
        owns = 1;
    }
    int in[4] = { stack, size, 0, 0 }, out[4] = { 0, 0, 0, 0 };
    func_00579CB8(out, in, 0x10);
    const int base = out[0];
    const int usable = (unsigned)out[1] > 0x50u ? out[1] - 0x50 : 0;
    struct GameThreadParam tp = { 0 };
    tp.func = (int)game_5786F0;
    tp.stack = base;
    tp.stackSize = usable;
    tp.gp = 0x006DDDF0;
    tp.initPriority = func_005785F0(a2);
    unsigned char *obj = (unsigned char *)(base + usable);
    func_00574FC8((int)obj, 0);
    int id = func_005ADAA0(&tp);
    while (id == -1)
    {
        func_00577F80();
        id = func_005ADAA0(&tp);
    }
    unsigned *generation = (unsigned *)(0x00874950 + id * 4);
    const unsigned g = (*generation + 1) & 0xFFFF;
    *generation = g;
    *(unsigned *)(obj + 0x30) = (unsigned)id | (g << 8);
    for (int i = 0; i < 8; i++)
        obj[0x38 + i] = name8[i];
    *(int *)(obj + 0x44) = owns;
    *(int *)(obj + 0x48) = stack;
    *(int *)(obj + 0x4C) = usable;
    return (int)obj;
}

/* 0x00575DC8 malloc: the game heap at 0x008744D0, 16-byte aligned */
int func_005725A8(int heap, int size, int align);
int game_malloc(int size) __asm__("_func_00575DC8");
int game_malloc(int size) { return func_005725A8(0x008744D0, size, 0x10); }

/* 0x005C1498 operator new: malloc, retrying through the new-handler (D_00659A20) while it is
 * set. Out of memory with no handler throws bad_alloc on the EE; here it stops with a message. */
void gt4_unimplemented(unsigned address, const char *name);
int game_new(int size) __asm__("_func_005C1498");
int game_new(int size)
{
    if (size == 0)
        size = 1;
    for (;;)
    {
        const int p = game_malloc(size);
        if (p)
            return p;
        void (*handler)(void) = *(void (**)(void))0x00659A20;
        if (!handler)
        {
            gt4_unimplemented(0x005C1498, "operator new: out of memory (bad_alloc)");
            return 0;
        }
        handler();
    }
}

/* 0x00574FC8: object init: func_005787A0(obj, a1), then clear +0x38..+0x4F with +0x40 = a1 */
void func_005787A0(int obj, int a1);
void game_574FC8(int obj, int a1) __asm__("_func_00574FC8");
void game_574FC8(int obj, int a1)
{
    func_005787A0(obj, a1);
    int *o = (int *)obj;
    o[0x38 / 4] = 0;
    o[0x3C / 4] = 0;
    o[0x40 / 4] = a1;
    o[0x44 / 4] = 0;
    o[0x48 / 4] = 0;
    o[0x4C / 4] = 0;
}

/* Race-unit constructors (0x0042E8D8 .. 0x0043C9B0), all on func_0043A3F8 / func_0043C310 bases. */
void func_0043A3F8(int obj);
void func_00430958(int elem);
void func_00431D80(int elem);
void func_0043C310(int obj, int a1, int name, int a3);
void func_0043B8D8(int obj, int a1);
void func_0043B928(int obj, int a1);
void func_0043B9D8(int obj, int a1);

void game_430CB8(int obj) __asm__("_func_00430CB8");
void game_430CB8(int obj)
{
    func_0043A3F8(obj);
    *(int *)obj = 0x00687A20;
    for (int i = 0; i < 0x300; i++)
        func_00430958(obj + 4 + i * 4);
}

void game_432368(int obj) __asm__("_func_00432368");
void game_432368(int obj)
{
    func_0043A3F8(obj);
    *(int *)obj = 0x00687A60;
    for (int i = 0; i < 0x7D; i++)
        func_00431D80(obj + 4 + i * 0x1F8);
}

void game_42E8D8(int obj) __asm__("_func_0042E8D8");
void game_42E8D8(int obj)
{
    func_0043A3F8(obj);
    *(int *)(obj + 0x2408) = 0;
    *(int *)obj = 0x006878C8;
    long long *q = (long long *)(obj + 8);
    for (int i = 0; i < 1024 + 128; i++) /* +0x8 .. +0x2400: two tables of -1 */
        q[i] = -1;
}

void game_43C410(int obj) __asm__("_func_0043C410");
void game_43C410(int obj)
{
    func_0043C310(obj, 0, 0x006233E8, *(int *)(obj + 8));
    *(int *)(obj + 0xC) = 0x00688130;
    func_0043B8D8(obj, 0);
    *(unsigned char *)(obj + 0x1A) = 1;
}

void game_43C6A8(int obj) __asm__("_func_0043C6A8");
void game_43C6A8(int obj)
{
    func_0043C310(obj, 0, 0x00623408, *(int *)(obj + 8));
    *(int *)(obj + 0xC) = 0x006880C0;
    func_0043B928(obj, 0);
    *(unsigned char *)(obj + 0x24) = 1;
}

void game_43C9B0(int obj) __asm__("_func_0043C9B0");
void game_43C9B0(int obj)
{
    func_0043C310(obj, 0, 0x00623450, 0x006234A0);
    *(int *)(obj + 0xC) = 0x00688050;
    func_0043B9D8(obj, 0);
    *(unsigned char *)(obj + 0x28) = 1;
    *(unsigned char *)(obj + 0x26) = 1;
    *(unsigned char *)(obj + 0x27) = 1;
}

/* 0x005BC4C8 __do_global_ctors: the EE's .ctors list (at 0x00616F24, count or -1 first) runs in
 * reverse. LoadGame relocated the entries that have native code; any left as PS2 addresses are
 * reported and skipped. */
void func_005BEC48(void *, void *);
int func_005A2ED0(void (*)(void));
void func_005BC438(void);
void gt4_log_missing(unsigned ps2, const char *what);
int game_5BC4C8(void) __asm__("_func_005BC4C8");
int game_5BC4C8(void)
{
    typedef void (*ctor)(void);
    unsigned *list = (unsigned *)0x00616F24;
    func_005BEC48((void *)0x006D3E00, (void *)0x0088D7B0);
    unsigned n = list[0];
    if (n == 0xFFFFFFFFu)
        for (n = 0; list[n + 1] != 0; n++)
            ;
    /* the list is read from a copy: a constructor that writes where it should not is reported
     * (by index) instead of derailing the rest */
    static unsigned copy[512], check[16];
    for (unsigned i = 0; i <= n && i < 512; i++)
        copy[i] = list[i];
    for (unsigned i = n; i != 0; i--)
    {
        for (unsigned k = 0; k < 16; k++)
            check[k] = list[k + 1];
        if (copy[i] < 0x00620000u)
            gt4_log_missing(copy[i], "global constructor");
        else
            ((ctor)copy[i])();
        for (unsigned k = 0; k < 16; k++)
            if (check[k] != list[k + 1])
            {
                gt4_log_missing(copy[i], "constructor that overwrote the .ctors list");
                break;
            }
    }
    return func_005A2ED0(func_005BC438);
}

/* 0x004ACC28 / 0x004B1490: construct a registered object: the base constructor gets all the
 * caller's arguments (they stay in $a0-$t1 on the EE), then the object links itself (at +0xF8 /
 * +0xB0: { next, owner }) onto the list at 0x006318BC. */
int func_004ACA40(int p, int a, int b, int c, int d, int e);
int func_004B0960(int p, int a, int b, int c, int d, int e);
static void link_6318BC(int p, int at)
{
    int *node = (int *)(p + at);
    node[0] = *(int *)0x006318BC;
    node[1] = p;
    *(int *)0x006318BC = (int)node;
}
int game_4ACC28(int p, int a, int b, int c, int d, int e) __asm__("_func_004ACC28");
int game_4ACC28(int p, int a, int b, int c, int d, int e)
{
    func_004ACA40(p, a, b, c, d, e);
    link_6318BC(p, 0xF8);
    return p;
}
int game_4B1490(int p, int a, int b, int c, int d, int e) __asm__("_func_004B1490");
int game_4B1490(int p, int a, int b, int c, int d, int e)
{
    func_004B0960(p, a, b, c, d, e);
    link_6318BC(p, 0xB0);
    return p;
}

/* 0x00577D48: IOP start-up of the module loader object: SIF init, CD init and media mode, the
 * object's reboot hook (gcc 2.9 vtable at +4, slot +0x20: {delta, index, fn}), again, then the
 * post-reboot SIF setup. The decomp's version calls it as an Itanium virtual (wrong natively). */
void func_005779E8(int s);
int func_00580CD8(int a);
int func_005813F8(int mode);
void func_00577A08(int s);
void game_577D48(int s) __asm__("_func_00577D48");
void game_577D48(int s)
{
    typedef void (*fn_t)(int);

    const int mode = *(int *)(s + 0xC) ? 2 : 1;
    func_005779E8(s);
    func_00580CD8(0);
    func_005813F8(mode);
    const char *e = (const char *)(*(int *)(s + 4) + 0x20);
    ((fn_t)(*(int *)(e + 4)))(s + *(short *)e);
    func_005779E8(s);
    func_00580CD8(0);
    func_005813F8(mode);
    func_00577A08(s);
}

/* 0x00577610 (dir, name, suffix, argsize, args): load an IOP module. The IOP side is native, so
 * nothing is loaded; the module's EE-side set-up callbacks around it still run. */
void gt4_tty(const char *s, int len);
void game_577610(const char *dir, const char *name, const char *suffix, int argsize, int args) __asm__("_func_00577610");
void game_577610(const char *dir, const char *name, const char *suffix, int argsize, int args)
{
    char line[160];
    int n = 0;
    const char *parts[3] = { dir, name, suffix };
    const char *pre = "[iop module] ";
    while (*pre && n < 150)
        line[n++] = *pre++;
    for (int i = 0; i < 3; i++)
        for (const char *p = parts[i]; p && *p && n < 150; p++)
            line[n++] = *p;
    line[n++] = '\n';
    gt4_tty(line, n);
    (void)argsize; (void)args;
}

/* 0x005778F8 / 0x00577DF0: module-list base constructors (gcc 2.9 vtable pointer at +4):
 * +0 = the module table, +8 = x. The decomp's C++ versions get the Itanium layout. */
void game_5778F8(int *self, int table) __asm__("_func_005778F8");
void game_5778F8(int *self, int table)
{
    self[0] = table;
    self[1] = 0x00689DD8;
}
void game_577DF0(int *self, int x, int table) __asm__("_func_00577DF0");
void game_577DF0(int *self, int x, int table)
{
    game_5778F8(self, table);
    self[2] = x;
    self[1] = 0x00689E30;
}

/* 0x005779C8: run the module tables (func_00577A90 on the same object) */
void func_00577A90(int self);
void game_5779C8(int self) __asm__("_func_005779C8");
void game_5779C8(int self) { func_00577A90(self); }

/* 0x004A03C0: graphics start-up (asm-only in the decomp: COP0/VU0 instructions). Clears the
 * scratchpad's GS state block, creates its semaphore, resets the GS through CSR/IMR, sets up the
 * 640x448 display and buffers, and installs the VBLANK-start/end and GS interrupt handlers.
 * From m2c's draft and the asm; the VU0 vi14 write and the COP0 performance counter setup are
 * left out (nothing reads them natively). */
void func_005A48D8(int dst, int v, int n); /* memset */
int func_005ADCA0(int *sema);              /* CreateSema */
void func_004A0890(int a, int b, int c);
void func_0049FEE8(void);
void func_0057FD08(int a, int b, int c, int d);
void func_004A0BB0(int w, int h);
void func_004A0B78(int x, int y, int w, int h);
void func_0049FF38(void);
void func_004A0D98(void);
void func_004AA350(int buf, int size);
int func_005AD980(int cause, void (*handler)(void), int arg); /* AddIntcHandler */
void func_005AE7E8(int cause);                                 /* EnableIntc */
void func_004A02A0(int state);
void func_004AB430(void);
void func_004AB548(void);
void func_004AB668(void);
int game_4A03C0(int interlace, int a1, int a2, int a3) __asm__("_func_004A03C0");
int game_4A03C0(int interlace, int a1, int a2, int a3)
{
    volatile unsigned char *done = (unsigned char *)0x00624DC0;
    unsigned char *s = (unsigned char *)0x70002000;
    volatile unsigned long long *csr = (unsigned long long *)0x12001000, *imr = (unsigned long long *)0x12001010;
    if (*done == 1)
        return 1;
    func_005A48D8(0x70002000, 0, 0x1840);
    int sema[8] = { 0, 1, 1, 0, 0, 0, 0, 0 };
    *(int *)(s + 0x110) = func_005ADCA0(sema);
    *(int *)(s + 0x114) = -1;
    *(int *)(s + 0x118) = 0;
    func_004A0890((short)a1, (short)a2, (short)a3);
    if (interlace & 0xFF)
    {
        func_0049FEE8();
        func_0057FD08(0, (short)a1, (short)a2, (short)a3);
    }
    else
        *csr = 0x100; /* RESET */
    s[0x50 + 0x98] = (unsigned char)(*csr >> 16); /* GS revision */
    *(long long *)(s + 0xD0) = -0x201;
    *imr = (unsigned long long)-0x201;
    *csr = 2; /* clear FINISH */
    func_004A0BB0(0x280, 0x1C0);
    func_004A0B78(0, 0, 0x280, 0x1C0);
    func_0049FF38();
    func_004A0D98();
    func_004AA350(0x00624DD0, 0x3FF0);
    *(int *)(s + 0x50 + 0x10) = 0;
    *(int *)(s + 0x50 + 0xA0) = func_005AD980(2, func_004AB430, 0); /* VBLANK start */
    *(int *)(s + 0x50 + 0xB4) = func_005AD980(5, func_004AB548, 0); /* timer / VBLANK end */
    *(int *)(s + 0x50 + 0xB8) = func_005AD980(0, func_004AB668, 0); /* GS */
    func_005AE7E8(2);
    func_005AE7E8(5);
    func_005AE7E8(0);
    func_004A02A0(0x70002000);
    /* The EE uploads the VU0 and VU1 micro images here (0x004A12B8: 0xA80 bytes at 0x006D3280, 0x3FF0
     * at 0x00624DD0). Left out: the DMA list is on the stack, a host address that the walker folded into
     * the 32 MB of RAM, so it sent nothing at all, or whatever lay there, and no code here needs them
     * (the VU0 programs are native, the race's VU1 code comes with its own display lists). */
    *done = 1;
    return 1;
}

/* 0x004AA570: take a free slot in the scratchpad's 20-byte record table at +0xC30 and link it
 * after the current one (from m2c's draft). */
void func_004AAD78(int state, int slot);
signed char func_004AAA20(int state, int a);
int game_4AA570(int a0, int a1) __asm__("_func_004AA570");
int game_4AA570(int a0, int a1)
{
    unsigned char *s = (unsigned char *)0x70002000;
    signed char pend = (signed char)s[0xEBE];
    if (pend >= 0)
    {
        func_004AAD78(0x70002000, pend);
        s[0xEBE] = 0xFF;
    }
    signed char v = func_004AAA20(0x70002000, a0);
    unsigned char *rec = s + v * 0x14;
    if (v >= 0)
    {
        signed char cur = (signed char)s[0xEBA];
        if (cur >= 0)
            s[cur * 0x14 + 0xC3A] = (unsigned char)v;
        else
            s[0xEBB] = (unsigned char)v;
        rec[0xC3A] = 0xFF;
        rec[0xC3B] = (unsigned char)cur;
        s[0xEBA] = (unsigned char)v;
        rec[0xC38] = 2;
    }
    *(int *)(rec + 0xC48) = a1;
    return v >= 0 ? *(int *)(rec + 0xC40) : -1;
}

/* ---- The graphics library's DMA engine (asm-only in the decomp), from m2c drafts and the asm.
 * State block at scratchpad 0x70002050 (st): +0x10 VBLANK callback, +0x14 field, +0x15..+0x18
 * readback/GIF counters, +0x40 VBLANK waiter list, +0x44 readback descriptor; per DMA channel ch
 * (0 VIF0, 1 VIF1, 2 GIF) at st + 0x10 + ch*0xC: +0xC "stopped at a tag", +0xD busy, +0x10
 * waiter list (nodes { next, thread id }). D_00629DC8[ch] points at the channel's CHCR. */
#define ST ((unsigned char *)0x70002050)
#define CH_CHCR(ch) (((volatile unsigned **)0x00629DC8)[ch])
int func_005ADCA0(int *sema);
int gt4_syscall(int number, int a0, int a1, int a2, int a3);

/* 0x005AEB68 iWakeupThread (the SDK wrapper defers a thread's wake-up of itself; the kernel's
 * wakeup count does the same) */
int game_5AEB68(int tid) __asm__("_func_005AEB68");
int game_5AEB68(int tid) { return gt4_syscall(0x34, tid, 0, 0, 0); }

/* read the whole list before waking anyone: a woken thread may run at once and reuse its node */
static void WakeList(unsigned *node)
{
    int ids[64], n = 0;
    for (; node && n < 64; node = (unsigned *)node[0])
        ids[n++] = (int)node[1];
    for (int i = 0; i < n; i++)
        game_5AEB68(ids[i]);
}

/* 0x0049FF38: reset VIF0, VIF1 and the GIF (FBRST, GIF CTRL), GIF MODE, VIF ERR masks. The
 * VU FBRST (vi28) half is left out. */
void game_49FF38(void) __asm__("_func_0049FF38");
void game_49FF38(void)
{
    *(volatile unsigned *)0x10003810 = 1;
    *(volatile unsigned *)0x10003C10 = 1;
    *(volatile unsigned *)0x10003000 = 1;
    *(volatile unsigned *)0x10003010 = 4;
    *(volatile unsigned *)0x10003820 = 6;
    *(volatile unsigned *)0x10003C20 = 6;
}

/* 0x004A0D00: channel set-up: CHCR = mode, MADR/QWC/TADR/ASR0/SADR cleared, flags cleared, a
 * semaphore { max 1, init 1 } */
void game_4A0D00(int ch, int chcr) __asm__("_func_004A0D00");
void game_4A0D00(int ch, int chcr)
{
    volatile unsigned *r = CH_CHCR(ch);
    r[0] = chcr;
    r[0x10 / 4] = 0;
    r[0x30 / 4] = 0;
    r[0x40 / 4] = 0;
    r[0x50 / 4] = 0;
    r[0x80 / 4] = 0;
    ST[0x10 + ch * 0xC + 0xD] = 0;
    ST[0x10 + ch * 0xC + 0xC] = 0;
    int sema[8] = { 0, 1, 1, 0, 0, 0, 0, 0 };
    *(int *)(0x70002000 + 0x10 + ch * 0xC + 0x64) = func_005ADCA0(sema);
}

/* 0x004A7454: VU0 vf28-vf31 = identity (the matrix 0x0049FFA0 stores); flags the scratchpad */
void game_4A7454(void) __asm__("_func_004A7454");
#include "gt4_vu0.h"
void game_4A7454(void)
{
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            gt4_vu0_m[i][j] = i == j ? 1.0f : 0.0f;
    *(unsigned char *)0x70002000 = 1;
}

/* 0x0049FFA0: graphics context defaults: three identity matrices at +0xED0, colour scales */
void game_49FFA0(unsigned char *c) __asm__("_func_0049FFA0");
void game_49FFA0(unsigned char *c)
{
    game_4A7454();
    for (int m = 0; m < 3; m++)
    {
        float *f = (float *)(c + 0xED0 + m * 0x40);
        for (int i = 0; i < 16; i++)
            f[i] = (i % 5) == 0 ? 1.0f : 0.0f;
    }
    const float k = *(float *)0x006AF790;
    *(float *)(c + 0x2DC) = 1.0f;
    *(short *)(c + 0xF92) = 0x40;
    *(short *)(c + 0xF94) = 0x50;
    *(float *)(c + 0xFCC) = k;
    *(float *)(c + 0xFBC) = 255.0f;
    *(float *)(c + 0xFD4) = 0.5f;
    c[0] = 1;
    *(short *)(c + 0xF90) = 0;
    *(float *)(c + 0xFC0) = k;
    *(float *)(c + 0xFC4) = k;
    *(float *)(c + 0xFC8) = k;
    *(float *)(c + 0xFD0) = 0.5f;
    *(float *)(c + 0xFD8) = 1.0f;
    *(float *)(c + 0xFDC) = 1.0f;
    c[1] = 0;
    c[3] = 0;
    *(int *)(c + 0x2D8) = 0;
    *(int *)0x00628DC0 = 0x00628DC8;
}

/* 0x004AC260 / 0x004AC334: the fast VU0 sine and cosine (a quadrant reduction by 2/pi, then a
 * polynomial on VU0; asm-only in the decomp). mColorFace draws its filled circles with them
 * (func_00285690), which collapsed to a point while they were link stubs returning 0. */
float sinf(float);
float cosf(float);
float game_4AC260(float a) __asm__("_func_004AC260");
float game_4AC260(float a) { return sinf(a); }
float game_4AC334(float a) __asm__("_func_004AC334");
float game_4AC334(float a) { return cosf(a); }

/* 0x00498E48: blends two colour tables into an item's output by the weight t at +0x18
 * (A*t + B*(1-t) per byte, 12-bit fixed point as pmulth/pmaddh do it), then clears the dirty
 * byte at +0x1F. Tables are 8-byte entries {?, u32 *colours}; +0x10/+0x12 pick A and B,
 * +0x4 is the colour count, +0x8 the output. Called per item by func_00498F18. */
void game_498E48(char *it) __asm__("_func_00498E48");
void game_498E48(char *it)
{
    if (*(unsigned char *)(it + 0x1F) == 0) return;
    char *tables = *(char **)(it + 0xC);
    const unsigned int *a = *(unsigned int **)(tables + *(unsigned short *)(it + 0x10) * 8 + 4);
    const unsigned int *b = *(unsigned int **)(tables + *(unsigned short *)(it + 0x12) * 8 + 4);
    unsigned int *out = *(unsigned int **)(it + 0x8);
    int w = (int)(*(float *)(it + 0x18) * 4096.0f);
    short wa = (short)w, wb = (short)(0x1000 - w);
    unsigned short n = *(unsigned short *)(it + 0x4);
    for (int i = 0; i < n; i++) {
        unsigned int r = 0;
        for (int k = 0; k < 32; k += 8) {
            int sum = (int)((a[i] >> k) & 0xFF) * wa + (int)((b[i] >> k) & 0xFF) * wb;
            r |= ((((unsigned int)sum) >> 12) & 0xFF) << k;
        }
        out[i] = r;
    }
    *(unsigned char *)(it + 0x1F) = 0;
}

/* 0x0057F360: libgcc's __fixsfdi (float -> 64-bit integer), from the disassembly: truncates
 * toward zero, |x| < 1 gives 0, and |x| >= 2^64 gives -1 (positive) or 1 (negative). A link
 * stub returned eax only, so GT Mode's status page printed mileage with a garbage high word. */
long long game_57F360(float f) __asm__("_func_0057F360");
long long game_57F360(float f)
{
    unsigned a;
    __builtin_memcpy(&a, &f, 4);
    const int e = (a >> 23) & 0xFF;
    const unsigned long long m = e < 0x7F ? 0 : (unsigned long long)((a & 0x7FFFFF) | 0x800000);
    const int s = e - 150;
    long long v = s >= 0 ? (long long)(m << (s & 63)) : (long long)(m >> ((-s) & 63));
    long long neg = -v;
    if (e >= 0xBF)
        v = -1, neg = 1;
    return (a >> 31) ? neg : v;
}

/* 0x00579E00: decrypts [src, src + size) into dst (in place for replays) with a float keystream
 * seeded from key, then returns whether the checksum (func_00572C90's CRC) matches the key: the
 * license tests' demo inputs ignore the answer, a saved replay is "corrupted" without it. The
 * stream needs the EE FPU's own arithmetic bit for bit: there is no infinity (exponent 255 is an ordinary number,
 * overflow saturates to 0x7FFFFFFF), mul.s is the exact product less a Booth-tree correction,
 * truncated, and div.s is 25 digits of SRT with no remainder fix, so it can land one ulp above
 * the truncated quotient. Models of both below follow the hardware description in PCSX2's
 * soft-float work (PR 12001); they are written fresh here. The state saturates within 256 bytes
 * and then alternates between two values, so an early one-ulp miss flips the phase for the
 * whole rest of the record: B-3 and B-5's demo record counts came out as 0x7F7F7F7F and loading
 * them wrote past the end of RAM.
 * Tables: 0x00655C90 (bytes), 0x00655888 (256 floats, all in [1, 2)). */
/* 24 x 24 mantissa product as the EE multiplier forms it: exact, except that bit 15 comes from a
   partial Booth tree (radix 4, the low eight digits of b) and a mismatch there takes 2^15 off (which can
   borrow into the kept bits). neg: the digits whose multiple is negated, which want a 1 added at their
   place; LO/HI: a carry-save add's sum bits and its carries. Checked against a digit-by-digit version
   of the tree (400 million pairs). */
static unsigned long long ee_mul_mant(unsigned a, unsigned b)
{
    /* the eight Booth multiples by digit, shifted to each digit's place */
    const unsigned A[8] = { 0, a, a, a + a, ~(a + a), ~a, ~a, 0 };
#define D(k) (A[(b >> (2 * (k) - 1)) & 7] << (2 * (k)))
#define T(k) ((b >> (2 * (k) - 1)) & 7)
    static const unsigned neg[8] = { 0, 0, 0, 0, 1, 1, 1, 0 };
    const unsigned d0 = A[(b << 1) & 7], d1 = D(1), d2 = D(2), d3 = D(3), d4 = D(4) & ~0x7FFu, d5 = D(5), d6 = D(6);
    unsigned d7 = D(7) | ((d5 & 0x400) + (neg[T(5)] << 10));
    const unsigned d5m = d5 & ~0xFFFu;
#define LO(x, y, z) ((x) ^ (y) ^ (z))
#define HI(x, y, z) ((((x) ^ (y)) & (z) | (x) & (y)) << 1)
    const unsigned l0 = LO(d1, d2, d3), h0 = HI(d1, d2, d3), l1 = LO(d4, d5m, d6), h1 = HI(d4, d5m, d6) | neg[T(6)] << 12 | (d5 & 0x800);
    const unsigned l2 = LO(d0, l0, h0), h2 = HI(d0, l0, h0), l3 = LO(d7, l1, h1), h3 = HI(d7, l1, h1);
    const unsigned l4 = LO(h2, l3, h3), h4 = HI(h2, l3, h3), l5 = LO(l2, l4, h4), h5 = HI(l2, l4, h4) + (neg[T(7)] << 14);
    const unsigned long long full = (unsigned long long)a * b;
    return full - ((l5 ^ h5 ^ (unsigned)full) & 0x8000u);
}
#undef D
#undef T
#undef LO
#undef HI
unsigned long long gt4_ee_mul_mant(unsigned a, unsigned b) { return ee_mul_mant(a, b); } /* ee_float.c */
static unsigned ee_mul(unsigned x, unsigned y)
{
    const int ex = (x >> 23) & 0xFF, ey = (y >> 23) & 0xFF;
    const unsigned sign = (x ^ y) & 0x80000000u;
    if (!ex || !ey) return sign;
    int e = ex + ey - 127;
    unsigned m = (unsigned)(ee_mul_mant((x & 0x7FFFFF) | 0x800000, (y & 0x7FFFFF) | 0x800000) >> 23);
    if (m > 0xFFFFFF) m >>= 1, e++;
    if (e > 255) return sign | 0x7FFFFFFF;
    if (e < 1) return sign;
    return sign | ((unsigned)e << 23) | (m & 0x7FFFFF);
}
/* SRT quotient digit from the carry-save remainder: +1 at >= 1/4, -1 below -1/2, else 0 */
static int ee_div_sel(unsigned sum, unsigned carry)
{
    const int t = (int)(((sum & ~0xFFFFFFu) + carry) | (sum & 0xFFFFFFu));
    return t >= (1 << 23) ? 1 : t < -(1 << 24) ? -1 : 0;
}
static unsigned ee_div(unsigned x, unsigned y)
{
    const int ea = (x >> 23) & 0xFF, eb = (y >> 23) & 0xFF;
    const unsigned sign = (x ^ y) & 0x80000000u;
    if (!ea) return eb ? sign : sign | 0x7FFFFFFF;
    if (!eb) return sign | 0x7FFFFFFF;
    const unsigned bm = ((y & 0x7FFFFF) | 0x800000) << 2;
    unsigned cs = ((x & 0x7FFFFF) | 0x800000) << 2, cc = 0, q = 0;
    int qb = 1;
    for (int i = 0; i < 25; i++)
    {
        q = (q << 1) + (unsigned)qb;
        const unsigned add = qb > 0 ? ~bm : qb < 0 ? bm : 0;
        if (qb > 0) cc++;
        const unsigned u = cs ^ cc, lo = u ^ add, hi = ((cs & cc) | (u & add)) << 1;
        qb = qb ? ee_div_sel(lo, hi) : ee_div_sel(cs, cc);
        cs = lo << 1;
        cc = hi << 1;
    }
    int e = ea - eb + 126;
    if (q >= (1u << 24)) e++, q >>= 1;
    if (e > 255) return sign | 0x7FFFFFFF;
    if (e < 1) return sign;
    return sign | ((unsigned)e << 23) | (q & 0x7FFFFF);
}
/* PCSX2's EE FPU on default settings (round to zero, divide rounded to nearest, overflow clamped
 * to the largest finite float, denormals as zero): what a replay saved on PCSX2 was encrypted with.
 * A PS2 cannot read such a file; the port takes it when the exact keystream's checksum fails. */
static unsigned pcsx2_mul(unsigned x, unsigned y)
{
    const int ex = (x >> 23) & 0xFF, ey = (y >> 23) & 0xFF;
    const unsigned sign = (x ^ y) & 0x80000000u;
    if (!ex || !ey) return sign;
    int e = ex + ey - 127;
    unsigned m = (unsigned)(((unsigned long long)((x & 0x7FFFFF) | 0x800000) * ((y & 0x7FFFFF) | 0x800000)) >> 23);
    if (m > 0xFFFFFF) m >>= 1, e++;
    if (e > 254) return sign | 0x7F7FFFFF;
    if (e < 1) return sign;
    return sign | ((unsigned)e << 23) | (m & 0x7FFFFF);
}
static unsigned pcsx2_div(unsigned x, unsigned y)
{
    const int ex = (x >> 23) & 0xFF, ey = (y >> 23) & 0xFF;
    const unsigned sign = (x ^ y) & 0x80000000u;
    if (!ex) return sign;
    if (!ey) return sign | 0x7F7FFFFF;
    const unsigned long long mx = (x & 0x7FFFFF) | 0x800000, my = (y & 0x7FFFFF) | 0x800000;
    int e = ex - ey + 127;
    int sh = 23;
    if (mx < my) sh = 24, e--;
    const unsigned long long n = mx << sh;
    unsigned long long q = n / my;
    const unsigned long long r2 = (n - q * my) * 2;
    if (r2 > my || (r2 == my && (q & 1))) q++;
    if (q > 0xFFFFFF) q >>= 1, e++;
    if (e > 254) return sign | 0x7F7FFFFF;
    if (e < 1) return sign;
    return sign | ((unsigned)e << 23) | ((unsigned)q & 0x7FFFFF);
}
/* one pass of the keystream: the checksum the decrypted bytes give (as the key holds it), the
 * bytes written to dst only when write is set (src may be dst) */
static unsigned rpl_crypt(unsigned char *dst, const unsigned char *src, int size, unsigned key, int pcsx2, int write)
{
    const unsigned char *bytes = (const unsigned char *)0x00655C90;
    const unsigned *scale = (const unsigned *)0x00655888;
    const unsigned *crc_tab = (const unsigned *)0x00655358; /* func_00572C90's table */
    unsigned a = (key & 0xFFFFFF) | 0x3F000000, crc = 0xFFFFFFFFu, first = 0;
    for (int i = 0; i < size; i++)
    {
        const unsigned c = src[i];
        const unsigned b = a >> 8, h = a >> 16;
        const unsigned p = (c ^ b ^ a ^ h) & 0xFF;
        if (write) dst[i] = (unsigned char)p;
        if (!i) first = p;
        crc = crc_tab[(crc ^ p) & 0xFF] ^ (crc >> 8);
        const unsigned dv = ((unsigned)bytes[a & 0xFF] << 16) | ((unsigned)bytes[b & 0xFF] << 8) | bytes[h & 0xFF] | 0x3F000000;
        a = pcsx2 ? pcsx2_div(pcsx2_mul(scale[c], a), dv) : ee_div(ee_mul(scale[c], a), dv);
    }
    unsigned r = ~crc;
    if (size)
        r = (r & 0xFFFFFF) | (first << 24);
    return r;
}
int game_579E00(unsigned char *dst, const unsigned char *src, int size, unsigned key) __asm__("_func_00579E00");
int game_579E00(unsigned char *dst, const unsigned char *src, int size, unsigned key)
{
    if (rpl_crypt(dst, src, size, key, 0, 0) != key && rpl_crypt(dst, src, size, key, 1, 0) == key)
        return rpl_crypt(dst, src, size, key, 1, 1) == key;
    return rpl_crypt(dst, src, size, key, 0, 1) == key;
}

/* 0x0049DA60: picks the unpacker for one item of a model's vertex stream (func_0049D328, when
 * the command's bit 0x80 is set). The item header sits at list[0] + list[4].u16 * 16: with bit
 * 0x20 of flags a float scale, two byte counts and the data at +6 go to func_0049DCB0 (second
 * count nonzero) or func_0049DB08, scale in f12; otherwise two u16 counts and the data at +4 go
 * to func_0049D728 or func_0049D580. Two tail-call epilogues kept the recompiler off it (a
 * stub returning 0, thousands of calls a frame from the license tests' driver models). */
int func_0049DCB0(int, int, int, int, float);
int func_0049DB08(int, int, int, int, float);
int func_0049D728(int, int, int, int);
int func_0049D580(int, int, int, int);
int game_49DA60(int target, const unsigned *list, int flags) __asm__("_func_0049DA60");
int game_49DA60(int target, const unsigned *list, int flags)
{
    const unsigned char *p = (const unsigned char *)(list[0] + ((const unsigned short *)list)[2] * 16u);
    if (flags & 0x20)
    {
        float scale;
        __builtin_memcpy(&scale, p, 4);
        const int n0 = p[4], n1 = p[5];
        const int data = (int)(p + 6);
        return n1 ? func_0049DCB0(target, data, n0, n1, scale) : func_0049DB08(target, data, n0, 0, scale);
    }
    const int n0 = ((const unsigned short *)p)[0], n1 = ((const unsigned short *)p)[1];
    const int data = (int)(p + 4);
    return n1 ? func_0049D728(target, data, n0, n1) : func_0049D580(target, data, n0, 0);
}
