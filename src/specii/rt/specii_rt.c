/* The Spec II runtime: what the translated game code (tools/recomp_full.py) calls that is not game
 * code, and how host code calls into it. Built by recomp_full.py --hostlib into gt4specii_gen.lib
 * (clang, MSVC ABI); the host side (src/specii/specii_game.cpp, kernel.cpp under GT4_SPECII) sees only
 * the plain C functions at the end.
 *
 * Contexts: every host thread that runs game code owns an EeCtx (the EE's registers). A game thread
 * gets one when it starts (gt4s_thread_entry); any other host thread that calls game code (the timer
 * thread running interrupt handlers, IOP callbacks) gets one on first use, with a guest stack of its
 * own. A call into game code on a thread that is already inside it (an interrupt handler run from a
 * syscall) saves the context, runs below the current stack pointer and restores it. */
#include "../ee_ctx.h"

/* host (src/specii/specii_game.cpp, src/hal/kernel.cpp, src/hal/vu0.cpp) */
extern int gt4_syscall(int number, int a0, int a1, int a2, int a3);
extern unsigned gt4_cop0_status(void);
extern void gt4_dbg(const char *fmt, ...);
extern void gt4_vu0_callms(unsigned pc);
extern void *gt4_vu0; /* hal::Vu1: vf[32][4] at 0, acc[4] at 512, vi[16] (u16) at 528, q 560, i 568 */
extern void *gt4s_tls_get(void);
extern void gt4s_tls_set(void *p);
extern uint32_t gt4s_alloc_guest(uint32_t bytes); /* zeroed host memory below 4 GB, 16-byte aligned */
extern uint32_t gt4s_cop0_count(void);
extern void gt4_kernel_poll(void);
extern void gt4s_fatal(const char *what, uint32_t a, uint32_t b);

#define GT4S_GP 0x0073C1F0u /* the image's $gp (0x0065FBB8) */
#define HOST_STACK (512u << 10)

/* the runtime's own per-context state (c->host) */
typedef struct RtState {
    uint32_t di;              /* COP0 Status.EIE cleared by di (ei sets it again) */
    uint32_t tid;             /* the host thread */
    uint32_t sys_n, sys_ra;   /* the last syscall and where it was called from */
    uint32_t sys_sp;
    uint32_t ring[16][3];     /* the last 16 syscalls: number, caller, a0 */
    uint32_t ring_n;
} RtState;

extern uint32_t gt4s_host_tid(void);
#define MAX_CTX 128
static EeCtx *g_ctx[MAX_CTX];
static volatile long g_nctx;

static EeCtx *ctx_new(uint32_t sp)
{
    EeCtx *c = (EeCtx *)(uintptr_t)gt4s_alloc_guest(sizeof(EeCtx) + sizeof(RtState));
    c->host = (char *)c + sizeof(EeCtx);
    ((RtState *)c->host)->tid = gt4s_host_tid();
    const long i = __atomic_fetch_add(&g_nctx, 1, __ATOMIC_SEQ_CST);
    if (i < MAX_CTX)
        g_ctx[i] = c;
    c->vf[0].f[3] = 1.0f;
    c->gpr[28].d[0] = SX(GT4S_GP);
    c->gpr[29].d[0] = SX(sp);
    return c;
}

EeCtx *gt4s_ctx(void)
{
    EeCtx *c = (EeCtx *)gt4s_tls_get();
    if (!c) {
        const uint32_t stack = gt4s_alloc_guest(HOST_STACK);
        c = ctx_new(stack + HOST_STACK - 0x40);
        gt4s_tls_set(c);
    }
    return c;
}

/* A host call into the game: the function at guest address fn with a0..a3, returns v0. */
extern int gt4_envflag(const char *name);

