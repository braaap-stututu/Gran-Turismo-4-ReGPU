/* compiler: ee-gcc2.96-no-strict-aliasing */
typedef unsigned char u8;
typedef short s16;
typedef float f32;
typedef int I128 __attribute__((mode(TI)));

struct VEntry {
    s16 delta;
    s16 index;
    void *fn;
};

struct Course;

struct EntryList {
    char pad0[8];
    struct Entry **entries;
};

struct Owner {
    char pad0[0x60];
    EntryList *list;
    char pad64[0x80 - 0x64];
    Course *course;
};

struct Entry {
    char pad0[0x20];
    char spec[0x3444 - 0x20];
    int start;
    char pad3448[0x3468 - 0x3448];
    char settings[4];
};

struct CarState {
    char pad0[0x32];
    u8 type;
    char pad33[0x10D1 - 0x33];
    u8 x10D1;
};

struct Entrant {
    char pad0[0x10];
    CarState *state;
    char pad14[0x9A0 - 0x14];
    char x9A0[0x10A0 - 0x9A0];
};

struct CarData {
    char data[0x1100];
};

struct Event {
    u8 op;
    u8 b1;
    u8 b2;
    u8 b3;
};

struct ADPSource {
    char pad0[0x23];
    u8 x23;
    u8 x24;
    u8 x25;
};

struct Conductor {
    Owner *owner;
    char pad4[0x98 - 4];
    CarData carData[11];
    char pad[0xCBD8 - 0x98 - 11 * 0x1100];
    Course *course;
    u8 mode;
    char padCBDD[0xCBE3 - 0xCBDD];
    u8 xCBE3;
    u8 xCBE4;
    char padCBE5[1];
    u8 code[8];
    char padCBEE[0xCBF4 - 0xCBEE];
    s16 xCBF4;
    char padCBF6[0xCBFC - 0xCBF6];
    int timer[12];
    char padCC2C[0xCD7C - 0xCC2C];
    char grid[0xDA50 - 0xCD7C];
    char xDA50[0xF858 - 0xDA50];
    u8 xF858;
    char padF859[0xF866 - 0xF859];
    u8 xF866[6];
    s16 xF86C[6];
    s16 delay[6];
    s16 xF884;
    u8 xF886;
    u8 xF887;
    char padF888[0xF8A0 - 0xF888];
    int count;
    char padF8A4[0xF8F8 - 0xF8A4];
    Event evB[6];
    Event evA[6];
    char padF928[0x10140 - 0xF928];
    char *vtbl;
};

struct Vec {
    f32 x;
    f32 y;
    f32 z;
    f32 w;
};

static inline f32 vx(I128 v) {
    f32 f;
    __builtin_memcpy(&(f), &(v), 4);
    return f;
}

/* GT4 port: dsra32 on the low doubleword */
static inline I128 vsr32(I128 v) {
    I128 r = v;
    __builtin_memcpy((char *)&r, (char *)&v + 4, 4);
    return r;
}

/* GT4 port: pcpyud, the high doubleword */
static inline I128 vhi(I128 v) {
    I128 r = v;
    __builtin_memcpy((char *)&r, (char *)&v + 8, 8);
    return r;
}

#include "grid_ext.h"
/* GT4 port: grid > 6 cars: per-car arrays 6.. live in overflow storage (identical addresses for i < 6) */
#define GRID_EVA(c, i) ((Event *)gt4_cslot((c), 0xF910, sizeof(Event), (i)))
#define GRID_EVB(c, i) ((Event *)gt4_cslot((c), 0xF8F8, sizeof(Event), (i)))
#define GRID_CARDATA(c, i) ((CarData *)gt4_cslot((c), 0x98, 0x1100, (i)))
#define GRID_TIMER(c, i) (*(int *)gt4_cslot((c), 0xCBFC, 4, (i)))
#define GRID_DELAY(c, i) (*(s16 *)gt4_cslot((c), 0xF878, 2, (i)))
#define GRID_F86C(c, i) (*(s16 *)gt4_cslot((c), 0xF86C, 2, (i)))
#define GRID_F866(c, i) (*(u8 *)gt4_cslot((c), 0xF866, 1, (i)))

/* GT4 port: grid > 6 cars: with the grid off every index stays on the game's inline array */
static inline void *gt4_cslot(Conductor *c, unsigned off, unsigned stride, int i) { return (i < 6 || !gt4_grid_on()) ? (void *)((char *)c + off + (unsigned)i * stride) : gt4_grid_slot((void *)c, off, stride, i); }

extern char D_0069F648[];

