#include "types.h"

struct VEntry003A8338 {
    s16 delta;
    s16 index;
    void (*fn)(void *, float, float);
};
extern "C" void gt4_dial_redzone(char *panel, int rpm);

extern "C" void RaceSimplePanel__setTachometerRedZone(char *arg0, int arg1) {
    char *a2 = arg0 + 0x100;
    VEntry003A8338 *e = (VEntry003A8338 *)((char *)*(void **)(a2 + 0x14) + 0x50);

    e->fn(a2 + e->delta, 0.0f, (float)arg1);
    gt4_dial_redzone(arg0, arg1);
}
