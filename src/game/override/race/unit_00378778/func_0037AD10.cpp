#include "types.h"

/* port: the change-view cycle (bumper, chase, bonnet) with the cockpit (runtime/cockpit.c) after the bonnet */
static const s32 kViews[4] = { 0, 1, 6, 21 };

extern "C" char *getenv(const char *);

extern "C" s32 func_0037AD10(s32 arg0, s32 arg1) {
    static s32 n;
    if (n == 0) { /* GT4_COCKPIT=0: GT4's own three */
        const char *e = getenv("GT4_COCKPIT");
        n = e && e[0] == '0' ? 3 : 4;
    }
    return kViews[(u32)(arg0 + arg1 + n) % (u32)n];
}
