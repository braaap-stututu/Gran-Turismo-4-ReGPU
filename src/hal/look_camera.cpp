// The race camera's look (as GT3 Revisited and Forza have it): the right stick's direction is where
// the view turns (right: 90 degrees right, pulled back: behind, pushed up: ahead), eased there and
// back to the front when let go. The in-car views (bumper, hood) turn about the camera's own up axis
// with the eye in place; the chase views go round the car, about the world's up axis through it.
// The race draw (src/game/override/race/RaceBGMPS2_RacePS2Base/func_0033EAB8.cpp) hands every
// picture's view matrix here once the camera has set it; look_camera = false in gt4.ini turns it off
// (and gives the right stick back to the game while driving: iop_pad.cpp). GT4_LOOKLOG=1 traces it.
#include "hal/game_abi.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>

#include "hal/kernel.h"
#include "host/automation.h"
#include "host/log.h"
#include "host/settings.h"

extern "C" void gt4_pad_look(float* x, float* y); // iop_pad.cpp
extern "C" unsigned gt4_pad_look_clicks(void);    // iop_pad.cpp
extern "C" int gt4_look_camera(void);             // host/settings.cpp

namespace
{
constexpr double kPi = 3.14159265358979323846;
constexpr double kLookStart = 0.2, kLookFull = 0.5; // the stick's reach: turn from, full turn at
constexpr double kLookRate = 14.0;                  // the ease (1/s; 95 % in about 0.2 s)
constexpr double kChaseFrom = 3.5; // metres from the car: a chase view beyond (Ford Ka: bumper 0.89, hood 1.32, chase 6.08)
constexpr double kLookSign = -1.0;                  // GT4's camera space (forward -z): a turn about +y by + goes left
constexpr double kLookMirror = 0.35;                // turned past this (radians): no rear-view mirror

double Wrap(double a) // to (-pi, pi]
{
    a = std::fmod(a + kPi, 2 * kPi);
    if (a < 0)
        a += 2 * kPi;
    return a - kPi;
}

struct Look
{
    double turn = 0;     // the eased turn (radians, + right)
    double last = -1;    // the picture time it was eased to (steps of 1/60 s)
    unsigned serial = 0; // its step
};
Look g_look;

// The turn for a picture `t` steps before step `serial`, eased from the last picture's
double Ease(int kind, unsigned serial, float t)
{
    Look& l = g_look;
    float x = 0, y = 0;
    gt4_pad_look(&x, &y);
    double aim = 0;
    const double m = std::min(std::hypot(double(x), double(y)), 1.0);
    if (m > kLookStart)
    {
        const double s = std::clamp((m - kLookStart) / (kLookFull - kLookStart), 0.0, 1.0);
        aim = std::atan2(double(x), -double(y)) * s * s * (3 - 2 * s);
    }
    // pictures come in time order within a step and step to step (a new race or a replay's jump
    // starts afresh: no ease across it)
    const double now = double(serial) - double(t);
    double dt = 0;
    if (l.last >= 0 && serial - l.serial < 8u && now > l.last)
        dt = std::min((now - l.last) / 60.0, 0.1);
    else if (serial - l.serial >= 8u)
        l.turn = 0; // a new race, a restart or a replay's jump: from the front
    if (now > l.last || serial != l.serial)
        l.last = now, l.serial = serial;
    if (kind == 0)
        return l.turn = 0; // a camera of the game's own (replay, intro): as it is
    // the shorter way round, except straight behind: kept on the side it turned from
    const double target = l.turn + Wrap(aim - l.turn);
    l.turn = Wrap(l.turn + (target - l.turn) * (1 - std::exp(-kLookRate * dt)));
    static const bool trace = std::getenv("GT4_LOOKLOG") != nullptr;
    if (trace && t == 0 && serial % 30 == 0)
        Log("look: step %u stick %.2f %.2f aim %.3f turn %.3f dt %.4f kind %d", serial, x, y, aim, l.turn, dt, kind);
    if (aim == 0 && std::fabs(l.turn) < 1e-4)
        l.turn = 0; // back in front: the view exactly as without
    return l.turn;
}
}

