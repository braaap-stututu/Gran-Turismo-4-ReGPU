#include "types.h"
#include "cheats.h"

struct Key {
    s32 a, b;
};

struct Obj {
    char pad[0x2408];
    s32 flag;
};

extern "C" void *func_005A3008(const void *, const void *, s32, s32, s32 (*)(const void *, const void *));
extern "C" s32 func_0042EA58(const void *, const void *);

extern "C" s32 func_0042EA80(Obj *self, unsigned long long key, void *table, s32 count) {
    if (self->flag != 0 || gt4_cheat_arcade_host()) /* GT4 port: or the Arcade cheat, which leaves the save alone */
        return 1;
    return func_005A3008(&key, table, count, 8, func_0042EA58) != 0;
}
