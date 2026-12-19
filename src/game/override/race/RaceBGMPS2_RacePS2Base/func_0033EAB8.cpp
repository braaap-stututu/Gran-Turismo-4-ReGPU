/* compiler: ee-gcc2.96-no-strict-aliasing */
typedef int s32;
typedef short s16;
typedef float f32;
struct V { s16 d, i; void *fn; };
#define P(p,o) (*(char **)((char *)(p)+(o)))
#define I(p,o) (*(s32 *)((char *)(p)+(o)))
#define F(p,o) (*(f32 *)((char *)(p)+(o)))
typedef char *(*Get)(char *, int);
typedef s32 (*Test)(char *);
typedef f32 (*FGet)(char *);
typedef void (*Fn)(char *);
typedef void (*FnF)(char *, f32);
typedef void (*FnP)(char *, void *);
typedef void (*FnPF)(char *, void *, f32);
typedef void (*FnPI)(char *, void *, s32);
/* port: slot 0x378 is render_reflection (self, buf, aux, flag, t): the MIPS sets a0-a3 and f12
   only, so the car argument must not go in front of t (it read the -1 as t, a NaN) */
typedef void (*FnPPIF)(char *, void *, void *, s32, f32);
typedef void (*FnPPPF)(char *, void *, void *, void *, f32);
typedef void (*FnPIIIF)(char *, void *, s32, s32, s32, f32);
typedef void (*FnIF)(char *, s32, f32);
struct Rect { f32 x, y, w, h, scale; };
extern s32 D_00621D24;
extern "C" {
void func_001056A0(void *);
void func_00105708(void *);
void func_001057F8(void *);
s32 func_00105818(void *);
void func_001079C8(s32, s32);
void func_0033DC88(char *, void *, s32, f32) throw();
void func_0033EA30(char *, void *) throw();
void func_00341D88(char *, void *, s32);
void func_00342470(void *);
void func_00342580(void *, f32, f32);
void func_00396B80(char *, char *, s32, f32, f32);
void func_00396D40(char *);
void func_00397CE0(char *);
void func_00397D48(char *);
void func_00397DF8(char *);
void func_003985A0(char *, char *);
void func_00398650(char *, char *);
void func_003B7B68(char *, s32);
void func_003B80E8(char *, void *);
void func_003B8848(char *);
void func_003C2838(char *);
s32 Pitmen__isNotRenderOthersPeriod(char *, s32);
void func_003E50E0(char *);
void func_003E5338(char *);
void func_00456918(f32);
void func_004A1638(s32);
void func_004A3078(s32);
void func_004A3088(f32);
void func_004A3230(s32);
void RaceEntryCar__update(s32);
void func_004A53F8(...);
void func_004A5400(...);
void func_004A7454(...);
void func_004A7698(char *);
}
extern "C" f32 gt4port_hfr_t;  /* startup func_001016E8 */
extern "C" s32 gt4port_hfr_race;
extern "C" unsigned gt4port_hfr_serial;
extern "C" int gt4port_view; /* triple screen / VR stereo: the pass's screen or eye (startup func_001016E8) */
extern "C" void gt4_view_adjust(f32 *m, int view); /* VR stereo: the eye's pose on the view (src/hal/triple.cpp) */
extern "C" int gt4_view_mirror(int view);
extern "C" void func_004A74B4(const void *); /* the matrix stack's top: load */
extern "C" void func_004A7550(void *);       /* and store */
static inline bool hasFlag(char *obj, s32 mask) { return (I(obj, 0x10) & mask) != 0; }
static inline void setFlare(s32 on) { D_00621D24 = on; }
static inline V *entry(char *p, int off) { return (V *)(P(p, 0) + off); }
static inline V *method(char *self, int off) { return (V *)(P(self, 0x64) + off); }

