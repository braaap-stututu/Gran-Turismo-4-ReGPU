/* The run-time side of the clean Spec II build: a MIPS (R5900) interpreter for code the translation
 * does not cover, and the code shadow that tells which translated functions still match the disc.
 *
 * gt4pc-specii.exe is translated from the GT4 Online beta's own code (tools/recomp_full.py on the
 * beta's CORE image), so it contains nothing of Spec II. The player's Spec II disc differs from the
 * beta in a few code words (crt0's call of the start-up hook) and adds the hook module, which
 * rewrites more code words when it runs. Here:
 *   - the disc's code below hal::kRamFirst (not mapped: the host exe lives there) is kept in a shadow
 *     buffer; code from there on is in guest memory as loaded. The buffer starts lower, at the PS2's
 *     free RAM below the executable (0x80000-0xFFFFF): Spec II leaves it alone, but a mod can keep
 *     data and GIF packets there, and Windows has its own memory at those addresses;
 *   - every translated function carries the hash of the beta words it was translated from
 *     (gt4s_fnrange, functable.c); a function whose words on the disc, or after a store into code,
 *     hash differently is dirty, and its translation hands over to the interpreter on entry;
 *   - calls and jumps to addresses with no translation (the hook module, its Adhoc natives) are
 *     interpreted too.
 * The instruction meanings are the E_* macros of ee_ctx.h, as in the translation. */
#include "../ee_ctx.h"

extern void gt4_dbg(const char *fmt, ...);
extern void gt4s_fatal(const char *what, uint32_t a, uint32_t b);
extern int gt4s_rt_callback(EeCtx *c, uint32_t target); /* rt/sdk.c */

#define LOW_RAM   0x00080000u /* the PS2's free RAM below the executable: data only, no code */
#define SHADOW_LO 0x00100000u
#define SHADOW_HI 0x00600000u /* hal::kRamFirst */
#define RAM_END 0x02000000u

static _Alignas(16) uint32_t g_shadow[(SHADOW_HI - LOW_RAM) / 4];
static volatile long g_code_lock;
static volatile uint32_t g_dirty_n;
static uint64_t g_icount; /* instructions interpreted */

/* where the interpreter spends its time: instructions per entry address, logged every 20M */
#define PROF_N 64
static struct { uint32_t pc; uint64_t n; } g_prof[PROF_N];
static uint64_t g_prof_next = 20000000u;

static void prof_add(uint32_t entry, uint64_t n)
{
    uint32_t i = (entry >> 2) % PROF_N;
    if (g_prof[i].pc != entry) { /* a collision takes the slot over */
        g_prof[i].pc = entry;
        g_prof[i].n = 0;
    }
    g_prof[i].n += n;
    const uint64_t total = __atomic_add_fetch(&g_icount, n, __ATOMIC_RELAXED);
    if (total < g_prof_next)
        return;
    g_prof_next = total + 20000000u;
    uint32_t top[4] = {0};
    uint64_t topn[4] = {0};
    for (int k = 0; k < PROF_N; k++)
        for (int j = 0; j < 4; j++)
            if (g_prof[k].n > topn[j]) {
                for (int m = 3; m > j; m--) { top[m] = top[m - 1]; topn[m] = topn[m - 1]; }
                top[j] = g_prof[k].pc;
                topn[j] = g_prof[k].n;
                break;
            }
    gt4_dbg("specii: interpreted %llu M instructions; most from %08X (%llu M) %08X (%llu M) %08X (%llu M) %08X (%llu M)",
            (unsigned long long)(total / 1000000u), top[0], (unsigned long long)(topn[0] / 1000000u), top[1],
            (unsigned long long)(topn[1] / 1000000u), top[2], (unsigned long long)(topn[2] / 1000000u), top[3],
            (unsigned long long)(topn[3] / 1000000u));
}

/* ------------------------------------------------------------------------------------ code shadow */

GT4S_INLINE uint8_t *ip_mem(uint32_t ea)
{
    const uint32_t pa = ea & 0x1FFFFFFFu;
    if (__builtin_expect(pa - LOW_RAM < SHADOW_HI - LOW_RAM, 0))
        return (uint8_t *)g_shadow + (pa - LOW_RAM);
    return (uint8_t *)E_PTR(ea);
}

/* The low RAM for the DMAC (hal/dmac.cpp), by physical address; 0 when pa is not in it. A transfer that
   runs on past 0x100000 reads the disc's code, as on the PS2: the longest (0xFFFF quadwords) still ends
   inside the buffer. */
_Static_assert(SHADOW_LO + 0xFFFFu * 16 <= SHADOW_HI, "a DMA transfer from the low RAM must end inside the shadow");
uint8_t *gt4s_low_ram(uint32_t pa)
{
    return pa - LOW_RAM < SHADOW_LO - LOW_RAM ? (uint8_t *)g_shadow + (pa - LOW_RAM) : 0;
}

GT4S_INLINE uint32_t ip_fetch(uint32_t pc)
{
    const uint32_t pa = pc & 0x1FFFFFFFu;
    if (pa - SHADOW_LO < SHADOW_HI - SHADOW_LO)
        return g_shadow[(pa - LOW_RAM) >> 2];
    return *(volatile uint32_t *)E_PTR(pa);
}

static int executable(uint32_t a)
{
    const uint32_t pa = a & 0x1FFFFFFFu;
    return !(a & 3) && pa >= SHADOW_LO && pa < RAM_END;
}

static uint32_t range_hash(uint32_t lo, uint32_t hi)
{
    uint32_t h = 0x811C9DC5u;
    for (uint32_t a = lo; a < hi; a += 4) {
        const uint32_t w = ip_fetch(a);
        h = (h ^ (w & 0xFFFFu)) * 0x01000193u;
        h = (h ^ (w >> 16)) * 0x01000193u;
    }
    return h;
}

