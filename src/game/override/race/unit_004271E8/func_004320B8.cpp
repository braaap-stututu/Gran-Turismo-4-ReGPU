#include "types.h"
struct D32 { char c[32]; };
struct Rec { unsigned key; u16 a; u8 b; u8 c; u8 d; D32 data; };
struct Tmp { u16 a; u8 b; u8 c; u8 time[4]; }; /* GT4 port: the callee writes a date and a time, 8 bytes */
extern "C" void func_00431E88(void *t, Rec *src, int pos);
extern "C" int func_00432040(void *e, unsigned key);
extern "C" s64 func_00548918(...);
extern "C" void func_00579BD8(void *, long long); /* GT4 port: the time is 64 bits (it does not fit in 32) */

extern "C" int func_004320B8(void *t, unsigned key, u8 d, D32 *data) {
    int pos = func_00432040(t, key);
    if (pos < 0) return 0;
    struct { Rec v; char pad[112]; } r__gt4buf; /* GT4 port: the callee fills the caller's stack buffer, which may be longer than this struct */
    Rec &r = r__gt4buf.v;
    Tmp tmp;
    r.key = key;
    Tmp *pt = &tmp;
    s64 v = func_00548918(t, key, d, data);
    func_00579BD8(pt, v);
    r.a = tmp.a;
    r.b = tmp.b;
    r.c = tmp.c;
    r.d = d;
    r.data = *data;
    func_00431E88(t, &r, pos);
    return 1;
}
