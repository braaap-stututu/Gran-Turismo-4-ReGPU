// True triple screen (see triple.h).
#include "hal/game_abi.h"
#include "triple.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <cstring>

#include <cstdio>
#include <mutex>

#include <windows.h>

#include "hal/chase_camera.h"
#include "host/log.h"
#include "host/settings.h"
#include "host/sslight.h"
#include "host/xr.h"

namespace
{
constexpr float kPi = 3.14159265f, kD2R = kPi / 180.0f, kAspect = 16.0f / 9.0f;

// A screen seen from the eye (top view, x right, z forward): turned by `yaw` (right positive), its plane
// `d` in front of the eye along its own forward, its picture from `l` to `r` across that plane, `halfH`
// above and below eye height.
struct Screen
{
    float yaw = 0, d = 1, l = -1, r = 1, halfH = 1;
};

// The clip-space map from the game's frustum (x scale p00g, y scale p11g, 16:9) to the screen's:
// x' = a x + b w, w' = c x + d w, y' = e y (the camera turned to face the screen, then an off-axis
// projection over its picture).
struct ClipMap
{
    float a = 1, b = 0, c = 0, d = 1, e = 1;
};
ClipMap MapOf(const Screen& s, float p00g, float p11g)
{
    const float a = 2.0f * s.d / (s.r - s.l), cs = (s.r + s.l) / (s.r - s.l);
    const float c = cosf(s.yaw), sn = sinf(s.yaw);
    ClipMap m;
    m.a = (a * c - cs * sn) / p00g;
    m.b = -a * sn - cs * c;
    m.c = sn / p00g;
    m.d = c;
    m.e = (s.d / s.halfH) / p11g;
    return m;
}

void PhysicalScreens(const TripleSettings& t, Screen (&out)[3], float& turnL, float& turnR)
{
    const float diag = std::max(5.0f, t.diag) * 0.0254f;
    const float w = diag * 16.0f / sqrtf(16.0f * 16.0f + 9.0f * 9.0f), h = w * 9.0f / 16.0f;
    const float dist = std::max(0.2f, t.dist * 0.01f);
    const float bezel = std::max(0.0f, t.bezelMm * 0.001f);
    const float gap = std::max(0.0f, t.gapMm * 0.001f);
    const float edge = bezel + gap * 0.5f; // from a picture's edge to the hinge between two screens
    const float hinge = w * 0.5f + edge;   // the hinge's distance from the centre line
    // a side screen turned by phi in from the centre screen's plane: its plane's distance and its picture in it
    auto side = [&](float phi, Screen& s) {
        s.d = hinge * sinf(phi) + dist * cosf(phi);
        s.l = hinge * cosf(phi) - dist * sinf(phi) + edge;
        s.r = s.l + w;
        s.halfH = h * 0.5f;
    };
    // "facing the eye": the angle that puts the eye on the side screen's centre line (l + r = 0)
    auto facing = [&] {
        float lo = 0.0f, hi = 89.0f * kD2R;
        for (int i = 0; i < 40; i++)
        {
            const float mid = 0.5f * (lo + hi);
            Screen s;
            side(mid, s);
            (s.l + s.r > 0.0f ? lo : hi) = mid;
        }
        return 0.5f * (lo + hi);
    };
    turnL = t.angleLeft > 0.0f ? std::min(t.angleLeft * kD2R, 89.0f * kD2R) : facing();
    turnR = t.angleRight > 0.0f ? std::min(t.angleRight * kD2R, 89.0f * kD2R) : facing();
    out[1] = Screen{ 0.0f, dist, -w * 0.5f, w * 0.5f, h * 0.5f };
    side(turnR, out[2]);
    out[2].yaw = turnR;
    side(turnL, out[0]);
    out[0].yaw = -turnL;
    std::swap(out[0].l, out[0].r); // (mirrored: its picture lies left of the hinge)
    out[0].l = -out[0].l, out[0].r = -out[0].r;
}

// every screen alike at a unit distance, vertical field of view vs, turned by `turn`
void AutoScreens(Screen (&out)[3], float vs, float turn)
{
    const float halfW = tanf(vs * 0.5f) * kAspect, halfH = tanf(vs * 0.5f);
    for (int i = 0; i < 3; i++)
        out[i] = Screen{ (i - 1) * turn, 1.0f, -halfW, halfW, halfH };
}

std::mutex g_slotLock;
float g_slotGeom[3][5];
bool g_slotHave = false;

bool SwapSides()
{
    static const bool swap = [] {
        const char* e = getenv("GT4_TRIPLE_SWAP");
        return e && *e && strcmp(e, "0") != 0;
    }();
    return swap;
}
} // namespace

