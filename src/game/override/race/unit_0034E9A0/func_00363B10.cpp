/* compiler: ee-gcc2.96-no-strict-aliasing */
/* Per-car (re)initialisation for the start or restart of a race, called from DynamicsConductor::initialize for entry `index`. In order: choose
 * the grid stage (start 0..2 from the section-set offset when a start distance is given), load default car settings (003433E8) or the given
 * settings block (0035DCA8), copy the entry's body kind from the race entry list, build the driver-assist flag byte at state +0x4E5 from the
 * entry's three assist settings (forced off in some game types and by data checks) and two option bytes of D_00620CD8, run the setup
 * routine 00361908 on the car data (temporarily swapping two data records in game type 2), and reset the physics block. The start position
 * comes from one of three sources chosen by mode: the course query 0034C5E0 (modes 1..5, with `distance` wrapped by the course length into a
 * lap count and an offset, and the lane found through 0046B108), the table at conductor+0xDA50 via 0046BEC0 (modes 6 and 7), or the
 * coordinates given (modes 0 and 8 additionally shift them by the car's length along the heading). Placement is then done by 003630C0, and a
 * long list of state fields (lap +0x4AC, section +0x4AE, flags, penalties, timers such as 120/180/300 for some modes) is reset. A start
 * speed (speed * 0x1.1c71c6p-2, i.e. km/h to m/s) is applied through 00363868 and the result of 00361908 is returned. The meaning of mode
 * values and of most state fields (named by offset) is inferred from this use only; the mode numbers are not named anywhere. */
#include "grid_ext.h"
typedef unsigned char u8;
typedef signed char s8;
typedef int I128 __attribute__((mode(TI)));

struct VEntry { short d, i; int (*f)(char *); };
struct VEntryF { short d, i; float (*f)(char *); };
struct VEntryFI { short d, i; float (*f)(char *, int); };

struct Entry { char p0[0x343C]; int m343C; char p3440[4]; int m3444; char p3448[4]; int m344C; int m3450; int m3454; int m3458; };
struct EntryList { char p0[8]; Entry **e; };
struct Race { char p0[0x60]; EntryList *m60; char p64[0x1C]; char *m80; };
struct Car { float m0; char p4[0x2D]; u8 m31; char p32[0x10D4 - 0x32]; float m10D4; float m10D8; };
struct Con {
    char p0[0xCBDE]; u8 mCBDE;
    char pCBDF[0xDA50 - 0xCBDF]; char mDA50[0xF818 - 0xDA50]; char mF818[0xFB2C - 0xF818];
    char mFB2C[6][0xD4];
    char *m10024[6];
    char p1003C[0x10140 - 0x1003C]; char *vtbl;
};
struct State {
    char p0[0x440]; u8 m440; s8 m441; char p442[0x466 - 0x442]; s8 m466;
    char p467[0x4A4 - 0x467]; float m4A4; char p4A8[4]; short m4AC; u8 m4AE; u8 m4AF;
    u8 m4B0; u8 m4B1; u8 m4B2; char p4B3; u8 m4B4; char p4B5[2]; u8 m4B7; short m4B8; short m4BA; u8 m4BC;
    char p4BD[0x4DC - 0x4BD]; int m4DC; float m4E0; u8 m4E4; u8 m4E5;
    char p4E6[0x526 - 0x4E6]; u8 m526; char p527[0x590 - 0x527]; short m590;
    char p592[0x5C1 - 0x592]; u8 m5C1; u8 m5C2; u8 m5C3; char p5C4[0x5FA - 0x5C4]; u8 m5FA; u8 m5FB;
    char p5FC[0x614 - 0x5FC]; int m614; char p618[0x62C - 0x618];
    u8 m62C; u8 m62D; u8 m62E; u8 m62F; u8 m630; u8 m631; u8 m632; char p633[0x64C - 0x633];
    short m64C; s8 m64E; s8 m64F; char p650[0x65B - 0x650]; u8 m65B;
};
struct Physics { char p0[0x28]; float m28; };
struct Self { Race *race; Con *con; char *m8; int mC; Car *car; Physics physics; char p[0x104 - 0x14 - sizeof(Physics)]; State state; };
struct Data { char p0[4]; char recs[0x1F5 - 4]; u8 m1F5; char p1F6[9]; u8 m1FF; };