extern "C" {
void func_0034C7E0(Conductor *) throw();
u8 DynamicsConductor__getCourseType(Conductor *) throw();
Entrant *func_0034C190(Conductor *, int) throw();
void func_00343AB8(Entrant *, Conductor *, Owner *, CarData *) throw();
void func_00343ED0(Entrant *) throw();
void func_00344040(Entrant *) throw();
ADPSource *GetADPsource(Conductor *, int, unsigned int);
void func_00414658(char *, Conductor *);
void func_0046B0A8(char *, Course *);
int func_0046B9F0(char *);
void func_00360348(Conductor *);
void func_003F0100(...);
void *func_005A48D8(void *, int, unsigned int);
void func_003F3B68(char *, char *, int, int, int, char *);
I128 func_003952C0(Course *, int);
f32 func_00395228(Course *, int);
extern "C" int func_00363B10__gt4ford(Entrant *, char *, int, int, int, int, int, int, float, float, float, float, int, int, char *) __asm__("_func_00363B10"); /* GT4 port: the definition orders its float parameters differently (separate registers on the EE) */
static inline int func_00363B10(Entrant * gt4_f0, char * gt4_f1, int gt4_f2, f32 gt4_f3, f32 gt4_f4, f32 gt4_f5, f32 gt4_f6, int gt4_f7, int gt4_f8, int gt4_f9, int gt4_f10, int gt4_f11, int gt4_f12, int gt4_f13, char * gt4_f14) { return func_00363B10__gt4ford(gt4_f0, gt4_f1, gt4_f2, gt4_f7, gt4_f8, gt4_f9, gt4_f10, gt4_f11, gt4_f3, gt4_f4, gt4_f5, gt4_f6, gt4_f12, gt4_f13, gt4_f14); }
void func_003F2560(Entrant *);
int func_004462A0(char *);
void func_00385410(char *, char *);
void func_0035DCF0(Entrant *);
void func_003F1E60(Conductor *);
void func_003F71A0(Entrant *, int);
}

static inline VEntry *ventry(Conductor *self, int off) {
    return (VEntry *)(self->vtbl + off);
}

/* GT4 port: the start type option. A race against other cars starts as its course has it (a rolling start when
   the course's start code says so) or as the player chose. Only GT4's ordinary races: the single player's own
   conductor (not licences, missions, free runs, two players), an event that stands on the grid when it doesn't
   roll (start type 2), no car with a place, speed or count of its own, and a course with a lap (a drag strip
   has no run-up). A replay starts as its race did: gt4port_start_used is what the race ran with, kept in the
   replay's header beside its physics rate (func_0034DB30.cpp). */
#include "race_options.h"
extern char DynamicsConductorSinglePlayer__vtable[];
extern "C" { int gt4port_start_used = GT4_START_GAME; }
static void gt4_choose_start(Conductor *self) {
    char *base = *(char **)((char *)self->owner + 0x84); /* RaceBase */
    const int replay = base && *(unsigned *)(base + 0xCC8) >= 2;
    const char *info = *(const char **)((char *)self->owner + 0x70);
    const int want = replay ? gt4port_start_used : gt4_start_type();
    const int rolls = self->code[0] != 0 && self->xF886 != 0;
    int i;
    if (!replay)
        gt4port_start_used = GT4_START_GAME;
    gt4_dbg("race start: %s, wanted %d, the course %s, start type %d, %d cars, course kind %d, replay %d",
            self->vtbl == DynamicsConductorSinglePlayer__vtable ? "single player" : "other", want, rolls ? "rolls" : "stands",
            info[0x40], self->count, ((u8 *)self)[0xCBDE], replay);
    if (want == GT4_START_GAME || (want == GT4_START_ROLLING) == rolls)
        return;
    if (self->vtbl != DynamicsConductorSinglePlayer__vtable || info[0x40] != 2 || self->count < 2 || ((u8 *)self)[0xCBDE] == 1)
        return;
    for (i = 0; i < self->xF858 + 1; i++)
        if (GRID_DELAY(self, i) || GRID_F86C(self, i) || GRID_F866(self, i))
            return;
    if (want == GT4_START_STANDING) {
        self->xF886 = 0;
    } else {
        /* the course's own values where it has them, else the game's defaults (as above), or on dirt and snow a
           shorter, slower run-up that takes the same time. (GT4 stands on those and on High-Speed Ring, Midfield
           and Apricot Hill.) */
        const int loose = DynamicsConductor__getCourseType(self) == 2 || DynamicsConductor__getCourseType(self) == 3;
        ADPSource *src = GetADPsource(self, DynamicsConductor__getCourseType(self), 0);
        self->xF884 = src->x23 ? -(src->x23 * 10) : loose ? -300 : -400;
        self->xF886 = src->x24 ? src->x24 : loose ? 60 : 80;
        self->xF887 = src->x25 ? src->x25 : 20;
    }
    gt4port_start_used = want;
}

