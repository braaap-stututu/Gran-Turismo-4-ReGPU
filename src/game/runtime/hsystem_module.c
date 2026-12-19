/* HSystemModule::Get (0x316EA8): builds the script "system" module. Missing from the decomp;
   written from the original's call sequence. Strings are libstdc++ v2 reps {len, cap, ref, sel}
   placed before the chars, with the shared empty rep at 0x659FA8. */
typedef struct { int len, cap, ref, sel; } Rep;
typedef struct { const char *name; } Alloc;

extern Rep g_empty_rep __asm__("_D_00659FA8");
char *g_5C2560(Rep *r) __asm__("_func_005C2560");
int g_57F260(const char *s) __asm__("_func_0057F260");
void *g_5C2630(void *s, int pos, int n, const char *lit, int len) __asm__("_func_005C2630");
Alloc *g_5C11A8(void) __asm__("_func_005C11A8");
void g_326798(void *p, int size, int align, const char *name) __asm__("_func_00326798");
void g_2ECDE0(void *o) __asm__("_func_002ECDE0");
void g_306D98(void *o, void *name) __asm__("_func_00306D98");
void g_2ECE20(void *o, int v) __asm__("_func_002ECE20");
void g_306800(int h, void *sym, void *v) __asm__("_func_00306800");
void g_2ED5C0(void *o, int f) __asm__("_func_002ED5C0");
void g_2EFBF0(void *o) __asm__("_func_002EFBF0");
void g_314B20(void *o, void *s) __asm__("_func_00314B20");
void g_2EEEB0(void *o, int a, void *b) __asm__("_func_002EEEB0");
void g_309378(void *o, int f) __asm__("_func_00309378");
void g_312318(void *o, int f) __asm__("_func_00312318");
void g_316E18(void *o) __asm__("_func_00316E18");
void g_306938(int h, void *name, void *v) __asm__("_func_00306938");
void g_3068A8(int h, void *name, void *fn) __asm__("_func_003068A8");
void g_317C80(void *o) __asm__("_func_00317C80");
void g_306638(void *o, int h, void *v) __asm__("_func_00306638");
void g_323B60(void *o, int f) __asm__("_func_00323B60");
void g_3041B8(void *o, int f) __asm__("_func_003041B8");
void g_3041A0(void *dst, void *src) __asm__("_func_003041A0");
void g_2EA590(void *o, int f) __asm__("_func_002EA590");
extern char fn_exit[] __asm__("_func_00316DF8");
extern char fn_debug[] __asm__("_func_00316E08");
extern char fn_dump[] __asm__("_func_00316E10");
void *game_316EA8(int *ret) __asm__("_func_00316EA8");

#define LIT(a) ((const char *)(a))

static void str_init(char **s, const char *lit) {
    Rep *r = &g_empty_rep;
    if (r->sel) *s = g_5C2560(r);
    else { r->ref++; *s = (char *)(r + 1); }
    g_5C2630(s, 0, -1, lit, g_57F260(lit));
}

static void str_release(char **s) {
    Rep *q = (Rep *)(*s - 0x10);
    if (--q->ref == 0) g_326798(q, q->cap + 0x10, 4, g_5C11A8()->name);
}

void *game_316EA8(int *ret) {
    int env[4], mod[4], plat[4], v30[4], v40[4], home[4], v80[4];
    char *s50, *s70;
    g_2ECDE0(env);
    g_306D98(mod, (void *)0x840AE8);
    g_2ECE20(plat, env[0]);
    g_306800(mod[0], (void *)0x840AD0, plat);
    g_2ED5C0(plat, 2);
    g_2EFBF0(plat);
    str_init(&s50, LIT(0x69E1E8));
    g_314B20(v40, &s50);
    g_2EEEB0(v30, plat[0], v40);
    g_309378(v30, 2);
    g_312318(v40, 2);
    str_release(&s50);
    g_306800(mod[0], (void *)0x840AD8, plat);
    str_init(&s70, LIT(0x69E1F0));          /* "playstation" */
    g_314B20(v30, &s70);
    str_release(&s70);
    g_316E18(&s70);
    g_314B20(home, &s70);
    str_release(&s70);
    str_init(&s70, LIT(0x69E200)); g_306938(mod[0], &s70, v30); str_release(&s70);   /* PLATFORM */
    str_init(&s70, LIT(0x69E210)); g_306938(mod[0], &s70, home); str_release(&s70);  /* HOME */
    str_init(&s70, LIT(0x69E218)); g_3068A8(mod[0], &s70, fn_exit); str_release(&s70);
    str_init(&s70, LIT(0x69E220)); g_3068A8(mod[0], &s70, fn_debug); str_release(&s70);
    str_init(&s70, LIT(0x69E230)); g_3068A8(mod[0], &s70, fn_dump); str_release(&s70);
    g_317C80(v80);
    {
        int tmp[4];
        g_306638(tmp, mod[0], v80);
        g_323B60(tmp, 2);
    }
    g_3041B8(v80, 2);
    g_3041A0(ret, mod);
    g_312318(home, 2);
    g_312318(v30, 2);
    g_2ED5C0(plat, 2);
    g_3041B8(mod, 2);
    g_2EA590(env, 2);
    return ret;
}

