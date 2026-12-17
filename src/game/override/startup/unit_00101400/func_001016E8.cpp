/* compiler: ee-gcc2.96-no-strict-aliasing */
/* port: the game's frame loop, with a high frame rate mode for races (gt4.ini frame_interpolation).
   The simulation steps once a frame at 60 Hz as before (the update list); the race world is drawn
   n times a step (hfr_pictures). First with the render list as usual, (n-1)/n of a step back (t:
   the game's own render time parameter, see race func_0033EAB8), shown at the VBLANK; then the
   render list alone for each later picture k, (n-1-k)/n back, shown k/n of a frame on (the
   presenter times it, GsEndFrame's presentAt). Each picture is handed to the display as it is
   shown (gt4_hfr_shown).
   Later pictures are drawn only when the last frame drew the race world and the update stepped the
   simulation (a paused race has nothing between two steps); outside races the loop is the PS2's.
   A missed VBLANK in a race gets a catch-up step (the update list alone), as fixed-step loops do.
   Uncapped races (physics above 60 Hz, gt4_race_free; frame_interpolation is off then) draw the later
   pictures one after another until the next VBLANK instead of n a step, each at its own t: as far
   through the step as the screen will be when the picture is shown (gt4_race_free_t), so the frame
   rate is not a multiple of 60. */
typedef int s32;
struct VObj;
struct VEntry { short delta; short index; void (*fn)(void *); };
struct VObj {
    char pad[0x5C];
    s32 f5C;
    char pad60[4];
    char *vt;
};
extern "C" void func_00100E40(s32 arg0);
extern "C" void func_00100EA0(void *buf);
extern "C" void func_00101430(void);
extern "C" void func_001015B8(void) throw();
extern "C" void func_00107730(void);
extern "C" void func_00107768(void);
extern "C" void func_00107788(void);
extern "C" void func_001077F8(void);
extern "C" void func_00107840(void);
extern "C" s32 func_00107878(s32);
extern "C" int gt4_hfr_render_behind(void);
extern "C" int gt4_hfr_render_wait(int k, int n); /* src/hal/gs.cpp */
extern "C" int gt4_hfr_limit(int which);
extern "C" void func_004A0690(void);
extern "C" void func_004A06F0(void);
extern "C" void func_00576788(void *);
extern "C" void func_005767C0(void *);
extern "C" void func_00578B10(s32);
extern char D_006D67B0[];
extern char D_00617CB8[];
extern char D_00617CF8[];
extern VObj *D_00617D40;
extern VObj *D_00617D44;
extern s32 D_00617D48;
extern volatile s32 D_00617D84;

/* the flip of func_00107878 without its VBLANK wait (the host paced the picture already) */
struct E { char b[0x3C]; };
struct G { E e[2]; s32 cur; };
struct T { char pad[0x28]; s32 f28; char pad2[0x3C - 0x2C]; G g1; G g2; };
extern T D_006184D0;
extern G D_0061850C;
extern s32 D_006186E0;
extern "C" void func_00105510(void *, s32);
extern "C" void func_00105608(char *);
extern "C" void func_00107368(void *);
extern "C" void func_00107AD8(int);
extern "C" void func_004A11F8(s32);
extern "C" void func_004A1C98(void);
extern "C" void func_004A20C8(void);
extern "C" void func_004AA4A0(void);
extern "C" s32 func_005ADB30(s32, s32);
extern "C" s32 func_005ADB90(void);
static void hfr_flip(s32 arg0) {
    func_004AA4A0();
    func_004A1C98();
    func_00105510(D_0061850C.e + D_0061850C.cur, D_006186E0 ^ 1);
    s32 s2 = func_005ADB90();
    s32 s3 = func_005ADB30(s2, 1);
    func_004A20C8();
    char *b = (char *)&D_006184D0;
    func_00107368(b);
    func_00107AD8(*(s32 *)(b + 0x28) > 0);
    char *v1 = b + 0x3C;
    s32 t = 1 - *(s32 *)(v1 + 0x78);
    *(s32 *)(v1 + 0x78) = t;
    b = b + 0xB8;
    func_00105608(v1 + t * 0x3C);
    *(s32 *)(b + 0x78) = 1 - *(s32 *)(b + 0x78);
    if (arg0 == 0) func_004A11F8(0);
    func_005ADB30(s2, s3);
}

