typedef int s32;

struct Obj {
    char pad0[0xC8];
    s32 unkC8;
};

extern "C" long long func_0055F0F8(s32 arg0, s32 arg1);

extern "C" s32 func_00612690(Obj *arg0, int gt4_p1 = 0) {
    return func_0055F0F8(arg0->unkC8, gt4_p1);
}
