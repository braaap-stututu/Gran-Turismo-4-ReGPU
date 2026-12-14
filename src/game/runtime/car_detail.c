/* Car detail (gt4.ini car_detail): how far away race cars keep their detailed models.
 *
 * A car body has three models. Its callback picks one from the car's size on screen against a limit: the first above
 * the limit, the second above 0.33 of it, else the third. RacePS2Base::render_cars (0x00340950) sets the limit before
 * each car: the course's (220 on most), half of it for the player's car or the one a replay follows. On a PS2 a rival
 * drops to the second model about 8 m from the chase view, and to the third about 23 m. Lowering the limit moves both
 * out. The wheels have their own sizes (func_003B1750), scaled the same way.
 * The mirror and the wet road's reflections ask for the third model by number, so they keep it. */
extern int gt4_car_detail_host(void); /* src/hal/game.cpp: 0 original, 1 high, 2 ultra */

/* How many times GT4's distances. Ultra stops at ten: a rival there is about 75 m away and about a dozen PS2 pixels wide,
 * and drawing a full grid's first models at any distance costs a third of the frame rate. */
static float Reach(void)
{
    const int d = gt4_car_detail_host();
    return d == 0 ? 1.0f : d == 1 ? 3.0f : 10.0f;
}

float gt4_car_lod_limit(float limit)
{
    return limit / Reach();
}

float gt4_wheel_lod_size(float size)
{
    return size * Reach();
}
