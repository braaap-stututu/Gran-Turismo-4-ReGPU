/* Telemetry out (gt4.ini telemetry; src/hal/telemetry.cpp): the player's car read from its record in the
   dynamics conductor once a simulation step, nothing of it written. The fields are those GT4's own race HUD
   reads (RaceDisplay::update and the Automobile getters) and the physics' (checked on a recorded race: the
   velocities against the position's differences, the rates against the angles'). */
#include "../include/telemetry.h"

typedef unsigned char u8;
typedef unsigned short u16;
#define F(p, o) (*(const float *)((const u8 *)(p) + (o)))
#define I(p, o) (*(const int *)((const u8 *)(p) + (o)))

extern void *gt4_grid_slot(void *base, unsigned off, unsigned stride, int i);
extern u8 *func_00359510(void *);           /* the wheel layout */
extern u8 *func_00360F80(void *, int, int); /* wheel i's tyre record on surface j */

static float root(float x) { return x > 0.0f ? __builtin_sqrtf(x) : 0.0f; }

/* runMode: the race's (RaceBase +0xCC8): 0 and 1 driven, 2 and up replays */
void gt4_telemetry_step(char *conductor, unsigned step, int runMode)
{
    static Gt4Telemetry t;
    int count, i, w, wheels, layout;
    const u8 *car = 0, *data;
    if (!conductor || (unsigned)runMode >= 2u || !gt4_telemetry_on())
        return;
    count = I(conductor, 0xF8A0);
    for (i = 0; i < count && i < 32; i++) {
        car = (const u8 *)gt4_grid_slot(conductor, 0x6698, 0x10A0, i);
        if (car[0x56A] == 0) /* the player's (2: a computer driver's; +0x56B is set while the start drives it) */
            break;
        car = 0;
    }
    if (!car || !(data = *(const u8 *const *)(car + 0x10)))
        return;
    t.step = step;
    t.rpm = F(car, 0x738);
    t.rpmMax = (float)*(const u16 *)(data + 0x200);
    t.rpmIdle = (float)*(const u16 *)(data + 0x202);
    t.engine = 2166136261u; /* (the engine's revs table and limits) */
    for (i = 0x134; i < 0x134 + 0x6C; i++)
        t.engine = (t.engine ^ data[i]) * 16777619u;
    for (i = 0x200; i < 0x204; i++)
        t.engine = (t.engine ^ data[i]) * 16777619u;
    t.gear = car[0x624];
    t.throttle = F(car, 0x58C);
    t.brake = F(car, 0x590);
    t.handbrake = F(car, 0x594);
    t.steer = -F(car, 0x560);
    t.speed = F(car, 0x640);
    for (i = 0; i < 3; i++) {
        t.position[i] = F(car, 0x888 + i * 4);
        t.velocity[i] = F(car, 0xA28 + i * 4);
    }
    t.pitch = F(car, 0x66C), t.roll = F(car, 0x670), t.yaw = F(car, 0x674);
    t.yawRate = F(car, 0x680), t.pitchRate = F(car, 0x684), t.rollRate = F(car, 0x688);
    t.fuelMax = F(car, 0x5D0), t.fuel = F(car, 0x5D4);
    t.boost = F(data, 0x10D8) > 0.0f ? F(car, 0x5E4) : 0.0f;
    layout = data[0x234]; /* (as func_003F9D00 takes it) */
    t.drivetrain = layout == 1 ? 0 : layout == 0 || (layout >= 5 && layout <= 7) ? 1 : 2;
    t.rank = (signed char)car[0x5B3];
    t.cars = count;
    t.lap = *(const short *)(car + 0x5B0);
    t.clock = (unsigned)I(conductor, 0xF898) / 3u;
    t.lapStart = (unsigned)I(car, 0x718);
    wheels = func_00359510((void *)data)[1];
    for (w = 0; w < 4; w++) {
        const u8 *r = car + 0x164 + w * 0xEC;
        t.wheel[w].speed = F(r, 0x20);
        t.wheel[w].angle = F(r, 0x24);
        t.wheel[w].press = -F(r, 0x94);
        t.wheel[w].ground = F(r, 0x48) > 0.0f;
        t.wheel[w].slipAlong = t.wheel[w].grip = 0.0f;
        if (w < wheels && t.wheel[w].ground) {
            const u8 *tyre = func_00360F80((void *)data, w, r[0x89]);
            const float slip = F(r, 0x38), circle = F(r, 0x58) * F(r, 0x4C);
            const float best = slip > 0.0f ? F(tyre, 0x168) : -F(tyre, 0x164);
            if (best > 0.0f)
                t.wheel[w].slipAlong = slip / best;
            if (circle > 0.0f)
                t.wheel[w].grip = root(F(r, 0x68) * F(r, 0x68) + F(r, 0x6C) * F(r, 0x6C)) / circle;
        }
    }
    gt4_telemetry_out(&t);
}
