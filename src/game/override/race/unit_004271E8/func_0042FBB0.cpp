#include "types.h"

struct Self { s32 m0; s32 m4; s32 m8; };
extern char D_00845C40[];
extern "C" s32 func_0057B1E8(char *, s32, s32);

/* GT4 port: the game's next mode ("menu", "single_race") goes in the crash log's recent events */
extern "C" void gt4_event(const char *tag, const char *a, const char *b);

extern "C" void func_0042FBB0(Self *self, s32 x) {
    gt4_event("mode", (const char *)x, 0);
    s32 v = func_0057B1E8(D_00845C40, x, 0);
    self->m4 = self->m8;
    self->m8 = v;
}