namespace
{
std::atomic<int> g_views{ 0 };  // this step's passes (gt4_views)
std::atomic<bool> g_vr{ false };
uint32_t g_stepPose = 0, g_prevPassPose = 0; // (the EE thread) VR: the step's pose snapshot, and the last pass's

// VR: the eye's own off-axis field of view on the game's projection (clip x' = sx x + ox w, y' = sy y + oy w)
void EyeProjection(float* p, int eye)
{
    XrEyePoses poses;
    if (!XrPoses(g_stepPose, poses))
        return;
    const float tl = tanf(poses.fov[eye][0]), tr = tanf(poses.fov[eye][1]), tu = tanf(poses.fov[eye][2]), td = tanf(poses.fov[eye][3]);
    const float p00 = p[0], p11 = p[5];
    if (fabsf(p00) < 1e-4f || fabsf(p11) < 1e-4f || tr <= tl || tu <= td)
        return;
    static const float flipY = getenv("GT4_VR_FLIP_Y") ? -1.0f : 1.0f;
    const float sx = 2.0f / ((tr - tl) * p00), ox = -(tr + tl) / (tr - tl);
    const float sy = 2.0f / ((tu - td) * p11), oy = -(tu + td) / (tu - td) * flipY;
    for (int r = 0; r < 4; r++)
    {
        float* row = p + r * 4;
        const float x = row[0], y = row[1], w = row[3];
        row[0] = sx * x + ox * w;
        row[1] = sy * y + oy * w;
    }
}
} // namespace

bool TripleOn() { return GetSettings().triple.on; }
bool TripleSideScreen(int view) { return TripleOn() && !g_vr.load() && (view == 0 || view == 2); }
int MultiviewCount() { return g_views.load(std::memory_order_relaxed); }
bool MultiviewVr() { return g_vr.load(std::memory_order_relaxed); }
std::atomic<bool> g_gameWide{ false };
float g_fovRatio = 1.0f; // (the EE thread) the pass's picture over the camera's own: how much larger it draws things
bool MultiviewGameWide() { return g_gameWide.load(std::memory_order_relaxed); }

std::atomic<bool> g_monoPass{ false };
void MultiviewTraceMono();
void MultiviewMonoPass() { g_monoPass.store(true, std::memory_order_relaxed), MultiviewTraceMono(); }

void MultiviewClose(int view, int& slot, uint32_t& pose)
{
    static const int lag = getenv("GT4_TRIPLE_LAG") ? atoi(getenv("GT4_TRIPLE_LAG")) : 1;
    const int n = std::max(1, g_views.load(std::memory_order_relaxed));
    slot = ((view - lag) % n + n) % n;
    pose = g_prevPassPose;
    g_prevPassPose = g_stepPose;
    // the world this frame carries is the pass before's: an ordinary one since the last close (the step
    // before was no views' step) makes it no view's picture (the renderer keeps it off the window)
    const bool mono = g_monoPass.exchange(false, std::memory_order_relaxed);
    if (mono && lag > 0)
        slot = -1;
    static const bool trace = getenv("GT4_MV_TRACE") != nullptr;
    if (trace)
        Log("mvtrace: close pass %d -> slot %d%s", view, slot, mono ? " (after an ordinary pass)" : "");
}
void MultiviewTraceMono()
{
    static const bool trace = getenv("GT4_MV_TRACE") != nullptr;
    if (trace)
        Log("mvtrace: ordinary race pass");
}

extern "C" int gt4_triple_on(void) { return TripleOn() ? 1 : 0; }

extern "C" int GT4_GAME_ABI gt4_views(void)
{
    static const bool trace = getenv("GT4_MV_TRACE") != nullptr;
    if (trace)
        Log("mvtrace: step");
    if (TripleOn())
    {
        g_vr = false, g_views = 3;
        return 3;
    }
    if (XrStereoActive())
        if (const uint32_t id = XrTakePoses())
        {
            g_stepPose = id;
            g_vr = true, g_views = 2;
            return 2;
        }
    g_vr = false, g_views = 0;
    return 0;
}