/* 0x306D98: makes a plain module object (0x2C bytes) for a symbol id and wraps it in a handle. */
int g_326750(int size, int align, const char *name) __asm__("_func_00326750");
void g_305270(int self, void *id) __asm__("_func_00305270");
void g_309348(void *out, void *obj) __asm__("_func_00309348");
void game_306D98(void *out, void *id) __asm__("_func_00306D98");

void game_306D98(void *out, void *id) {
    int obj = g_326750(0x2C, 4, LIT(0x69DC80));
    g_305270(obj, id);
    g_309348(out, &obj);
}

/* 0x5EEDE0: map<unsigned, T>::find. Map is {?, header}; node {color, parent, left, right, key}. */
char *game_5EEDE0(char *map, const unsigned *key) __asm__("_func_005EEDE0");

char *game_5EEDE0(char *map, const unsigned *key) {
    char *head = *(char **)(map + 4), *y = head, *x = *(char **)(head + 4);
    while (x) {
        if (*(unsigned *)(x + 0x10) < *key) x = *(char **)(x + 0xC);
        else { y = x; x = *(char **)(x + 8); }
    }
    if (y == head || *key < *(unsigned *)(y + 0x10)) return head;
    return y;
}

/* hCode::read (0x2F4A10): loads compiled script code from a stream. Layout: symbol vector
   {start, finish, eos} at +0x14, two ints at +0x24/+0x28, instruction vector at +0x30. */
void g_2FFA40(void *in, char **s) __asm__("_func_002FFA40");
void g_2FF998(void *in, int *v) __asm__("_func_002FF998");
void g_2FF7E8(void *in, void *buf, int n) __asm__("_func_002FF7E8");
void g_5EDE90(void *vec, int *pos, int n, int *val) __asm__("_func_005EDE90");
int g_3166B8(char **s) __asm__("_func_003166B8");
void g_2F4988(char *self) __asm__("_func_002F4988");
Alloc *g_5EE2B0(void) __asm__("_func_005EE2B0");
void g_5A47D4(void *d, const void *s, unsigned n) __asm__("_func_005A47D4");
void g_2FB218(int *h, int op) __asm__("_func_002FB218");
void g_2F4900(char *self, int inst) __asm__("_func_002F4900");
void g_2FB1C0(int *h, int f) __asm__("_func_002FB1C0");
void game_2F4A10(char *self, void *in) __asm__("_func_002F4A10");

void game_2F4A10(char *self, void *in) {
    char *str;
    int n, tmp = 0, i;
    unsigned char hdr[8];
    Rep *r = &g_empty_rep;
    if (r->sel) str = g_5C2560(r);
    else { r->ref++; str = (char *)(r + 1); }
    g_2FFA40(in, &str);
    g_2FF998(in, &n);
    {
        int **sv = (int **)(self + 0x14);       /* start, finish, eos */
        int size = (int)(sv[1] - sv[0]);
        if (n < size) sv[1] = sv[0] + n;
        else g_5EDE90(self + 0x10, sv[1], n - size, &tmp);
        for (i = 0; i < n; i++) {
            g_2FFA40(in, &str);
            tmp = g_3166B8(&str);
            (*(int **)(self + 0x14))[i] = tmp;
        }
    }
    g_2FF998(in, (int *)(self + 0x24));
    g_2FF998(in, (int *)(self + 0x28));
    g_2FF998(in, &n);
    g_2F4988(self);
    {
        int **iv = (int **)(self + 0x30);
        if ((int)(iv[2] - iv[0]) < n) {
            int bytes = (int)((char *)iv[1] - (char *)iv[0]);
            int *mem = (int *)g_326750(n * 4, 4, g_5EE2B0()->name);
            g_5A47D4(mem, iv[0], bytes);
            if (iv[0]) g_326798(iv[0], (int)(iv[2] - iv[0]) * 4, 4, g_5EE2B0()->name);
            iv[2] = mem + n;
            iv[1] = (int *)((char *)mem + bytes);
            iv[0] = mem;
        }
    }
    for (i = 0; i < n; i++) {
        char *obj, *vt;
        g_2FF7E8(in, hdr, 5);
        g_2FB218(&tmp, hdr[4]);
        obj = (char *)tmp;
        vt = *(char **)(obj + 4) + 0x50;
        ((void (*)(char *, void *))*(void **)(vt + 4))(obj + *(short *)vt, in);
        g_2F4900(self, tmp);
        g_2FB1C0(&tmp, 2);
    }
    str_release(&str);
}

/* 0x2FF998: HIO >> int. */
int g_2FF870(void *in) __asm__("_func_002FF870");
void *game_2FF998(void *in, int *v) __asm__("_func_002FF998");
void *game_2FF998(void *in, int *v) { *v = g_2FF870(in); return in; }

/* 0x30F740 / 0x30F808: vector<4-byte> copy constructor and destructor (allocator name from 5DBC00). */
Alloc *g_5DBC00(void) __asm__("_func_005DBC00");
int *g_5EDCF0(int *b, int *e, int *d) __asm__("_func_005EDCF0");
void g_5C1628(void *p) __asm__("_func_005C1628");
void game_30F740(int **self, int **src) __asm__("_func_0030F740");
void game_30F808(int **self, int flags) __asm__("_func_0030F808");
void game_30F740(int **self, int **src)
{
    /* {alloc, start, finish, eos} */
    int bytes = (int)((char *)src[2] - (char *)src[1]);
    int *mem;
    self[1] = self[2] = self[3] = 0;
    mem = (int *)g_326750(bytes, 4, g_5DBC00()->name);
    self[1] = mem;
    self[3] = (int *)((char *)mem + bytes);
    self[2] = mem;
    self[2] = g_5EDCF0(src[1], src[2], mem);
}
void game_30F808(int **self, int flags)
{
    int *s = self[1];
    if (s) g_326798(s, (int)(self[3] - s) * 4, 4, g_5DBC00()->name);
    if (flags & 1) g_5C1628(self);
}