static void set_dirty(uint32_t i, int dirty)
{
    if (gt4s_dirty[i] == (uint8_t)dirty)
        return;
    gt4s_dirty[i] = (uint8_t)dirty;
    if (dirty)
        g_dirty_n++;
    else
        g_dirty_n--;
    gt4_dbg("specii: %s %08X (%08X-%08X)%s", dirty ? "interpreting" : "translation back for", gt4s_fnrange[i].start,
            gt4s_fnrange[i].lo, gt4s_fnrange[i].hi,
            (gt4s_fnrange[i].flags & 1) && dirty ? ": a host override stands in for it, the change is not seen" : "");
}

/* the loader (specii_game.cpp): the disc's words at [addr, addr + bytes) below kRamFirst */
void gt4s_code_put(uint32_t addr, const void *src, uint32_t bytes)
{
    const uint8_t *s = (const uint8_t *)src;
    for (uint32_t i = 0; i < bytes; i++) {
        const uint32_t a = addr + i;
        if (a >= LOW_RAM && a < SHADOW_HI)
            ((uint8_t *)g_shadow)[a - LOW_RAM] = s[i];
    }
}

/* after loading: which translations match the disc. Returns the number that do not. */
uint32_t gt4s_code_scan(void)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < gt4s_fnrange_count; i++) {
        const int d = range_hash(gt4s_fnrange[i].lo, gt4s_fnrange[i].hi) != gt4s_fnrange[i].hash;
        set_dirty(i, d);
        n += (uint32_t)d;
    }
    gt4_dbg("specii: %u of %u translated functions differ from the disc and are interpreted", n, gt4s_fnrange_count);
    return n;
}

/* a store into the code range by interpreted code: re-check the functions that contain it */
static void code_stored(uint32_t pa, uint32_t bytes)
{
    while (__atomic_exchange_n(&g_code_lock, 1, __ATOMIC_ACQUIRE))
        ;
    for (uint32_t i = 0; i < gt4s_fnrange_count; i++) {
        const gt4s_fn_range *r = &gt4s_fnrange[i];
        if (pa + bytes > r->lo && pa < r->hi)
            set_dirty(i, range_hash(r->lo, r->hi) != r->hash);
    }
    __atomic_store_n(&g_code_lock, 0, __ATOMIC_RELEASE);
}

GT4S_INLINE void ip_stored(uint32_t ea, uint32_t bytes)
{
    const uint32_t pa = ea & 0x1FFFFFFFu;
    if (__builtin_expect(pa - SHADOW_LO < gt4s_code_hi - SHADOW_LO, 0))
        code_stored(pa, bytes);
}

/* the translated function whose range holds pc (index), or -1 */
static int32_t fn_at(uint32_t pc)
{
    uint32_t lo = 0, hi = gt4s_fnrange_count;
    while (lo < hi) {
        const uint32_t m = (lo + hi) >> 1;
        if (gt4s_fnrange[m].start <= pc)
            lo = m + 1;
        else
            hi = m;
    }
    for (int32_t i = (int32_t)lo - 1; i >= 0 && i >= (int32_t)lo - 8; i--)
        if (pc >= gt4s_fnrange[i].lo && pc < gt4s_fnrange[i].hi)
            return i;
    return -1;
}

/* ------------------------------------------------------------------------------------ instructions */

static void unhandled(EeCtx *c, uint32_t pc, uint32_t w)
{
    gt4s_unhandled(c, pc, w);
}

/* lwl/lwr/ldl/ldr/swl/swr/sdl/sdr on an aligned host pointer (ee_ctx.h's e_* with the address split) */
static uint64_t i_lwl(uint64_t old, uint32_t a)
{
    const uint32_t sh = (a & 3) << 3, mem = *(volatile uint32_t *)ip_mem(a & ~3u);
    return SX(((uint32_t)old & (0x00FFFFFFu >> sh)) | (mem << (24 - sh)));
}
static uint64_t i_lwr(uint64_t old, uint32_t a)
{
    const uint32_t sh = (a & 3) << 3, mem = *(volatile uint32_t *)ip_mem(a & ~3u);
    if (!sh)
        return SX(mem);
    return (old & 0xFFFFFFFF00000000ull) | (((uint32_t)old & (0xFFFFFFFFu << (32 - sh))) | (mem >> sh));
}
static void i_swl(uint64_t v, uint32_t a)
{
    const uint32_t sh = (a & 3) << 3;
    uint32_t *p = (uint32_t *)ip_mem(a & ~3u);
    *p = ((uint32_t)v >> (24 - sh)) | (*p & (0xFFFFFF00u << sh));
}
static void i_swr(uint64_t v, uint32_t a)
{
    const uint32_t sh = (a & 3) << 3;
    uint32_t *p = (uint32_t *)ip_mem(a & ~3u);
    *p = ((uint32_t)v << sh) | (*p & (0x00FFFFFFu >> (24 - sh)));
}
static uint64_t i_ldl(uint64_t old, uint32_t a)
{
    const uint32_t sh = (a & 7) << 3;
    const uint64_t mem = *(volatile uint64_t *)ip_mem(a & ~7u);
    return (old & (0x00FFFFFFFFFFFFFFull >> sh)) | (mem << (56 - sh));
}
static uint64_t i_ldr(uint64_t old, uint32_t a)
{
    const uint32_t sh = (a & 7) << 3;
    const uint64_t mem = *(volatile uint64_t *)ip_mem(a & ~7u);
    return (old & (0xFFFFFFFFFFFFFF00ull << (56 - sh))) | (mem >> sh);
}
static void i_sdl(uint64_t v, uint32_t a)
{
    const uint32_t sh = (a & 7) << 3;
    uint64_t *p = (uint64_t *)ip_mem(a & ~7u);
    *p = (v >> (56 - sh)) | (*p & (0xFFFFFFFFFFFFFF00ull << sh));
}
static void i_sdr(uint64_t v, uint32_t a)
{
    const uint32_t sh = (a & 7) << 3;
    uint64_t *p = (uint64_t *)ip_mem(a & ~7u);
    *p = (v << sh) | (*p & (0x00FFFFFFFFFFFFFFull >> (56 - sh)));
}