extern "C" {
void func_003433E8(char *);
int func_003452F0(Self *);
int func_00345400(Self *);
void func_003455F0(Self *);
void func_003487F0(Self *, int);
float DynamicsConductor__GetCourseLength(Con *);
int DynamicsConductor__GetStartVOffsetBySectionSet(Con *);
int func_0034C470(Con *);
int func_0034C5E0(Con *, int *, float *, float *, float *, float *, int, int);
int func_0034C760(Con *, int);
u8 DynamicsConductor__getCourseType(Con *);
int func_0034C998(Con *);
void func_00350EB0(Self *) throw();
void func_00354AF8(Self *, char *, int) throw();
void func_00355840(Self *) throw();
void func_00355DC8(Self *) throw();
void func_0035C7E0(Self *) throw();
void func_0035D108(Self *, int) throw();
void func_0035DCA8(Self *, char *) throw();
void func_0035E3B8(Self *) throw();
void AutomobileSetCrashPenalty(State *, int) throw();
int func_00361908(Car *, Data *, int, int, char *, char *) throw();
int func_00362DF8(Race *) throw() __attribute__((const));
void func_00362E00(State *, int) throw();
void func_00362E10(State *, int) throw();
void func_00362FA8(Self *) throw();
void func_003630C0(Self *, int, float, float, float, float) throw();
void func_00363528(Self *) throw();
void func_00363560(Self *) throw();
void func_00363868(Self *, float) throw();
void func_003658A0(Self *);
void func_00366388(Self *);
void func_003683C8(Self *);
float func_00395228(char *, int);
I128 func_003952C0(char *, int);
void func_003F1700(Data *);
int func_003F1728(Data *);
void func_003F1748(Data *);
int func_003F1750(Data *);
void func_003F1BD8(Con *, int, int, int);
void func_003F27E8(Self *);
void func_003F3360(Self *);
void func_003F9CF0(State *);
void func_004639E0(Physics *, int);
void func_00463AE0(Self *, int);
void func_00466C20(Physics *, int, int);
void func_00467148(Physics *, int);
void func_004673D8(Physics *, Car *);
void func_00469440(Self *);
void func_00469468(Con *);
void func_00469E58(Physics *);
int func_0046B108(char *, float, float, float);
void func_0046BEC0(char *, int, float *, float *, int *);
float func_0057D1F0(float);
float func_0057D2B8(float) throw();
}
extern u8 D_00620CD8[];
extern int D_00620AD8[];

static inline int vcall(Con *c, int off) { VEntry *v = (VEntry *)(c->vtbl + off); return v->f((char *)c + v->d); }
static inline float vcallf(Con *c, int off) { VEntryF *v = (VEntryF *)(c->vtbl + off); return v->f((char *)c + v->d); }
static inline float vcallfi(Con *c, int off, int n) { VEntryFI *v = (VEntryFI *)(c->vtbl + off); return v->f((char *)c + v->d, n); }
static inline float vx(I128 v) { float f; __builtin_memcpy(&(f), &(v), 4); return f; }
static inline I128 vhi(I128 v) { I128 r; (__builtin_memcpy(&(r), (char *)&(v) + 8, 8), __builtin_memcpy((char *)&(r) + 8, (char *)&(v) + 8, 8)); return r; }

/* GT4 port: grid > 6 cars: the course's runway has six grid slots; func_003952C0 makes the rest by
   stepping each lane straight back, which leaves the track where it bends behind the grid (Tsukuba's last
   hairpin). Standing starts put those cars on the course itself instead: found the distance along the course
   of the column's last real slot (the course point nearest it), then each further row one row gap (the
   column's real row spacing) further back. Both columns can resolve to the same course lane, so each keeps
   its real slot's sideways offset from that lane, measured square to the course there: two staggered
   columns all the way back, not one file. */
