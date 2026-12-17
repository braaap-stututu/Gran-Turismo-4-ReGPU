#include "types.h"
#include "grid_ext.h"

extern "C" s32 func_0034C190(s32 a, s32 b);
extern "C" void func_003F8540(void *dst, const void *src);
extern "C" void func_0045CDC8(s32 a, s32 b);
extern "C" s32 func_0045D0D8(s32 a);
extern "C" void *func_005A48D8(s32 a, s32 b, s32 c);

/* port: with the physics in ticks (func_0034DB30) a car carries state outside its block: the
   history of its wheels (func_00369DE8) and the engine levels' carry (func_003554A0). The lap
   record this keeps (the car block at +0x54) is what a time trial's ghost restarts each lap from
   (func_0035ABA8), so that state is kept beside it, found again by the record's bytes (the game
   copies records between its lap and best-lap slots). Without it the ghost left its lap after
   ~20 s at 360 Hz. */
extern "C" void gt4_dbg(const char *, ...);
struct WheelSnap { unsigned off, age; int count, head; float pos[16], vel[16], acc[16]; };
extern "C" int gt4port_wheel_history_save(const unsigned char *car, unsigned size, WheelSnap *out, int max) throw();
extern "C" void gt4port_wheel_history_load(unsigned char *car, unsigned size, const WheelSnap *in, int n) throw();
extern "C" int gt4port_carry_get(void *car, float out[2]) throw();
extern "C" void gt4port_carry_set(void *car, const float in[2]) throw();
struct GhostKeep { unsigned hash, used; float carry[2]; int wheels; WheelSnap wheel[8]; };
static GhostKeep g_keep[32];
static unsigned g_keep_clock;
static unsigned record_hash(const unsigned char *rec) {
    unsigned h = 2166136261u;
    for (unsigned i = 0; i < 0x10A0; i++)
        h = (h ^ rec[0x54 + i]) * 16777619u;
    return h | 1;
}
extern "C" void gt4port_ghost_keep(const void *record, void *car) throw() {
    const unsigned h = record_hash((const unsigned char *)record);
    GhostKeep *k = &g_keep[0];
    for (int i = 0; i < 32; i++) {
        if (g_keep[i].hash == h) { k = &g_keep[i]; break; }
        if (g_keep[i].used < k->used) k = &g_keep[i]; /* else the longest unused */
    }
    k->hash = h;
    k->used = ++g_keep_clock;
    gt4port_carry_get(car, k->carry);
    k->wheels = gt4port_wheel_history_save((const unsigned char *)car, 0x10A0, k->wheel, 8);
    static int told;
    if (!told++)
        gt4_dbg("ghost: lap state kept with %d wheel histories", k->wheels);
}
extern "C" void gt4port_ghost_give(const void *record, void *car) throw() {
    const unsigned h = record_hash((const unsigned char *)record);
    for (int i = 0; i < 32; i++)
        if (g_keep[i].hash == h) {
            g_keep[i].used = ++g_keep_clock;
            gt4port_carry_set(car, g_keep[i].carry);
            gt4port_wheel_history_load((unsigned char *)car, 0x10A0, g_keep[i].wheel, g_keep[i].wheels);
            return;
        }
    /* a lap from before (a saved ghost): the ghost's own leftovers go */
    static const float zero[2] = {0.0f, 0.0f};
    gt4port_carry_set(car, zero);
    gt4port_wheel_history_load((unsigned char *)car, 0x10A0, 0, 0);
}

extern "C" void func_0035AB08(s32 arg0, s32 arg1, s32 arg2) {
    s32 temp_s0;
    s32 temp_s2;
    s32 temp_off;

    temp_s2 = arg1 + 0x10F4;
    func_003F8540((void *)(arg1 + 0x54), (const void *)func_0034C190(arg0, arg2));
    gt4port_ghost_keep((const void *)arg1, (void *)func_0034C190(arg0, arg2)); /* port */
    func_005A48D8(temp_s2, 0, 0x400);
    temp_off = 0;
    temp_s0 = (s32)gt4_grid_slot((void *)arg0, 0xDA78, 0x4F0, arg2); /* GT4 port: grid > 6 cars */

    if ((u32)func_0045D0D8(temp_s0) < 0x401U) {
        func_0045CDC8(temp_s0, temp_s2);
    }
}
