/* compiler: ee-gcc2.96-no-strict-aliasing */
/* GT4 port override: see the array end below */
typedef int s32;
struct V4 { char pad[0x10]; };
struct H { void *p; char pad[0xC]; };
extern "C" {
void func_0013BD68(void *, int) throw();
void func_0013BDC0(void *, int) throw();
s32 func_00145BE8(void *);
void func_00145C30(void *, V4 *, s32);
void func_002030A0(V4 *);
void func_00203118(V4 *, int);
void func_00203620(void *, int);
void func_00204558(void *, V4 *);
void func_002ED5C0(void *, int);
void *func_002EEEB0(void *, void *, void *);
void func_002EFBF0(void *);
void func_00309378(void *, s32);
void func_003285A8(void *);
void func_003285F8(void *);

void MCarGarage__getColors(void **arg0, int gt4_p1 = 0) {
    void *obj;
    V4 arr[64];
    H h;
    H tmp;
    struct { V4 v; char pad[1168]; } v__gt4buf; /* GT4 port: the callee fills the caller's stack buffer, which may be longer than this struct */
    V4 &v = v__gt4buf.v;
    int i;
    func_0013BDC0(&obj, gt4_p1);
    s32 n = func_00145BE8(obj);
    V4 *pp = arr;
    for (i = 63; i != -1; i--) { func_002030A0(pp); pp++; }
    func_00145C30(obj, arr, 0x40);
    H *ph = &h;
    func_002EFBF0(ph);
    H *p_tmp;
    if (n > 0) {
        p_tmp = &tmp;
        V4 *q;
        for (q = arr, i = n; i != 0; i--) {
            void *hp = ph->p;
            func_00204558(&v, q);
            func_002EEEB0(p_tmp, hp, &v);
            q++;
            func_00309378(p_tmp, 2);
            func_00203620(&v, 2);
        }
    }
    if (arg0 != &ph->p) {
        void *p = ph->p;
        if (p != 0) func_003285A8(p);
        if (*arg0 != 0) func_003285F8(*arg0);
        *arg0 = p;
    }
    func_002ED5C0(ph, 2);
    /* GT4 port: the end of arr (the PS2's stack put h just past it, so the decomp read &h; natively
       h sits below arr and this loop walked the whole address space, ~270M calls: a 150-300 ms
       freeze on every showroom car and colour change, with the sound hanging meanwhile) */
    V4 *c = arr + 64;
    if (arr != c) {
        do {
            c--;
            func_00203118(c, 2);
        } while (arr != c);
    }
    func_0013BD68(&obj, 2);
}
}