extern "C" void gt4_dbg(const char *, ...);
extern "C" int gt4port_start_used; /* DynamicsConductor__initialize.cpp: the start the player chose */
static int gt4_nearest(Con *con, int lane, float bx, float by, int from, int to, int step) {
    int best = from, id;
    float bestErr = 1e30f, x, y, z, a;
    for (int d = from; d <= to; d += step) {
        if (func_0034C5E0(con, &id, &x, &y, &z, &a, d, lane) == 0) continue;
        float e = (x - bx) * (x - bx) + (y - by) * (y - by);
        if (e < bestErr) { bestErr = e; best = d; }
    }
    return best;
}
/* the course point at d in the lane and the unit left of the course's direction there (from d - 2 to d + 2) */
static int gt4_course_at(Con *con, int lane, int d, int *id, float *x, float *y, float *z, float *a, float *lx, float *ly) {
    int i2;
    float x0, y0, x1, y1, zz, aa;
    if (func_0034C5E0(con, id, x, y, z, a, d, lane) == 0) return 0;
    if (func_0034C5E0(con, &i2, &x0, &y0, &zz, &aa, d - 2, lane) == 0) return 0;
    if (func_0034C5E0(con, &i2, &x1, &y1, &zz, &aa, d + 2, lane) == 0) return 0;
    float fx = x1 - x0, fy = y1 - y0, n = __builtin_sqrtf(fx * fx + fy * fy);
    if (n < 0.01f) return 0;
    *lx = -fy / n;
    *ly = fx / n;
    return 1;
}
/* GT4 port: is there road under a car standing at x, y (game coordinates, z its height) facing along the course's
   left unit (lx, ly)? Its four corners, 1 m to each side and 2.2 m ahead and behind, asked of the course's runway
   search (func_00395760, as the car's own placement asks it: flag 1 = nothing found). */
extern "C" void func_00395760(void *owner, void *point);
static int gt4_ground_under(char *owner, float x, float y, float z, float lx, float ly) {
    if (!owner) return 1;
    for (int c = 0; c < 4; c++) {
        const float s = (c & 1) ? 1.0f : -1.0f, f = (c & 2) ? 2.2f : -2.2f;
        struct { float x, y, z; char pad[0x24]; signed char flag; char more[0x80]; } q;
        q.x = x + s * lx + f * ly;
        q.y = z;
        q.z = -(y + s * ly - f * lx);
        q.flag = 1;
        func_00395760(owner, &q);
        if (q.flag != 0) return 0;
    }
    return 1;
}
static void gt4_back_row(Con *con, Race *race, char *owner, int slot, int *point, float *px, float *py, float *pz, float *pa) {
    int l = slot & 1, r = slot >> 1;
    I128 a = func_003952C0(race->m80, l + 2), b = func_003952C0(race->m80, l + 4);
    float ax = vx(a), ay = -vx(vhi(a)), bx = vx(b), by = -vx(vhi(b));
    float gap = __builtin_sqrtf((bx - ax) * (bx - ax) + (by - ay) * (by - ay));
    int lane = func_0046B108(con->mDA50, bx, by, 0.0f);
    int length = (int)DynamicsConductor__GetCourseLength(con) - 21;
    int d = gt4_nearest(con, lane, bx, by, -length, length, 8);
    d = gt4_nearest(con, lane, bx, by, d - 8, d + 8, 1);
    int id;
    float x, y, z, ang, lx, ly, side = 0.0f;
    if (gt4_course_at(con, lane, d, &id, &x, &y, &z, &ang, &lx, &ly))
        side = (bx - x) * lx + (by - y) * ly;
    /* A standing start the player chose (race_options.h) puts this grid on courses GT4 only rolls on, where the
       road behind the six slots can narrow or the line leave its middle (Tsukuba: the outer column stood in the
       pit entry). Those rows stand on the course's own line, which is always road, half a row apart. GT4's own
       standing starts keep the full columns: saved replays replay them. */
    if (gt4port_start_used == 2)
        side = 0.0f;
    d -= (int)((float)(r - 2) * gap + 0.5f);
    if (!gt4_course_at(con, lane, d, &id, &x, &y, &z, &ang, &lx, &ly)) {
        if (func_0034C5E0(con, &id, &x, &y, &z, &ang, d, lane) == 0) return;
        lx = ly = side = 0.0f;
    }
    /* the column's side offset can leave the road where it narrows behind the grid (Akasaka's slot 27 stood
       half on nothing, height FLT_MAX, and never moved): closer to the course's line then, which is road */
    if (side != 0.0f && !gt4_ground_under(owner, x + side * lx, y + side * ly, z, lx, ly)) {
        const float was = side, half = side * 0.5f;
        side = gt4_ground_under(owner, x + half * lx, y + half * ly, z, lx, ly) ? half : 0.0f;
        gt4_dbg("grid: slot %d: no road under the car %.1f m to the side: %.1f m", slot, was, side);
    }
    x += side * lx;
    y += side * ly;
    gt4_dbg("grid: slot %d lane %d at %d m (row gap %.1f m, side %.1f m): %.1f %.1f %.1f, %.2f rad (was %.1f %.1f %.1f, %.2f)", slot, lane,
            d, gap, side, x, y, z, ang, *px, *py, *pz, *pa);
    *point = id; *px = x; *py = y; *pz = z; *pa = ang;
}