/* 0x2127E8: MManager registers a class: casts the class object to the manager type 0x82B4E0,
   names the instance after the class (virtual +0x190) and inserts {name, handle} into the
   map at +0x10. */
void g_2556B0(int *h) __asm__("_func_002556B0");
void g_30ADA0(int cls, int *out, void *type, int a, int b) __asm__("_func_0030ADA0");
const char *g_305570(int obj) __asm__("_func_00305570");
void g_2550A0(int *dst, int *src) __asm__("_func_002550A0");
void g_5D8BE8(void *ret, void *map, void *pair) __asm__("_func_005D8BE8");
void g_2550B8(int *h, int f) __asm__("_func_002550B8");
void game_2127E8(char *self, int *cls) __asm__("_func_002127E8");
void game_2127E8(char *self, int *cls)
{
    int h, pair[2], res[4];
    char *str;
    g_2556B0(&h);
    g_30ADA0(*cls, &h, (void *)0x82B4E0, 0, 0);
    if (h) {
        char *obj = (char *)h, *vt = *(char **)(obj + 4) + 0x190;
        str_init(&str, g_305570(*cls));
        ((void (*)(char *, char **))*(void **)(vt + 4))(obj + *(short *)vt, &str);
        str_release(&str);
        str_init(&str, g_305570(h));
        {
            Rep *r = (Rep *)(str - 0x10);
            pair[0] = r->sel ? (int)g_5C2560(r) : (r->ref++, (int)str);
        }
        g_2550A0(&pair[1], &h);
        g_5D8BE8(res, self + 0x10, pair);
        g_2550B8(&pair[1], 2);
        str_release((char **)&pair[0]);
        str_release(&str);
    }
    g_2550B8(&h, 2);
}

/* 0x5D8BE8: map<string, Handle>::insert_unique(value) -> pair<iterator, bool> in ret.
   Tree {alloc, header, count}; node {color (0 = red), parent, left, right, value at +0x10}. */
int g_5C2A50(const void *a, const void *b, int pos, int n) __asm__("_func_005C2A50");
void g_5D9548(int *ret, void *tree, char *x, char *y, const void *v) __asm__("_func_005D9548");
int *game_5D8BE8(int *ret, char *tree, const void *v) __asm__("_func_005D8BE8");
#define N(p, o) (*(char **)((p) + (o)))
int *game_5D8BE8(int *ret, char *tree, const void *v)
{
    char *head = N(tree, 4), *y = head, *x = N(head, 4), *j;
    int comp = 1, it;
    while (x) {
        y = x;
        comp = g_5C2A50(v, x + 0x10, 0, -1) < 0;
        x = comp ? N(x, 8) : N(x, 0xC);
    }
    j = y;
    if (comp) {
        if (j == N(head, 8)) goto insert;
        /* --j */
        if (*(int *)j == 0 && N(N(j, 4), 4) == j) j = N(j, 0xC);
        else if (N(j, 8)) { j = N(j, 8); while (N(j, 0xC)) j = N(j, 0xC); }
        else { char *p = N(j, 4); while (j == N(p, 8)) { j = p; p = N(p, 4); } j = p; }
    }
    if (g_5C2A50(j + 0x10, v, 0, -1) < 0) goto insert;
    ret[0] = (int)j; ret[1] = 0;
    return ret;
insert:
    g_5D9548(&it, tree, x, y, v);
    ret[0] = it; ret[1] = 1;
    return ret;
}
#undef N

/* 0x57D1F0: cosf. (Its rotation caller 0x24BEF8 puts this result on the matrix diagonal;
   PCSX2's RAM shows the map cursor's -22.5 degree matrix as cos 0.924 there.) */
/* GT4 port: the trig below is the EE code transcribed with the EE FPU's own arithmetic
   (ee_float.c): physics reads it, and replays only reproduce the cars' paths bit for bit. */
unsigned gt4_ee_add(unsigned, unsigned), gt4_ee_sub(unsigned, unsigned), gt4_ee_mul(unsigned, unsigned),
    gt4_ee_div(unsigned, unsigned), gt4_ee_cvtsw(int);
static unsigned trig_bits(float f) { union { float f; unsigned u; } v; v.f = f; return v.u; }
static float trig_float(unsigned u) { union { float f; unsigned u; } v; v.u = u; return v.f; }
/* cvt.w.s: truncate, saturate; exponent 0 is zero */
static int trig_cvtws(unsigned x)
{
    const unsigned e = (x >> 23) & 0xFF;
    if (!e) return 0;
    if (e >= 158) return (x >> 31) ? (int)0x80000000 : 0x7FFFFFFF;
    return (int)trig_float(x);
}
/* the shared odd polynomial: r (reduced, sign applied) -> r - r^3/6 + r^5/120 - r^7/5040 + r^9/362880,
   accumulated as 0x57D1F0 / 0x57D2B8 do (adda, madda x3, madd) */