#ifdef GT4S_LQ_UNMASKED
#define QMASK 0xFFFFFFFFu
#else
#define QMASK 0xFFFFFFF0u
#endif

static void op_special(EeCtx *restrict c, uint32_t pc, uint32_t w)
{
    const uint32_t rs = (w >> 21) & 31, rt = (w >> 16) & 31, rd = (w >> 11) & 31, sa = (w >> 6) & 31;
    switch (w & 63) {
    case 0x00: E_SLL(rd, rt, sa); return;
    case 0x02: E_SRL(rd, rt, sa); return;
    case 0x03: E_SRA(rd, rt, sa); return;
    case 0x04: E_SLLV(rd, rt, rs); return;
    case 0x06: E_SRLV(rd, rt, rs); return;
    case 0x07: E_SRAV(rd, rt, rs); return;
    case 0x0A: E_MOVZ(rd, rs, rt); return;
    case 0x0B: E_MOVN(rd, rs, rt); return;
    case 0x0C: gt4s_syscall(c, (w >> 6) & 0xFFFFF); return;
    case 0x0D: gt4s_trap(c, pc, w); return;
    case 0x0F: return; /* sync */
    case 0x10: E_MFHI(rd); return;
    case 0x11: E_MTHI(rs); return;
    case 0x12: E_MFLO(rd); return;
    case 0x13: E_MTLO(rs); return;
    case 0x14: E_DSLLV(rd, rt, rs); return;
    case 0x16: E_DSRLV(rd, rt, rs); return;
    case 0x17: E_DSRAV(rd, rt, rs); return;
    case 0x18: E_MULT(rs, rt); E_MFLO(rd); return;
    case 0x19: E_MULTU(rs, rt); E_MFLO(rd); return;
    case 0x1A: E_DIV(rs, rt); return;
    case 0x1B: E_DIVU(rs, rt); return;
    case 0x20: case 0x21: E_ADDU(rd, rs, rt); return;
    case 0x22: case 0x23: E_SUBU(rd, rs, rt); return;
    case 0x24: E_AND(rd, rs, rt); return;
    case 0x25: E_OR(rd, rs, rt); return;
    case 0x26: E_XOR(rd, rs, rt); return;
    case 0x27: E_NOR(rd, rs, rt); return;
    case 0x28: E_MFSA(rd); return;
    case 0x29: E_MTSA(rs); return;
    case 0x2A: E_SLT(rd, rs, rt); return;
    case 0x2B: E_SLTU(rd, rs, rt); return;
    case 0x2C: case 0x2D: E_DADDU(rd, rs, rt); return;
    case 0x2E: case 0x2F: E_DSUBU(rd, rs, rt); return;
    case 0x30: if (S64(rs) >= S64(rt)) gt4s_trap(c, pc, w); return;
    case 0x31: if (GP(rs) >= GP(rt)) gt4s_trap(c, pc, w); return;
    case 0x32: if (S64(rs) < S64(rt)) gt4s_trap(c, pc, w); return;
    case 0x33: if (GP(rs) < GP(rt)) gt4s_trap(c, pc, w); return;
    case 0x34: if (GP(rs) == GP(rt)) gt4s_trap(c, pc, w); return;
    case 0x36: if (GP(rs) != GP(rt)) gt4s_trap(c, pc, w); return;
    case 0x38: E_DSLL(rd, rt, sa); return;
    case 0x3A: E_DSRL(rd, rt, sa); return;
    case 0x3B: E_DSRA(rd, rt, sa); return;
    case 0x3C: E_DSLL(rd, rt, sa + 32); return;
    case 0x3E: E_DSRL(rd, rt, sa + 32); return;
    case 0x3F: E_DSRA(rd, rt, sa + 32); return;
    default: unhandled(c, pc, w); return;
    }
}

static void op_regimm(EeCtx *restrict c, uint32_t pc, uint32_t w)
{
    const uint32_t rs = (w >> 21) & 31;
    const int64_t i = (int16_t)(w & 0xFFFF);
    switch ((w >> 16) & 31) {
    case 0x08: if (S64(rs) >= i) gt4s_trap(c, pc, w); return;
    case 0x09: if (GP(rs) >= (uint64_t)i) gt4s_trap(c, pc, w); return;
    case 0x0A: if (S64(rs) < i) gt4s_trap(c, pc, w); return;
    case 0x0B: if (GP(rs) < (uint64_t)i) gt4s_trap(c, pc, w); return;
    case 0x0C: if (GP(rs) == (uint64_t)i) gt4s_trap(c, pc, w); return;
    case 0x0E: if (GP(rs) != (uint64_t)i) gt4s_trap(c, pc, w); return;
    case 0x18: E_MTSAB(rs, w & 0xFFFF); return;
    case 0x19: E_MTSAH(rs, w & 0xFFFF); return;
    default: unhandled(c, pc, w); return;
    }
}