/* GT4 port: grid > 6 cars (a race of more than six): a rolling start (modes 2..5) sets the cars out in one file, each the conductor's
   spacing (20 m) behind the one before, so the last of a big grid starts hundreds of metres back. Two
   columns instead, as a standing grid: each car half the spacing behind the one before, alternating between
   course lanes 1 and 2 and told to keep to its lane (so the field holds formation until the start). The lead
   car's distance and the spacing come from the conductor's start query (vtable +0xF0) for slots 0 and 1. */
struct VEntryStart { short d, i; void (*f)(char *, int, int *, int *, int *); };
static int gt4_roll_distance(Con *con, Race *race, int slot, int distance) {
    int d0 = 0, d1 = 0, have = 0, i, n = *(int *)((char *)con + 0xF8A0); /* the race's cars */
    if (n > GT4_GRID_MAX) n = GT4_GRID_MAX;
    for (i = 0; i < n && have != 3; i++) {
        int sl = race->m60->e[i]->m3444, m = 0, d = 0, sp = 0;
        if (sl != 0 && sl != 1) continue;
        VEntryStart *v = (VEntryStart *)(con->vtbl + 0xF0);
        v->f((char *)con + v->d, i, &m, &d, &sp);
        if (sl == 0) { d0 = d; have |= 1; } else { d1 = d; have |= 2; }
    }
    if (have != 3 || d0 - d1 <= 0) return distance;
    return d0 - slot * (d0 - d1) / 2;
}

/* GT4 port: a standing start the player chose, on a course without places for GT4's six cars (Capri, Assisi and
   the Paris rally course only ever roll, and what their files hold for a grid is off the road): the whole field
   stands in one file on the course's line, 9 m apart from 12 m before the start. 0: the course has its grid. */
extern "C" char *CourseData__getRunway(int);
static int gt4_line_grid(Con *con, Race *race, int slot) {
    if (gt4port_start_used != 2 || *(int *)(race->m80 + 0xB0) >= 0)
        return 0;
    const int places = *(unsigned short *)(CourseData__getRunway(*(int *)(race->m80 + 4)) + 0x3A);
    if (slot == 0)
        gt4_dbg("race start: the course has %d grid places", places);
    return places < GT4_GRID_GAME ? -12 - 9 * slot : 0;
}