extern "C" int gt4_hfr_on(void);
extern "C" unsigned gt4_hfr_vsyncs(void);
extern "C" int gt4_hfr_fixed(void);
extern "C" int gt4_hfr_test_miss(void); /* GT4_HFR_TEST_MISS (src/hal/gs.cpp) */
extern "C" int gt4_hfr_test_flat(void); /* GT4_HFR_TEST_FLAT (src/hal/gs.cpp) */
extern "C" unsigned gt4_hfr_display_cap(void);
extern "C" void gt4_hfr_shown(int k, int n);
extern "C" unsigned gt4_hfr_now_us(void);
extern "C" void gt4_hfr_stats(int pictures, unsigned slackUs, int missed, unsigned loadUs, int steps);
extern "C" unsigned gt4_hfr_load_us(void);
extern "C" void gt4_hfr_note(int from, int to, int missed, unsigned load, float render, float ee);
extern "C" int gt4_race_free(void);          /* uncapped races (src/hal/gs.cpp) */
extern "C" float gt4_race_free_t(void);
extern "C" int gt4_race_free_wait(unsigned vs);
extern "C" void gt4_race_free_shown(int first);
extern "C" int gt4_views(void);                      /* src/hal/triple.cpp: 3 triple screen, 2 VR stereo, 0 */
extern "C" void gt4_triple_shown(int view, int first); /* src/hal/gs.cpp */
extern "C" int gt4_views_free(void);                 /* the same: more than one set of views a step */
extern "C" float gt4_views_free_t(void);
extern "C" int gt4_views_free_wait(unsigned vs);
extern "C" void gt4_step_time(int steps, unsigned us); /* src/hal/gs.cpp */
extern "C" void gt4_views_free_done(void);
extern "C" {
int gt4port_view = -1;       /* triple screen: the screen this render pass draws (0 left, 1 centre, 2 right; func_0033EAB8) */
float gt4port_hfr_t = 0.0f;  /* added to the race render's t (func_0033EAB8) */
s32 gt4port_hfr_race = 0;    /* the race world was drawn (func_0033EAB8) */
int gt4port_hfr_steps = 0;   /* simulation steps (RaceBase__updateRace) */
unsigned gt4port_hfr_serial = 0; /* every simulation step's number (the same) */
/* the later pictures of a step (and triple/VR views past the first) are being drawn: no simulation
   step then (RaceBase__updateRace). A replay behind a menu page (the licence pages' demo) is stepped
   from the render list, not the update list, so every extra picture stepped it again: at 360 Hz
   physics, uncapped, it ran about eight times too fast. */
int gt4port_hfr_between = 0;
}

/* Pictures a step. A race step is drawn n times, as GT3 Revisited draws between its fixed steps:
   picture k shows the world (n-1-k)/n of a step back and goes up k/n of a frame after the VBLANK.
   n is as many as the frame has room for. Each step's load is the busiest render thread's (VU1,
   GS, GS back) busy time and the EE's (the frame less its VBLANK wait), smoothed per n; what one
   more picture adds is the step from n-1 to n (or the per-picture share before that is known).
   One more is tried after 60 steps it is predicted to fit (render load under 16 ms, EE under
   13 ms of the 16.7); one fewer as soon as the render load passes 18 ms or the EE's 14.5 ms (the
   render threads overlap the step, and pictures the renderer cannot take are dropped), or a
   VBLANK is missed (limits: gt4_hfr_limit, src/hal/gs.cpp) (a miss costs a hitch, no game time: the
   loop's catch-up step), and then no more for 300 steps. The count taken up starts from its
   prediction (one more) or its share of the load (one fewer), not what it learnt before. With
   vsync on the screen bounds n (its
   refresh over 59.94: one picture on a 60 Hz screen); with vsync off only the load does, up to
   HFR_MAX. GT4_HFR_PICTURES (test runs) fixes n.
   The step from n-1 is only a prediction while n-1's load is recent: one learnt in another
   scene (a menu at one picture before the race) made the race's third picture look 4-5 ms
   dearer than its 1 ms, and after a scene change's spike took n down it stayed there. With
   n-1's load older than 600 steps, n + 1 is tried when n's load leaves room (render under 14 ms, EE under 11 ms),
   starting from n's load; a try taken down again within 300 steps doubles the next wait. One
   picture is always tried that way. */