/* port: the camera for the high frame rate loop's pictures between two steps. The camera manager
   (DevelopCamera func_00373490 / func_00373548) hands t to the active camera: at 0 it takes the
   camera's matrix as its update left it, otherwise it rebuilds the view from the camera's rig
   (three angle and position pairs, old and new: func_00379818). The game itself draws only at
   t = 0, and some cameras (the rolling start's) leave the rig alone and set the matrix some other
   way: their rig view is stale (a fixed point, in the barrier), and the chase camera's rig field
   of view is not the one it draws with. So the view at t is the camera's
   own only when its rig at t ~ 0 gives the matrix t = 0 does and its rig at 1 the last step's (a
   replay camera's rig can match at t ~ 0 for a step and still hold an old view); otherwise the views t = 0 gives at
   this step and the step before are blended, old * t + new * (1 - t) as the game's getters do,
   unless the camera cut or turned sharply between them (then the current view). After a step or
   two the loop drew nothing (its catch-up for a missed VBLANK) the step before is gap steps back:
   the blend goes over the gap, old * t / gap + new * (1 - t / gap), as the cars' getters (they
   keep the last step's state, drawn or not) put them t back too; the current view instead put a
   replay's TV camera, panning after the car, half a step ahead of it (Motegi, a picture with the
   car jumped 26 pixels). */
struct HfrCam {
    char *peer;          /* the camera the manager had active */
    unsigned serial;     /* the simulation step `now` belongs to */
    unsigned gap;        /* steps since the last one tracked (drawn) */
    s32 havePrev, rigBad, cut;
    s32 haveGap;         /* or prev is that camera's view gap (2 or 3) steps back */
    s32 fresh;           /* the camera just changed: prev is another camera's */
    f32 now[16], prev[16];
    f32 pos[3], vel[3]; /* the camera's position this step and its move since the last */
    unsigned pserial;    /* the projection's step, and its t = 0 one then and the step before */
    s32 havePP;
    f32 pnow[16], pprev[16];
    s32 haveVel;
};
static HfrCam g_hfrCam;
static inline f32 hfr_abs(f32 x) { return x < 0.0f ? -x : x; }
static s32 hfr_same_view(const f32 *a, const f32 *b) {
    f32 s = 1.0f;
    for (int i = 12; i < 15; i++) if (hfr_abs(b[i]) > s) s = hfr_abs(b[i]);
    for (int i = 0; i < 16; i++)
        if (hfr_abs(a[i] - b[i]) > (i >= 12 ? 1e-3f * s : 1e-3f)) return 0;
    return 1;
}
static s32 hfr_cut(const f32 *a, const f32 *b) {
    for (int r = 0; r < 3; r++) { /* a row turned more than ~20 degrees */
        f32 d = 0.0f, la = 0.0f, lb = 0.0f;
        for (int k = 0; k < 3; k++) d += a[r * 4 + k] * b[r * 4 + k], la += a[r * 4 + k] * a[r * 4 + k], lb += b[r * 4 + k] * b[r * 4 + k];
        if (d < 0.0f || d * d < 0.88f * la * lb) return 1;
    }
    /* or the camera moved more than 10 m (600 m/s): its position p from p.x r0 + p.y r1 + p.z r2
       + r3 = 0, rows orthogonal */
    f32 d = 0.0f;
    for (int r = 0; r < 3; r++) {
        f32 pa = 0.0f, pb = 0.0f, la = 0.0f, lb = 0.0f;
        for (int k = 0; k < 3; k++) {
            pa -= a[12 + k] * a[r * 4 + k], la += a[r * 4 + k] * a[r * 4 + k];
            pb -= b[12 + k] * b[r * 4 + k], lb += b[r * 4 + k] * b[r * 4 + k];
        }
        if (la <= 0.0f || lb <= 0.0f) return 1;
        d += (pa / la - pb / lb) * (pa / la - pb / lb);
    }
    return d > 100.0f;
}
/* the camera's position p from p.x r0 + p.y r1 + p.z r2 + r3 = 0, rows orthogonal */
static s32 hfr_pos(const f32 *a, f32 *p) {
    for (int r = 0; r < 3; r++) {
        f32 pa = 0.0f, la = 0.0f;
        for (int k = 0; k < 3; k++) pa -= a[12 + k] * a[r * 4 + k], la += a[r * 4 + k] * a[r * 4 + k];
        if (la <= 0.0f) return 0;
        p[r] = pa / la;
    }
    return 1;
}
static char *hfr_peer(char *cam) {
    V *g = (V *)(P(cam, 0) + 27 * 8);
    return ((char *(*)(char *, int))g->fn)(cam + g->d, I(cam, 0x9BC));
}
/* the step's camera bookkeeping, from its view at t = 0 (now): the last step's view, and whether
   the camera cut between them (h.cut). Once a step, from whichever of hfr_projection and
   hfr_view comes first. */