static unsigned trig_poly_slow(unsigned r, unsigned sgn)
{
    const unsigned r2 = gt4_ee_mul(r, r);
    r = gt4_ee_mul(r, sgn);
    const unsigned r4 = gt4_ee_mul(r2, r2);
    const unsigned r3 = gt4_ee_mul(r2, r);
    unsigned acc = gt4_ee_add(r, 0);
    const unsigned r5 = gt4_ee_mul(r4, r);
    const unsigned r7 = gt4_ee_mul(r4, r3);
    acc = gt4_ee_add(acc, gt4_ee_mul(0xBE2AAAA4u, r3));
    const unsigned r9 = gt4_ee_mul(r5, r4);
    acc = gt4_ee_add(acc, gt4_ee_mul(0x3C08873Eu, r5));
    acc = gt4_ee_add(acc, gt4_ee_mul(0xB94FB21Fu, r7));
    return gt4_ee_add(acc, gt4_ee_mul(0x362E9C14u, r9));
}
static float ee_cos_slow(float xf)
{
    const unsigned x = trig_bits(xf);
    const int q = trig_cvtws(gt4_ee_mul(x, 0x3EA2F983u));
    const unsigned neg = (x >> 31) & 1;
    const unsigned pi = gt4_ee_add(0x3FC90FDBu, 0x3FC90FDBu);
    const unsigned acc = gt4_ee_sub(x, 0x3FC90FDBu);
    const int qq = q - (int)neg;
    const unsigned sgn = ((neg ^ (~(unsigned)q & 1)) << 31) | 0x3F800000u;
    const unsigned r = gt4_ee_sub(acc, gt4_ee_mul(gt4_ee_cvtsw(qq), pi));
    return trig_float(trig_poly_slow(r, sgn));
}
static float ee_sin_slow(float xf)
{
    const unsigned x = trig_bits(xf);
    const unsigned x4 = gt4_ee_add(x, 0x3FC90FDBu);
    const unsigned pi = gt4_ee_add(0x3FC90FDBu, 0x3FC90FDBu);
    const int q = trig_cvtws(gt4_ee_mul(x4, 0x3EA2F983u));
    const unsigned neg = (x4 >> 31) & 1;
    const unsigned acc = gt4_ee_add(x, 0);
    const int qq = q - (int)neg;
    const unsigned sgn = ((neg ^ ((unsigned)q & 1)) << 31) | 0x3F800000u;
    const unsigned r = gt4_ee_sub(acc, gt4_ee_mul(gt4_ee_cvtsw(qq), pi));
    return trig_float(trig_poly_slow(r, sgn));
}
/* The fast path below gives the same bits as the step-by-step code above (checked on every
   input for sin and cos); the step-by-step code stays for zero, |x| >= 256 and the rare
   values next to a quadrant boundary. */
typedef unsigned u32;
typedef unsigned long long u64;
unsigned long long gt4_ee_mul_mant(unsigned, unsigned);
/* mul.s of two positive normal values whose product cannot leave the exponent range */
static inline u32 tp_mul(u32 x, u32 y)
{
    const u32 a = (x & 0x7FFFFFu) | 0x800000u, b = (y & 0x7FFFFFu) | 0x800000u;
    u64 p = (u64)a * b;
    /* the Booth correction (2^15 at most) reaches bit 23 only through a borrow: bits 15..22 clear */
    if (__builtin_expect(!((u32)p & 0x7F8000u), 0) && (b & 0xFFFFu)) p = gt4_ee_mul_mant(a, b);
    const u32 hi = (u32)(p >> 32), top = hi >> 15;
    const u32 m = ((hi << 9) | ((u32)p >> 23)) >> top;
    return (((x >> 23) + (y >> 23) + top - 128) << 23) + m;
}

/* add.s (sub = 1) of positive normal x >= y; the sum stays positive and in range */
static inline u32 tp_add(u32 x, u32 y, u32 sub)
{
    const u32 ex = x >> 23, d = ex - (y >> 23);
    if (d > 24) return x;
    const u32 t = ((((y & 0x7FFFFFu) | 0x800000u) & ((0xFFFFFFFFu << d) >> 1)) << 6) >> d;
    const u32 am = (((x & 0x7FFFFFu) | 0x800000u) << 6) + ((t ^ (0u - sub)) + sub);
    const u32 lz = (u32)__builtin_clz(am);
    return ((ex + 1 - lz) << 23) + ((am << lz) >> 8);
}

/* the odd polynomial of 0x57D1F0 / 0x57D2B8, on |r| (the arithmetic is sign-symmetric):
   for 2^-11 <= |r| < 2 every product is a normal number, every term is smaller than the
   running sum and the sum keeps r's sign; anything else takes the step-by-step path */
static unsigned trig_poly(unsigned r, unsigned sgn)
{
    const u32 er = (r >> 23) & 0xFF;
    if (__builtin_expect(er - 116u > 11u, 0))
    {
        if (!er) return 0; /* r = +-0: every term is zero, the sum +0 */
        return trig_poly_slow(r, sgn);
    }
    const u32 s = (r ^ sgn) & 0x80000000u;
    r &= 0x7FFFFFFFu;
    const u32 r2 = tp_mul(r, r);
    const u32 r4 = tp_mul(r2, r2);
    const u32 r3 = tp_mul(r2, r);
    const u32 r5 = tp_mul(r4, r);
    const u32 r7 = tp_mul(r4, r3);
    u32 acc = tp_add(r, tp_mul(0x3E2AAAA4u, r3), 1);
    const u32 r9 = tp_mul(r5, r4);
    acc = tp_add(acc, tp_mul(0x3C08873Eu, r5), 0);
    acc = tp_add(acc, tp_mul(0x394FB21Fu, r7), 1);
    return s | tp_add(acc, tp_mul(0x362E9C14u, r9), 0);
}
/* k * pi as mul.s gives it (k an integer converted by cvt.s.w), k = 0..82. The multiplier's
   correction makes k = 1 end in ...DA, not ...DB. */