uint32_t gt4s_host_call(uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3)
{
    EeCtx *c = gt4s_ctx();
    static int trace = -1, traced;
    if (trace < 0)
        trace = gt4_envflag("GT4_SPECII_CALLS");
    if (trace && traced < 400) { /* GT4_SPECII_CALLS=1: host calls into the game (handlers, callbacks) */
        traced++;
        gt4_dbg("specii: host call %08X (%08X %08X %08X %08X) on host %u", fn, a0, a1, a2, a3, ((RtState *)c->host)->tid);
    }
    EeCtx save;
    __builtin_memcpy(&save, c, sizeof save);
    const uint32_t di = ((RtState *)c->host)->di;
    GP(4) = SX(a0);
    GP(5) = SX(a1);
    GP(6) = SX(a2);
    GP(7) = SX(a3);
    GP(29) = SX((G32(29) - 0x200u) & ~15u);
    GP(28) = SX(GT4S_GP);
    GP(31) = 0;
    gt4s_call(c, fn);
    const uint32_t v0 = G32(2);
    __builtin_memcpy(c, &save, sizeof save);
    ((RtState *)c->host)->di = di; /* handlers end in ei */
    return v0;
}

/* A game thread's entry (kernel.cpp ThreadMain): a fresh context on this host thread. */
void gt4s_thread_entry(uint32_t fn, uint32_t arg, uint32_t stackTop, uint32_t gp)
{
    EeCtx *c = (EeCtx *)gt4s_tls_get();
    if (!c) {
        c = ctx_new(0);
        gt4s_tls_set(c);
    }
    GP(29) = SX((stackTop - 0x20u) & ~15u);
    GP(28) = SX(gp ? gp : GT4S_GP);
    GP(4) = SX(arg);
    GP(31) = 0;
    gt4s_call(c, fn);
}

/* The PS2 entry (crt0 at 0x00100008) on the calling thread: kernel set-up, the hook, main, Exit. */
void gt4s_boot(void)
{
    EeCtx *c = gt4s_ctx();
    gt4s_call(c, 0x00100008u);
}

/* ------------------------------------------------------------------------------------------- hooks */
extern int gt4s_rt_callback(EeCtx *c, uint32_t target); /* rt/sdk.c */

extern int gt4s_interp_miss(EeCtx *c, uint32_t target); /* rt/interp.c */

void gt4s_call_miss(EeCtx *c, uint32_t target)
{
    if (gt4s_rt_callback(c, target))
        return;
    if (gt4s_interp_miss(c, target)) /* code the translation does not have (Spec II's hook, its natives) */
        return;
    static uint32_t seen[64];
    static int n;
    int known = 0;
    for (int i = 0; i < n; i++)
        known |= seen[i] == target;
    if (!known) {
        if (n < 64)
            seen[n++] = target;
        gt4_dbg("specii: call to 0x%08X, which has no translation (ra %08X): returns 0", target, G32(31));
    }
    GP(2) = 0;
}

void gt4s_bad_jump(EeCtx *c, uint32_t pc, uint32_t target)
{
    if (gt4s_interp_miss(c, target))
        return;
    gt4s_fatal("jump through a register to an address with no translation", pc, target);
}

/* The main thread's stack is the last 32 KB of the PS2's RAM and the game heap ends under it
   (0x00681970: 0x01FF8000). When another program owns a block up there (gt4_guest_hole), both move down
   below the lowest one. crt0 asks for the stack before the heap is set up. */
extern int gt4_guest_hole(int n, unsigned *lo, unsigned *hi); /* hal/memory.cpp */
static uint32_t g_main_top = 0x02000000u;
static uint32_t main_stack_top(void)
{
    uint32_t *heap_end = (uint32_t *)(uintptr_t)0x00681970u;
    unsigned lo, hi;
    if (!gt4_guest_hole(0, &lo, &hi) || lo >= 0x02000000u)
        return 0x02000000u;
    if (*heap_end != 0x01FF8000u)
        gt4s_fatal("the game heap's end is not where it was expected", (uint32_t)(uintptr_t)heap_end, *heap_end);
    *heap_end = lo - 0x8000u;
    gt4_dbg("specii: the main stack and the game heap end at %08X, below another program's memory", lo);
    g_main_top = lo;
    return lo;
}