static void hfr_track(char *cam, const f32 *now) {
    HfrCam &h = g_hfrCam;
    char *peer = hfr_peer(cam);
    if (peer != h.peer) h.peer = peer, h.havePrev = 0, h.haveVel = 0, h.serial = gt4port_hfr_serial - 2u, h.rigBad = 0, h.fresh = 1; /* no blend across cameras */
    if (h.serial != gt4port_hfr_serial) {
        h.gap = gt4port_hfr_serial - h.serial;
        h.havePrev = h.gap == 1u;
        h.haveGap = !h.fresh && h.gap >= 2u && h.gap <= 3u;
        h.fresh = 0;
        for (int i = 0; i < 16; i++) h.prev[i] = h.now[i];
        h.serial = gt4port_hfr_serial;
        h.cut = -1;
    }
    for (int i = 0; i < 16; i++) h.now[i] = now[i];
    if (h.cut < 0) {
        /* a view change (select: bumper to chase) moves the camera a few metres in one step, under
           hfr_cut's 10 m, and blending it puts pictures inside the car. A camera's move per step
           changes little from one step to the next (racing: under 0.06 m; hood to bumper:
           0.44 m), so a step whose move differs from the last one's by more than 0.15 m is a cut
           too. A false one only costs a step's in-betweens. After a step or two the renderer
           skipped (it fell behind) the move is checked over the gap: the in-betweens then come
           from the game's own rig, which blends from the step before, across a cut too. */
        f32 p[3];
        s32 ok = hfr_pos(now, p), jump = 0;
        if (ok && h.haveVel && h.gap <= 3u) {
            f32 g = (f32)h.gap, d = 0.0f;
            for (int k = 0; k < 3; k++) d += (p[k] - h.pos[k] - h.vel[k] * g) * (p[k] - h.pos[k] - h.vel[k] * g);
            jump = d > 0.15f * 0.15f * g * g;
        }
        h.cut = jump || ((h.havePrev || h.haveGap) && hfr_cut(h.prev, now));
        /* after a cut the next step's move is measured afresh */
        if (ok && h.gap <= 3u && !h.cut) for (int k = 0; k < 3; k++) h.vel[k] = (p[k] - h.pos[k]) / (f32)h.gap;
        h.haveVel = ok && h.gap <= 3u && !h.cut && (h.havePrev || h.haveVel);
        if (ok) for (int k = 0; k < 3; k++) h.pos[k] = p[k];
    }
}
/* the projection likewise: the camera's t = 0 one (its update's) unless its field of view at
   t ~ 0 makes the same (the last call is the one kept: it also sets the GS's LOD from it) */
