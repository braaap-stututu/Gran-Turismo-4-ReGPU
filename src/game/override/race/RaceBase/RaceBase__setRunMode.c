#include "types.h"
/* port: a race (or its replay) starting resets what the physics ticks carry (func_0034DB30.cpp) */
void *memcpy(void *, const void *, unsigned int);
void gt4port_phys_reset(void);
void gt4_note_cars(void *course, int mode); /* the crash log's recent events (func_003B7850.cpp) */

struct func_00387CF0_arg0 {
    char pad0[0xCC0];
    u32 unkCC0;
    u32 unkCC4;
    u32 unkCC8;
    s32 unkCCC;
};

void RaceBase__setRunMode(struct func_00387CF0_arg0 *arg0, u32 arg1) {
    s32 var_v1;

    gt4port_phys_reset();
    if (arg1 < 4U) gt4_note_cars(*(void **)((char *)arg0 + 0x6C), arg1);
    arg0->unkCC0 = arg1;
    arg0->unkCC8 = arg1;
    if (arg1 < 2U) {
        arg0->unkCC4 = arg1;
    }
    arg0->unkCCC = 0;
    var_v1 = 0;
    if ((arg1 == 1) || (arg1 == 3)) {
        var_v1 = 1;
    }
    if (var_v1 != 0) {
        arg0->unkCCC = 1;
    }
}
