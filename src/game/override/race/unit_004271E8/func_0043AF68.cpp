#include "types.h"
#include "cheats.h"

extern "C" long long func_004359E0(s32 arg0);

/* GT4 port: the credits; with infinite money they never read as less than GT4_CHEAT_CREDITS. */
extern "C" s32 func_0043AF68(s32 arg0) {
    s32 credits = func_004359E0(arg0 + 0xB8E8);
    if (credits < GT4_CHEAT_CREDITS && gt4_cheat_money_host())
        return GT4_CHEAT_CREDITS;
    return credits;
}