static void hfr_projection(char *cam, f32 t, f32 own) {
    V *e = entry(cam, 0x10);
    if (own != 0.0f || t == 0.0f) {
        ((FnF)e->fn)(cam + e->d, t);
        return;
    }
    f32 top[16], now[16], rig[16];
    func_004A7550(top);
    { /* a cut (chase to hood) changes the field of view too: the rig's at t is the old view's */
        V *ev = entry(cam, 0x18);
        ((FnF)ev->fn)(cam + ev->d, 0.0f);
        func_004A7550(now);
        func_004A74B4(top);
        hfr_track(cam, now);
    }
    ((FnF)e->fn)(cam + e->d, 0.0f);
    func_004A7550(now);
    func_004A74B4(top);
    HfrCam &h = g_hfrCam;
    if (h.pserial != gt4port_hfr_serial) {
        h.havePP = h.pserial + 1u == gt4port_hfr_serial;
        for (int i = 0; i < 16; i++) h.pprev[i] = h.pnow[i];
        h.pserial = gt4port_hfr_serial;
    }
    for (int i = 0; i < 16; i++) h.pnow[i] = now[i];
    if (h.cut) {
        ((FnF)e->fn)(cam + e->d, 0.0f);
        return;
    }
    ((FnF)e->fn)(cam + e->d, 1.0f / 65536.0f);
    func_004A7550(rig);
    s32 same = 1;
    for (int i = 0; i < 16; i++) {
        f32 m = hfr_abs(now[i]);
        if (hfr_abs(rig[i] - now[i]) > 1e-3f * (m > 1.0f ? m : 1.0f)) same = 0;
    }
    func_004A74B4(top);
    if (same && h.havePP) { /* and its old end the last step's */
        ((FnF)e->fn)(cam + e->d, 1.0f);
        func_004A7550(rig);
        func_004A74B4(top);
        for (int i = 0; i < 16; i++) {
            f32 m = hfr_abs(h.pprev[i]);
            if (hfr_abs(rig[i] - h.pprev[i]) > 1e-3f * (m > 1.0f ? m : 1.0f)) same = 0;
        }
    }
    ((FnF)e->fn)(cam + e->d, same ? t : 0.0f);
}
static void hfr_view(char *cam, f32 t, f32 own) {
    V *e = entry(cam, 0x18);
    f32 top[16], now[16];
    func_004A7550(top);
    ((FnF)e->fn)(cam + e->d, own);
    if (own != 0.0f) { /* the game's own t: its own way */
        if (t != own) { func_004A74B4(top); ((FnF)e->fn)(cam + e->d, t); }
        return;
    }
    func_004A7550(now);
    hfr_track(cam, now);
    HfrCam &h = g_hfrCam;
    if (t == 0.0f) return;
    f32 rig[16];
    func_004A74B4(top);
    ((FnF)e->fn)(cam + e->d, 1.0f / 65536.0f);
    func_004A7550(rig);
    h.rigBad = !hfr_same_view(rig, now);
    if (!h.rigBad && h.havePrev) { /* its old end must be the last step's view too */
        func_004A74B4(top);
        ((FnF)e->fn)(cam + e->d, 1.0f);
        func_004A7550(rig);
        h.rigBad = !hfr_same_view(rig, h.prev);
    }
    func_004A74B4(top);
    if (h.cut) { /* the rig's old view would be the other side of the cut too */
        func_004A74B4(now);
        return;
    }
    if (!h.rigBad) {
        ((FnF)e->fn)(cam + e->d, t);
        return;
    }
    if (!h.havePrev && !h.haveGap) {
        func_004A74B4(now);
        return;
    }
    const f32 w = h.havePrev ? t : t / (f32)h.gap;
    f32 m[16];
    for (int i = 0; i < 16; i++) m[i] = h.prev[i] * w + now[i] * (1.0f - w);
    func_004A74B4(m);
}

/* port: the right stick's look (src/hal/look_camera.cpp, as GT3 Revisited and Forza have it), on the
   picture's final view (after hfr_track and the blend: the look is no camera move). Only the
   player's own camera (the window's cams[0], at +0x148 of the window; no override mode at +0x134
   (9 none; 5 the course introduction, 7 photo mode) or replay/TV direction (+0x138 == 2)), with the car it rides (its
   RaceEntryCar at +0x18C, the Automobile at +0x18; position getters func_00344798/7F8/828 at the
   picture's t). The camera's own view class (vtable 0xA8) does not tell the views apart (bumper 0,
   hood and chase 1), so look_camera.cpp goes by the eye's distance from the car. */
extern "C" void gt4_look_view(f32 *m, s32 kind, const f32 *pivot, unsigned serial, f32 t);
extern "C" s32 gt4_look_hides_mirror(void);
extern "C" f32 func_00344798(char *, f32);
extern "C" f32 func_003447F8(char *, f32);
extern "C" f32 func_00344828(char *, f32);
/* port: the chase camera (src/hal/chase_camera.cpp, a Forza-style third view after GT4's chase view):
   with it on, the picture's view is replaced before the look turns it, and the projection's field of
   view changed. It needs the car at the step (t less the high frame rate loop's part) as well as at
   the picture's t, and the car's body angles (func_00344858/888/8B8: +0x66C/0x670/0x674, the last
   the heading). */