extern "C" int GT4_GAME_ABI gt4_view_mirror(int view)
{
    if (view < 0 || g_vr.load())
        return 1;
    return view == 1;
}

extern "C" void GT4_GAME_ABI gt4_view_adjust(float* m, int view)
{
    if (!g_vr.load() || view < 0 || view > 1)
        return;
    XrEyePoses poses;
    if (!XrPoses(g_stepPose, poses))
        return;
    // m: world to GT4's eye space (PS2 row vectors; GL axes: x right, y up, -z forward, as OpenXR's).
    // The eye's pose E in the recentred seat space (that eye space): world to the eye is m E^-1, with
    // E^-1 = [R 0; -t R 1] for row vectors (R the pose's rotation as a column-vector matrix).
    const float* q = poses.orientation[view];
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    const float R[3][3] = { { 1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w) },
                            { 2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w) },
                            { 2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y) } };
    const float* t = poses.position[view];
    float A[4][4] = {};
    for (int k = 0; k < 3; k++)
        for (int j = 0; j < 3; j++)
            A[k][j] = R[k][j];
    for (int j = 0; j < 3; j++)
        A[3][j] = -(t[0] * R[0][j] + t[1] * R[1][j] + t[2] * R[2][j]);
    A[3][3] = 1;
    static int told = 0;
    if (told < 1)
    {
        told++;
        float len[3];
        for (int r = 0; r < 3; r++)
            len[r] = sqrtf(m[r * 4] * m[r * 4] + m[r * 4 + 1] * m[r * 4 + 1] + m[r * 4 + 2] * m[r * 4 + 2]);
        Log("vr: race view [%.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.2f %.2f %.2f %.2f] (row lengths %.3f %.3f %.3f)", m[0], m[1], m[2], m[3], m[4], m[5], m[6],
            m[7], m[8], m[9], m[10], m[11], m[12], m[13], m[14], m[15], len[0], len[1], len[2]);
    }
    float out[16];
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            out[i * 4 + j] = m[i * 4 + 0] * A[0][j] + m[i * 4 + 1] * A[1][j] + m[i * 4 + 2] * A[2][j] + m[i * 4 + 3] * A[3][j];
    memcpy(m, out, sizeof out);
}

float TripleFovRatio() { return g_fovRatio; }

