/* port: with the physics in ticks (GT4_PHYS_DIV, race func_0034DB30) the wheel leaves the ground on
 * the PS2's test, over one 60 Hz step: where it would be a frame on from its state a frame ago
 * against where the road puts it now. Tested over a tick, the margin (half the wheel's acceleration
 * times the step squared) is 0.05 mm at 960 Hz against 12 mm at 60 Hz, so the course mesh's slope
 * breaks and the rounding of x (a difference of heights near 150 m) lifted wheels for single ticks:
 * 2 % of the time at 360 Hz, 8 % at 960 Hz, against 0.5 % at 60 Hz. */
#include "grid_ext.h"
typedef unsigned char u8;

#define F(b, o) (*(float *)((b) + (o)))

extern "C" float func_00369B48(u8 *prm, int mode, float v); /* port: (s, i, v), as the MIPS calls it */
extern "C" float func_003F2650(u8 *p, int arg, float v);
extern "C" int gt4port_phys_div;         /* func_0034DB30 */
extern "C" unsigned gt4port_phys_serial; /* func_0034DB30: counts ticks */
extern "C" int gt4port_phys_step;       /* func_0034DB30: frame ticks between this car's (grid > 6 cars) */

/* each wheel's state at the start of its last ticks: position, velocity, force over mass */
struct WheelHistory { u8 *st; unsigned serial; int count, head; float pos[16], vel[16], acc[16]; };
static WheelHistory g_wheel[GT4_GRID_MAX * 4]; /* GT4 port: grid > 6 cars: was [64] */
/* a race starting (or its replay) starts every wheel afresh, as at the first race */
extern "C" void gt4port_wheel_history_reset(void) throw() {
    for (int i = 0; i < GT4_GRID_MAX * 4; i++) {
        g_wheel[i].st = 0;
        g_wheel[i].count = 0;
    }
}

/* A ghost (Arcade time trial) restarts each lap from the car state the game kept at the player's
   line crossing (func_0035AB08 keeps it, func_0035ABA8 puts it in the ghost). The history of that
   car's wheels goes with it: saved by the wheel's place in the car block and by how many ticks old
   it was, put back on the ghost's wheels as of the same age. */
struct WheelSnap { unsigned off, age; int count, head; float pos[16], vel[16], acc[16]; };
extern "C" int gt4port_wheel_history_save(const u8 *car, unsigned size, WheelSnap *out, int max) throw() {
    int n = 0;
    for (int i = 0; i < GT4_GRID_MAX * 4 && n < max; i++) {
        const WheelHistory &h = g_wheel[i];
        if (!h.st || h.st < car || h.st >= car + size || !h.count)
            continue;
        WheelSnap &s = out[n++];
        s.off = (unsigned)(h.st - car);
        s.age = gt4port_phys_serial - h.serial;
        s.count = h.count;
        s.head = h.head;
        for (int j = 0; j < 16; j++)
            s.pos[j] = h.pos[j], s.vel[j] = h.vel[j], s.acc[j] = h.acc[j];
    }
    return n;
}
static WheelHistory *wheel_history(u8 *st);
extern "C" void gt4port_wheel_history_load(u8 *car, unsigned size, const WheelSnap *in, int n) throw() {
    for (int i = 0; i < GT4_GRID_MAX * 4; i++) /* the ghost's own history ends here */
        if (g_wheel[i].st >= car && g_wheel[i].st < car + size)
            g_wheel[i].count = 0;
    for (int k = 0; k < n; k++) {
        WheelHistory *h = wheel_history(car + in[k].off);
        h->serial = gt4port_phys_serial - in[k].age;
        h->count = in[k].count;
        h->head = in[k].head;
        for (int j = 0; j < 16; j++)
            h->pos[j] = in[k].pos[j], h->vel[j] = in[k].vel[j], h->acc[j] = in[k].acc[j];
    }
}
/* the ghost's catch-up frame (a solitary step inside the frame's step, func_0034DB30) ticks on
   serials of its own: its wheels are made as of the tick before `serial` again */
extern "C" void gt4port_wheel_history_rebase(unsigned from, unsigned serial) throw() {
    for (int i = 0; i < GT4_GRID_MAX * 4; i++)
        if (g_wheel[i].st && g_wheel[i].serial >= from)
            g_wheel[i].serial = serial - 1;
}