static const u32 trig_kpi[83] = {
    0x00000000, 0x40490FDA, 0x40C90FDA, 0x4116CBE4, 0x41490FDA, 0x417B53D1,
    0x4196CBE4, 0x41AFEDDF, 0x41C90FDA, 0x41E231D6, 0x41FB53D1, 0x420A3AE6,
    0x4216CBE4, 0x42235CE1, 0x422FEDDF, 0x423C7EDD, 0x42490FDA, 0x4255A0D8,
    0x426231D6, 0x426EC2D4, 0x427B53D1, 0x4283F267, 0x428A3AE6, 0x42908365,
    0x4296CBE4, 0x429D1463, 0x42A35CE1, 0x42A9A560, 0x42AFEDDF, 0x42B6365E,
    0x42BC7EDD, 0x42C2C75C, 0x42C90FDA, 0x42CF5859, 0x42D5A0D8, 0x42DBE957,
    0x42E231D6, 0x42E87A55, 0x42EEC2D4, 0x42F50B52, 0x42FB53D1, 0x4300CE28,
    0x4303F267, 0x430716A7, 0x430A3AE6, 0x430D5F25, 0x43108365, 0x4313A7A4,
    0x4316CBE4, 0x4319F023, 0x431D1463, 0x432038A2, 0x43235CE1, 0x43268121,
    0x4329A560, 0x432CC9A0, 0x432FEDDF, 0x4333121F, 0x4336365E, 0x43395A9D,
    0x433C7EDD, 0x433FA31C, 0x4342C75C, 0x4345EB9B, 0x43490FDA, 0x434C341A,
    0x434F5859, 0x43527C99, 0x4355A0D8, 0x4358C518, 0x435BE957, 0x435F0D96,
    0x436231D6, 0x43655615, 0x43687A55, 0x436B9E94, 0x436EC2D4, 0x4371E713,
    0x43750B52, 0x43782F92, 0x437B53D1, 0x437E7811, 0x4380CE28,
};

/* floor(F) for F = (x + bias) / pi as the EE computes it (x + bias, times 1/pi, truncated), for
   a normal x below 256 in magnitude: done on integers (x in 2^-23 units, 1/pi as 0xA2F983 * 2^-25).
   The EE result is within 2^-14 of F here, so unless F is within 2^-12 of an integer both agree. */
static inline int trig_floor(u32 x, long long bias, int *qq, long long *f)
{
    const u32 e = (x >> 23) & 0xFF, m = (x & 0x7FFFFFu) | 0x800000u;
    const long long xi = e >= 127 ? (long long)m << (e - 127) : (long long)(m >> (127 - e < 31 ? 127 - e : 31));
    const long long p = ((x >> 31 ? -xi : xi) + bias) * 0xA2F983;
    if (((unsigned long long)(p + (1LL << 36)) & ((1ULL << 48) - 1)) < (1ULL << 37))
        return 0;
    *qq = (int)(p >> 48);
    *f = p;
    return 1;
}
static inline u32 trig_kpi_s(int qq) { return trig_kpi[qq < 0 ? -qq : qq] | ((u32)qq & 0x80000000u); }

static float ee_sin(float xf)
{
    const u32 x = trig_bits(xf), e = (x >> 23) & 0xFF;
    int qq;
    long long f;
    if (__builtin_expect(e - 1u > 133u, 0)) /* 0 and |x| >= 256 */
    {
        if (!e) return 0.0f; /* x4 = pi/2, q = 0, r = 0: +0 */
        return ee_sin_slow(xf);
    }
    if (!trig_floor(x, 0xC90FDB, &qq, &f)) return ee_sin_slow(xf);
    const u32 neg = f < 0, q = (u32)qq + neg;
    const u32 sgn = ((neg ^ (q & 1)) << 31) | 0x3F800000u;
    const u32 r = qq ? gt4_ee_sub(x, trig_kpi_s(qq)) : x;
    return trig_float(trig_poly(r, sgn));
}
static float ee_cos(float xf)
{
    const u32 x = trig_bits(xf), e = (x >> 23) & 0xFF;
    int qq;
    long long f;
    if (__builtin_expect(e - 1u > 133u, 0)) return ee_cos_slow(xf); /* 0 and |x| >= 256 */
    const u32 neg = x >> 31;
    if (e < 127) qq = -(int)neg; /* |x| < 1: q = 0 */
    else if (!trig_floor(x, 0, &qq, &f)) return ee_cos_slow(xf);
    const u32 q = (u32)qq + neg;
    const u32 sgn = ((neg ^ (~q & 1)) << 31) | 0x3F800000u;
    const u32 acc = gt4_ee_sub(x, 0x3FC90FDBu);
    const u32 r = qq ? gt4_ee_sub(acc, trig_kpi_s(qq)) : acc;
    return trig_float(trig_poly(r, sgn));
}
static float ee_tan(float xf)
{
    unsigned x = trig_bits(xf);
    int odd = 0;
    if ((x & 0x7FFFFFFFu) > 0x3F490FDBu && ((x >> 23) & 0xFF)) /* c.lt.s pi/4, |x| */
    {
        const unsigned half = (x >> 31) ? 0xBF000000u : 0x3F000000u;
        const int q = trig_cvtws(gt4_ee_add(gt4_ee_mul(x, 0x3F22F983u), half));
        odd = q & 1;
        x = gt4_ee_sub(x, gt4_ee_mul(gt4_ee_cvtsw(q), 0x3FC90FDBu));
    }
    const unsigned r2 = gt4_ee_mul(x, x);
    const unsigned r4 = gt4_ee_mul(r2, r2);
    const unsigned r3 = gt4_ee_mul(r2, x);
    unsigned acc = gt4_ee_add(0x3F800000u, 0);
    acc = gt4_ee_add(acc, gt4_ee_mul(0xBEE38E39u, r2));
    const unsigned r5 = gt4_ee_mul(r4, x);
    unsigned den = gt4_ee_add(acc, gt4_ee_mul(0x3C820821u, r4));
    acc = gt4_ee_add(x, 0);
    acc = gt4_ee_add(acc, gt4_ee_mul(0xBDE38E39u, r3));
    const unsigned num = gt4_ee_add(acc, gt4_ee_mul(0x3A8AB356u, r5));
    if (odd)
        return trig_float(gt4_ee_div(den ^ 0x80000000u, num));
    return trig_float(gt4_ee_div(num, den));
}

