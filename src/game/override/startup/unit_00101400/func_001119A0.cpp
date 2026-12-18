#include "types.h"
struct VEnt { short adj; short pad; void (*fn)(void *); };
struct Vt { char pad[0x2C0]; VEnt e; };
struct Sub { s32 f0; char pad[0xDC - 4]; s32 fDC; };
struct Self {
    char pad[0x64]; Vt *vt; char pad1[4]; s32 sub;
    char pad2[0xD48 - 0x70]; s32 fD48;
};
#define SUB(a) ((Sub *)(a)->sub)
extern char D_0068D3B8[];
extern "C" void func_0010FE40(void *);
extern "C" void func_0012BFC0(int);
extern "C" void func_0012BFD0(int);
extern "C" void func_00387EF0(void *, int, int);
/* port: GT4_DIRECT_RACE (func_0010B290's override): no pre-race screen (the quick-arcade project
   D_0068D3B8, which the course introduction (fD48 set: RaceBase::postInitialize starts it) plays
   behind) and no introduction: its command (the race runner's hud, D_006187A8, +0) is START the
   first time and EXIT once the race is over (+0x46C set), as the screen leaves it. */
extern "C" int gt4_direct_racing;
extern "C" int gt4_auto_force_exit;
extern "C" s32 *D_006187A8;

extern "C" void func_001119A0(Self *arg0) {
    s32 one = 1;
    Sub *s = SUB(arg0);
    s->fDC = one;
    s32 saved = s->f0;
    SUB(arg0)->f0 = 0;
    arg0->fD48 = gt4_direct_racing ? 0 : one;
    func_00387EF0(arg0, 4, 1);
    func_0012BFC0((int)arg0);
    func_0012BFD0(1);
    if (gt4_direct_racing || gt4_auto_force_exit) {
        s32 *hud = D_006187A8;
        if (gt4_auto_force_exit) {
            gt4_auto_force_exit = 0;
            hud[0] = 2;
        } else {
            hud[0] = hud[0x46C / 4] == 0 ? 1 : 2;
        }
    } else {
        func_0010FE40(D_0068D3B8);
    }
    func_0012BFC0(0);
    VEnt *e = &arg0->vt->e;
    e->fn((char *)arg0 + e->adj);
    arg0->fD48 = 0;
    SUB(arg0)->fDC = 0;
    SUB(arg0)->f0 = saved;
}
