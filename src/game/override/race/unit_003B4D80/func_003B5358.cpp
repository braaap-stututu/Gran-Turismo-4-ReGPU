#include "types.h"

struct Ent { short delta; short pad; void (*fn)(char *, char *); };
struct CarInfo { s64 q[3]; };

extern "C" s64 func_004454C0(char *arg0);
extern "C" s64 func_004454D0(char *arg0);
extern "C" int func_00448820(s64 rowId, CarInfo *dest);
extern "C" int SPEC_DATABASE__RaceSpec__getCourseType(void *spec);
extern "C" char *GT4Model__CarModel__getModelFileName(s64 arg0, char *arg1, s32 arg2, s32 arg3);
extern "C" char *D_00621CB4; /* the race's organization */
extern "C" int gt4_roofs_down(void); /* port: src/host/settings.cpp */

/* An entry's car model asked for: arg1 how detailed, arg2 its open body (car/open/) or the closed one (car/lod/).
   port: RaceBase::initialize has the convertibles open with two cars on the track at most, the PS2's memory being what it
   is; here in any field (gt4.ini roofs_down). The car's level (its row's byte 0x14): 0 closed, 1 a body of each kind, 2 and
   up always open. Not on the courses GT4 keeps them closed on (type 2) */
extern "C" void func_003B5358(char *arg0, s32 arg1, s32 arg2) {
    char buf[0x50];
    if (!arg2 && arg1 != 2 && D_00621CB4 && gt4_roofs_down()) {
        CarInfo info;
        if (func_00448820(func_004454C0(arg0 + 0x20), &info) && ((unsigned char *)&info)[0x14] != 0 &&
            SPEC_DATABASE__RaceSpec__getCourseType(*(void **)(D_00621CB4 + 0x70)) != 2)
            arg2 = 1;
    }
    *(s32 *)(arg0 + 0x288C) = arg2;
    GT4Model__CarModel__getModelFileName(func_004454D0(arg0 + 0x20), buf, arg1 == 2, arg2);
    char *a = *(char **)(arg0 + 0x2880);
    Ent *e = (Ent *)(*(char **)(a + 8) + 0x60);
    e->fn(a + e->delta, buf);
}
