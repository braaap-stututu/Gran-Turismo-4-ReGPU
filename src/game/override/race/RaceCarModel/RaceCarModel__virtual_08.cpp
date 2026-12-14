#include "types.h"

struct RaceCarModelLayout {
    char pad0[0x18];
    char car_model[0x5C8];
};

extern "C" void func_004519A0(void *arg0, f32 arg1);
extern "C" f32 gt4_car_lod_limit(f32 limit); /* port: runtime/car_detail.c */

/* port: the MIPS leaves f12 (render_cars' level-of-detail distance) untouched for the callee;
   the decomp dropped it */
extern "C" void RaceCarModel__virtual_08(RaceCarModelLayout *arg0, f32 arg1) {
    func_004519A0(arg0->car_model, gt4_car_lod_limit(arg1));
}