float game_57D1F0(float x) __asm__("_func_0057D1F0");
float game_57D1F0(float x) { return ee_cos(x); }

/* 0x5D9548: _Rb_tree<string, pair<const string, Handle>>::_M_insert(x, y, v): a 0x18-byte node
   (value at +0x10: string, handle), linked under y and rebalanced (0 = red, 1 = black). */
Alloc *g_5D9F58(void) __asm__("_func_005D9F58");
int *game_5D9548(int *ret, char *tree, char *x, char *y, const int *v) __asm__("_func_005D9548");
#define N(p, o) (*(char **)((p) + (o)))
#define COLOR(p) (*(int *)(p))
static void rot_left(char *x, char **root)
{
    char *y = N(x, 0xC);
    N(x, 0xC) = N(y, 8);
    if (N(y, 8)) N(N(y, 8), 4) = x;
    N(y, 4) = N(x, 4);
    if (x == *root) *root = y;
    else if (x == N(N(x, 4), 8)) N(N(x, 4), 8) = y;
    else N(N(x, 4), 0xC) = y;
    N(y, 8) = x;
    N(x, 4) = y;
}
static void rot_right(char *x, char **root)
{
    char *y = N(x, 8);
    N(x, 8) = N(y, 0xC);
    if (N(y, 0xC)) N(N(y, 0xC), 4) = x;
    N(y, 4) = N(x, 4);
    if (x == *root) *root = y;
    else if (x == N(N(x, 4), 0xC)) N(N(x, 4), 0xC) = y;
    else N(N(x, 4), 8) = y;
    N(y, 0xC) = x;
    N(x, 4) = y;
}
static void rb_rebalance(char *x, char **root)
{
    COLOR(x) = 0;
    while (x != *root && COLOR(N(x, 4)) == 0) {
        char *p = N(x, 4), *g = N(p, 4);
        if (p == N(g, 8)) {
            char *u = N(g, 0xC);
            if (u && COLOR(u) == 0) { COLOR(p) = 1; COLOR(u) = 1; COLOR(g) = 0; x = g; }
            else {
                if (x == N(p, 0xC)) { x = p; rot_left(x, root); }
                COLOR(N(x, 4)) = 1; COLOR(N(N(x, 4), 4)) = 0;
                rot_right(N(N(x, 4), 4), root);
            }
        } else {
            char *u = N(g, 8);
            if (u && COLOR(u) == 0) { COLOR(p) = 1; COLOR(u) = 1; COLOR(g) = 0; x = g; }
            else {
                if (x == N(p, 8)) { x = p; rot_right(x, root); }
                COLOR(N(x, 4)) = 1; COLOR(N(N(x, 4), 4)) = 0;
                rot_left(N(N(x, 4), 4), root);
            }
        }
    }
    COLOR(*root) = 1;
}
int *game_5D9548(int *ret, char *tree, char *x, char *y, const int *v)
{
    char *head = N(tree, 4);
    char *z = (char *)g_326750(0x18, 4, g_5D9F58()->name);
    {
        Rep *r = (Rep *)(v[0] - 0x10);
        *(int *)(z + 0x10) = r->sel ? (int)g_5C2560(r) : (r->ref++, v[0]);
        g_2550A0((int *)(z + 0x14), (int *)(v + 1));
    }
    if (y == head || x || g_5C2A50(v, y + 0x10, 0, -1) < 0) {
        N(y, 8) = z;
        if (y == head) { N(head, 4) = z; N(head, 0xC) = z; }
        else if (y == N(head, 8)) N(head, 8) = z;
    } else {
        N(y, 0xC) = z;
        if (y == N(head, 0xC)) N(head, 0xC) = z;
    }
    N(z, 4) = y;
    N(z, 8) = 0;
    N(z, 0xC) = 0;
    rb_rebalance(z, (char **)(head + 4));
    (*(int *)(tree + 8))++;
    ret[0] = (int)z;
    return ret;
}
#undef N
#undef COLOR