/* port: the skip mission waits option (race_options.h). The "catch the cars ahead" missions hold the player's
   car for up to two minutes while the others drive off. The steps of that wait run back to back, a few dozen a
   picture, until four seconds are left (the 3, 2, 1 plays as ever): the same steps as waiting runs, so the cars
   ahead are where they would be and the replay is the same race. */
#include "race_options.h"
extern "C" int gt4port_start_wait; /* frames left, set by each step (race func_0034DB30) */
static int skip_wait(void) {
    const unsigned from = gt4_hfr_now_us();
    int ran = 0;
    while (gt4port_start_wait > 240 && D_00617D84 == 0 && gt4_skip_mission_wait() && gt4_hfr_now_us() - from < 25000u) {
        gt4port_start_wait = 0; /* (a step sets it again; a pause or the race's end does not) */
        func_00100E40((s32)D_00617CB8);
        ran++;
    }
    return ran;
}

#define HFR_MAX 16
static int g_n = 1, g_fit = 0, g_shown = 1;
static unsigned g_freeVs = 0; /* the uncapped loop's last VBLANK (0: not in a race) */
static unsigned g_lastVs = 0, g_load = 0;
static float g_render[HFR_MAX + 1], g_ee[HFR_MAX + 1]; /* us a step, by pictures; 0: none yet */
static unsigned g_step = 0, g_at[HFR_MAX + 1]; /* steps learnt, and the step each count was last run at */
static unsigned g_tryAt = 0, g_tryWait = 300; /* a try's step (0: none), the wait after a failed one */
/* (at one picture there is no step from n-1 at all: the prediction would take the whole load as
   per-picture, so a race at 8-10 ms never tried a second; it is tried from n's load instead) */
static int hfr_stale(int n) { return n == 1 || g_step - g_at[n - 1] > 600u; }
static void hfr_smooth(float *v, float x) { *v = *v > 0.0f ? *v + (x - *v) * 0.1f : x; }
/* a count's smoothed load as it is taken up again: what was learnt there may be stale (a scene
   change's spike, a lighter scene) */
