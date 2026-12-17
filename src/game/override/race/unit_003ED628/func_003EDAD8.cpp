#include "types.h"

/* GT4 port: 0x96000 in a race and 0xB4000 in the menus, or what the biggest car of a mod needs (src/hal/mod_cars.cpp) */
extern "C" int gt4_car_room(int menu);
extern "C" s32 func_003EDAD8(void) {
    return gt4_car_room(0);
}