/* 0x261BC8: the widget reader's tag dispatch: looks the event's tag (string at ev+0xC) up in the
   map 0x830A08 of gcc 2.96 member-function pointers {short delta, short index, fn | delta2} and
   calls it on self. index < 0: plain fn on self+delta; else through the vtable at self+delta2,
   entry index (8-byte {delta, -, fn}). */
void g_5DDF68(int *ret, void *tree, char **key) __asm__("_func_005DDF68");
int game_261BC8(char *self, char *ev) __asm__("_func_00261BC8");
int game_261BC8_named(char *self, char *ev) __asm__("_mSlideShowFace__virtual_61");
int game_261BC8_named(char *self, char *ev) { return game_261BC8(self, ev); }
int game_261BC8(char *self, char *ev)
{
    char *str = *(char **)(ev + 0xC);
    int it;
    char *node;
    Rep *r = (Rep *)(str - 0x10);
    if (r->sel) str = g_5C2560(r); else r->ref++;
    g_5DDF68(&it, (void *)0x830A08, &str);
    str_release(&str);
    node = (char *)it;
    if (node == *(char **)(0x830A08 + 4)) return 0;
    {
        short delta = *(short *)(node + 0x14), index = *(short *)(node + 0x16);
        unsigned fn = *(unsigned *)(node + 0x18);
        char *obj;
        if (index >= 0) {
            char *e = *(char **)(self + *(short *)(node + 0x18)) + index * 8;
            fn = *(unsigned *)(e + 4);
            obj = self + delta + *(short *)e;
        } else
            obj = self + delta;
        if (fn < 0x01000000u) {
            return 0; /* not a relocated code address */
        }
        ((void (*)(char *, char *))fn)(obj, ev);
    }
    return 1;
}

/* 0x31A6A0 mBinaryOperator::execute(hThread *): pops right then left from the thread's value stack
   (thread+0x2C: base at +0x14, count at +0x20), resolves the gcc 2.96 member-function pointer at
   self+0xC {short delta, short index, fn | short delta2} on the left object (or on a default
   object from 0x300A60 when either operand is null), calls fn(this, &result, left, 1, right) and
   pushes the result handle. */
void g_30BB18(void *h) __asm__("_func_0030BB18");
void g_300A60(void *h) __asm__("_func_00300A60");
void g_3005D8(void *h, int f) __asm__("_func_003005D8");
void g_309378(void *h, int f) __asm__("_func_00309378");
void g_3285A8(int p) __asm__("_func_003285A8");
void g_3285F8(int p) __asm__("_func_003285F8");
static void pmf_call5(char *self, char *obj, int *result, int *a2, int a3, int *t0)
{
    short delta = *(short *)(self + 0xC), index = *(short *)(self + 0xE);
    unsigned fn;
    char *thisp;
    if (index >= 0) {
        char *e = *(char **)(obj + *(short *)(self + 0x10)) + index * 8 - 8;
        thisp = obj + *(short *)e + delta;
        fn = *(unsigned *)(e + 4);
    } else {
        thisp = obj + delta;
        fn = *(unsigned *)(self + 0x10);
    }
    ((int (*)(char *, int *, int *, int, int *))fn)(thisp, result, a2, a3, t0);
}
static void binop_call(char *self, char *obj, int *result, int *left, int *right)
{
    pmf_call5(self, obj, result, left, 1, right);
}
/* push a handle onto the thread's value stack (assign with retain/release, count + 1) */
static void vs_push(char *thread, int *h)
{
    char *vs = *(char **)(thread + 0x2C);
    int *slot = (int *)(*(char **)(vs + 0x14) + 4 * *(int *)(vs + 0x20));
    if (slot != h) {
        int v = h[0];
        if (v) g_3285A8(v);
        if (*slot) g_3285F8(*slot);
        *slot = v;
    }
    ++*(int *)(vs + 0x20);
}
static int *vs_pop(char *thread)
{
    char *vs = *(char **)(thread + 0x2C);
    return (int *)(*(char **)(vs + 0x14) + 4 * --*(int *)(vs + 0x20));
}
/* a gcc 2.96 virtual call: vtable at obj+4, 8-byte entry {short delta, -, fn} at byte offset off */
static unsigned vfn(char *obj, int off, char **thisp)
{
    char *e = *(char **)(obj + 4) + off;
    *thisp = obj + *(short *)e;
    return *(unsigned *)(e + 4);
}
int game_31A6A0(char *self, char *thread) __asm__("_mBinaryOperator__execute");
int game_31A6A0(char *self, char *thread)
{
    char *vs = *(char **)(thread + 0x2C);
    int *right = (int *)(*(char **)(vs + 0x14) + 4 * --*(int *)(vs + 0x20));
    vs = *(char **)(thread + 0x2C);
    int *left = (int *)(*(char **)(vs + 0x14) + 4 * --*(int *)(vs + 0x20));
    int result[4];
    g_30BB18(result);
    if (*left == 0 || *right == 0) {
        int tmp[4];
        g_300A60(tmp);
        binop_call(self, (char *)tmp[0], result, left, right);
        g_3005D8(tmp, 2);
    } else
        binop_call(self, (char *)*left, result, left, right);
    vs = *(char **)(thread + 0x2C);
    int *slot = (int *)(*(char **)(vs + 0x14) + 4 * *(int *)(vs + 0x20));
    if (slot != result) {
        int v = result[0];
        if (v) g_3285A8(v);
        if (*slot) g_3285F8(*slot);
        *slot = v;
    }
    ++*(int *)(vs + 0x20);
    g_309378(result, 2);
    return 0;
}