void gt4s_syscall(EeCtx *c, uint32_t code)
{
    (void)code;
    int32_t n = (int32_t)G32(3);
    if (n < 0)
        n = -n; /* the interrupt-context variants */
    RtState *rs = (RtState *)c->host;
    rs->sys_n = (uint32_t)n;
    rs->sys_ra = G32(31);
    rs->sys_sp = G32(29);
    {
        uint32_t *e = rs->ring[rs->ring_n++ & 15];
        e[0] = (uint32_t)n;
        e[1] = G32(31);
        e[2] = G32(4);
    }
    int r;
    switch (n) {
    case 0x3C: { /* SetupThread(gp, stack, size, args, root): the main thread's stack top */
        const uint32_t stack = G32(5), size = G32(6);
        r = (int)(stack == 0xFFFFFFFFu ? main_stack_top() - 0x40u : stack + size);
        if (stack != 0xFFFFFFFFu && stack + size == 0x02000000u)
            r = (int)main_stack_top(); /* what Spec II's crt0 asks for: 0x01FF8000, 32 KB */
        break;
    }
    /* the SDK's alarms (libkernl's alarm patch): crt0 copies a kernel routine to 0x80076000 (0x5A) and
       installs it as syscall 0xFC (0x5B); 0xFC/0xFD then take SetAlarm's and ReleaseAlarm's arguments */
    case 0xFC:
        r = gt4_syscall(0x18, (int)G32(4), (int)G32(5), (int)G32(6), (int)G32(7));
        break;
    case 0xFD:
        r = gt4_syscall(0x19, (int)G32(4), (int)G32(5), (int)G32(6), (int)G32(7));
        break;
    default:
        r = gt4_syscall(n, (int)G32(4), (int)G32(5), (int)G32(6), (int)G32(7));
        break;
    }
    GP(2) = SX((uint32_t)r);
}

void gt4s_trap(EeCtx *c, uint32_t pc, uint32_t word)
{
    (void)c;
    gt4_dbg("specii: trap at %08X (%08X), ra %08X", pc, word, G32(31));
}

void gt4s_unhandled(EeCtx *c, uint32_t pc, uint32_t word)
{
    (void)c;
    gt4_dbg("specii: unhandled instruction %08X at %08X", word, pc);
}

uint32_t gt4s_mfc0(EeCtx *c, uint32_t reg)
{
    switch (reg) {
    case 9: return gt4s_cop0_count();
    case 12: return gt4_cop0_status() & (((RtState *)c->host)->di ? ~0x10000u : ~0u);
    case 15: return 0x2E20; /* PRId: R5900 */
    default: return 0;
    }
}

/* The kernel asks before it runs interrupt handlers on a game thread (kernel.cpp): with the thread's
   interrupts off they wait, as on the PS2. */
int gt4s_interrupts_off(void)
{
    const EeCtx *c = (const EeCtx *)gt4s_tls_get();
    return c && ((const RtState *)c->host)->di;
}

void gt4s_mtc0(EeCtx *c, uint32_t reg, uint32_t value) { (void)c; (void)reg; (void)value; }
/* ei / di flip Status.EIE as the game reads it back, and kernel.cpp runs no handler on a thread that has
   it cleared; eret, tlb*: nothing to do natively */
void gt4s_cop0(EeCtx *c, uint32_t pc, uint32_t word)
{
    (void)pc;
    if (word == 0x42000039u)
        ((RtState *)c->host)->di = 1;
    else if (word == 0x42000038u && ((RtState *)c->host)->di) {
        ((RtState *)c->host)->di = 0;
        gt4_kernel_poll(); /* what waited meanwhile comes now */
    }
}

/* VU0 micro mode on the shared register file: the macro-mode registers live in the context, the
 * micro programs (hal::Vu0Exec) work on hal::Vu0(), so they are copied across around the call. */