extern "C" void gt4_chase_view(f32 *m, s32 kind, const f32 *pivot0, const f32 *pivotT, const f32 *ang0, const f32 *angT, unsigned serial, f32 hfrT);
extern "C" void gt4_chase_projection(f32 *p);
/* port: the chase views moved along their view to make up for a changed field of view (chase_camera.cpp) */
extern "C" void gt4_fov_distance(f32 *m, s32 kind, const f32 *pivot);
/* port: the cockpit view's seat moved, tilted, its field of view (src/hal/cockpit_seat.cpp); mount: the camera's place in
   the car's table (the RaceCamera's +0x180) */
extern "C" void gt4_seat_move(f32 *m, s32 mount, const f32 *ang);
extern "C" void gt4_seat_tilt(f32 *m, s32 mount);
extern "C" void gt4_seat_projection(f32 *p, s32 mount);
extern "C" f32 func_00344858(char *, f32);
extern "C" f32 func_00344888(char *, f32);
extern "C" f32 func_003448B8(char *, f32);
static char *look_car(char *cam) { /* the player's own camera's car (its Automobile), or 0 */
    char *peer = hfr_peer(cam);
    char *win = cam + 0x10 + I(cam, 0x9BC) * 0x19C;
    if (peer && peer == P(win, 0x148) && I(win, 0x134) == 9 && I(win, 0x138) != 2) {
        char *entryCar = P(peer, 0x18C);
        return entryCar ? P(entryCar, 0x18) : 0;
    }
    return 0;
}
static void look_view(char *cam, f32 t) {
    char *a = look_car(cam);
    s32 kind = a ? 1 : 0;
    f32 pivot[3], pivot0[3], ang[3], ang0[3];
    const f32 t0 = t - gt4port_hfr_t;
    if (a) {
        pivot[0] = func_00344798(a, t), pivot[1] = func_003447F8(a, t), pivot[2] = func_00344828(a, t);
        pivot0[0] = func_00344798(a, t0), pivot0[1] = func_003447F8(a, t0), pivot0[2] = func_00344828(a, t0);
        ang[0] = func_00344858(a, t), ang[1] = func_00344888(a, t), ang[2] = func_003448B8(a, t);
        ang0[0] = func_00344858(a, t0), ang0[1] = func_00344888(a, t0), ang0[2] = func_003448B8(a, t0);
    }
    f32 m[16];
    func_004A7550(m);
    gt4_chase_view(m, kind, kind ? pivot0 : 0, kind ? pivot : 0, ang0, ang, gt4port_hfr_serial, gt4port_hfr_t);
    const s32 mount = a ? I(hfr_peer(cam), 0x180) : -1;
    gt4_seat_move(m, mount, ang);
    gt4_look_view(m, kind, kind ? pivot : 0, gt4port_hfr_serial, gt4port_hfr_t);
    gt4_seat_tilt(m, mount);
    gt4_fov_distance(m, kind, kind ? pivot : 0);
    if (gt4port_view >= 0)
        gt4_view_adjust(m, gt4port_view);
    func_004A74B4(m);
}
/* port: ultrawide windows (src/hal/ultrawide.cpp): every race picture's projection widened to the
   window's shape (GT4's widescreen option, D_006184F0, says what shape the game drew it for) */
extern "C" void gt4_wide_projection(f32 *p, s32 gameWide);
extern "C" void gt4_wide_squeeze(f32 *v);
extern int D_006184F0;
/* port: triple screen (src/hal/triple.h): the frame loop runs this once a screen (gt4port_view 0
   left, 1 centre, 2 right), each pass's projection mapped to its screen's (in place of the
   ultrawide widening): culling, level of detail and clipping follow from it */