extern "C" int func_00363B10(Self *self, Data *data, int id, int control, int arg4, int arg5, int index, int mode,
                             float x, float y, float z, float angle, int distance, int speed, char *settings) {
    int point = id;
    float px = x, py = y, pz = z, pa = angle;
    int old[2];
    float pos[4] __attribute__((aligned(16)));
    float rot[4] __attribute__((aligned(16)));
    int result;
    Car *car;
    Con *con;
    Race *race;
    int start;
    State *state = &self->state;
    con = self->con;
    start = 0;
    car = self->car;
    race = self->race;
    if (DynamicsConductor__GetStartVOffsetBySectionSet(con) != 0 && distance > 0) {
        start = 1;
        if (distance >= DynamicsConductor__GetStartVOffsetBySectionSet(con)) start = 2;
    }
    if (settings == 0) func_003433E8((char *)self + 0x6DC);
    else func_0035DCA8(self, settings);
    self->m8 = race->m80;
    self->mC = race->m60->e[index]->m343C;
    int kind = 1;
    switch (race->m60->e[index]->m344C) {
    case 0: break;
    case 1: kind = 2; break;
    case 2: kind = 3; break;
    }
    func_003487F0(self, kind);
    state->m440 = index;
    state->m441 = arg5;
    func_00362E00(state, control);
    Entry *e = race->m60->e[index];
    int assist0 = e->m3450;
    int assist1 = e->m3454;
    int assist2 = e->m3458;
    if (func_0034C998(con) != 0) { assist0 = 0; assist1 = 0; }
    if (assist0 == 0) func_003F1700(data);
    if (assist1 == 0) func_003F1748(data);
    if (func_003F1728(data) != 0) assist0 = 0;
    if (func_003F1750(data) != 0) assist1 = 0;
    u8 *flags = &state->m4E5;
    *flags = 0;
    u8 ctl = state->m466;
    if (ctl < 2 || (s8)ctl == 3) {
        if (assist1) *flags = 1;
        if (assist0) *flags |= 4;
        switch (D_00620CD8[0x131]) {
        case 0: break;
        case 1: if (assist1) *flags |= 2; break;
        case 2: if (assist0) *flags |= 2; break;
        case 3: *flags |= 2; break;
        }
        if (assist2) *flags |= 8;
        switch (D_00620CD8[0x133]) {
        case 0: break;
        case 1: if (assist0) *flags |= 0x10; break;
        case 2: *flags |= 0x10; break;
        }
    }
    int sel = data->m1FF;
    char *recs = data->recs;
    int oldsel = data->m1F5;
    int sel3 = sel + 3;
    int off0 = sel * 0xA8;
    int off1 = sel3 * 0xA8;
    int i0 = off0 + 0x275;
    int i1 = off1 + 0x275;
    u8 *a = (u8 *)(recs + i0);
    u8 *b = (u8 *)(recs + i1);
    old[0] = *a;
    old[1] = *b;
    if (func_0034C998(con) == 2) {
        data->m1F5 = sel;
        *a = ((u8 *)(off0 + (int)recs))[0x27F];
        *b = ((u8 *)(off1 + (int)recs))[0x27F];
    }
    result = func_00361908(car, data, state->m466, 0, con->mF818, settings);
    if (func_0034C998(con) == 2) {
        data->m1F5 = oldsel;
        *a = old[0];
        *b = old[1];
    }
    unsigned n = state->m440;
    /* GT4 port: grid > 6 cars: the tail record and its pointer slot for cars >= 6 are overflow storage */
    *(char **)gt4_grid_slot(con, 0x10024, 4, n) = (char *)gt4_grid_slot(con, 0xFB2C, 0xD4, n);
    Physics *physics = &self->physics;
    func_00469440(self);
    func_00466C20(physics, car->m31, DynamicsConductor__getCourseType(con));
    if (vcall(con, 0x1A0) != 0) func_00469468(con);
    if (state->m466 == 2) func_00467148(physics, car->m31);
    int lap = 0;
    func_004673D8(physics, car);
    func_00362E10(state, arg4);
    state->m4B1 = 0; state->m5C2 = 0; state->m5C1 = 0; state->m4B8 = 0;
    state->m64E = -1; state->m64F = -1; state->m64C = 0;
    state->m62C = 0; state->m62D = 0;
    int rollLane = -1; /* GT4 port: grid > 6 cars, rolling start: the car's column */
    /* only when the race has more than the game's six cars: a smaller race (and every PS2 replay, the
       demos too) starts in the game's own single file, whatever the grid option says */
    if (gt4_grid_on() && *(int *)((char *)con + 0xF8A0) > GT4_GRID_GAME && (unsigned)(mode - 2) < 4 && con->mCBDE != 1) {
        int slot = race->m60->e[index]->m3444;
        distance = gt4_roll_distance(con, race, slot, distance);
        rollLane = 1 + (slot & 1);
    }
    if (mode == 0 && gt4_line_grid(con, race, race->m60->e[index]->m3444) != 0) { /* GT4 port: above */
        mode = 1;
        distance = gt4_line_grid(con, race, race->m60->e[index]->m3444);
    }
    int length = (int)DynamicsConductor__GetCourseLength(self->con);
    if (distance > 0) {
        lap = 1;
        while (distance >= length) { distance -= length; lap++; }
    } else if (distance < 0) {
        while (distance <= -length) distance += length;
    }
    int invalid = 0;
    int lane = -1;
    if (con->mCBDE != 2) {
        I128 v = func_003952C0(race->m80, race->m60->e[index]->m3444);
        lane = func_0046B108(con->mDA50, vx(v), -vx(vhi(v)), 0.0f);
    }
    if ((unsigned)(mode - 1) < 5) {
        int r = 0;
        if (rollLane >= 0) { /* GT4 port: the column's lane, when the course has it here */
            r = func_0034C5E0(con, &point, &px, &py, &pz, &pa, distance, rollLane);
            if (r == 0) rollLane = -1;
        }
        if (rollLane < 0) r = func_0034C5E0(con, &point, &px, &py, &pz, &pa, distance, con->mCBDE == 1 ? lane : -1);
        if (r == 0) mode = 0;
        else if (r < 0) invalid = 1;
    } else if ((unsigned)(mode - 6) < 2) {
        func_0046BEC0(self->con->mDA50, index, pos, rot, &point);
        px = pos[0]; py = pos[1]; pz = pos[2]; pa = rot[2];
    }
    if (mode == 0 && gt4_grid_on() && race->m60->e[index]->m3444 >= GT4_GRID_GAME)
        gt4_back_row(con, race, self->m8, race->m60->e[index]->m3444, &point, &px, &py, &pz, &pa);
    if (mode == 0 || mode == 8) {
        float off = car->m0;
        px += off * func_0057D2B8(pa);
        py -= off * func_0057D1F0(pa);
    }
    state->m65B = 0;
    if (start) {
        if (mode == 2) state->m65B = 1;
        else state->m65B = start;
    }
    func_003630C0(self, point, px, py, pz, pa);
    func_003455F0(self);
    func_00363560(self);
    func_00362FA8(self);
    func_00363528(self);
    AutomobileSetCrashPenalty(state, 0);
    state->m62E = 0; state->m5C3 = 0; state->m62F = 0; state->m630 = 0; state->m631 = 0;
    func_00354AF8(self, con->mF818, index);
    if (car->m10D4 > 0.0f) state->m4E0 = car->m10D8;
    else state->m4E0 = 0.0f;
    state->m4E4 = 0;
    state->m4DC = 0;
    func_003F3360(self);
    func_00355840(self);
    func_00355DC8(self);
    func_0035D108(self, 0);
    func_003658A0(self);
    state->m4B0 = 0;
    state->m4B4 = 0;
    if (invalid) {
        state->m4AE = 0;
        state->m4AC = 0;
    } else {
        int count = vcall(self->con, 0x150) - 1;
        state->m4AE = count;
        for (int i = 0; i < count; i++) {
            if (state->m4A4 < vcallfi(self->con, 0x158, i)) { state->m4AE = i; break; }
        }
        if (mode == 6) {
            if (DynamicsConductor__GetCourseLength(self->con) * 0.5f < state->m4A4) state->m4B0 = 1;
            state->m4AE = 0;
            state->m4AC = 0;
        } else if (lap > 0) {
            state->m4AC = lap;
        } else if (state->m4AE == count) {
            if (func_0034C470(con) != 0 && state->m4A4 < vcallf(con, 0x138)) {
                state->m4AE = 0;
                state->m4AC = 1;
            } else if (!(state->m4A4 < DynamicsConductor__GetCourseLength(con) * 0.5f)) {
                state->m4AE = 0;
                state->m4AC = 0;
            } else {
                state->m4AE = 0;
                state->m4AC = 1;
            }
        } else {
            state->m4AC = 1;
        }
    }
    state->m614 = 0;
    int chosen = -1;
    func_0035E3B8(self);
    state->m4BC = 0; state->m4BA = 0; state->m4B2 = 0; state->m632 = 0; state->m5FA = 0; state->m5FB = 0;
    state->m4B7 = func_0034C760(con, index);
    state->m4AF = index + 1;
    if ((unsigned)(mode - 2) < 4) {
        chosen = rollLane >= 0 ? rollLane : 6;
    } else if (mode != 8) {
        if (con->mCBDE == 1) chosen = lane;
        else if (state->m466 == 0) chosen = 7;
        else if (func_00362DF8(race)) {
            int rem = race->m60->e[index]->m3444 % 6;
            I128 v = func_003952C0(race->m80, 0);
            I128 w = func_003952C0(race->m80, 1);
            float x0 = vx(v);
            float z0 = vx(vhi(v));
            float dy = -(z0 - vx(vhi(w)));
            float dx = x0 - vx(w);
            float heading = func_00395228(race->m80, 0);
            float s = -func_0057D2B8(heading);
            float side = dx * func_0057D1F0(heading) - s * dy;
            int left = side < 0.0f ? 1 : 0;
            chosen = D_00620AD8[rem];
            if (!left) {
                if (chosen == 2) chosen = 1;
                else if (chosen == 1) chosen = 2;
            }
        }
    }
    func_003F1BD8(self->con, 2, index, 0);
    func_004639E0(physics, chosen);
    func_00469E58(physics);
    if ((unsigned)(mode - 6) < 2) {
        func_00345400(self);
        state->m4BA = 120;
    }
    state->m590 = 0;
    if ((unsigned)(mode - 2) < 3 || mode == 8) {
        func_003452F0(self);
        state->m526 = 12;
        if (mode == 3) state->m590 = 180;
        else if (mode == 8) state->m590 = 300;
    }
    float velocity;
    if (mode == 4) velocity = physics->m28;
    else velocity = (float)speed * 0x1.1c71c6p-2f;
    if (velocity != 0.0f) func_00363868(self, velocity);
    func_00463AE0(self, mode == 0);
    func_003F9CF0(state);
    func_003F27E8(self);
    func_0035C7E0(self);
    func_003683C8(self);
    func_00350EB0(self);
    func_00366388(self);
    return result;
}