extern "C" void DynamicsConductor__initialize(Conductor *self, int mode) {
    int m = (u8)mode;
    Owner *owner = self->owner;
    Course *course = owner->course;
    int i;

    self->mode = mode;
    self->course = course;
    if (m == 1)
        self->mode = 0;
    else if (m == 3)
        self->mode = 2;
    func_0034C7E0(self);
    if (self->code[0]) {
        ADPSource *src = GetADPsource(self, DynamicsConductor__getCourseType(self), 0);
        int d = -(src->x23 * 10);
        self->xF884 = d;
        self->xF886 = src->x24;
        self->xF887 = src->x25;
        if (d == 0)
            self->xF884 = -400;
        if (self->xF886 == 0)
            self->xF886 = 80;
        if (self->xF887 == 0)
            self->xF887 = 20;
        int n = self->xF858 + 1;
        for (i = 0; i < n; i++) {
            if (GRID_DELAY(self, i) || GRID_F86C(self, i) || GRID_F866(self, i))
                self->xF886 = 0;
        }
        {
            VEntry *e = ventry(self, 0x30);
            if (((int (*)(char *))e->fn)((char *)self + e->delta))
                self->xF886 = 0;
        }
    }
    gt4_choose_start(self); /* GT4 port */
    self->xCBE4 = 0;
    self->xCBE3 = 0;
    self->xCBF4 = 0;
    func_00414658(self->grid, self);
    func_0046B0A8(self->xDA50, self->course);
    func_0046B9F0(self->xDA50);
    func_00360348(self);
    func_003F0100(self, mode);
    {
        VEntry *e = ventry(self, 0xD0);
        ((void (*)(char *, int))e->fn)((char *)self + e->delta, 1);
    }
    for (i = 0; i < self->count; i++) {
        Entry *entry = owner->list->entries[i];
        Entrant *car = func_0034C190(self, i);
        char *spec = entry->spec;
        Vec pos;
        Vec rot;
        struct { int v; char pad[60]; } control__gt4buf; /* GT4 port: the callee fills a stack buffer here, not one word */
        int &control = control__gt4buf.v;
        struct { int v; char pad[60]; } arg4__gt4buf; /* GT4 port: the callee fills a stack buffer here, not one word */
        int &arg4 = arg4__gt4buf.v;
        struct { int v; char pad[60]; } arg5__gt4buf; /* GT4 port: the callee fills a stack buffer here, not one word */
        int &arg5 = arg5__gt4buf.v;
        struct { int v; char pad[60]; } grid__gt4buf; /* GT4 port: the callee fills a stack buffer here, not one word */
        int &grid = grid__gt4buf.v;
        char cfg[0x600];
        struct { int v; char pad[60]; } mode2__gt4buf; /* GT4 port: the callee fills a stack buffer here, not one word */
        int &mode2 = mode2__gt4buf.v;
        struct { int v; char pad[60]; } distance__gt4buf; /* GT4 port: the callee fills a stack buffer here, not one word */
        int &distance = distance__gt4buf.v;
        struct { int v; char pad[60]; } speed__gt4buf; /* GT4 port: the callee fills a stack buffer here, not one word */
        int &speed = speed__gt4buf.v;
        I128 p;
        int start;

        func_005A48D8(GRID_EVA(self, i), 0, sizeof(Event));
        func_005A48D8(GRID_EVB(self, i), 0, sizeof(Event));
        func_00343AB8(car, self, owner, GRID_CARDATA(self, i));
        {
            VEntry *e = ventry(self, 0xE8);
            ((void (*)(char *, int, int *, int *, int *, int *))e->fn)((char *)self + e->delta, i, &grid, &arg4,
                                                                       &control, &arg5);
        }
        func_003F3B68(cfg, spec, grid, DynamicsConductor__getCourseType(self), 0, D_0069F648);
        start = entry->start;
        p = func_003952C0(owner->course, start);
        pos.x = vx(p);
        pos.y = -vx(vhi(p));
        pos.z = vx(vsr32(p));
        rot.z = func_00395228(owner->course, start);
        mode2 = 0;
        distance = 0;
        speed = 0;
        {
            VEntry *e = ventry(self, 0xF0);
            ((void (*)(char *, int, int *, int *, int *))e->fn)((char *)self + e->delta, i, &mode2, &distance,
                                                                &speed);
        }
        func_00363B10(car, cfg, -1, pos.x, pos.y, pos.z, rot.z, control, arg4, arg5, i, mode2, distance, speed,
                      entry->settings);
        GRID_TIMER(self, i) = 0;
        if (speed == 0)
            GRID_TIMER(self, i) = GRID_DELAY(self, i) * 60;
        func_003F2560(car);
        {
            CarState *st = car->state;
            st->x10D1 = 0;
            if (func_004462A0(spec))
                st->x10D1 = 1;
            else if (st->type == 2)
                st->x10D1 = 1;
        }
        func_00385410(spec, car->x9A0);
        func_0035DCF0(car);
        func_00343ED0(car);
        func_00344040(car);
    }
    func_003F1E60(self);
    {
        VEntry *e = ventry(self, 0xD8);
        ((void (*)(char *, int))e->fn)((char *)self + e->delta, 1);
    }
    for (i = 0; i < self->count; i++)
        func_003F71A0(func_0034C190(self, i), 0);
}