extern "C" void GT4_GAME_ABI gt4_triple_projection(float* p, int view, int gameWide)
{
    g_gameWide.store(gameWide != 0, std::memory_order_relaxed);
    g_fovRatio = 1.0f;
    if (g_vr.load())
    {
        if (view >= 0 && view < 2)
            EyeProjection(p, view), SsLightCameraFromMatrix(view, p);
        return;
    }
    if (view < 0 || view >= kTripleViews)
        return;
    const TripleSettings& t = GetSettings().triple;
    // the game's projection as a 16:9 one first (GT4 projects 4:3 unless its widescreen option is
    // on): Hor+, its vertical field of view kept
    const float game = gameWide ? kAspect : 4.0f / 3.0f;
    if (game != kAspect)
    {
        const float k = game / kAspect;
        p[0] *= k, p[4] *= k;
    }
    // PS2 row vectors: clip x is column 0 (p[0], p[4], p[8], p[12]), y column 1, z column 2, w column 3
    const float p00g = fabsf(p[0]), p11g = fabsf(p[5]);
    static int told = 0;
    if (told < 1)
    {
        told++;
        Log("triple: race projection [%.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f]", p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[8], p[9],
            p[10], p[11], p[12], p[13], p[14], p[15]);
    }
    if (!(p00g > 1e-4f && p11g > 1e-4f))
        return;
    Screen screens[3];
    float turnL = 0, turnR = 0;
    const bool physical = t.physical;
    if (physical)
        PhysicalScreens(t, screens, turnL, turnR);
    else
    {
        const float vs = t.fov > 1.0f ? std::min(t.fov, 150.0f) * kD2R : 2.0f * atanf(1.0f / p11g);
        const float hFov = 2.0f * atanf(tanf(vs * 0.5f) * kAspect);
        turnL = turnR = std::min((t.angle > 0.0f ? t.angle * kD2R : hFov) + t.bezel * kD2R, 89.0f * kD2R);
        AutoScreens(screens, vs, turnR);
    }
    g_fovRatio = screens[1].d / screens[1].halfH / p11g;
    // once per layout: where the screens sit
    static float logged = -1;
    const float sig = turnL * 3 + turnR + screens[1].d + screens[1].r + screens[1].halfH;
    if (fabsf(logged - sig) > 0.02f * fabsf(logged) + 1e-4f)
    {
        logged = sig;
        auto angle = [](const Screen& s, float u) { return atan2f(u * cosf(s.yaw) + s.d * sinf(s.yaw), -u * sinf(s.yaw) + s.d * cosf(s.yaw)); };
        const float across = (angle(screens[2], screens[2].r) - angle(screens[0], screens[0].l)) / kD2R;
        Log("triple: %s layout: side screens turned %.1f / %.1f deg, %.1f deg across, %.1f deg high", physical ? "physical" : "auto", turnL / kD2R, turnR / kD2R, across,
            2.0f * atanf(screens[1].halfH / screens[1].d) / kD2R);
    }
    const int which = SwapSides() ? 2 - view : view;
    {
        std::lock_guard<std::mutex> l(g_slotLock);
        const Screen& s = screens[which];
        const float g[5] = { s.yaw, s.d, s.l, s.r, s.halfH };
        memcpy(g_slotGeom[view], g, sizeof g);
        g_slotHave = true;
    }
    const ClipMap m = MapOf(screens[which], p00g * (p[0] < 0 ? -1.0f : 1.0f), p11g * (p[5] < 0 ? -1.0f : 1.0f));
    {
        // (screen-space lighting: in the screen's own turned frame its projection is off-centre)
        const Screen& s = screens[which];
        SsLightCamera(view, 2.0f * s.d / (s.r - s.l), -(s.r + s.l) / (s.r - s.l), s.d / s.halfH, 0.0f, s.yaw);
    }
    // depth: z/w kept consistent for the turned w (z' = z + A (w' - w), A the projection's z per w)
    const float A = fabsf(p[11]) > 1e-6f ? p[10] / p[11] : 0.0f;
    for (int r = 0; r < 4; r++)
    {
        float* row = p + r * 4;
        const float x = row[0], y = row[1], w = row[3];
        const float x2 = m.a * x + m.b * w, w2 = m.c * x + m.d * w;
        row[0] = x2, row[1] = m.e * y, row[3] = w2;
        row[2] += A * (w2 - w);
    }
}

// (study) the race draw's screen matrix and the stack after it, once
extern "C" void GT4_GAME_ABI gt4_triple_screen(const float* n, const float* m)
{
    static int told = 0;
    if (told++ >= 1)
        return;
    Log("triple: screen matrix [%.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f]", n[0], n[1], n[2], n[3], n[4], n[5], n[6], n[7], n[8], n[9], n[10], n[11], n[12], n[13],
        n[14], n[15]);
    const float* v = reinterpret_cast<const float*>(uintptr_t(0x70002F10)); // the VU0 context's viewport matrix (func_0049E480: vf24..27 = stack x ctx+0xF10)
    Log("triple: viewport matrix [%.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f]", v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10], v[11], v[12], v[13],
        v[14], v[15]);
    const float* e = reinterpret_cast<const float*>(uintptr_t(0x70002ED0));
    Log("triple: ctx+0xED0 [%.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f] mode %u", e[0], e[1], e[2], e[3], e[4], e[5], e[6], e[7], e[8], e[9], e[10], e[11], e[12], e[13],
        e[14], e[15], unsigned(*reinterpret_cast<const unsigned char*>(uintptr_t(0x70002001))));
    Log("triple: after it [%.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f | %.4f %.4f %.4f %.4f]", m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9], m[10], m[11], m[12], m[13],
        m[14], m[15]);
}

// ---- the layout's in-game page (F7 while triple screen is on; drawn as the chase camera's page is)

