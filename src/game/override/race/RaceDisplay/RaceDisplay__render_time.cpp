/* port: the race clock and the lap times can be hidden (Options, Race HUD) */
#include "hud_show.h"
#include "types.h"

struct VE {
    s16 delta;
    s16 index;
    void (*fn)(void *self);
};

static inline void sub_call(char *s) {
    VE *e = (VE *)(*(char **)(s + 0x14) + 0x28);
    e->fn(s + e->delta);
}

static inline void sub_test(char *s, int id) {
    if (*(u8 *)s != 0 && gt4_hud_show(id)) {
        sub_call(s);
    }
}

extern "C" void RaceDisplay__render_time(void *arg0) {
    char *self = (char *)arg0;

    sub_test(self + 0x15F8, HUD_CLOCK);     /* this lap's time, top middle */
    sub_test(self + 0x13F0, HUD_LAP_TIMES); /* the laps so far */
    sub_test(self + 0x1438, HUD_CLOCK);
    sub_test(self + 0x1588, HUD_LAP_TIMES); /* best and last lap, top right */
    sub_test(self + 0x14A8, HUD_LAP_TIMES);

    {
        f32 v = *(f32 *)(self + 0xBC) * *(f32 *)(self + 0x14D0);
        char *a = self + 0x16A0;
        char *s0 = self + 0x16BC;
        *(f32 *)(a + 0xC) = v;
        *(f32 *)(s0 + 0xC) = v;

        sub_test(a, HUD_LAP_TIMES); /* (their labels) */
        sub_test(s0, HUD_LAP_TIMES);
        sub_test(self + 0x16D8, HUD_LAP_TIMES);
    }

    sub_test(self + 0x1748, HUD_LAP_TIMES);
    sub_test(self + 0x1518, HUD_CLOCK);
}
