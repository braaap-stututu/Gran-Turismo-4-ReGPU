struct Buffers_00461150 {
    char pad0[0xC];
    void *mC;
    void *m10;
};

extern "C" Buffers_00461150 D_008468D0;
extern "C" void func_004610E8(...);
extern "C" void *func_00578CB0(int size);

/* Port: m10 takes a page's whole .sqt file, read with no size check. The game's 0x19000 fits its
   own songs (the largest, race.sqt, is 98444 bytes); a longer replacement ran over the heap after
   it. 0x30000 holds five GT2 menu songs (169 KB). */
extern "C" void func_00461150(int gt4_a0, int gt4_a1, int gt4_a2, int gt4_a3) {
    func_004610E8(gt4_a0, gt4_a1, gt4_a2, gt4_a3);

    if (D_008468D0.m10 == 0) {
        D_008468D0.m10 = func_00578CB0(0x30000);
    }
    if (D_008468D0.mC == 0) {
        D_008468D0.mC = func_00578CB0(0x2800);
    }
}
