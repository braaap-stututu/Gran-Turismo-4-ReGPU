/* Applies a loaded configuration block to global state: sets two doubled sizes (fields at +0x18/+0x1C, doubled) through 004A0BE0, stores
 * the result of 004390D0 on the sub-block at +0x24 in D_006184F0, passes field +0xC to 00472528 together with the PDISTD UNIT_MANAGER
 * global, writes the three bytes at +0x10..+0x12 into the first three words of that global, then runs 00439888 on the block at +0x1650 and
 * 00460AF8 on the field at +0x10B0. What the block configures is purpose unknown (the callee names are not recovered). */
#include "types.h"

struct Rep {
    s32 len;
    s32 cap;
    s32 ref;
    s32 sel;
};

struct Str {
    char *p;
    char pad[0xC];
};

struct S00659988 {
    const char *name;
};

extern s32 D_006184F0;
extern char PDISTD__UNIT_MANAGER[];
extern "C" void func_004A0BE0(s32, s32);
extern "C" void func_00472528(void *, s32);
extern "C" void func_00439888(void *);
extern "C" void func_00460AF8(s32);

struct func_004365B8_arg0 {
    char pad0[0xC];
    s32 unkC;
    char pad10[0x8];
    s32 unk18;
    s32 unk1C;
    char pad20[0x1090];
    s32 unk10B0;
};
struct func_004365B8_v_s1 {
    char pad0[0x4];
    s32 unk4;
    s32 unk8;
};

/* port: the widescreen option follows the picture's shape (src/hal/ultrawide.cpp gt4_game_wide), whatever
   the block, a new game's or a memory card's, says: it starts off, for a 4:3 TV. Both halves are set: the
   block's monitor record (func_00437110; the 3D view) and D_006184F0 (the HUD's layout). Applied with the
   options, as the menus start (func_0010B290) and as the ReGPU options are (regpu_options.c). */
extern "C" s32 gt4_game_wide(void);
extern "C" void func_00437110(char *config, s32 wide);

extern "C" void gt4_wide_apply(s32 *config) {
    const s32 wide = gt4_game_wide();
    func_00437110((char *)config, wide);
    D_006184F0 = wide;
}

extern "C" void func_004365B8(s32 *config) {
    char *unitManager;
    unitManager = (char *)&PDISTD__UNIT_MANAGER;
    func_004A0BE0((((struct func_004365B8_arg0 *)config)->unk18 << 1), (((struct func_004365B8_arg0 *)config)->unk1C << 1));
    gt4_wide_apply(config);
    func_00472528(unitManager, ((struct func_004365B8_arg0 *)config)->unkC);
    *(s32 *)(char *)unitManager = (s32)*(u8 *)((char *)config + 0x10);
    ((struct func_004365B8_v_s1 *)unitManager)->unk4 = (s32)*(u8 *)((char *)config + 0x11);
    ((struct func_004365B8_v_s1 *)unitManager)->unk8 = (s32)*(u8 *)((char *)config + 0x12);
    func_00439888((char *)config + 0x1650);
    func_00460AF8(((struct func_004365B8_arg0 *)config)->unk10B0);
    /* port: one memory card. Replays (+0x1148) and the photo album (+0x1178) use slot 1; their rows are
       hidden from Options (src/game/runtime/regpu_options.c), so a save made with slot 2 is put back. */
    config[0x1148 / 4] = 0;
    config[0x1178 / 4] = 0;
}
