/* Reads the word at +0x39D78 of the object that global D_00622F4C points to and calls func_003C0C40(self, value ^ 1, 0). */
/* GT4 port: GT Mode's races set the player's gearbox here, so the driving aids option does its part here too:
   the entry (the player's, 0) starts with ASM and TCS on, which leaves each car's own settings to decide. */
#include "types.h"
#include "race_options.h"
struct Obj;
extern "C" void func_003C0C40(struct Obj *arg0, s32 arg1, s32 arg2);
extern "C" void func_003C0D78(struct Obj *arg0, s32 arg1, s32 arg2); /* ASM */
extern "C" void func_003C0D98(struct Obj *arg0, s32 arg1, s32 arg2); /* TCS */
extern "C" void *D_00622F4C;
struct func_0010F848_D_00622F4C {
    char pad0[0x39D78];
    s32 unk39D78;
};
extern "C" void func_0010F848(struct Obj *self) {
    s32 flag = ((struct func_0010F848_D_00622F4C *)D_00622F4C)->unk39D78;
    func_003C0C40(self, flag ^ 1, 0);
    if (gt4_driving_aids() != 0) {
        func_003C0D78(self, 0, 0);
        func_003C0D98(self, gt4_driving_aids() == 1, 0);
    }
}
