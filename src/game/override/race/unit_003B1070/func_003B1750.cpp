#include "types.h"

extern "C" void func_003B1648(void *self, f32 *a, f32 *b, s32 c, s32 d, s32 e);
extern "C" f32 gt4_wheel_lod_size(f32 size); /* port: runtime/car_detail.c */

extern "C" void func_003B1750(char *arg0, s32 arg1, s32 arg2, s32 arg3, s32 arg4, s32 arg5, s32 arg6) {
    f32 lim[4];
    struct { f32 v; char pad[60]; } sp10__gt4buf; /* GT4 port: the callee fills a stack buffer here, not one word */
    f32 &sp10 = sp10__gt4buf.v;
    struct { f32 v; char pad[60]; } sp14__gt4buf; /* GT4 port: the callee fills a stack buffer here, not one word */
    f32 &sp14 = sp14__gt4buf.v;
    s32 v;
    s32 flag;

    lim[0] = *(f32 *)(arg0 + 0x708);
    lim[1] = *(f32 *)(arg0 + 0x70C);
    func_003B1648(arg0, &sp10, &sp14, arg1, arg2, arg3);
    sp10 = gt4_wheel_lod_size(sp10); /* port: the Car detail option */
    if (sp10 < 0x1.999998p-6f) {
        v = 3;
    } else if (sp10 < lim[1]) {
        v = 2;
    } else if (sp10 < lim[0]) {
        v = 1;
    } else {
        v = 0;
    }
    if (sp14 >= 0x1.B33332p-1f) {
        if (v < arg4) {
            v = arg4;
        }
    }
    flag = arg5 < v;
    if (flag) {
        v = arg5;
    }
    if (v < arg6) {
        v = arg6;
    }
    *(s32 *)(arg0 + 0x6A0) = v;
}
