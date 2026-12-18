#include "types.h"

extern "C" s32 func_003ED6F0(...);
extern "C" void free(s32 arg0);
extern "C" void func_003ED710(void *arg0);
extern "C" void gt4_model_units_free(void);

extern char D_00621F78[];
extern s32 D_00621F74;

extern "C" void func_003ED998(int gt4_a0, int gt4_a1, int gt4_a2, int gt4_a3) {
    free(func_003ED6F0(gt4_a0, gt4_a1, gt4_a2, gt4_a3));
    gt4_model_units_free(); /* GT4 port: the units past the pool's own (func_003ED9F0.cpp) */
    func_003ED710(D_00621F78);
    D_00621F74 = 0;
}