// m: the view (world to camera, row vectors: p.x r0 + p.y r1 + p.z r2 + r3), changed in place.
// kind 0: none (the game's camera untouched); 1: the player's camera, riding the car at `pivot` (its
// position in the world). An eye over kChaseFrom from the car is a chase view, which goes round the
// car; nearer (bumper, hood) the view turns about the eye. t: the picture's time before step
// `serial` (0..1).
extern "C" void GT4_GAME_ABI gt4_look_view(float* m, int kind, const float* pivot, unsigned serial, float t)
{
    struct NoteOnExit
    {
        const float* m;
        int kind;
        ~NoteOnExit() { host::AutomationNoteCameraView(m, kind); }
    } note{ m, kind };
    if (host::AutomationCameraView(m))
        return;
    if (!gt4_look_camera())
        return;
    if (kind && pivot)
    {
        // the eye: p.x r0 + p.y r1 + p.z r2 + r3 = 0, the rows orthogonal
        double d2 = 0;
        for (int r = 0; r < 3; r++)
        {
            double pr = 0, len = 0;
            for (int k = 0; k < 3; k++)
                pr -= double(m[12 + k]) * m[r * 4 + k], len += double(m[r * 4 + k]) * m[r * 4 + k];
            if (len <= 0)
                return;
            d2 += (pr / len - pivot[r]) * (pr / len - pivot[r]);
        }
        kind = d2 > kChaseFrom * kChaseFrom ? 2 : 1;
        static int lastLogged = -1;
        if (kind != lastLogged)
            Log("look: eye %.2f m from the car", std::sqrt(d2)), lastLogged = kind;
    }
    else if (kind)
        kind = 1;
    static int lastKind = -1;
    if (kind != lastKind)
        Log("look: camera kind %d (0 the game's, 1 in-car, 2 chase) at step %u", kind, serial), lastKind = kind;
    const double a = Ease(kind, serial, t);
    if (a == 0)
        return;
    double v[16];
    for (int i = 0; i < 16; i++)
        v[i] = m[i];
    // the axis and the pivot in camera space
    double u[3] = { 0, 1, 0 }, c[3] = { 0, 0, 0 };
    if (kind == 2 && pivot)
    {
        // the world's up (its y; the sign as the camera's own up has it) and the car's position
        u[0] = v[4], u[1] = v[5], u[2] = v[6];
        const double n = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
        if (n <= 0)
            return;
        const double s = (u[1] < 0 ? -1 : 1) / n;
        for (double& e : u)
            e *= s;
        for (int k = 0; k < 3; k++)
            c[k] = pivot[0] * v[k] + pivot[1] * v[4 + k] + pivot[2] * v[8 + k] + v[12 + k];
    }
    // the world turns the other way round the view: p' = (p - c) R + c in camera space, R the
    // row-vector form of a turn by -a about u (Rodrigues' formula, transposed)
    const double th = -a * kLookSign, cs = std::cos(th), sn = std::sin(th), ic = 1 - cs;
    double r[3][3]; // r[i][j]: column-vector rotation R(i, j)
    r[0][0] = cs + u[0] * u[0] * ic, r[0][1] = u[0] * u[1] * ic - u[2] * sn, r[0][2] = u[0] * u[2] * ic + u[1] * sn;
    r[1][0] = u[1] * u[0] * ic + u[2] * sn, r[1][1] = cs + u[1] * u[1] * ic, r[1][2] = u[1] * u[2] * ic - u[0] * sn;
    r[2][0] = u[2] * u[0] * ic - u[1] * sn, r[2][1] = u[2] * u[1] * ic + u[0] * sn, r[2][2] = cs + u[2] * u[2] * ic;
    double A[4][4] = {}; // row vectors: p' = p A, A's 3x3 = R transposed, its last row c - c R^T
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            A[i][j] = r[j][i];
    for (int j = 0; j < 3; j++)
    {
        double cr = 0;
        for (int i = 0; i < 3; i++)
            cr += c[i] * A[i][j];
        A[3][j] = c[j] - cr;
    }
    A[3][3] = 1;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
        {
            double s = 0;
            for (int k = 0; k < 4; k++)
                s += v[i * 4 + k] * A[k][j];
            m[i * 4 + j] = float(s);
        }
}

// Whether the rear-view mirror should go (looking aside or back: it would still show straight back)
extern "C" int GT4_GAME_ABI gt4_look_hides_mirror(void)
{
    return gt4_look_camera() && std::fabs(g_look.turn) > kLookMirror;
}

// The showroom turntable (func_00153BB8 asks each frame a car turns on it): whether the right stick has it,
// with the stick's push left (-1) to right (1) in *x. It keeps the car for a few seconds after it is let go,
// with a push of 0, and then GT4's own turning takes over again.
extern "C" int GT4_GAME_ABI gt4_showroom_stick(float* x)
{
    constexpr double kFrom = 0.1;  // the stick's reach: below this it is at rest (a worn stick, no deadzone set)
    constexpr double kWait = 2.0;  // seconds from letting go to turning by itself
    static double until = -1;
    *x = 0;
    if (!GetSettings().showroomRotate)
        return 0;
    float sx = 0, sy = 0;
    gt4_pad_look(&sx, &sy);
    const double now = hal::GameSeconds(), m = std::fabs(double(sx));
    if (m > kFrom)
    {
        const double push = std::min((m - kFrom) / (1 - kFrom), 1.0);
        *x = float(std::copysign(push, double(sx)));
        until = now + kWait;
    }
    return now < until;
}

// The showroom camera's zoom, as a car on the turntable is drawn (mCarModelPS2__virtual_57, or func_001D5C00 in
// Arcade's car selection): how much larger the car is than the game has it. A click of the right stick (R3) zooms in on the car, another back out, each eased over
// kTime. Another car keeps the zoom; leaving the turntable for a moment puts it back.
extern "C" float GT4_GAME_ABI gt4_showroom_zoom(void)
{
    constexpr double kZoom = 1.6;  // how much larger the car is, zoomed in
    constexpr double kTime = 0.6;  // seconds from one to the other
    constexpr double kGone = 0.75; // seconds without a turntable: the next one starts zoomed out
    static double last = -10, at = 0;
    static unsigned clicks = 0;
    static bool in = false;
    const double now = hal::GameSeconds();
    const unsigned n = gt4_pad_look_clicks();
    if (!GetSettings().showroomRotate || now - last > kGone || now < last)
        in = false, at = 0, clicks = n;
    if ((n - clicks) & 1)
        in = !in;
    clicks = n;
    const double step = std::clamp(now - last, 0.0, 0.1) / kTime;
    last = now;
    at = std::clamp(at + (in ? step : -step), 0.0, 1.0);
    if (at == 0)
        return 1;
    const double s = at * at * at * (at * (at * 6 - 15) + 10); // (still at both ends)
    return float(std::pow(kZoom, s));
}

// The same as a field of view, from the game's own (degrees)
extern "C" float GT4_GAME_ABI gt4_showroom_fov(float fov)
{
    const double zoom = gt4_showroom_zoom();
    return zoom == 1 ? fov : float(std::atan(std::tan(fov * kPi / 360) / zoom) * 360 / kPi);
}
