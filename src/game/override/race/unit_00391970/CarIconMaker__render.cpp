/* compiler: ee-gcc2.96-no-strict-aliasing */
#include "grid_ext.h"
typedef int s32;
struct Pair { s32 a, b; };
struct Cnt { s32 count; };
struct Inner { char pad[0x60]; Cnt *f60; };
struct Obj {
    char pad0[0x6C]; s32 f6C; Pair *f70; Inner *f74; char pad78[4]; s32 f7C;
};
struct Local { char b[0x40]; };
extern "C" s32 func_001052E0(void *, s32, s32, s32);
extern "C" void func_001059F8(void *, s32, s32);
extern "C" void func_00105280(void *, s32);
extern "C" void func_00393D20(Obj *, s32, void *, s32, s32, s32);
extern "C" void gt4_dbg(const char *, ...);
extern "C" s32 gt4_icon_buffer_alloc(s32 size); /* runtime/grid_ext.c */
extern "C" void gt4_icon_buffer_free(s32 p);

/* GT4 port: grid > 6 cars. A race keeps six car icon slots at +0x22708 (an icon and a small icon
   in one 0x4000-byte game-heap buffer each), and the results, the split popups and the HUD read the
   slot of a car by its number, so cars 7 and up read past them (the results' missing or broken
   icons). With more cars the icons go to a table of GT4_GRID_MAX slots: the race's six, then ones
   allocated here like the race's (game heap: the GS copies an icon to guest RAM only), freed with
   the race's first slot (func_00393738). The table is handed to whatever held the race's: the
   display (+0xE440, +8), the window at +0xE424 (+0x14) and the results (func_003DF970, +0x60). */
static Pair g_pairs[GT4_GRID_MAX];
static Pair *g_base;   /* the race's six (0: no extra slots) */
static void *g_holder; /* the last func_003DF970 target */
extern "C" void gt4_icon_pairs_note(void *holder) throw() { g_holder = holder; }
extern "C" void gt4_icon_pairs_release(void *base) {
    if (!g_base || base != (void *)g_base)
        return;
    for (int i = GT4_GRID_GAME; i < GT4_GRID_MAX; i++) {
        if (g_pairs[i].a)
            gt4_icon_buffer_free(g_pairs[i].a);
        g_pairs[i].a = g_pairs[i].b = 0;
    }
    g_base = 0;
}
static void swap_ptr(char *where, Pair *from, Pair *to) {
    if (where && *(Pair **)where == from)
        *(Pair **)where = to;
}
static Pair *extend(Pair *base, s32 cars, void *list) {
    if (!gt4_grid_on() || cars <= GT4_GRID_GAME)
        return 0;
    /* only a race's table: the menus make icons too (more than six of them on some pages); a race
       hands its cars at +0x6C to the maker (CarIconMaker__structor_1) */
    if ((unsigned)(char *)base < 0x100000u || *(void **)((char *)base - 0x22708 + 0x6C) != list)
        return 0;
    if (g_base && g_base != base)
        gt4_icon_pairs_release(g_base); /* a race that never freed its slots */
    if (g_base != base) {
        for (int i = 0; i < GT4_GRID_MAX; i++)
            g_pairs[i].a = g_pairs[i].b = 0;
        for (int i = 0; i < GT4_GRID_GAME; i++)
            g_pairs[i] = base[i];
        for (int i = GT4_GRID_GAME; i < GT4_GRID_MAX && i < cars; i++) {
            char *m = (char *)gt4_icon_buffer_alloc(0x4000);
            if (!m)
                break;
            g_pairs[i].a = (s32)m;
            g_pairs[i].b = (s32)(m + 0x3000);
        }
        g_base = base;
    }
    char *race = (char *)base - 0x22708;
    swap_ptr(race + 0xE440 + 8, base, g_pairs);
    swap_ptr(*(char **)(race + 0xE424) ? *(char **)(race + 0xE424) + 0x14 : 0, base, g_pairs);
    swap_ptr(g_holder ? (char *)g_holder + 0x60 : 0, base, g_pairs);
    return g_pairs;
}

static void render_icons(Obj *self, Pair *pairs, s32 i, s32 end) {
    for (; i < end && i < self->f74->f60->count; i++) {
        struct { Local v; char pad[96]; } loc__gt4buf; /* GT4 port: the callee fills the caller's stack buffer, which may be longer than this struct */
        Local &loc = loc__gt4buf.v;
        func_001052E0(&loc, 2, 0x60, 0x40);
        func_00393D20(self, i, &loc, 0x80, 0x40, 0);
        func_001059F8(&loc, pairs[i].a, 2);
        func_00105280(&loc, 2);
        func_001052E0(&loc, 2, 0x40, 0x20);
        func_00393D20(self, i, &loc, 0x40, 0x20, 1);
        func_001059F8(&loc, pairs[i].b, 2);
        func_00105280(&loc, 2);
    }
}

/* The maker is a game object: it renders on its first frame (f7C 0 -> 1); CarIconMaker__virtual_06
   counts its frames and ends it on the third. GT4 port: grid > 6 cars: a frame's packet holds about
   fourteen icons (16 ran over into the game heap), so each frame renders eight: the first frame
   (f7C 0), then f7C 2 again and again (set back to 1, so virtual_06 doesn't end the maker) until
   every car has one. */
#define GT4_ICONS_A_FRAME 8
static s32 g_next; /* the next car to get its icons */
extern "C" void CarIconMaker__render(Obj *self) {
    s32 lim = self->f6C;
    Pair *pairs = self->f70;
    if (gt4_grid_on() && lim > GT4_GRID_GAME) {
        Pair *ext = self->f7C == 0 ? extend(self->f70, lim, self->f74) : (g_base == self->f70 ? g_pairs : 0);
        if (ext) {
            pairs = ext;
            if (lim > GT4_GRID_MAX)
                lim = GT4_GRID_MAX;
            for (int j = GT4_GRID_GAME; j < lim; j++)
                if (!pairs[j].a) { lim = j; break; } /* the heap had no room for more */
        } else {
            lim = GT4_GRID_GAME;
        }
    }
    if (self->f7C == 0) {
        g_next = lim > GT4_ICONS_A_FRAME && pairs != self->f70 ? GT4_ICONS_A_FRAME : lim;
        render_icons(self, pairs, 0, g_next);
        self->f7C = self->f7C + 1;
    } else if (self->f7C == 2 && pairs != self->f70 && g_next < lim) {
        const s32 end = g_next + GT4_ICONS_A_FRAME < lim ? g_next + GT4_ICONS_A_FRAME : lim;
        render_icons(self, pairs, g_next, end);
        g_next = end;
        if (end < lim)
            self->f7C = 1; /* virtual_06 makes it 2 again: one more frame */
        else
            gt4_dbg("grid: car icons for %d cars", lim);
    }
}