static void op_mmi(EeCtx *restrict c, uint32_t pc, uint32_t w)
{
    const uint32_t rs = (w >> 21) & 31, rt = (w >> 16) & 31, rd = (w >> 11) & 31, sa = (w >> 6) & 31;
#define Q3(f) E_Q3(rd, rs, rt, f)
    switch (w & 63) {
    case 0x00: E_MADD(rs, rt); E_MFLO(rd); return;
    case 0x01: E_MADDU(rs, rt); E_MFLO(rd); return;
    case 0x04: E_PLZCW(rd, rs); return;
    case 0x08: /* MMI0 */
        switch (sa) {
        case 0x00: Q3(q_paddw); return;   case 0x01: Q3(q_psubw); return;   case 0x02: Q3(q_pcgtw); return;
        case 0x03: Q3(q_pmaxw); return;   case 0x04: Q3(q_paddh); return;   case 0x05: Q3(q_psubh); return;
        case 0x06: Q3(q_pcgth); return;   case 0x07: Q3(q_pmaxh); return;   case 0x08: Q3(q_paddb); return;
        case 0x09: Q3(q_psubb); return;   case 0x0A: Q3(q_pcgtb); return;   case 0x10: Q3(q_paddsw); return;
        case 0x11: Q3(q_psubsw); return;  case 0x12: Q3(q_pextlw); return;  case 0x13: Q3(q_ppacw); return;
        case 0x14: Q3(q_paddsh); return;  case 0x15: Q3(q_psubsh); return;  case 0x16: Q3(q_pextlh); return;
        case 0x17: Q3(q_ppach); return;   case 0x18: Q3(q_paddsb); return;  case 0x19: Q3(q_psubsb); return;
        case 0x1A: Q3(q_pextlb); return;  case 0x1B: Q3(q_ppacb); return;   case 0x1E: Q3(q_pext5); return;
        case 0x1F: Q3(q_ppac5); return;
        default: break;
        }
        break;
    case 0x09: /* MMI2 */
        switch (sa) {
        case 0x00: E_PMADDW(rd, rs, rt); return;  case 0x02: Q3(q_psllvw); return;  case 0x03: Q3(q_psrlvw); return;
        case 0x04: E_PMSUBW(rd, rs, rt); return;  case 0x08: E_PMFHI(rd); return;    case 0x09: E_PMFLO(rd); return;
        case 0x0A: Q3(q_pinth); return;           case 0x0C: E_PMULTW(rd, rs, rt); return;
        case 0x0D: E_PDIVW(rs, rt); return;       case 0x0E: Q3(q_pcpyld); return;
        case 0x10: E_PMADDH(rd, rs, rt); return;  case 0x12: Q3(q_pand); return;     case 0x13: Q3(q_pxor); return;
        case 0x14: E_PMSUBH(rd, rs, rt); return;  case 0x1A: Q3(q_pexeh); return;    case 0x1B: Q3(q_prevh); return;
        case 0x1C: E_PMULTH(rd, rs, rt); return;  case 0x1E: Q3(q_pexew); return;    case 0x1F: Q3(q_prot3w); return;
        default: break;
        }
        break;
    case 0x10: E_MFHI1(rd); return;
    case 0x11: E_MTHI1(rs); return;
    case 0x12: E_MFLO1(rd); return;
    case 0x13: E_MTLO1(rs); return;
    case 0x18: E_MULT1(rs, rt); E_MFLO1(rd); return;
    case 0x19: E_MULTU1(rs, rt); E_MFLO1(rd); return;
    case 0x1A: E_DIV1(rs, rt); return;
    case 0x1B: E_DIVU1(rs, rt); return;
    case 0x20: E_MADD1(rs, rt); E_MFLO1(rd); return;
    case 0x21: E_MADDU1(rs, rt); E_MFLO1(rd); return;
    case 0x28: /* MMI1 */
        switch (sa) {
        case 0x01: Q3(q_pabsw); return;   case 0x02: Q3(q_pceqw); return;   case 0x03: Q3(q_pminw); return;
        case 0x04: Q3(q_padsbh); return;  case 0x05: Q3(q_pabsh); return;   case 0x06: Q3(q_pceqh); return;
        case 0x07: Q3(q_pminh); return;   case 0x0A: Q3(q_pceqb); return;   case 0x10: Q3(q_padduw); return;
        case 0x11: Q3(q_psubuw); return;  case 0x12: Q3(q_pextuw); return;  case 0x14: Q3(q_padduh); return;
        case 0x15: Q3(q_psubuh); return;  case 0x16: Q3(q_pextuh); return;  case 0x18: Q3(q_paddub); return;
        case 0x19: Q3(q_psubub); return;  case 0x1A: Q3(q_pextub); return;  case 0x1B: E_QFSRV(rd, rs, rt); return;
        default: break;
        }
        break;
    case 0x29: /* MMI3 */
        switch (sa) {
        case 0x00: E_PMADDUW(rd, rs, rt); return;  case 0x03: Q3(q_psravw); return;  case 0x08: E_PMTHI(rs); return;
        case 0x09: E_PMTLO(rs); return;            case 0x0A: Q3(q_pinteh); return;  case 0x0C: E_PMULTUW(rd, rs, rt); return;
        case 0x0D: E_PDIVUW(rs, rt); return;       case 0x0E: Q3(q_pcpyud); return;  case 0x12: Q3(q_por); return;
        case 0x13: Q3(q_pnor); return;             case 0x1A: Q3(q_pexch); return;   case 0x1B: Q3(q_pcpyh); return;
        case 0x1E: Q3(q_pexcw); return;
        default: break;
        }
        break;
    case 0x30: E_PMFHL(rd, sa); return;
    case 0x31: E_PMTHL(rs); return;
    case 0x34: E_QSH(rd, rt, sa, q_psllh); return;
    case 0x36: E_QSH(rd, rt, sa, q_psrlh); return;
    case 0x37: E_QSH(rd, rt, sa, q_psrah); return;
    case 0x3C: E_QSH(rd, rt, sa, q_psllw); return;
    case 0x3E: E_QSH(rd, rt, sa, q_psrlw); return;
    case 0x3F: E_QSH(rd, rt, sa, q_psraw); return;
    default: break;
    }
#undef Q3
    unhandled(c, pc, w);
}

