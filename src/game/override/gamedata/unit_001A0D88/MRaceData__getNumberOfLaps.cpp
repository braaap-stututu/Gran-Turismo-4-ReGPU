#include "types.h"
#include "grid_ext.h"

struct Rep {
    s32 len;
    s32 cap;
    s32 ref;
    s32 sel;
};

struct Str {
    char *p;
    char pad[0xC];
};

struct S00659988 {
    const char *name;
};

extern "C" void * func_001A0B50(void *, int);
extern "C" void * func_002FE278(void *, s32);
extern "C" char *SPEC_DATABASE__RaceSpec__getRaceLabel(void *);
extern "C" void func_003285A8(s32);
extern "C" void func_003285F8(s32);
extern "C" void func_002FC870(void *, s32);
extern "C" void func_001A0AF8(void *, s32);

extern "C" void MRaceData__getNumberOfLaps(s32 *arg0, int gt4_p1 = 0) {
    s32 buf0[4];
    s32 buf1[4];
    s32 *p_s2;
    s32 newVal;
    s32 oldVal;
    func_001A0B50(buf0, gt4_p1);
    p_s2 = buf1;
    /* GT4 port: the event pages show the laps the race will run (Extended Grid's lap multiplier) */
    func_002FE278(p_s2, gt4_career_laps(*(u8 *)((char *)buf0[0] + 0x53), SPEC_DATABASE__RaceSpec__getRaceLabel((char *)buf0[0] + 0x10)));
    if (arg0 != p_s2) {
        newVal = *p_s2;
        if (newVal != 0) {
            func_003285A8(newVal);
        }
        oldVal = *arg0;
        if (oldVal != 0) {
            func_003285F8(oldVal);
        }
        *arg0 = newVal;
    }
    func_002FC870(p_s2, 0x2);
    func_001A0AF8(buf0, 0x2);
}
