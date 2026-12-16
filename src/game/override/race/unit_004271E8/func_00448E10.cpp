#include "types.h"

extern char D_006A7658[];
extern "C" void *gt4_mod_makers(int which, int *count); /* GT4 port: the list with the mods' makers (src/hal/mod_cars.cpp), or 0 */

extern "C" s32 func_00448E10(s32 *arg0) {
    void *gt4_list = gt4_mod_makers(1, arg0);
    if (gt4_list)
        return (s32)gt4_list;
    *arg0 = 0x60;
    return (s32)D_006A7658;
}
