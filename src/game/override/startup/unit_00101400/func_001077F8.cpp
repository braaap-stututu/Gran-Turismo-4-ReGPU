#include "types.h"
#include "spr.h"

struct DoubleBuf {
    s32 buf[2];
    s32 arg;
    s32 cur;
};

extern DoubleBuf D_006184C0;
extern "C" void func_004A1A00(s32, s32);
extern "C" void func_004A1BB0(void);
extern "C" int func_00575E60(int align, int size);
extern "C" unsigned gt4_guest_ram_top(void); /* src/hal/memory.cpp */
extern "C" void gt4_dbg(const char *, ...);

/* GT4 port: a picture's display list grows up from the start of its buffer and what goes to the GIF (textures) down from
   the end, and nobody checks that they meet: GT4's 640 KB are plenty for six cars. Sixteen with car_detail = ultra need
   more, and the two wrote over each other as the field set off (a hang or a crash). With a bigger grid the lists get
   buffers of their own in the RAM it adds (gt4_guest_ram_top: past eight cars). 1.5 MB held 32 cars; 64 on Paris's rally
   course drew 17 KB past it (the DMAC read garbage, the renderer crashed), so past 64 MB of RAM (24 cars) they get 3. */
static int kBigList = 0x180000;
static void big_lists(void) {
    static int done;
    if (done) return;
    done = 1;
    if (gt4_guest_ram_top() <= 0x02000000u) return;
    if (gt4_guest_ram_top() > 0x04000000u) kBigList = 0x300000;
    const int both = func_00575E60(0x40, 2 * kBigList);
    if (both == 0) return;
    D_006184C0.buf[0] = both;
    D_006184C0.buf[1] = both + kBigList;
    D_006184C0.arg = kBigList;
    gt4_dbg("grid: display lists of %d KB at %08X", kBigList >> 10, both);
}

/* The list that fills up says so, once for each 64 KB less room */
static void list_room(void) {
    static int said = 0x10000;
    const char *s = (const char *)spr_base();
    const int room = (*(const int *)(s + 0x1FC) & 0x0fffffff) - (*(const int *)(s + 0x1F8) & 0x0fffffff);
    if ((*(const int *)(s + 0x1F8) & 0x0fffffff) == 0 || room >= said) return;
    said = room - 0x10000;
    gt4_dbg("display list: %d KB of room left of %d KB", room >> 10, D_006184C0.arg >> 10);
}

extern "C" void func_001077F8(void) {
    list_room();
    big_lists();
    D_006184C0.cur = 1 - D_006184C0.cur;
    func_004A1A00(D_006184C0.buf[D_006184C0.cur], D_006184C0.arg);
    func_004A1BB0();
}
