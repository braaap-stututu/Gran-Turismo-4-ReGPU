#include "types.h"
/* GT4 port: the music stop's fade time (f12) passes through untouched to func_00460A90 and on to the
   music player (func_00461AF8 / func_00460188 read it); the decomp dropped it, so fadeOutMusic
   (MSound, the title page's onCancel) left the menu music playing */
void func_00460A90(s32, f32);
struct func_002C3C70_arg0 {
    char pad0[0x10];
    s32 unk10;
    s32 unk14;
};
void func_002C3C70(struct func_002C3C70_arg0 *arg0, f32 seconds) {
    if (arg0->unk10 != 0) {
        func_00460A90(arg0->unk14, seconds);
        arg0->unk14 = 0;
    }
}