static void op_cop1(EeCtx *restrict c, uint32_t pc, uint32_t w)
{
    const uint32_t rs = (w >> 21) & 31, rt = (w >> 16) & 31, rd = (w >> 11) & 31, sa = (w >> 6) & 31;
    switch (rs) {
    case 0: E_MFC1(rt, rd); return;
    case 2: E_CFC1(rt, rd); return;
    case 4: E_MTC1(rt, rd); return;
    case 6: E_CTC1(rt, rd); return;
    case 16:
        switch (w & 63) {
        case 0x00: E_ADD_S(sa, rd, rt); return;
        case 0x01: E_SUB_S(sa, rd, rt); return;
        case 0x02: E_MUL_S(sa, rd, rt); return;
        case 0x03: E_DIV_S(sa, rd, rt); return;
        case 0x04: E_SQRT_S(sa, rt); return;
        case 0x05: E_ABS_S(sa, rd); return;
        case 0x06: E_MOV_S(sa, rd); return;
        case 0x07: E_NEG_S(sa, rd); return;
        case 0x16: E_RSQRT_S(sa, rd, rt); return;
        case 0x18: E_ADDA_S(rd, rt); return;
        case 0x19: E_SUBA_S(rd, rt); return;
        case 0x1A: E_MULA_S(rd, rt); return;
        case 0x1C: E_MADD_S(sa, rd, rt); return;
        case 0x1D: E_MSUB_S(sa, rd, rt); return;
        case 0x1E: E_MADDA_S(rd, rt); return;
        case 0x1F: E_MSUBA_S(rd, rt); return;
        case 0x24: E_CVT_W_S(sa, rd); return;
        case 0x28: E_MAX_S(sa, rd, rt); return;
        case 0x29: E_MIN_S(sa, rd, rt); return;
        case 0x30: E_C_F_S(); return;
        case 0x32: E_C_EQ_S(rd, rt); return;
        case 0x34: E_C_LT_S(rd, rt); return;
        case 0x36: E_C_LE_S(rd, rt); return;
        default: break;
        }
        break;
    case 20:
        if ((w & 63) == 0x20) { E_CVT_S_W(sa, rd); return; }
        break;
    default: break;
    }
    unhandled(c, pc, w);
}

/* VU0 macro mode (recomp_full.py Xlat.vu0): ft = rt, fs = rd, fd = sa. Writes to vf0/vi0 are undone by
   the caller, as the translation leaves them out. */