namespace
{
// One row: its value in TripleSettings (null: the layout choice, the link tick box or the undo button)
struct PageRow
{
    const char* label;
    float TripleSettings::*field;
    float lo, hi, step;
    const char* unit;
    int decimals;
    const char* zero; // what 0 means, shown instead of the value (null: just 0)
};
const PageRow kLayoutRow = { "Field of view from", nullptr, 0, 0, 0, "", 0, nullptr };
const PageRow kSimpleRows[] = {
    { "Field of view (each screen, high)", &TripleSettings::fov, 0, 90, 1, " deg", 0, "Camera's" },
    { "Side screen turn", &TripleSettings::angle, 0, 89, 0.5f, " deg", 1, "One screen" },
    { "Extra turn (bezels)", &TripleSettings::bezel, -20, 30, 0.5f, " deg", 1, nullptr },
};
const PageRow kPhysicalRows[] = {
    { "Screen size", &TripleSettings::diag, 10, 100, 0.5f, " in", 1, nullptr },
    { "Eye to centre screen", &TripleSettings::dist, 20, 300, 1, " cm", 0, nullptr },
    { "Bezel width (one screen)", &TripleSettings::bezelMm, 0, 100, 0.5f, " mm", 1, nullptr },
    { "Gap between screens", &TripleSettings::gapMm, 0, 300, 1, " mm", 0, nullptr },
    { "Left screen angle", &TripleSettings::angleLeft, 0, 89, 0.5f, " deg", 1, "Facing you" },
    { "Right screen angle", &TripleSettings::angleRight, 0, 89, 0.5f, " deg", 1, "Facing you" },
};
const PageRow kLinkRow = { "Same angle both sides", nullptr, 0, 0, 0, "", 0, nullptr };
const PageRow kUndoRow = { "Undo changes", nullptr, 0, 0, 0, "", 0, nullptr };
const PageRow kCarRow = { "Keep the car's size", &TripleSettings::carSize, 0, 100, 5, " %", 0, "Off" };
const PageRow kGridRow = { "Calibration grid", nullptr, 0, 0, 0, "", 0, nullptr };

std::atomic<bool> g_pageOpen{ false };
std::atomic<int> g_pageRow{ 0 };
std::atomic<uint32_t> g_pageVersion{ 1 };
TripleSettings g_pageAtOpen;     // Undo's
bool g_pageChanged = false;
bool g_pageLink = true;           // Same angle both sides
std::atomic<bool> g_pageGrid{ true }; // the calibration grid
uint16_t g_pageLastHeld = 0xFFFF;
int g_pageRepeatDir = 0;
ULONGLONG g_pageRepeatAt = 0;

// the page's rows as the layout has them now
int PageRows(const PageRow** out, int max)
{
    int n = 0;
    out[n++] = &kLayoutRow;
    if (GetSettings().triple.physical)
    {
        for (const PageRow& r : kPhysicalRows)
            out[n++] = &r;
        out[n++] = &kLinkRow;
    }
    else
        for (const PageRow& r : kSimpleRows)
            out[n++] = &r;
    out[n++] = &kCarRow;
    out[n++] = &kGridRow;
    out[n++] = &kUndoRow;
    return std::min(n, max);
}

// the angle a side screen faces the eye at (what an angle of 0 means)
float FacingAngle()
{
    TripleSettings t = GetSettings().triple;
    t.angleLeft = t.angleRight = 0;
    Screen s[3];
    float l = 0, r = 0;
    PhysicalScreens(t, s, l, r);
    return r / kD2R;
}

void PageChanged()
{
    g_pageChanged = true;
    g_pageVersion++;
}

void PageAdjust(const PageRow& r, int dir)
{
    TripleSettings& t = GetSettings().triple;
    if (&r == &kLayoutRow)
    {
        const bool phys = dir > 0;
        if (phys == t.physical)
            return;
        t.physical = phys;
        g_pageRow = 0;
        return PageChanged();
    }
    if (&r == &kGridRow)
    {
        g_pageGrid = !g_pageGrid;
        g_pageVersion++;
        return;
    }
    if (&r == &kLinkRow)
    {
        g_pageLink = !g_pageLink;
        if (g_pageLink)
            t.angleRight = t.angleLeft;
        return PageChanged();
    }
    if (!r.field)
        return;
    float& v = t.*r.field;
    float from = v;
    const bool angle = r.field == &TripleSettings::angleLeft || r.field == &TripleSettings::angleRight;
    if (angle && from <= 0.0f) // (0 is "facing you": a step starts from that angle)
        from = std::round(FacingAngle() / r.step) * r.step;
    float n = std::clamp(std::round((from + dir * r.step) / r.step) * r.step, r.lo, r.hi);
    if (angle && n < r.step)
        n = 0;
    v = n;
    if (angle && g_pageLink)
        t.angleLeft = t.angleRight = n;
    PageChanged();
}

void PageClose()
{
    g_pageOpen = false;
    g_pageVersion++;
    if (g_pageChanged)
        SaveTripleSettings();
    g_pageChanged = false;
    Log("triple: layout page closed");
}
} // namespace

