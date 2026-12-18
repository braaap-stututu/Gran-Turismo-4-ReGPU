/* A rolling start's race clock waits for the field to reach the line: this sets the gate byte +0xCBE4 that holds the
 * race time (+0xF898, DynamicsConductor__ProcessLapTimeCommonPost) at 0 until a car on lap 0 crosses the line
 * (DynamicsConductorSinglePlayer__ProcessLap0ControlLine clears it). GT4 port: only when a car starts on lap 0. A big
 * grid (from 55 cars on Autumn Ring mini, two columns at half GT4's spacing from a back about 400 m before the line)
 * starts every car past the line on lap 1; nothing ever opened the gate, the race time stayed 0 and every finish time
 * came out a few ms behind the winner's. Such a race's clock now runs from the start, like a standing start's. Races of
 * six cars or fewer (PS2 replays too) keep GT4's check unchanged. */
#include "types.h"
#include "grid_ext.h"
#include "gt4/DynamicsConductorSinglePlayer.h"

s32 DynamicsConductorBattle2P__virtual_26(void *);
s32 func_00353570(void *);
void *func_0034C190(void *, s32);
void gt4_dbg(const char *, ...);

static int gt4_any_on_lap0(struct DynamicsConductorSinglePlayer *self) {
    int n = *(s32 *)((char *)self + 0xF8A0), i;
    if (n <= GT4_GRID_GAME) /* GT4's own races and every PS2 replay: as GT4 did */
        return 1;
    if (n > GT4_GRID_MAX) n = GT4_GRID_MAX;
    for (i = 0; i < n; i++)
        if (*(s16 *)((char *)func_0034C190(self, i) + 0x104 + 0x4AC) == 0) /* the car's lap */
            return 1;
    return 0;
}

void DynamicsConductorSinglePlayer__virtual_26(struct DynamicsConductorSinglePlayer *arg0) {
    DynamicsConductorBattle2P__virtual_26(arg0);
    if ((arg0->unkF886 != 0) && (arg0->unkF884 < 0) && (arg0->unkF887 != 0)) {
        if (gt4_any_on_lap0(arg0))
            arg0->unkCBE4 = 1;
        else
            gt4_dbg("race start: no car starts on lap 0 (%d cars): the clock runs from the start", *(s32 *)((char *)arg0 + 0xF8A0));
    }
    func_00353570(arg0);
}