/* 0x3207C8 mUnaryOperator::execute(hThread *): pops the operand, calls the member-function pointer
   at self+0xC on it as fn(this, &result, operand, 0, 0), pushes the result. */
int game_3207C8(char *self, char *thread) __asm__("_mUnaryOperator__execute");
int game_3207C8(char *self, char *thread)
{
    int *operand = vs_pop(thread);
    int result[4];
    g_30BB18(result);
    pmf_call5(self, (char *)*operand, result, operand, 0, 0);
    vs_push(thread, result);
    g_309378(result, 2);
    return 0;
}

/* 0x31A208 mBinaryAssignOperator::execute(hThread *): pops right and the left reference; reads the
   reference's value (its virtual at +0x88), applies the operator (member-function pointer at
   self+0xC: fn(this, &result, &value, 1, right)), stores the result back through the reference
   (virtual at +0x90) and pushes it. */
int game_31A208(char *self, char *thread) __asm__("_mBinaryAssignOperator__execute");
int game_31A208(char *self, char *thread)
{
    int *right = vs_pop(thread);
    int *ref = vs_pop(thread);
    int cur[4], result[4];
    char *t;
    unsigned fn;
    g_30BB18(cur);
    fn = vfn((char *)*ref, 0x88, &t);
    ((void (*)(char *, int *))fn)(t, cur);
    g_30BB18(result);
    pmf_call5(self, (char *)cur[0], result, cur, 1, right);
    fn = vfn((char *)*ref, 0x90, &t);
    ((void (*)(char *, int *))fn)(t, result);
    vs_push(thread, result);
    g_309378(result, 2);
    g_309378(cur, 2);
    return 0;
}

/* 0x320318 mUnaryAssignOperator::execute(hThread *): pops the reference; reads its value (+0x88),
   copies it (the value's virtual at +0x80, returning into a handle), stores the copy back (+0x90),
   applies the operator to the copy (fn(this, &result, &copy, 0, 0)) and pushes the result. */
int game_320318(char *self, char *thread) __asm__("_mUnaryAssignOperator__execute");
int game_320318(char *self, char *thread)
{
    int *ref = vs_pop(thread);
    int cur[4], copy[4], result[4];
    char *t;
    unsigned fn;
    g_30BB18(cur);
    fn = vfn((char *)*ref, 0x88, &t);
    ((void (*)(char *, int *))fn)(t, cur);
    fn = vfn((char *)cur[0], 0x80, &t);
    ((void (*)(int *, char *))fn)(copy, t);
    fn = vfn((char *)*ref, 0x90, &t);
    ((void (*)(char *, int *))fn)(t, copy);
    g_30BB18(result);
    pmf_call5(self, (char *)copy[0], result, copy, 0, 0);
    vs_push(thread, result);
    g_309378(result, 2);
    g_309378(copy, 2);
    g_309378(cur, 2);
    return 0;
}

/* 0x57D380: tanf (reduces by pi/2, then sin/cos polynomials; odd quadrants give -cos/sin). */
float game_57D380(float x) __asm__("_func_0057D380");
float game_57D380(float x) { return ee_tan(x); }
float game_57D380_cxx(float x) __asm__("__Z13func_0057D380f");
float game_57D380_cxx(float x) { return ee_tan(x); }

/* 0x57D2B8: sinf (0x57D1F0's reduction and polynomial on x - pi/2). */
float game_57D2B8(float x) __asm__("_func_0057D2B8");
float game_57D2B8(float x) { return ee_sin(x); }
float game_57D2B8_cxx(float x) __asm__("__Z13func_0057D2B8f");
float game_57D2B8_cxx(float x) { return ee_sin(x); }

/* 0x578598: the next random number (0x579330) as a float in [0, 1): normalised by its leading
   bit (plzcw), exponent 95 + bit, the bits below the top two as the mantissa. */
unsigned func_00579330(unsigned *rng);
float game_578598(unsigned *rng) __asm__("_func_00578598");
float game_578598(unsigned *rng)
{
    /* A replay camera can ask with no state set (its +0x180 still 0: a 32-car GT Mode replay crashed here,
       func_003814A0 -> func_00384928). The PS2 reads and writes the word at address 0 then; natively there is
       nothing at 0, so the same thing on a word of its own. */
    static unsigned zero_page;
    if (!rng)
        rng = &zero_page;
    unsigned v = func_00579330(rng), bits = 0;
    if (v != 0)
    {
        int lz = (int)v < 0 ? -1 : (__builtin_clz(v) - 1) & 0x1F;
        unsigned e = 0x7D - lz;
        bits = (e << 23) | ((v << (-e & 31)) >> 9);
    }
    float f;
    __builtin_memcpy(&f, &bits, 4);
    return f;
}

/* 0x5A6900: strncat (newlib's, with the 128-bit end-of-string scan). */
char *game_5A6900(char *dst, const char *src, unsigned n) __asm__("_func_005A6900");
char *game_5A6900(char *dst, const char *src, unsigned n)
{
    char *d = dst;
    while (*d)
        d++;
    while (n-- != 0 && (*d = *src++) != 0)
        d++;
    *d = 0;
    return dst;
}