namespace
{
std::atomic<bool> g_vrAdjust{ false };
VrSettings g_vrAtOpen;
uint16_t g_vrLastHeld = 0xFFFF;
int g_vrRepeatDir = 0; // (1 up, 2 down, 3 left, 4 right)
ULONGLONG g_vrRepeatAt = 0;
}
bool VrHudAdjustOpen() { return g_vrAdjust.load(std::memory_order_relaxed); }
void VrHudAdjustToggle()
{
    VrSettings& v = GetSettings().vr;
    if (g_vrAdjust.exchange(false))
    {
        if (v.hudDistance != g_vrAtOpen.hudDistance || v.hudFov != g_vrAtOpen.hudFov)
            SaveVrHudSettings();
        Log("vr: HUD adjust mode closed (HUD %.1f m away, %.0f deg wide)", v.hudDistance, v.hudFov);
        return;
    }
    g_vrAtOpen = v;
    g_vrLastHeld = 0xFFFF;
    g_vrRepeatDir = 0;
    g_vrAdjust = true;
    Log("vr: HUD adjust mode opened");
}
void VrHudAdjustInput(uint16_t held, uint8_t lx, uint8_t ly)
{
    if (ly < 0x30)
        held |= 1u << 4;
    if (ly > 0xD0)
        held |= 1u << 6;
    if (lx < 0x30)
        held |= 1u << 7;
    if (lx > 0xD0)
        held |= 1u << 5;
    const uint16_t pressed = uint16_t(held & ~g_vrLastHeld);
    g_vrLastHeld = held;
    VrSettings& v = GetSettings().vr;
    const int dir = (held >> 4) & 1 ? 1 : (held >> 6) & 1 ? 2 : (held >> 7) & 1 ? 3 : (held >> 5) & 1 ? 4 : 0;
    const ULONGLONG now = GetTickCount64();
    bool step = false;
    if (dir == 0)
        g_vrRepeatDir = 0;
    else if (dir != g_vrRepeatDir)
        g_vrRepeatDir = dir, g_vrRepeatAt = now + 350, step = true;
    else if (now >= g_vrRepeatAt)
        g_vrRepeatAt = now + 60, step = true;
    if (step)
    {
        if (dir == 1)
            v.hudDistance = std::max(0.3f, std::round((v.hudDistance - 0.1f) * 10) / 10);
        else if (dir == 2)
            v.hudDistance = std::min(20.0f, std::round((v.hudDistance + 0.1f) * 10) / 10);
        else if (dir == 3)
            v.hudFov = std::max(15.0f, std::round(v.hudFov - 1));
        else
            v.hudFov = std::min(100.0f, std::round(v.hudFov + 1));
    }
    if ((pressed >> 15) & 1)
        v.hudDistance = 1.5f, v.hudFov = 50.0f;
    if ((pressed >> 13) & 1 || (pressed >> 12) & 1 || (pressed >> 3) & 1)
        VrHudAdjustToggle();
}

bool TriplePageOpen() { return g_pageOpen.load(std::memory_order_relaxed); }
bool TripleGridOn() { return g_pageOpen.load(std::memory_order_relaxed) && g_pageGrid.load(std::memory_order_relaxed); }
bool TripleSlotScreens(float out[3][5])
{
    std::lock_guard<std::mutex> l(g_slotLock);
    if (!g_slotHave)
        return false;
    memcpy(out, g_slotGeom, sizeof g_slotGeom);
    return true;
}

void TriplePageToggle()
{
    if (g_pageOpen.load())
        return PageClose();
    g_pageAtOpen = GetSettings().triple;
    g_pageLink = g_pageAtOpen.angleLeft == g_pageAtOpen.angleRight;
    g_pageLastHeld = 0xFFFF;
    g_pageRepeatDir = 0;
    g_pageOpen = true;
    g_pageVersion++;
    Log("triple: layout page opened");
}