static void op_cop2(EeCtx *restrict c, uint32_t pc, uint32_t w)
{
    const uint32_t rs = (w >> 21) & 31, rt = (w >> 16) & 31, rd = (w >> 11) & 31, sa = (w >> 6) & 31, fn = w & 63;
    const uint32_t ft = rt, fs = rd, fd = sa, dest = (w >> 21) & 15, fsf = (w >> 21) & 3, ftf = (w >> 23) & 3;
    switch (rs) {
    case 1: E_QMFC2(rt, rd); return;
    case 2: E_CFC2(rt, rd); return;
    case 5: E_QMTC2(rt, rd); return;
    case 6: E_CTC2(rt, rd); return;
    default: break;
    }
    if (!(rs & 0x10)) {
        unhandled(c, pc, w);
        return;
    }
    const uint32_t bc = fn < 0x3C ? (fn & 3) : (w & 3);
    vu_vec *vf = c->vf;
    const float Q = c->vq, I = c->vi_i;
#define S vf[fs].f[k]
#define T vf[ft].f[k]
#define A c->vacc.f[k]
#define B vf[ft].f[bc]
#define VF(e) E_VU(dest, &vf[fd], (e))
#define ACC(e) E_VU(dest, &c->vacc, (e))
    if (fn < 0x3C) {
        switch (fn) {
        case 0x00: case 0x01: case 0x02: case 0x03: VF(S + B); return;
        case 0x04: case 0x05: case 0x06: case 0x07: VF(S - B); return;
        case 0x08: case 0x09: case 0x0A: case 0x0B: VF(A + S * B); return;
        case 0x0C: case 0x0D: case 0x0E: case 0x0F: VF(A - S * B); return;
        case 0x10: case 0x11: case 0x12: case 0x13: VF(vu_max(S, B)); return;
        case 0x14: case 0x15: case 0x16: case 0x17: VF(vu_min(S, B)); return;
        case 0x18: case 0x19: case 0x1A: case 0x1B: VF(S * B); return;
        case 0x1C: VF(S * Q); return;
        case 0x1D: VF(vu_max(S, I)); return;
        case 0x1E: VF(S * I); return;
        case 0x1F: VF(vu_min(S, I)); return;
        case 0x20: VF(S + Q); return;
        case 0x21: VF(A + S * Q); return;
        case 0x22: VF(S + I); return;
        case 0x23: VF(A + S * I); return;
        case 0x24: VF(S - Q); return;
        case 0x25: VF(A - S * Q); return;
        case 0x26: VF(S - I); return;
        case 0x27: VF(A - S * I); return;
        case 0x28: VF(S + T); return;
        case 0x29: VF(A + S * T); return;
        case 0x2A: VF(S * T); return;
        case 0x2B: VF(vu_max(S, T)); return;
        case 0x2C: VF(S - T); return;
        case 0x2D: VF(A - S * T); return;
        case 0x2E: E_VU(dest & 14, &vf[fd], A - vf[fs].f[(k + 1) % 3] * vf[ft].f[(k + 2) % 3]); return;
        case 0x2F: VF(vu_min(S, T)); return;
        case 0x30: E_VIADD(sa, rd, rt); return;
        case 0x31: E_VISUB(sa, rd, rt); return;
        case 0x32: E_VIADDI(rt, rd, (sa & 16) ? (int32_t)sa - 32 : (int32_t)sa); return;
        case 0x34: E_VIAND(sa, rd, rt); return;
        case 0x35: E_VIOR(sa, rd, rt); return;
        case 0x38: gt4s_vcallms(c, ((w >> 6) & 0x7FFFu) * 8u); return;
        case 0x39: gt4s_vcallms(c, c->vi[27] * 8u); return;
        default: unhandled(c, pc, w); return;
        }
    }
    const uint32_t o2 = (sa << 2) | (w & 3);
    static const float sc[4] = {1.0f, 16.0f, 4096.0f, 32768.0f};
    switch (o2) {
    case 0x00: case 0x01: case 0x02: case 0x03: ACC(S + B); return;
    case 0x04: case 0x05: case 0x06: case 0x07: ACC(S - B); return;
    case 0x08: case 0x09: case 0x0A: case 0x0B: ACC(A + S * B); return;
    case 0x0C: case 0x0D: case 0x0E: case 0x0F: ACC(A - S * B); return;
    case 0x10: case 0x11: case 0x12: case 0x13: E_VU(dest, &vf[ft], (float)vf[fs].s[k] / sc[o2 - 0x10]); return;
    case 0x14: case 0x15: case 0x16: case 0x17: E_VUI(dest, &vf[ft], vu_cvtw(vf[fs].f[k] * sc[o2 - 0x14])); return;
    case 0x18: case 0x19: case 0x1A: case 0x1B: ACC(S * B); return;
    case 0x1C: ACC(S * Q); return;
    case 0x1D: E_VU(dest, &vf[ft], __builtin_fabsf(S)); return;
    case 0x1E: ACC(S * I); return;
    case 0x1F: E_VCLIPW(fs, ft); return;
    case 0x20: ACC(S + Q); return;
    case 0x21: ACC(A + S * Q); return;
    case 0x22: ACC(S + I); return;
    case 0x23: ACC(A + S * I); return;
    case 0x24: ACC(S - Q); return;
    case 0x25: ACC(A - S * Q); return;
    case 0x26: ACC(S - I); return;
    case 0x27: ACC(A - S * I); return;
    case 0x28: ACC(S + T); return;
    case 0x29: ACC(A + S * T); return;
    case 0x2A: ACC(S * T); return;
    case 0x2C: ACC(S - T); return;
    case 0x2D: ACC(A - S * T); return;
    case 0x2E: E_VU(dest & 14, &c->vacc, vf[fs].f[(k + 1) % 3] * vf[ft].f[(k + 2) % 3]); return;
    case 0x2F: return; /* vnop */
    case 0x30: E_VMOVE(dest, ft, fs); return;
    case 0x31: E_VMR32(dest, ft, fs); return;
    case 0x34: E_VLQI(dest, ft, fs); return;
    case 0x35: E_VSQI(dest, fs, ft); return;
    case 0x36: E_VLQD(dest, ft, fs); return;
    case 0x37: E_VSQD(dest, fs, ft); return;
    case 0x38: E_VQSET(vu_div(vf[fs].f[fsf], vf[ft].f[ftf])); return;
    case 0x39: E_VQSET(vu_sqrt(vf[ft].f[ftf])); return;
    case 0x3A: E_VQSET(vu_div(vf[fs].f[fsf], vu_sqrt(vf[ft].f[ftf]))); return;
    case 0x3B: return; /* vwaitq */
    case 0x3C: E_VMTIR(ft, fs, fsf); return;
    case 0x3D: E_VMFIR(dest, ft, fs); return;
    case 0x3E: case 0x3F: {
        const int lane = dest == 8 ? 0 : dest == 4 ? 1 : dest == 2 ? 2 : dest == 1 ? 3 : -1;
        if (lane < 0)
            break;
        if (o2 == 0x3E)
            E_VILWR(dest, ft, fs, lane);
        else
            E_VISWR(dest, ft, fs, lane);
        return;
    }
    case 0x40: E_VRNEXT(dest, ft); return;
    case 0x41: E_VRGET(dest, ft); return;
    case 0x42: E_VRINIT(fs, fsf); return;
    case 0x43: E_VRXOR(fs, fsf); return;
    default: break;
    }
#undef S
#undef T
#undef A
#undef B
#undef VF
#undef ACC
    unhandled(c, pc, w);
}