extern "C" void gt4_triple_projection(f32 *p, int view, int gameWide);
/* port: screen-space lighting and paint (src/host/sslight.h): the sun (the flare's source, scene + 0xAD0, while
   the scene has one: flag 0x800) and the view it is seen with */
extern "C" void gt4_sun_view(int view, const f32 *viewMatrix, const f32 *sun, int on);
extern "C" void gt4_triple_screen(const f32 *screen, const f32 *composite);
static void wide_projection(void) {
    f32 p[16];
    func_004A7550(p);
    if (gt4port_view >= 0)
        gt4_triple_projection(p, gt4port_view, D_006184F0);
    else
        gt4_wide_projection(p, D_006184F0);
    func_004A74B4(p);
}
static void chase_projection(char *cam) {
    if (!look_car(cam)) return;
    f32 p[16];
    func_004A7550(p);
    gt4_chase_projection(p);
    gt4_seat_projection(p, I(hfr_peer(cam), 0x180));
    func_004A74B4(p);
}

extern "C" void func_0033EAB8(char *self, void *buf, void *cur, void *aux, f32 t, s32 car) {
    /* port: the high frame rate loop (startup func_001016E8) draws the world n times a step, k/n of
       a step back. t is the game's own: 0 the current step, 1 the one before (the car and camera
       state getters blend old * t + new * (1 - t)); the camera's goes by hfr_view and
       hfr_projection. */
    gt4port_hfr_race = 1;
    t += gt4port_hfr_t;
    f32 one = 1.0f;
    char *course = P(P(P(self, 0x6C), 0x80), 4);
    char *scene = P(course, 0x80);
    V *v = method(self, 0xD0);
    char *cam = ((Get)v->fn)(self + v->d, 0);
    func_001056A0(buf);
    func_00105708(cur);
    func_004A3078(I(self, 0xCF64));
    func_004A3088(one);
    func_004A3230(3);
    func_0033EA30(self, buf);
    func_001056A0(buf);
    RaceEntryCar__update(1);
    func_004A7454(self, buf, cur, aux);
    F(cam, 0xA08) = F(scene, 0x20);
    hfr_projection(cam, t, t - gt4port_hfr_t);
    chase_projection(cam);
    wide_projection();
    func_004A7698(self + 0xE36C);
    if (gt4port_view >= 0) { /* port: triple screen: the screen matrix, to scale the projection's units */
        f32 m[16];
        func_004A7550(m);
        gt4_triple_screen((const f32 *)(self + 0xE36C), m);
    }
    func_00456918(one);
    RaceEntryCar__update(0);
    func_004A7454(self, buf, cur, aux);
    hfr_view(cam, t, t - gt4port_hfr_t);
    look_view(cam, t);
    { f32 vm[16]; func_004A7550(vm); gt4_sun_view(gt4port_view, vm, (const f32 *)(scene + 0xAD0), hasFlag(scene, 0x800)); }
    func_00397CE0(scene);
    if (I(self, 0xE340)) {
        func_00396B80(course, P(course, 0x54), -1, one, 1000.0f);
        func_00398650(scene, self + 0xDA0);
    }
    func_00397DF8(scene);
    if (I(self, 0xE33C)) {
        func_00396D40(course);
        func_004A3230(2);
        func_00342470(buf);
        { V *e = method(self, 0x370); ((FnPI)e->fn)(self + e->d, cam, I(self, 0xE334)); }
        if (I(self, 0xE34C)) func_001079C8(0, 0);
        { V *e = method(self, 0x378); ((FnPPIF)e->fn)(self + e->d, buf, aux, I(self, 0xE334), t); }
    }
    func_00397D48(scene);
    func_00342580(buf, F(scene, 0x3C), 1.0f);
    if (I(self, 0xE33C)) {
        func_004A53F8(self, buf, cur, aux);
        if (I(P(self, 0x6C), 0xE0) == 0) {
            if (hasFlag(scene, 0x800)) {
                setFlare(1);
                func_003E50E0(scene + 0xAD0);
            } else {
                setFlare(0);
            }
            func_003E5338(self + 0x35E8);
        }
        func_004A5400(self, buf, cur, aux);
    }
    { V *e = method(self, 0x468);
      if (((Test)e->fn)(self + e->d)) {
          func_004A1638(5);
          V *e2 = method(self, 0x3A0); ((FnP)e2->fn)(self + e2->d, aux);
      } }
    s32 index = *(s16 *)(cam + I(cam, 0x9BC) * 0x19C + 0x1C);
    if (I(self, 0xE338)) {
        func_004A53F8(self, buf, cur, aux);
        s32 target = -1;
        func_004A1638(5);
        if (Pitmen__isNotRenderOthersPeriod(self + 0x3628, index)) target = index;
        func_0033DC88(self, aux, index, t);
        { V *e = method(self, 0x3D8); ((FnPPPF)e->fn)(self + e->d, buf, cur, aux, t); }
        { V *e = method(self, 0x380); ((FnPIIIF)e->fn)(self + e->d, aux, car, car < 0, target, t); }
        { V *e = method(self, 0x3E0); ((FnPPPF)e->fn)(self + e->d, buf, cur, aux, t); }
        func_004A5400(self, buf, cur, aux);
    }
    func_004A53F8(self, buf, cur, aux);
    { V *e = entry(cam, 0x1C8); ((Fn)e->fn)(cam + e->d); }
    func_004A5400(self, buf, cur, aux);
    { V *e = method(self, 0x498); ((FnPF)e->fn)(self + e->d, aux, 0.0f); }
    if (I(self, 0xE33C)) { V *e = method(self, 0x3A8); ((FnP)e->fn)(self + e->d, cam); }
    { V *e = method(self, 0x3B8); F(self, 0xE328) = ((FGet)e->fn)(self + e->d); }
    V *e3 = method(self, 0x3B0);
    s32 on = ((Test)e3->fn)(self + e3->d);
    s32 flag = 0;
    if (F(self, 0xE328) <= 0.999f) flag = on != 0;
    I(self, 0xE324) = flag;
    /* port: not while the look turns the view aside, nor on a triple screen's side screens */
    if (on && !gt4_look_hides_mirror() && gt4_view_mirror(gt4port_view)) {
        s32 w = I(buf, 8);
        s32 h = func_00105818(buf);
        s32 rh = h * 58 / 448;
        s32 rw = w * 260 / 640;
        s32 cy = h * 49 / 448;
        Rect *r = (Rect *)(self + 0xE2E0);
        r->scale = 1.3f;
        r->w = (f32)rw;
        r->h = (f32)rh;
        gt4_wide_squeeze(&r->w); /* port: ultrawide: the mirror keeps its shape, with the HUD in the middle */
        r->w = (f32)(s32)r->w;
        r->x = (f32)(w / 2 - (s32)r->w / 2);
        r->y = (f32)(cy - rh / 2);
        if (I(self, 0xE324)) {
            if (0.5f < F(self, 0xE328)) func_00341D88(self, buf, 0);
        } else {
            V *e = method(self, 0x3C0); ((FnPI)e->fn)(self + e->d, buf, 0);
        }
    }
    if (I(self, 0xE344)) {
        char *rb = self + 0xDA0;
        func_003B7B68(rb, 0);
        func_003B80E8(rb, buf);
        func_003985A0(scene, rb);
        /* port: the lights pass (RacePS2Base__virtual_125) takes (self, t): the MIPS call also left
           the scene's 0x8000 flag in a1, which it never reads. Called as (self, on, t), t went
           into the wrong register here and the lights were placed at a stale time: in HFR
           in-between pictures their flares sat off the headlights and their glow flickered. */
        { V *e = method(self, 0x3F0); ((FnF)e->fn)(self + e->d, t); }
        if (hasFlag(scene, 0x200000)) { V *e = method(self, 0x3F8); ((Fn)e->fn)(self + e->d); }
        func_003B8848(rb);
        if (!Pitmen__isNotRenderOthersPeriod(self + 0x3628, index)) func_003C2838(self + 0x3238);
    }
    { V *e = method(self, 0x3E8); ((FnPPPF)e->fn)(self + e->d, buf, cur, aux, t); }
    func_001057F8(buf);
}