static WheelHistory *wheel_history(u8 *st)
{
    int i, free = -1;
    for (i = 0; i < GT4_GRID_MAX * 4; i++) {
        if (g_wheel[i].st == st)
            return &g_wheel[i];
        if (free < 0 && (g_wheel[i].st == 0 || g_wheel[i].serial + 600 < gt4port_phys_serial))
            free = i;
    }
    if (free < 0)
        free = 0;
    g_wheel[free].st = st;
    g_wheel[free].count = 0;
    return &g_wheel[free];
}

extern "C" void func_00369DE8(u8 *p, u8 *st, u8 *prm, int arg3, int mode, float x, float k)
{
    u8 *s = p + 0x104;
    float lim;
    float pos;
    float dt;

    lim = F(prm, 0x8);
    if (*(unsigned short *)(s + 0x4BA) != 0)
        lim = F(prm, 0x44);
    dt = F(p, 0x54C);
    pos = F(st, 0x94) + (F(st, 0x98) + (F(st, 0x9C) + F(st, 0xA0)) / F(prm, 0x38) * 0.5f * dt) * dt;
    if (lim < pos)
        pos = lim;
    else if (pos < F(prm, 0x4))
        pos = F(prm, 0x4);

    int air = pos < x;
    if (gt4port_phys_div > 1) {
        int div = gt4port_phys_div;
        WheelHistory *h = wheel_history(st);
        if (h->count && h->serial + (unsigned)gt4port_phys_step != gt4port_phys_serial)
            h->count = 0; /* a gap: start afresh */
        h->head = (h->head + 1) & 15;
        h->pos[h->head] = F(st, 0x94);
        h->vel[h->head] = F(st, 0x98);
        h->acc[h->head] = (F(st, 0x9C) + F(st, 0xA0)) / F(prm, 0x38);
        if (h->count < 16)
            h->count++;
        h->serial = gt4port_phys_serial;
        if (h->count >= div) {
            /* the PS2's prediction, a 60 Hz step on from the state a frame ago */
            int j = (h->head - (div - 1)) & 15;
            float step = dt * (float)div;
            float far = h->pos[j] + (h->vel[j] + h->acc[j] * 0.5f * step) * step;
            if (lim < far)
                far = lim;
            else if (far < F(prm, 0x4))
                far = F(prm, 0x4);
            air = far < x;
        }
    }
    if (air) {
        float r;
        x = pos;
        F(st, 0x9C) = -x * k;
        if (x == lim) {
            F(st, 0x98) = 0.0f;
        } else {
            r = F(s, 0x44C) * (x - F(st, 0x94));
            F(st, 0x98) = r;
            if (1.0f < r)
                F(st, 0x98) = 1.0f;
            else if (r < -1.0f)
                F(st, 0x98) = -1.0f;
        }
        F(st, 0xA0) = func_00369B48(prm, mode, F(st, 0x98));
        F(st, 0x94) = pos;
        F(st, 0x48) = 0.0f;
    } else {
        float lo;
        float d, a, b, r;
        lo = (x < F(prm, 0x4)) ? F(prm, 0x4) : x;
        d = lo - F(prm, 0x0);
        a = -lo * k;
        if (d < 0.0f)
            a += d * d * F(prm, 0x34);
        r = F(s, 0x44C) * (x - F(st, 0x94));
        F(st, 0x98) = r;
        b = func_00369B48(prm, mode, r);
        if (r < 0.0f && d < 0.0f) {
            if (r < -1.0f)
                r = -1.0f;
            b -= F(prm, 0x40) * r;
        }
        if ((*(u8 **)(p + 0x10))[0x1076] != 0)
            b += func_003F2650(p, arg3, lo);
        F(st, 0x94) = lo;
        F(st, 0x9C) = a;
        F(st, 0xA0) = b;
        {
            float t = a + b + F(prm, 0x3C);
            F(st, 0x48) = t;
            if (t < 0.0f) {
                F(st, 0x9C) = -F(prm, 0x3C);
                F(st, 0xA0) = 0.0f;
                F(st, 0x48) = 0.0f;
            }
        }
    }
}