/* one instruction that is not a branch or jump */
static void step(EeCtx *restrict c, uint32_t pc, uint32_t w)
{
    if (!w)
        return;
    const uint32_t op = w >> 26, rs = (w >> 21) & 31, rt = (w >> 16) & 31;
    const uint32_t imm = w & 0xFFFF;
    const int32_t simm = (int16_t)imm;
    const uint32_t ea = (uint32_t)(GP(rs) + (uint64_t)(int64_t)simm);
    switch (op) {
    case 0x00: op_special(c, pc, w); break;
    case 0x01: op_regimm(c, pc, w); break;
    case 0x08: case 0x09: E_ADDIU(rt, rs, simm); break;
    case 0x0A: E_SLTI(rt, rs, simm); break;
    case 0x0B: E_SLTIU(rt, rs, simm); break;
    case 0x0C: E_ANDI(rt, rs, imm); break;
    case 0x0D: E_ORI(rt, rs, imm); break;
    case 0x0E: E_XORI(rt, rs, imm); break;
    case 0x0F: E_LI(rt, SX(imm << 16)); break;
    case 0x10: /* COP0 */
        switch (rs) {
        case 0: if (rt) E_MFC0(rt, (w >> 11) & 31); else (void)gt4s_mfc0(c, (w >> 11) & 31); break;
        case 4: E_MTC0(rt, (w >> 11) & 31); break;
        case 8: case 16: gt4s_cop0(c, pc, w); break;
        default: unhandled(c, pc, w); break;
        }
        break;
    case 0x11: op_cop1(c, pc, w); break;
    case 0x12:
        op_cop2(c, pc, w);
        c->vf[0].u[0] = c->vf[0].u[1] = c->vf[0].u[2] = 0;
        c->vf[0].u[3] = 0x3F800000u;
        c->vi[0] = 0;
        break;
    case 0x18: case 0x19: E_DADDIU(rt, rs, simm); break;
    case 0x1A: GP(rt) = i_ldl(GP(rt), ea); break;
    case 0x1B: GP(rt) = i_ldr(GP(rt), ea); break;
    case 0x1C: op_mmi(c, pc, w); break;
    case 0x1E: { ee_q q; __builtin_memcpy(&q, ip_mem(ea & QMASK), 16); c->gpr[rt] = q; break; }
    case 0x1F: { ee_q q = c->gpr[rt]; __builtin_memcpy(ip_mem(ea & QMASK), &q, 16); ip_stored(ea & QMASK, 16); break; }
    case 0x20: GP(rt) = (uint64_t)(int64_t)*(volatile int8_t *)ip_mem(ea); break;
    case 0x21: GP(rt) = (uint64_t)(int64_t)*(volatile int16_t *)ip_mem(ea); break;
    case 0x22: GP(rt) = i_lwl(GP(rt), ea); break;
    case 0x23: GP(rt) = SX(*(volatile int32_t *)ip_mem(ea)); break;
    case 0x24: GP(rt) = *(volatile uint8_t *)ip_mem(ea); break;
    case 0x25: GP(rt) = *(volatile uint16_t *)ip_mem(ea); break;
    case 0x26: GP(rt) = i_lwr(GP(rt), ea); break;
    case 0x27: GP(rt) = *(volatile uint32_t *)ip_mem(ea); break;
    case 0x28: *(uint8_t *)ip_mem(ea) = (uint8_t)GP(rt); ip_stored(ea, 1); break;
    case 0x29: *(uint16_t *)ip_mem(ea) = (uint16_t)GP(rt); ip_stored(ea, 2); break;
    case 0x2A: i_swl(GP(rt), ea); ip_stored(ea & ~3u, 4); break;
    case 0x2B:
        *(volatile uint32_t *)ip_mem(ea) = (uint32_t)GP(rt);
        ip_stored(ea, 4);
        if ((ea & 0x1FFFFC00u) == 0x10003800u || (ea & 0x1FFFFFF0u) == 0x10008000u)
            gt4s_io_store(c, ea & 0x1FFFFFFFu);
        break;
    case 0x2C: i_sdl(GP(rt), ea); ip_stored(ea & ~7u, 8); break;
    case 0x2D: i_sdr(GP(rt), ea); ip_stored(ea & ~7u, 8); break;
    case 0x2E: i_swr(GP(rt), ea); ip_stored(ea & ~3u, 4); break;
    case 0x2F: case 0x33: break; /* cache, pref */
    case 0x31: c->f[rt] = *(volatile uint32_t *)ip_mem(ea); break;
    case 0x36: { vu_vec q; __builtin_memcpy(&q, ip_mem(ea & QMASK), 16); if (rt) c->vf[rt] = q; break; }
    case 0x37: GP(rt) = *(volatile uint64_t *)ip_mem(ea); break;
    case 0x39: *(uint32_t *)ip_mem(ea) = c->f[rt]; ip_stored(ea, 4); break;
    case 0x3E: { vu_vec q = c->vf[rt]; __builtin_memcpy(ip_mem(ea & QMASK), &q, 16); ip_stored(ea & QMASK, 16); break; }
    case 0x3F: *(uint64_t *)ip_mem(ea) = GP(rt); ip_stored(ea, 8); break;
    default: unhandled(c, pc, w); break;
    }
    c->gpr[0].d[0] = c->gpr[0].d[1] = 0;
}

/* ------------------------------------------------------------------------------------ control flow */

/* branch condition of w (taken?), and whether it is a likely / linking branch; -1 if w is no branch */
static int branch(EeCtx *restrict c, uint32_t w, int *likely, int *link)
{
    const uint32_t op = w >> 26, rs = (w >> 21) & 31, rt = (w >> 16) & 31;
    *likely = *link = 0;
    switch (op) {
    case 0x01:
        switch (rt) {
        case 0x00: return S64(rs) < 0;
        case 0x01: return S64(rs) >= 0;
        case 0x02: *likely = 1; return S64(rs) < 0;
        case 0x03: *likely = 1; return S64(rs) >= 0;
        case 0x10: *link = 1; return S64(rs) < 0;
        case 0x11: *link = 1; return S64(rs) >= 0;
        case 0x12: *link = *likely = 1; return S64(rs) < 0;
        case 0x13: *link = *likely = 1; return S64(rs) >= 0;
        default: return -1;
        }
    case 0x04: return GP(rs) == GP(rt);
    case 0x05: return GP(rs) != GP(rt);
    case 0x06: return S64(rs) <= 0;
    case 0x07: return S64(rs) > 0;
    case 0x14: *likely = 1; return GP(rs) == GP(rt);
    case 0x15: *likely = 1; return GP(rs) != GP(rt);
    case 0x16: *likely = 1; return S64(rs) <= 0;
    case 0x17: *likely = 1; return S64(rs) > 0;
    case 0x11: case 0x12:
        if (rs != 8 || rt > 3)
            return -1;
        *likely = rt >> 1;
        {
            const uint32_t cond = op == 0x11 ? c->fpcond : c->vu0_busy;
            return (rt & 1) ? cond != 0 : cond == 0;
        }
    default: return -1;
    }
}

