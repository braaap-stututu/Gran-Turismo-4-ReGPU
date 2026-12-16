#include "types.h"
struct V { char tag; s64 val; };
extern "C" s64 func_00440B18(s32 a); /* GT4 port: the whole 64-bit id */
extern "C" void func_0042F0E0(void *self, V *v);
extern "C" void func_0042F408(void *self, s32 x) {
    struct { V v; char pad[32]; } v__gt4buf; /* GT4 port: the callee fills the caller's stack buffer, which may be longer than this struct */
    V &v = v__gt4buf.v;
    v.tag = 7;
    v.val = func_00440B18(x);
    func_0042F0E0(self, &v);
}