static void hfr_seed(float *v, int n, float guess) { if (v[n] <= 0.0f || v[n] > guess) v[n] = guess; }
static float hfr_next(const float *v, int n) { /* the load predicted for n + 1 pictures */
    const float more = n > 1 && v[n - 1] > 0.0f && v[n] > v[n - 1] ? v[n] - v[n - 1] : v[n] / n;
    return v[n] + more;
}
static int hfr_learn(unsigned vs, unsigned slackUs) {
    const int missed = g_lastVs != 0 && vs - g_lastVs > 1 ? (int)(vs - g_lastVs - 1) : 0;
    g_lastVs = vs;
    g_load = gt4_hfr_load_us();
    /* this window: the last step's later pictures (drawn after its VBLANK) and this one's first */
    const int n = g_shown;
    g_step++;
    if (n == g_n) /* (a window cut short by the VBLANK is not that count's steady load) */
        g_at[n] = g_step;
    hfr_smooth(&g_render[n], (float)(g_load < 25000u ? g_load : 25000u)); /* (a loading hitch: not all the pictures') */
    hfr_smooth(&g_ee[n], (float)(slackUs < 16683u ? 16683u - slackUs : 0u));
    if (missed || (g_n > 1 && (g_render[g_n] > (float)gt4_hfr_limit(0) || g_ee[g_n] > (float)gt4_hfr_limit(3)))) {
        if (g_n > 1) {
            gt4_hfr_note(g_n, g_n - 1, missed, g_load, g_render[g_n], g_ee[g_n]);
            hfr_seed(g_render, g_n - 1, g_render[g_n] * (float)(g_n - 1) / (float)g_n);
            hfr_seed(g_ee, g_n - 1, g_ee[g_n] * (float)(g_n - 1) / (float)g_n);
            g_n--;
        }
        if (g_tryAt != 0 && g_step - g_tryAt <= 300u) /* a try that did not hold */
            g_tryWait = g_tryWait < 3600u ? g_tryWait * 2u : 3600u;
        else if (g_tryAt != 0)
            g_tryWait = 300u;
        g_tryAt = 0;
        g_fit = -(int)(g_tryWait > 300u ? g_tryWait : 300u);
    } else if (g_n < HFR_MAX && n == g_n && hfr_stale(g_n) && g_render[g_n] < (float)gt4_hfr_limit(2) && g_ee[g_n] < (float)gt4_hfr_limit(5)) {
        if (++g_fit >= 60) {
            gt4_hfr_note(g_n, g_n + 1, 0, g_load, g_render[g_n], g_ee[g_n]);
            g_render[g_n + 1] = g_render[g_n];
            g_ee[g_n + 1] = g_ee[g_n];
            g_at[g_n + 1] = g_step;
            g_n++, g_fit = 0, g_tryAt = g_step;
        }
    } else if (g_n < HFR_MAX && n == g_n && !hfr_stale(g_n) && hfr_next(g_render, g_n) < (float)gt4_hfr_limit(1) && hfr_next(g_ee, g_n) < (float)gt4_hfr_limit(4)) {
        if (++g_fit >= 60) {
            gt4_hfr_note(g_n, g_n + 1, 0, g_load, g_render[g_n], g_ee[g_n]);
            g_render[g_n + 1] = hfr_next(g_render, g_n);
            g_ee[g_n + 1] = hfr_next(g_ee, g_n);
            g_at[g_n + 1] = g_step;
            g_n++, g_fit = 0, g_tryAt = 0;
        }
    } else if (g_fit > 0) {
        g_fit = 0;
    } else if (g_fit < 0) {
        g_fit++;
    }
    return missed;
}
static int hfr_pictures(void) {
    const int fixed = gt4_hfr_fixed();
    int n = fixed > 0 ? fixed : g_n;
    const unsigned cap = gt4_hfr_display_cap();
    if (cap && n > (int)cap) n = (int)cap;
    return n < 1 ? 1 : n > HFR_MAX ? HFR_MAX : n;
}

