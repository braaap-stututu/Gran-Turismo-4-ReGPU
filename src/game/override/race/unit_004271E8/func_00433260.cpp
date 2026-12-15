#include "types.h"
struct B32 { char x[32]; };
struct Rec { s32 a; u16 b; u8 c; u8 d; s64 e; B32 data; };
struct Tmp { u16 h; u8 c; u8 d; };
extern "C" int func_00433178(void *, void *);
extern "C" s64 func_00548918(...);
extern "C" void func_00579BD8(void *, long long); /* GT4 port: the time is 64 bits (it does not fit in 32) */
extern "C" s64 func_00447BB8(s32);
extern "C" void func_00433028(void *, Rec *, int);

extern "C" s32 func_00433260(void *list, s32 key, s32 arg2, B32 *src) {
    int idx = func_00433178(list, (void *)key);
    if (idx < 0) return 0;
    struct { Rec v; char pad[112]; } r__gt4buf; /* GT4 port: the callee fills the caller's stack buffer, which may be longer than this struct */
    Rec &r = r__gt4buf.v;
    struct { Tmp v; char pad[112]; } t__gt4buf; /* GT4 port: the callee fills the caller's stack buffer, which may be longer than this struct */
    Tmp &t = t__gt4buf.v;
    r.a = key;
    func_00579BD8(&t, func_00548918(list, key, arg2, src));
    r.b = t.h;
    r.c = t.c;
    r.d = t.d;
    r.e = func_00447BB8(arg2);
    r.data = *src;
    func_00433028(list, &r, idx);
    return 1;
}