void TriplePageInput(uint16_t held, uint8_t lx, uint8_t ly)
{
    if (ly < 0x30)
        held |= 1u << 4;
    if (ly > 0xD0)
        held |= 1u << 6;
    if (lx < 0x30)
        held |= 1u << 7;
    if (lx > 0xD0)
        held |= 1u << 5;
    const uint16_t pressed = uint16_t(held & ~g_pageLastHeld);
    g_pageLastHeld = held;
    const auto down = [&](int bit) { return (pressed >> bit) & 1; };
    const PageRow* rows[16];
    const int n = PageRows(rows, 16);
    int row = std::clamp(g_pageRow.load(), 0, n - 1);
    if (down(4))
        row = (row + n - 1) % n, g_pageVersion++;
    if (down(6))
        row = (row + 1) % n, g_pageVersion++;
    g_pageRow = row;
    const PageRow& r = *rows[row];
    // left / right: a step, then repeats while held (sliders)
    const int dir = ((held >> 5) & 1) - ((held >> 7) & 1);
    const ULONGLONG now = GetTickCount64();
    if (dir == 0)
        g_pageRepeatDir = 0;
    else if (dir != g_pageRepeatDir)
        g_pageRepeatDir = dir, g_pageRepeatAt = now + 350, PageAdjust(r, dir);
    else if (now >= g_pageRepeatAt && r.field)
        g_pageRepeatAt = now + 60, PageAdjust(r, dir);
    // Cross: the choice, the tick box, Undo
    if (down(14))
    {
        if (&r == &kLayoutRow)
            PageAdjust(r, GetSettings().triple.physical ? -1 : 1);
        else if (&r == &kLinkRow || &r == &kGridRow)
            PageAdjust(r, 1);
        else if (&r == &kUndoRow)
        {
            const bool on = GetSettings().triple.on;
            GetSettings().triple = g_pageAtOpen;
            GetSettings().triple.on = on;
            g_pageRow = 0;
            PageChanged();
            Log("triple: layout page: changes undone");
        }
    }
    // Square: this row back to what it was when the page opened
    if (down(15) && r.field)
    {
        GetSettings().triple.*r.field = g_pageAtOpen.*r.field;
        PageChanged();
    }
    // Circle, Triangle, Select or Start: shut
    if (down(13) || down(12) || down(0) || down(3))
        PageClose();
}

int TriplePageRows(ChasePageRow* rows, int max, int& selected, uint32_t& version)
{
    const TripleSettings& t = GetSettings().triple;
    const PageRow* list[16];
    const int n = std::min(PageRows(list, 16), max);
    selected = std::clamp(g_pageRow.load(), 0, n - 1);
    version = g_pageVersion.load();
    for (int i = 0; i < n; i++)
    {
        const PageRow& r = *list[i];
        ChasePageRow& o = rows[i];
        memset(&o, 0, sizeof o);
        strncpy_s(o.label, r.label, _TRUNCATE);
        o.fill = -1;
        o.button = &r == &kUndoRow;
        if (&r == &kLinkRow)
            o.check = true, o.checked = g_pageLink;
        if (&r == &kGridRow)
            o.check = true, o.checked = g_pageGrid.load();
        if (&r == &kLayoutRow)
        {
            o.choices = 2, o.choice = t.physical ? 1 : 0;
            strncpy_s(o.names[0], "Simple", _TRUNCATE);
            strncpy_s(o.names[1], "Screens", _TRUNCATE);
        }
        if (!r.field)
            continue;
        const float v = t.*r.field;
        if (r.zero && v <= 0.0f)
        {
            const bool angle = r.field == &TripleSettings::angleLeft || r.field == &TripleSettings::angleRight;
            if (angle)
                snprintf(o.value, sizeof o.value, "Facing (%.1f)", FacingAngle());
            else
                strncpy_s(o.value, r.zero, _TRUNCATE);
        }
        else
            snprintf(o.value, sizeof o.value, "%.*f%s", r.decimals, double(v), r.unit);
        o.fill = (v - r.lo) / (r.hi - r.lo);
    }
    return n;
}