/* the delay slot at pc: 0, or 1 if it ended the function (a trap) */
static int slot(EeCtx *restrict c, uint32_t pc)
{
    const uint32_t w = ip_fetch(pc);
    int likely, link;
    const uint32_t op = w >> 26;
    if (w && (op == 2 || op == 3 || (op == 0 && ((w & 63) == 8 || (w & 63) == 9)) || branch(c, w, &likely, &link) >= 0)) {
        gt4s_unhandled(c, pc, w); /* a branch in a delay slot */
        return 1;
    }
    if (op == 0 && (w & 63) == 0x0D) { /* `beql rX, $zero; break`: the divide-by-zero trap */
        gt4s_trap(c, pc, w);
        return 1;
    }
    step(c, pc, w);
    return 0;
}

/* Run the guest code at pc as a function: until it jumps to the return address it was called with.
   A jump to a translated function that is not the interpreted one's own code becomes a call of that
   translation, which returns where this function would. */
void gt4s_interp(EeCtx *c, uint32_t pc)
{
    /* kept in memory: a longjmp to a setjmp this frame called lands here with the registers lost */
    volatile uint32_t v_pc = 0, v_ret = G32(31);
    volatile int32_t v_home = fn_at(pc);
    uint32_t ret = v_ret;
    int32_t home = v_home;
    const uint32_t entry = pc;
    uint32_t back = 0;
    uint64_t n = 0;
    for (;;) {
        const uint32_t w = ip_fetch(pc);
        const uint32_t op = w >> 26;
        uint32_t t;
        if (++n == 1000000u) {
            prof_add(entry, n);
            n = 0;
        }
        if (op == 0x02 || op == 0x03) { /* j, jal */
            t = ((pc + 4) & 0xF0000000u) | ((w & 0x03FFFFFFu) << 2);
            if (op == 0x03)
                GP(31) = pc + 8;
            if (slot(c, pc + 4))
                break;
            if (op == 0x03)
                goto do_call;
            goto do_jump;
        }
        if (op == 0x00 && ((w & 63) == 0x08 || (w & 63) == 0x09)) { /* jr, jalr */
            const uint32_t rd = (w >> 11) & 31;
            t = G32((w >> 21) & 31);
            if ((w & 63) == 0x09) {
                if (rd)
                    GP(rd) = pc + 8;
                if (slot(c, pc + 4))
                    break;
                goto do_call;
            }
            if (slot(c, pc + 4))
                break;
            if (t == ret)
                break;
            goto do_jump;
        }
        if (op == 0x00 && (w & 63) == 0x0D) { /* break */
            gt4s_trap(c, pc, w);
            break;
        }
        if (op == 0x10 && ((w >> 21) & 31) == 16 && (w & 63) == 0x18) { /* eret */
            gt4s_cop0(c, pc, w);
            break;
        }
        {
            int likely, link;
            const int taken = branch(c, w, &likely, &link);
            if (taken < 0) {
                step(c, pc, w);
                pc += 4;
                continue;
            }
            t = pc + 4 + ((uint32_t)(int32_t)(int16_t)(w & 0xFFFF) << 2);
            if (link)
                GP(31) = pc + 8;
            if (likely && !taken) {
                pc += 8;
                continue;
            }
            if (slot(c, pc + 4))
                break;
            if (!taken) {
                pc += 8;
                continue;
            }
            if (link)
                goto do_call;
            if (t <= pc && !(++back & 63))
                gt4s_spin(c);
            pc = t;
            continue;
        }
    do_jump: {
        gt4s_fn f = gt4s_find(t);
        if (f && (home < 0 || t < gt4s_fnrange[home].lo || t >= gt4s_fnrange[home].hi)) {
            f(c);
            break;
        }
        if (!executable(t))
            gt4s_fatal("interpreted code jumped to an address that holds no code", pc, t);
        if (t <= pc && !(++back & 63))
            gt4s_spin(c);
        pc = t;
        continue;
    }
    do_call: {
        gt4s_fn f = gt4s_find(t);
        if (f && t == gt4s_setjmp_addr) {
            /* as the translation calls setjmp (recomp_full.py SETJMP_ADDRS): the host buffer is taken in
               this frame, which stays live as long as the guest's jmp_buf can be used */
            const uint32_t jb = G32(4);
            v_pc = pc + 8;
            f(c);
            if (__builtin_setjmp(gt4s_sj_buf(jb))) {
                __asm__ volatile("" ::: "memory");
                pc = v_pc;
                ret = v_ret;
                home = v_home;
                continue;
            }
        } else if (f)
            f(c);
        else
            gt4s_call_miss(c, t);
        pc += 8;
    }
    }
    prof_add(entry, n);
}

/* gt4s_call_miss / gt4s_bad_jump (rt/specii_rt.c): code with no translation. 1 when it was interpreted. */
int gt4s_interp_miss(EeCtx *c, uint32_t target)
{
    if (!executable(target))
        return 0;
    gt4s_interp(c, target);
    return 1;
}

uint64_t gt4s_interp_count(void) { return __atomic_load_n(&g_icount, __ATOMIC_RELAXED); }
uint32_t gt4s_interp_dirty(void) { return g_dirty_n; }
