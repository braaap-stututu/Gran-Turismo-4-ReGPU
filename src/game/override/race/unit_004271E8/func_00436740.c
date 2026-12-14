#include "types.h"
extern char D_006184D0[];
void func_001074D0(char *a, s32 b, s32 c, s32 d, s32 e);
void func_004AB040(s32 a);
int gt4_envflag(const char *name);
s32 func_00436740(char *arg0) {
    func_001074D0(D_006184D0, 1, 0, 0x280, 0x1C0);
    func_004AB040(0x17);
    return *(s32 *)(arg0 + 0x16B0) != 0 && gt4_envflag("GT4_VIDEO_NATIVE"); /* GT4 port: run as normal (func_00436640) */
}
