#include "types.h"
/* GT4 port: the game heap's set-up. With the bigger grid option past eight cars the launcher maps more
   guest RAM than the PS2's 32 MB (src/hal/memory.cpp) and the heap runs on to its end: the PS2 heap
   ends at 0x01FF8000, under the EE main stack's 32 KB, which the port's native threads never use.

   Another program (an antivirus) can own a few blocks of that range (gt4_guest_hole). One at the end
   cuts the heap short; one further down is fenced off as a block in use that nobody frees. */
extern "C" void func_005720F0(void *arg0, s32 arg1, s32 arg2);
extern "C" void func_005A48D8(void *arg0, s32 arg1, s32 arg2);
extern "C" unsigned gt4_guest_ram_top(void); /* src/hal/memory.cpp */
extern "C" int gt4_guest_hole(int n, unsigned *lo, unsigned *hi); /* src/hal/memory.cpp */
extern "C" void func_005723D8(void *heap, void *block); /* takes a free block out of its bin */
extern "C" void func_005722F8(void *heap, void *block); /* puts one in */
extern "C" void gt4_dbg(const char *, ...);
extern s32 D_0065586C;
extern s32 D_00655870;
extern char D_008744D0[];
extern "C" void func_00575C78(void) {
    s32 s0 = (D_0065586C + 0xF) & -0x10;
    s32 end = D_00655870;
    const unsigned top = gt4_guest_ram_top();
    if (top > 0x02000000u && (unsigned)end <= 0x02000000u) {
        end = (s32)top;
        gt4_dbg("heap: the game heap runs to %08X (%u MB of guest RAM)", top, top >> 20);
    }
    unsigned lo, hi;
    int n = 0, i;
    while (gt4_guest_hole(n, &lo, &hi))
        n++;
    while (n > 0 && gt4_guest_hole(n - 1, &lo, &hi) && hi >= (unsigned)end) {
        if (lo < (unsigned)end) {
            end = (s32)lo;
            gt4_dbg("heap: the game heap ends at %08X, below another program's memory", lo);
        }
        n--;
    }
    s32 s1 = (end - s0) & -0x10;
    unsigned at = (unsigned)s0;
    for (i = 0; i < n; i++) {
        gt4_guest_hole(i, &lo, &hi);
        func_005A48D8((void *)at, 0, (s32)(lo - at));
        at = hi;
    }
    func_005A48D8((void *)at, 0, (s32)((unsigned)s0 + s1 - at));
    func_005720F0(D_008744D0, s0, s1);
    /* the heap: start, end, first block, bins; a block: previous, next, then its bin's links, or -1 and
       -1 in use. So far one free block, whose rest past each fence is the next. */
    unsigned *heap = (unsigned *)D_008744D0;
    unsigned *rest = (unsigned *)heap[2];
    if (n > 0) {
        /* The allocator loses track of the first block when that one's data needs more than 16-byte
           alignment and it is freed again (func_00572930 goes on with the address from before
           func_00572278 moved it). On the PS2 the first block is never freed; the split heap hands
           its blocks out in another order, so a small one that nobody frees goes first. */
        unsigned *first = rest;
        func_005723D8(heap, first);
        rest = first + 4;
        rest[0] = (unsigned)first;
        rest[1] = first[1];
        first[0] = 0;
        first[1] = (unsigned)rest;
        first[2] = first[3] = 0xFFFFFFFFu;
        func_005722F8(heap, rest);
    }
    for (i = 0; i < n; i++) {
        gt4_guest_hole(i, &lo, &hi);
        unsigned *fence = (unsigned *)(lo - 0x10);
        unsigned *after = (unsigned *)hi;
        func_005723D8(heap, rest);
        after[0] = (unsigned)fence;
        after[1] = rest[1];
        fence[0] = (unsigned)rest;
        fence[1] = hi;
        fence[2] = fence[3] = 0xFFFFFFFFu;
        rest[1] = (unsigned)fence;
        func_005722F8(heap, rest);
        func_005722F8(heap, after);
        rest = after;
        gt4_dbg("heap: %08X-%08X fenced off, another program's memory", lo, hi);
    }
}