extern "C" void func_001016E8(void) {
    s32 v = 0;
    func_00107730();
    func_00107788();
    if (D_00617D84 == 0) {
        do {
            func_004A0690();
            func_001077F8();
            if (v != 0) func_00578B10(1000);
            /* triple screen / VR stereo (src/hal/triple.h): in races the render list runs once a
               screen (left, centre, right) or eye, each pass with its own projection and view
               (func_0033EAB8); the high frame rate loop's pictures are off */
            const int views = gt4port_hfr_race ? gt4_views() : 0;
            const int tri = views > 1;
            int hfr = !tri && gt4port_hfr_race && gt4_hfr_on();
            /* uncapped (physics above 60 Hz): pictures one after another until the next VBLANK, each
               drawn as far through the step as the screen will be when it is shown; a 60 Hz screen
               with vsync on shows one a step, so it gets one at the step as before */
            int fr = !tri && gt4port_hfr_race && !hfr && gt4_race_free() && gt4_hfr_display_cap() != 1u;
            gt4port_hfr_race = 0;
            gt4port_hfr_steps = 0;
            gt4port_start_wait = 0;
            const unsigned stepFrom = gt4_hfr_now_us();
            func_00100E40((s32)D_00617CB8); /* func_00101400: the update list, */
            gt4_step_time(gt4port_hfr_steps, gt4_hfr_now_us() - stepFrom); /* (GT4_STEP_LOG) */
            if (gt4port_start_wait > 240 && skip_wait() != 0)
                hfr = fr = 0; /* one picture a pass meanwhile, and no VBLANKs to catch up on */
            const int n = hfr && gt4port_hfr_steps != 0 ? hfr_pictures() : 1;
            gt4port_hfr_t = gt4_hfr_test_flat() ? 0.0f : fr && gt4port_hfr_steps != 0 ? gt4_race_free_t() : (float)(n - 1) / (float)n;
            /* (uncapped, the views get sets of pictures between the steps too: all of a set at one time) */
            const int triFree = tri && gt4_views_free() && gt4port_hfr_steps != 0;
            const float triT = triFree && !gt4_hfr_test_flat() ? gt4_views_free_t() : 0.0f;
            if (triFree) gt4port_hfr_t = triT;
            if (tri) gt4port_view = 0;
            func_00100EA0(D_00617CF8);      /* then the render list */
            gt4port_view = -1;
            gt4port_hfr_t = 0.0f;
            const int triRace = tri && gt4port_hfr_race; /* (this pass drew the race world) */
            func_00107840();
            func_004A06F0();
            func_00101430();
            func_001015B8();
            func_00576788(D_006D67B0);
            if (D_00617D48 != 0) {
                VObj *a = D_00617D40;
                if (a != 0 && a->f5C == 0) {
                    VEntry *e = (VEntry *)(a->vt + 0x48);
                    e->fn((char *)a + e->delta);
                }
                VObj *b = D_00617D44;
                if (b != 0) {
                    VEntry *e = (VEntry *)(b->vt + 0x10);
                    e->fn((char *)b + e->delta);
                }
                D_00617D40 = D_00617D44;
                D_00617D44 = 0;
                D_00617D48 = 0;
            }
            func_005767C0(D_006D67B0);
            const unsigned waitFrom = gt4_hfr_now_us();
            v = func_00107878(D_00617D84);
            if (hfr) {
                const unsigned slack = gt4_hfr_now_us() - waitFrom;
                const unsigned vs = gt4_hfr_vsyncs();
                const int missed = hfr_learn(vs, slack) + (gt4port_hfr_steps != 0 && gt4_hfr_test_miss());
                const int stepped = gt4port_hfr_steps;
                gt4_hfr_shown(0, n);
                if (missed && stepped && D_00617D84 == 0) {
                    /* catch-up: the race steps 1/60 s a frame, so each missed VBLANK gets a step
                       of its own (the update list again, nothing drawn; at most two) and race time
                       keeps to real time; the later pictures are left out to win the time back */
                    for (int k = 0; k < missed && k < 2; k++)
                        func_00100E40((s32)D_00617CB8);
                }
                /* the later pictures of the step, each shown k/n of a frame on; none once the
                   next VBLANK has come (they would be late) */
                int shown = 1;
                gt4port_hfr_between = 1;
                for (int k = 1; k < n && !missed && D_00617D84 == 0 && gt4_hfr_vsyncs() == vs && gt4_hfr_render_wait(k, n); k++) {
                    gt4port_hfr_t = gt4_hfr_test_flat() ? 0.0f : (float)(n - 1 - k) / (float)n;
                    func_004A0690();
                    func_001077F8();
                    func_00100EA0(D_00617CF8);
                    gt4port_hfr_t = 0.0f;
                    func_00107840();
                    func_004A06F0();
                    func_00101430();
                    hfr_flip(D_00617D84);
                    gt4_hfr_shown(k, n);
                    shown++;
                }
                gt4port_hfr_between = 0;
                g_shown = shown;
                gt4_hfr_stats(shown, slack, missed, g_load, gt4port_hfr_steps);
            }
            if (fr) {
                const unsigned slack = gt4_hfr_now_us() - waitFrom;
                const unsigned vs = gt4_hfr_vsyncs();
                const int missed = (g_freeVs != 0 && vs - g_freeVs > 1u ? (int)(vs - g_freeVs - 1u) : 0) + (gt4port_hfr_steps != 0 && gt4_hfr_test_miss());
                g_freeVs = vs;
                const int stepped = gt4port_hfr_steps;
                gt4_race_free_shown(1);
                if (missed && stepped && D_00617D84 == 0)
                    for (int k = 0; k < missed && k < 2; k++) /* catch-up steps, as above */
                        func_00100E40((s32)D_00617CB8);
                int shown = 1;
                gt4port_hfr_between = 1;
                while (stepped && !missed && D_00617D84 == 0 && gt4_race_free_wait(vs)) {
                    gt4port_hfr_t = gt4_hfr_test_flat() ? 0.0f : gt4_race_free_t();
                    func_004A0690();
                    func_001077F8();
                    func_00100EA0(D_00617CF8);
                    gt4port_hfr_t = 0.0f;
                    func_00107840();
                    func_004A06F0();
                    func_00101430();
                    hfr_flip(D_00617D84);
                    gt4_race_free_shown(0);
                    shown++;
                }
                gt4port_hfr_between = 0;
                gt4_hfr_stats(shown, slack, missed, gt4_hfr_load_us(), gt4port_hfr_steps);
            }
            if (!hfr) g_lastVs = 0, g_shown = 1; /* a gap outside the race world is no miss */
            if (!fr) g_freeVs = 0;
            static unsigned triLastVs = 0;
            if (triRace) {
                const unsigned vs = gt4_hfr_vsyncs();
                const int missed = triLastVs != 0 && vs - triLastVs > 1 ? (int)(vs - triLastVs - 1) : 0;
                const int stepped = gt4port_hfr_steps;
                triLastVs = vs;
                gt4_triple_shown(0, 1);
                gt4port_hfr_between = 1;
                /* the other screens or eye: the same step, the render list again */
                for (int view = 1; view < views && D_00617D84 == 0; view++) {
                    gt4port_view = view;
                    gt4port_hfr_t = triT;
                    func_004A0690();
                    func_001077F8();
                    func_00100EA0(D_00617CF8);
                    gt4port_hfr_t = 0.0f;
                    gt4port_view = -1;
                    func_00107840();
                    func_004A06F0();
                    func_00101430();
                    hfr_flip(D_00617D84);
                    gt4_triple_shown(view, 0);
                }
                /* a missed VBLANK's catch-up step, as the high frame rate loop's (race time keeps
                   to real time) */
                if (missed && stepped && D_00617D84 == 0)
                    for (int k = 0; k < missed && k < 2; k++)
                        func_00100E40((s32)D_00617CB8);
                /* uncapped: more sets until the next VBLANK, each as far through the step as the screen will
                   be when it is shown (VR: each with the head's newest pose, gt4_views) */
                if (triFree) gt4_views_free_done();
                while (triFree && !missed && D_00617D84 == 0 && gt4_views_free_wait(vs) && gt4_views() == views) {
                    const float t = gt4_hfr_test_flat() ? 0.0f : gt4_views_free_t();
                    for (int view = 0; view < views && D_00617D84 == 0; view++) {
                        gt4port_view = view;
                        gt4port_hfr_t = t;
                        func_004A0690();
                        func_001077F8();
                        func_00100EA0(D_00617CF8);
                        gt4port_hfr_t = 0.0f;
                        gt4port_view = -1;
                        func_00107840();
                        func_004A06F0();
                        func_00101430();
                        hfr_flip(D_00617D84);
                        gt4_triple_shown(view, 0);
                    }
                    gt4_views_free_done();
                }
                gt4port_hfr_between = 0;
            } else {
                triLastVs = 0;
            }
        } while (D_00617D84 == 0);
    }
    func_00107768();
}