typedef struct Vu0Regs {
    float vf[32][4];
    float acc[4];
    uint16_t vi[16];
    float q, qnew, i;
} Vu0Regs;

void gt4s_vcallms(EeCtx *c, uint32_t addr)
{
    Vu0Regs *v = (Vu0Regs *)gt4_vu0;
    __builtin_memcpy(v->vf, c->vf, sizeof v->vf);
    __builtin_memcpy(v->acc, c->vacc.f, sizeof v->acc);
    for (int k = 0; k < 16; k++)
        v->vi[k] = (uint16_t)c->vi[k];
    v->q = v->qnew = c->vq;
    v->i = c->vi_i;
    gt4_vu0_callms(addr);
    __builtin_memcpy(&c->vf[1], v->vf[1], sizeof v->vf - sizeof v->vf[0]);
    __builtin_memcpy(c->vacc.f, v->acc, sizeof v->acc);
    for (int k = 1; k < 16; k++)
        c->vi[k] = v->vi[k];
    c->vq = v->qnew;
    c->vi_i = v->i;
}

/* The watchdog's thread list (kernel.cpp KernelDescribe): where the game code of host thread `tid`
   stands: its last syscall, and the return addresses on its guest stack (words that follow a jal). */
void gt4s_describe_host(uint32_t tid)
{
    for (long i = 0; i < g_nctx && i < MAX_CTX; i++) {
        EeCtx *c = g_ctx[i];
        RtState *rs = (RtState *)c->host;
        if (rs->tid != tid)
            continue;
        char line[400];
        int n = 0;
        const uint32_t sp = rs->sys_sp;
        /* nothing above the main thread's stack may be read */
        const uint32_t end = sp < g_main_top && sp + 0x1000 > g_main_top ? g_main_top : sp + 0x1000;
        for (uint32_t a = sp; a && a < end && n < 360; a += 4) {
            const uint32_t v = *(const uint32_t *)E_PTR(a);
            if ((v & 3) || v < 0x00100008u || v >= 0x0065D5E0u)
                continue;
            static const char hx[] = "0123456789ABCDEF";
            line[n++] = ' ';
            for (int k = 7; k >= 0; k--)
                line[n++] = hx[(v >> (k * 4)) & 15];
        }
        line[n] = 0;
        gt4_dbg("specii:   game thread on host %u: last syscall 0x%X from %08X, sp %08X; stack code words:%s", tid, rs->sys_n, rs->sys_ra, sp, line);
        n = 0;
        for (uint32_t k = rs->ring_n > 16 ? rs->ring_n - 16 : 0; k < rs->ring_n && n < 380; k++) {
            const uint32_t *e = rs->ring[k & 15];
            static const char hx[] = "0123456789ABCDEF";
            line[n++] = ' ';
            line[n++] = hx[(e[0] >> 4) & 15];
            line[n++] = hx[e[0] & 15];
            line[n++] = '@';
            for (int q = 5; q >= 0; q--)
                line[n++] = hx[(e[1] >> (q * 4)) & 15];
            line[n++] = '(';
            for (int q = 7; q >= 0; q--)
                line[n++] = hx[(e[2] >> (q * 4)) & 15];
            line[n++] = ')';
        }
        line[n] = 0;
        gt4_dbg("specii:     last syscalls:%s", line);
    }
}

/* E_SPIN: a thread polling memory or a device register. Interrupts run at kernel calls here, so a poll
   without one would hold off the VBLANK and every other handler it may be waiting on. */
void gt4s_spin(EeCtx *c)
{
    (void)c;
    gt4_kernel_poll();
}

/* E_SW_IO: a store into VIF0's registers (hal/vu0.cpp acts on FBRST.STC) */
extern void gt4_vif0_store(uint32_t addr);
void gt4s_io_store(EeCtx *c, uint32_t addr)
{
    (void)c;
    gt4_vif0_store(addr);
}
