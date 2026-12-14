/* port: the DualShock 2's pressures scaled over their whole range (linear_pressures) */
/* compiler: ee-gcc2.96-no-strict-aliasing */
typedef int s32; typedef unsigned short u16; typedef float f32;
#define M2C_FIELD(p,t,o) (*(t)((char *)(p) + (o)))
extern "C" void func_0043A138(void *) throw();
extern "C" float func_0043BAC8(int) throw() __attribute__((const));
extern "C" void func_0043BBC0(void *, void *, void *, int) throw();
extern "C" void func_0043C4D0(void *, void *, void *, int) throw();
extern "C" void func_0043C768(void *, void *, void *, int) throw();
extern "C" void func_0043CA78(void *, void *, void *, int) throw();
extern "C" void func_0043D288(void *, void *, void *, int);
extern "C" short func_0055EF50(void *, int);
extern "C" int func_0055F048(void *, int);
extern "C" int func_0055F0A0(void *, int);
extern "C" void *func_0055F1F0(void *);
extern "C" void gt4_pad_trigger_use(int l2, int r2) throw(); /* hal/iop_pad.cpp */
extern "C" int gt4_pad_pressure_linear(void) throw(); /* hal/iop_pad.cpp: 0 with GT4_PS2_PRESSURE=1 */

/* port: func_0043BBC0 (no decomp source; R5900 disassembly at 0x43BE90-0x43C064) maps each of a
 * type-5 pad's 12 pressures (channel order D_006A64E0) to the function its config byte names
 * (cfg+0x1D+k, the four d-pad ones off in mode 2): ids 4 accelerate (+8), 5 brake (+0xA), 6 (+0xE),
 * 7 (+0xC), each min(min(2p, 256) * 100 / D, 256) << 4 with D 35, 65, 20, 35, so full at pressure
 * 45, 84, 26, 45 of 255. A DualShock 2 needs a hard press to get there; a PC pad's analog trigger
 * reaches it in the first third of its travel. Here the same values are written again, linear
 * over the whole range (255 full, 4096), in the same order (the last channel with pressure wins).
 * Fully pressed buttons (255) read as before. */
static const unsigned char kPressureChannel[12] = { 5, 4, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 }; /* D_006A64E0 */
static void linear_pressures(char *cfg, void *state, char *words, int mode) {
    gt4_pad_trigger_use(*(signed char *)(cfg + 0x1D + 10), *(signed char *)(cfg + 0x1D + 11)); /* what L2 and R2 do */
    if (!gt4_pad_pressure_linear()) return;
    char *out = *(char **)state;
    for (int k = 0; k < 12; k++) {
        const int id = (mode == 2 && k < 4) ? -1 : (int)*(signed char *)(cfg + 0x1D + k);
        if (id < 4 || id > 7) continue;
        const short w = func_0055EF50(words, kPressureChannel[k]);
        if (w == 0) continue;
        const short v = (short)(((w & 0xFF) * 4096 + 127) / 255);
        switch (id) {
        case 4: M2C_FIELD(out, short *, 8) = v; break;
        case 5: M2C_FIELD(out, short *, 0xA) = v; break;
        case 6: M2C_FIELD(out, short *, 0xE) = v; break;
        case 7: M2C_FIELD(out, short *, 0xC) = v; break;
        }
    }
}
/* port: a PC wheel's handbrake and H-shifter (src/host/wheel.cpp), given as GT4's own controller functions
 * the DFP's buttons are set to (func_00438870, ids as the name table at 0x622E28 gives them: 6 BUTTON_SIDEBRAKE, 2
 * SHIFTDOWN, 3 SHIFTUP, 7 REVERSEGEAR), so they work whatever GT4's DFP set-up has on its buttons. */
