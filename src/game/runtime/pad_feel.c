/* What a PlayStation controller's triggers play of the player's car (src/hal/iop_pad.cpp): read from the
   car's record once a simulation step, nothing of it written. The levels follow GT4 Revisited's
   (third_party/gt3-revisited, MIT); the fields are those of the brakes' and the traction control's own
   routines (func_003F9870, func_003F9D00). */
typedef unsigned char u8;
#define F(p, o) (*(float *)((u8 *)(p) + (o)))

extern void *gt4_grid_slot(void *base, unsigned off, unsigned stride, int i);
extern u8 *func_00359510(void *);          /* the wheel layout */
extern u8 *func_00360F80(void *, int, int); /* wheel i's tyre record on surface j */
extern void gt4_pad_feel(float speed, float abs, float traction); /* hal/iop_pad.cpp */

static float clamp01(float x) { return x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x; }
static float root(float x) { return x > 0.0f ? __builtin_sqrtf(x) : 0.0f; }

/* how far past its best a driven tyre slips: nothing up to it, 0.6 at two and a half times it */
static float slip_level(float past)
{
    const float x = clamp01(past / 1.5f), level = 0.6f * x * root(x);
    return level < 0.05f ? 0.0f : level;
}

static int driven(int layout, int side) /* as func_003F9D00: side below 0 is behind the centre of gravity */
{
    if (layout == 1)
        return side > 0;
    if (layout == 0 || (layout >= 5 && layout <= 7))
        return side < 0;
    return 1;
}

void gt4_pad_feel_step(char *conductor)
{
    const int count = *(int *)(conductor + 0xF8A0);
    int i, w, wheels;
    u8 *car = 0, *s = 0, *data, *info;
    float throttle, brake, abs = 0.0f, traction = 0.0f;
    for (i = 0; i < count && i < 32; i++) {
        car = (u8 *)gt4_grid_slot(conductor, 0x6698, 0x10A0, i);
        s = car + 0x104;
        if (s[0x466] == 0 && s[0x467] == 0) /* a pad drives it, not the computer */
            break;
        car = 0;
    }
    if (!car || !(data = *(u8 **)(car + 0x10)))
        return;
    info = func_00359510(data);
    wheels = info[1] < 4 ? info[1] : 4;
    throttle = F(s, 0x488);
    brake = F(s, 0x48C);
    for (w = 0; w < wheels; w++) {
        const u8 *wheel = car + 0x164 + w * 0xEC;
        const u8 *tyre = func_00360F80(data, w, wheel[0x89]);
        const int axle = info[0x14 + w];
        const float slip = F(wheel, 0x38); /* above 0 braking, below 0 driving */
        if (!(F(wheel, 0x48) > 0.0f))
            continue; /* off the ground */
        if (throttle > 0.05f && driven(data[0x234], (signed char)info[0x3C + w])) {
            const float best = -F(tyre, 0x164), circle = F(wheel, 0x58) * F(wheel, 0x4C);
            if (best > 0.0f) {
                const float along = slip < 0.0f ? -slip / best : 0.0f;
                const float a = F(wheel, 0x68), b = F(wheel, 0x6C);
                const float across = circle > 0.0f ? root(a * a + b * b) / circle : 0.0f;
                const float level = slip_level(root(along * along + across * across) - 1.0f);
                if (level > traction)
                    traction = level;
            }
        }
        if (brake > 0.05f && slip > 0.0f && F(tyre, 0x168) > 0.0f) {
            const float target = F(tyre, 0x168), over = slip - target;
            float level = 0.4f * clamp01((slip / target - 0.85f) / 0.15f);
            if (over > 0.0f) { /* the ABS lets the brake go by over * gain; without it the wheel locks */
                const float gain = F(data, 0x1024 + axle * 4) * F(wheel, 0x3C);
                level = 0.4f + 0.6f * clamp01(gain > 0.0f ? over * gain : over * 2.0f);
            }
            if (level > abs)
                abs = level;
        }
    }
    /* the traction control cutting the throttle (not a gear change's cut) */
    if (s[0x5F9] == 2 && s[0x522] != 3 && throttle > 0.0f) {
        const float level = slip_level(1.5f * clamp01(1.0f - F(s, 0x494) / throttle));
        if (level > traction)
            traction = level;
    }
    traction *= clamp01(throttle * 2.0f);
    {
        const float v = F(s, 0x53C);
        gt4_pad_feel(v < 0.0f ? -v : v, abs, traction);
    }
}
