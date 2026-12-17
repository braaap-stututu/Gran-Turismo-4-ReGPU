#include "types.h"

extern "C" void func_00463858(void *arg0, s32 arg1, s32 arg2, u32 arg3);
extern "C" char D_00621F58[];

/* GT4 port: 0x96000 in a race and 0xB4000 in the menus, or what the biggest car of a mod needs (src/hal/mod_cars.cpp) */
extern "C" int gt4_car_room(int menu);
extern "C" void func_003ED6B8(s32 arg0, s32 arg1)
{
    func_00463858(D_00621F58, arg0, arg1, gt4_car_room(0));
}
