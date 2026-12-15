#include "types.h"

extern "C" void RaceMeterBase__setScale(s32 arg0, f32 fparg0, f32 fparg1); // MIPS: f12/f13 pass through untouched
extern "C" void gt4_dial_scale(char *panel, f32 scale, f32 value);

extern "C" void RaceSimplePanel__setTachometerScale(s32 arg0, f32 fparg0, f32 fparg1) { // MIPS: f12/f13 arrive and are passed on
    RaceMeterBase__setScale(arg0 + 0x100, fparg0, fparg1);
    gt4_dial_scale((char *)arg0, fparg0, fparg1);
}
