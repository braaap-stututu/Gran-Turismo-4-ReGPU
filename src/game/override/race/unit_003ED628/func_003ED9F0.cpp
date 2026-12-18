/* GT4 port: a race's car and driver models live in one pool of units, as many as the race has cars (func_0044CA98).
   An open car's driver is seen, and drivers need units of their own (two drivers to one): a full grid with one open car
   in it found the pool empty, and reading the next free unit crashed (GT4's own pre-race scripts keep open cars out of
   full grids). With none free, another unit from the game's heap, freed with the pool (func_003ED998). */
extern "C" char D_00621F58[];
extern "C" int D_00621F68; /* units in use */
extern "C" void *func_004638D8(void *, int);
extern "C" int func_005725A8(void *heap, int size, int align);
extern "C" char D_008744D0[];
extern "C" void free(int);
extern "C" int gt4_car_room(int menu);

#define EXTRA_MAX 64
static int g_extra[EXTRA_MAX];
static int g_extraCount;

extern "C" void gt4_model_units_free(void) {
    for (int i = 0; i < g_extraCount; i++)
        free(g_extra[i]);
    g_extraCount = 0;
}

/* a free unit, or 0 when the game's heap has no room for one more either */
extern "C" int gt4_model_unit(void) {
    if (*(int *)(D_00621F58 + 0xC) != 0)
        return (int)func_004638D8(D_00621F58, 0);
    if (g_extraCount >= EXTRA_MAX)
        return 0;
    int unit = func_005725A8(D_008744D0, gt4_car_room(0), 0x40);
    if (unit != 0) {
        g_extra[g_extraCount++] = unit;
        D_00621F68++; /* (func_00463908 counts it down when it is given back) */
    }
    return unit;
}

extern "C" int func_003ED9F0(void) {
    return gt4_model_unit();
}