extern "C" void func_00438870(void *, int, int);
extern "C" int gt4_wheel_handbrake(void);
extern "C" int gt4_wheel_shift(void);
static void wheel_extras(void *out) {
    if (gt4_wheel_handbrake()) func_00438870(out, 6, 1);
    const int id = gt4_wheel_shift();
    if (id >= 0) func_00438870(out, id, 1);
}
static inline int word(char *p) { return M2C_FIELD(p,u16 *,2); }
static inline int has(int v, int mask) { return (v & mask) == mask; }
static inline int modeIs(int v, int k) { return v == k; }
static inline int merge(int bits, int value) { return bits | value; }
static inline int buttons(int flags, int mask) {
    int result;
            result = 0;
            if (flags & 0x800) result |= 1;
            if (flags & 0x200) result |= 0x8000;
            if ((flags & mask) == mask) {
                result |= 0x80;
                if (flags & 0x80) result |= 0x100;
                if (flags & 0x20) result |= 0x200;
            }
            if ((flags & mask) == 0) {
                if (flags & 0x10) result |= 0x20;
                result = merge(flags & 0x40, result);
                if (flags & 0x80) result |= 4;
                if (flags & 0x20) result |= 8;
            }
            if (flags & 0x1000) result |= 0x10000;
            if (flags & 0x2000) result |= 0x20000;
            if (flags & 0x4000) result |= 0x2800;
    return result;
}
static inline void *run(char *arg0, void *arg1, char *arg2, s32 arg3, int mode2) {
    s32 temp_a2;
    s32 temp_a2_2;
    s32 temp_a2_3;
    s32 temp_a2_4;
    s32 temp_a2_5;
    s32 temp_a3;
    char *temp_s0;
    s32 temp_s1;
    s32 temp_s1_2;
    s32 temp_v0;
    void *temp_v0_2;
    s32 var_a2;
    s32 var_v0;
    s32 var_v1;
    int temp_a0;

    temp_s0 = arg2 + 4;
    M2C_FIELD(arg0, s32 *, 4) = (s32) M2C_FIELD(arg2, u16 *, 2);
    func_0043A138(arg1);
    int bits = func_0055F048(func_0055F1F0(arg2), 0);
    M2C_FIELD(arg1, s32 *, 0x18) |= bits;
    M2C_FIELD(arg1, f32 *, 8) = func_0043BAC8(func_0055EF50(temp_s0, 2));
    M2C_FIELD(arg1, f32 *, 0xC) = (f32) -func_0043BAC8(func_0055EF50(temp_s0, 3));
    M2C_FIELD(arg1, f32 *, 0x10) = func_0043BAC8(func_0055EF50(temp_s0, 0));
    M2C_FIELD(arg1, f32 *, 0x14) = (f32) -func_0043BAC8(func_0055EF50(temp_s0, 1));
    if ((arg3 == 0) || (arg3 == mode2)) {
        temp_a0 = word(arg2);
        temp_v0 = ((s32) temp_a0 >> 4) & 0xF;
        if (temp_v0 < 6) {
            if (__builtin_expect(temp_v0, 0)) {
                func_0043BBC0(arg0 + 0x18, arg1, arg2, arg3);
                if (temp_v0 == 5) linear_pressures(arg0 + 0x18, arg1, temp_s0, arg3); /* port */
            }
        }
        var_v1 = word(arg2) & 0xF;
        switch (var_v1) {                           /* irregular */
        case 1:
            func_0043C4D0(arg0 + 0x48, arg1, arg2, arg3);
            break;
        case 2:
            func_0043C768(arg0 + 0x64, arg1, arg2, arg3);
            break;
        case 3:
            func_0043CA78(arg0 + 0x8C, arg1, arg2, arg3);
            wheel_extras(arg1); /* port */
            break;
        }
    }
    switch (arg3) {
    case 1:
        func_0043D288(arg0, arg1, arg2, 1);
        break;
    case 3:
    case 4: {
            func_0043D288(arg0, arg1, arg2, arg3);
            temp_v0_2 = func_0055F1F0(arg2);
            temp_s1 = func_0055F048(temp_v0_2, 1);
            temp_s1_2 = temp_s1 | func_0055F0A0(temp_v0_2, 1);
            var_a2 = buttons(temp_s1_2, 0x400);
            M2C_FIELD(arg1, s32 *, 0x1C) |= var_a2;
        break;
        }
    }
    return arg1;
}

extern "C" void *func_0043CF90(char *a, void *b, char *c, int d) { return run(a,b,c,d,2); }
