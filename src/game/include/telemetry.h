/* What telemetry out (src/hal/telemetry.cpp) knows of the player's car after a simulation step: gathered by
   src/game/runtime/telemetry.c, plain C on both sides. Wheels: front left, front right, rear left, rear right. */
#ifndef GT4_TELEMETRY_H
#define GT4_TELEMETRY_H

#ifndef GT4_GAME_ABI /* (the host: src/hal/game_abi.h) */
#define GT4_GAME_ABI
#endif
typedef struct Gt4Telemetry
{
    unsigned step;            /* the simulation step's number */
    unsigned engine;          /* a number for the car's engine (the same for the same car and revs) */
    float rpm, rpmMax, rpmIdle;
    int gear;                 /* 0 reverse, 1 first, ... */
    float throttle, brake, handbrake; /* 0..1 */
    float steer;              /* -1 left .. 1 right */
    float speed;              /* m/s along the car (backwards: below 0) */
    float position[3];        /* GT4's world: y up, right-handed, metres */
    float velocity[3];
    float pitch, roll, yaw;   /* radians: nose up, right side down, turned left are above 0 */
    float pitchRate, rollRate, yawRate;
    float fuel, fuelMax;      /* fuelMax 0: the race uses none */
    float boost;
    int drivetrain;           /* Forza's: 0 front, 1 rear, 2 all wheels */
    int rank, cars, lap;      /* lap: 0 before the line is first crossed */
    unsigned clock, lapStart; /* the race clock and the current lap's start on it (ms) */
    struct
    {
        float speed;          /* the tread's, m/s */
        float angle;          /* turned, radians */
        float press;          /* the suspension pressed in by (m, from a mark of the car's own) */
        float slipAlong;      /* of its best: above 0 braking, below 0 driving; 1 is the limit */
        float grip;           /* sideways and lengthways force as a share of what the tyre holds, 0..1 */
        int ground;           /* on the ground */
    } wheel[4];
} Gt4Telemetry;

#ifdef __cplusplus
extern "C"
#endif
void GT4_GAME_ABI gt4_telemetry_out(const Gt4Telemetry *t); /* hal/telemetry.cpp */
#ifdef __cplusplus
extern "C"
#endif
int GT4_GAME_ABI gt4_telemetry_on(void);

#endif
