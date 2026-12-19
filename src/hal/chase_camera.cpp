// The chase camera: a third-person race view in the manner of Forza Motorsport's, added after GT4's
// own chase view in the change-view cycle. Compared with GT4's chase views it sits further back and
// higher, looks down more steeply, and swings out as the car turns, its heading lagging the car's.
//
// The feel follows Forza Motorsport 2's follow camera, whose tuning ships with that game
// (Media/Camera/CameraSettings.ini, FollowHighCam): the heading is a damped spring after the car's
// (m_YRotSpringK 4.5, m_YRotSpringD 4.4: just over critical damping) and the field of view widens
// with speed (53 degrees standing, 64 at speed). FM2's camera height is a spring in world height; here the
// camera rides the car's own frame instead (back along its heading and slope, up off it, from its base,
// the slope eased a little), so crests and dips at speed never leave it at road level.
//
// How it is drawn: GT4's own chase view stays the game's camera underneath (its culling, level of
// detail and car drawing are a chase view's), and the race draw
// (src/game/override/race/RaceBGMPS2_RacePS2Base/func_0033EAB8.cpp) hands each picture's view and
// projection here; with the chase camera on they are replaced: the eye behind and above the car, at
// the lagging heading, looking at a point just ahead of it. The look (look_camera.cpp: the right
// stick) then turns that view as it does GT4's chase view. Steps are 1/60 s and the high frame rate
// loop draws pictures between them (t back): the springs step once a step and pictures blend the
// last two steps' states, as the game's own getters blend the cars.
//
// gt4.ini chase_* (host/settings.h ChaseCamSettings), set live on the page; GT4_CHASELOG=1 traces it.
#include "hal/game_abi.h"
#include "chase_camera.h"
#include "cockpit_seat.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#include "host/automation.h"
#include "host/log.h"
#include "host/presenter.h"
#include "host/settings.h"
#include "triple.h"

namespace
{
constexpr double kPi = 3.14159265358979323846;
constexpr double kChaseFrom = 3.5;       // metres from the car: GT4's chase view beyond (look_camera.cpp's test)
constexpr double kTopSpeed = 250 / 3.6;  // the speed the speed settings are given for (m/s)
constexpr double kAimHeight = 0.6;       // the point looked at: this far over the orbit point (m)
constexpr double kAxle = 1.3;            // the orbit point's rear / front setting: this far behind / ahead of the car's middle (m)
constexpr double kMaxLag = 1.1;          // the heading never lags more than this (radians)
constexpr int kSubsteps = 4;             // spring substeps a 1/60 s step
constexpr double kPitchRate = 10.0;      // the slope's ease (1/s)

double Wrap(double a) // to (-pi, pi]
{
    a = std::fmod(a + kPi, 2 * kPi);
    if (a < 0)
        a += 2 * kPi;
    return a - kPi;
}

const bool g_trace = std::getenv("GT4_CHASELOG") != nullptr;

std::atomic<bool> g_active{ false };
std::atomic<int> g_class{ 0 };            // the player's camera last drawn: 0 the game's, 1 in-car, 2 chase
std::atomic<ULONGLONG> g_classAt{ 0 };

struct State
{
    bool have = false;
    unsigned serial = 0;
    double camYaw = 0, yawVel = 0;   // the heading's spring
    double pitch = 0;                // the car's pitch (its slope), smoothed: the camera rides the car's frame
    bool lookBack = false;           // GT4's look-back is on (its chase eye in front of the car)
    double speed = 0;                // m/s, smoothed
    double px = 0, py = 0, pz = 0;   // the car at the last step
    double lag[2] = {}, pitches[2] = {}, sp[2] = {}; // the last step's and this one's ([1])
    double upSign = 1;               // the world's up along y (+1 or -1), as GT4's chase eye shows it
    bool upKnown = false;
    // the projection: its focal lengths scaled by this the next picture (0: as the game has it)
    double fovScale = 0;
} g_s;

// The car's heading (radians) to a horizontal unit vector in GT4's world (x, z); yaw is the
// Automobile's body angle at +0x674 (the one func_00344040 keeps in (-2 pi, 2 pi)). Checked against
// the way the car moves: its direction of travel atan2(-dz, dx) is yaw + pi/2.
void Heading(double yaw, double& hx, double& hz)
{
    hx = -std::sin(yaw), hz = -std::cos(yaw);
}

double Noise(double t, double seed) // smooth, about -1..1
{
    return 0.55 * std::sin(t * 7.3 + seed) + 0.3 * std::sin(t * 13.9 + seed * 2.1) + 0.15 * std::sin(t * 23.7 + seed * 3.7);
}

// The springs, one step on (gap steps since the last), toward the car's state at the step
void Step(State& s, const float* pivot, double yaw, double pitch, unsigned gap)
{
    const ChaseCamSettings& c = GetSettings().chase;
    // smoothing 0..100 %: the heading spring's stiffness from 50 down to 0.5 (FM2's 4.5 at about 52 %),
    // damped a touch over critical as FM2's is (D / 2 sqrt K = 1.04)
    const double k = 0.5 * std::pow(100.0, 1.0 - std::clamp(double(c.smoothing), 0.0, 100.0) / 100.0);
    const double d = 2.07 * std::sqrt(k);
    const double h = 1.0 / (60.0 * kSubsteps);
    for (unsigned g = 0; g < gap * kSubsteps; g++)
    {
        const double e = Wrap(yaw - s.camYaw);
        s.yawVel += (k * e - d * s.yawVel) * h;
        s.camYaw = Wrap(s.camYaw + s.yawVel * h);
    }
    // never further behind than kMaxLag (a spin: the camera is dragged round)
    const double e = Wrap(yaw - s.camYaw);
    if (std::fabs(e) > kMaxLag)
        s.camYaw = Wrap(yaw - std::copysign(kMaxLag, e)), s.yawVel = 0;
    // the slope: eased over about a tenth of a second (kerbs and bumps don't shake the view; crests
    // and dips carry the camera round with the car, so it never sinks to the road behind it)
    s.pitch += (std::clamp(pitch, -0.6, 0.6) - s.pitch) * (1 - std::exp(-kPitchRate * gap / 60.0));
    const double dx = pivot[0] - s.px, dy = pivot[1] - s.py, dz = pivot[2] - s.pz;
    const double v = std::sqrt(dx * dx + dy * dy + dz * dz) * 60.0 / gap;
    s.speed += (std::min(v, 150.0) - s.speed) * (1 - std::exp(-4.0 * gap / 60.0));
    s.px = pivot[0], s.py = pivot[1], s.pz = pivot[2];
}

void Fresh(State& s, const float* pivot, double yaw, double pitch)
{
    s.camYaw = yaw, s.yawVel = 0;
    s.pitch = std::clamp(pitch, -0.6, 0.6);
    s.speed = 0;
    s.px = pivot[0], s.py = pivot[1], s.pz = pivot[2];
    s.have = true;
}

void Cross(const double a[3], const double b[3], double o[3])
{
    o[0] = a[1] * b[2] - a[2] * b[1], o[1] = a[2] * b[0] - a[0] * b[2], o[2] = a[0] * b[1] - a[1] * b[0];
}
double Dot(const double a[3], const double b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
bool Unit(double a[3])
{
    const double n = std::sqrt(Dot(a, a));
    if (n < 1e-9)
        return false;
    for (int k = 0; k < 3; k++)
        a[k] /= n;
    return true;
}

// m (GT4's view, eye at off from the car) rewritten: the eye at e looking along dir (a unit vector), its up
// toward upv. GT4's own matrix tells which way each of its axes runs and how long it is; those are kept.
bool PutView(float* m, const double e[3], const double dir[3], const double upv[3], const double off[3])
{
    double a[3][3], len[3]; // a[j]: camera axis j in the world (column j of the 3x3)
    for (int j = 0; j < 3; j++)
        for (int i = 0; i < 3; i++)
            a[j][i] = m[i * 4 + j];
    for (int j = 0; j < 3; j++)
        len[j] = std::sqrt(Dot(a[j], a[j]));
    if (len[0] <= 0 || len[1] <= 0 || len[2] <= 0)
        return false;
    double look[3] = { -off[0], -off[1], -off[2] }; // GT4's camera looks (roughly) at the car
    const double sF = Dot(a[2], look) > 0 ? 1 : -1;
    const double sU = Dot(a[1], upv) > 0 ? 1 : -1;
    double x0[3];
    Cross(a[1], a[2], x0);
    const double sX = Dot(a[0], x0) > 0 ? 1 : -1;
    double n2[3] = { sF * dir[0], sF * dir[1], sF * dir[2] };
    double u[3] = { upv[0] - Dot(upv, dir) * dir[0], upv[1] - Dot(upv, dir) * dir[1], upv[2] - Dot(upv, dir) * dir[2] };
    if (!Unit(u))
        return false;
    double n1[3] = { sU * u[0], sU * u[1], sU * u[2] }, n0[3];
    Cross(n1, n2, n0);
    for (double& v : n0)
        v *= sX;
    const double* n[3] = { n0, n1, n2 };
    for (int j = 0; j < 3; j++)
    {
        for (int i = 0; i < 3; i++)
            m[i * 4 + j] = float(n[j][i] * len[j]);
        m[12 + j] = float(-Dot(e, n[j]) * len[j]);
    }
    return true;
}
const double* worldUpOf(double up)
{
    static const double plus[3] = { 0, 1, 0 }, minus[3] = { 0, -1, 0 };
    return up > 0 ? plus : minus;
}

// ---- your own cameras (cameras.ini beside gt4pc.exe): views placed off the player's car, after the chase
// views in the change-view cycle. A [camera] section each, in cycle order:
//   name = Helicopter
//   mount = follow      ; follow: trails the car's heading, level; body: fixed to the car, pitching and rolling with it
//   x = 0  y = 8  z = 18 ; the eye from the car's middle, metres: right, up, back
//   yaw = 0  pitch = -18  roll = 0 ; degrees: the view turned right, up, tilted clockwise
//   fov = 50            ; vertical field of view, degrees (GT4's chase view: 48)
//   lag = 40            ; follow: 0 holds the car's heading, 100 trails it slowly
//   body_roll = 100     ; body: how much of the car's roll the view rolls with, 0 level
//   enabled = yes
// The file is read again when it changes, so a camera can be edited with the race running. In the manner of
// GT3 Revisited's own race cameras (github.com/matt-pulsipher/GT3-revisited, MIT, src/race/custom_cameras.h).
struct Cam
{
    std::string name;
    bool body = false;
    double x = 0, y = 2, z = 8, yaw = 0, pitch = -8, roll = 0, fov = 48, lag = 40, bodyRoll = 100;
};
std::mutex g_camLock; // the cameras and the file's state
std::vector<Cam> g_cams;
std::filesystem::path g_camFile;
uint64_t g_camStamp = ~0ull; // the file's last write time when read (0: there is none)
ULONGLONG g_camChecked = 0;
std::atomic<int> g_custom{ -1 }; // the camera on, or -1
std::atomic<int> g_camCount{ 0 };

struct CamState
{
    bool have = false;
    unsigned serial = 0;
    double yaw = 0;      // the follow mount's heading
    double yaws[2] = {}; // the last step's and this one's ([1])
    int cam = -1;
} g_cs;

std::string Trim(std::string s)
{
    const size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}
std::string Lower(std::string s)
{
    for (char& c : s)
        c = char(tolower((unsigned char)c));
    return s;
}

// Reads the file again when it has changed (once a second at most). Under g_camLock.
void CamsRefresh()
{
    const ULONGLONG now = GetTickCount64();
    if (g_camFile.empty() || (g_camStamp != ~0ull && now - g_camChecked < 1000))
        return;
    g_camChecked = now;
    WIN32_FILE_ATTRIBUTE_DATA info{};
    const uint64_t stamp = GetFileAttributesExW(g_camFile.c_str(), GetFileExInfoStandard, &info)
                               ? (uint64_t(info.ftLastWriteTime.dwHighDateTime) << 32 | info.ftLastWriteTime.dwLowDateTime) | 1
                               : 0;
    if (stamp == g_camStamp)
        return;
    g_camStamp = stamp;
    std::vector<Cam> cams;
    std::string text;
    if (stamp)
    {
        HANDLE h = CreateFileW(g_camFile.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE)
        {
            char buf[4096];
            DWORD got = 0;
            while (text.size() < (1u << 20) && ReadFile(h, buf, sizeof buf, &got, nullptr) && got)
                text.append(buf, got);
            CloseHandle(h);
        }
    }
    bool in = false, enabled = true;
    Cam cam;
    const auto finish = [&] {
        if (in && enabled && cams.size() < 32)
        {
            cam.fov = std::clamp(cam.fov, 10.0, 120.0), cam.lag = std::clamp(cam.lag, 0.0, 100.0), cam.bodyRoll = std::clamp(cam.bodyRoll, 0.0, 100.0);
            cam.pitch = std::clamp(cam.pitch, -89.0, 89.0);
            if (cam.name.empty())
                cam.name = "Camera " + std::to_string(cams.size() + 1);
            cams.push_back(cam);
        }
    };
    size_t at = 0;
    while (at <= text.size())
    {
        size_t end = text.find('\n', at);
        if (end == std::string::npos)
            end = text.size();
        std::string line = text.substr(at, end - at);
        at = end + 1;
        if (const size_t c = line.find_first_of(";#"); c != std::string::npos)
            line.resize(c);
        line = Trim(line);
        if (line.empty())
            continue;
        if (line.front() == '[')
        {
            finish();
            in = Lower(line).rfind("[camera", 0) == 0, enabled = true, cam = Cam{};
            continue;
        }
        const size_t eq = line.find('=');
        if (!in || eq == std::string::npos)
            continue;
        const std::string key = Lower(Trim(line.substr(0, eq))), value = Trim(line.substr(eq + 1));
        const double v = std::atof(value.c_str());
        if (key == "name")
            cam.name = value.substr(0, 40);
        else if (key == "mount")
            cam.body = Lower(value) == "body";
        else if (key == "enabled")
            enabled = !(Lower(value) == "no" || Lower(value) == "off" || value == "0" || Lower(value) == "false");
        else if (key == "x")
            cam.x = std::clamp(v, -60.0, 60.0);
        else if (key == "y")
            cam.y = std::clamp(v, -60.0, 60.0);
        else if (key == "z")
            cam.z = std::clamp(v, -60.0, 60.0);
        else if (key == "yaw")
            cam.yaw = v;
        else if (key == "pitch")
            cam.pitch = v;
        else if (key == "roll")
            cam.roll = v;
        else if (key == "fov")
            cam.fov = v;
        else if (key == "lag")
            cam.lag = v;
        else if (key == "body_roll")
            cam.bodyRoll = v;
    }
    finish();
    g_cams = std::move(cams);
    g_camCount = int(g_cams.size());
    if (g_custom.load() >= int(g_cams.size()))
        g_custom = -1;
    if (stamp || !g_cams.empty())
        Log("cameras: %zu of your own from %s", g_cams.size(), g_camFile.filename().string().c_str());
}

// v turned by angle (radians) about the unit axis k (right-handed)
void Turn(double v[3], const double k[3], double angle)
{
    const double c = std::cos(angle), s = std::sin(angle), d = Dot(k, v);
    double kv[3];
    Cross(k, v, kv);
    for (int i = 0; i < 3; i++)
        v[i] = v[i] * c + kv[i] * s + k[i] * d * (1 - c);
}

// The view of camera `index` (GT4's chase view underneath: off = its eye from the car). False: left as it is.
bool CustomView(float* m, int index, const double off[3], const float* pivot0, const float* pivotT, const float* ang0, const float* angT, unsigned serial, float hfrT, double up)
{
    Cam cam;
    {
        std::lock_guard guard(g_camLock);
        if (index < 0 || index >= int(g_cams.size()))
            return false;
        cam = g_cams[index];
    }
    CamState& s = g_cs;
    // the follow mount's heading: eased after the car's once a step, pictures between steps blended
    const double rate = cam.lag <= 0 ? 0 : 1.5 + 14.0 * (1 - cam.lag / 100.0) * (1 - cam.lag / 100.0); // 1/s
    if (!s.have || s.cam != index || serial - s.serial >= 8u)
        s.have = true, s.cam = index, s.serial = serial, s.yaw = ang0[2], s.yaws[0] = s.yaws[1] = 0;
    else if (serial != s.serial)
    {
        const unsigned gap = serial - s.serial;
        const double k = rate <= 0 ? 1 : 1 - std::exp(-rate * gap / 60.0);
        s.yaw += Wrap(ang0[2] - s.yaw) * k;
        s.serial = serial;
        s.yaws[0] = s.yaws[1], s.yaws[1] = Wrap(ang0[2] - s.yaw);
    }
    const double w = std::clamp(double(hfrT), 0.0, 1.0);
    const double heading = cam.body ? angT[2] : angT[2] - (s.yaws[1] * (1 - w) + s.yaws[0] * w);
    // the body's angles: +0x66C the pitch (nose up +), +0x670 the roll (right side down -: it goes negative in a
    // left turn, as the yaw climbs)
    const double carPitch = cam.body ? angT[0] : 0, carRoll = cam.body ? -angT[1] * cam.bodyRoll / 100.0 : 0;

    // the car's frame: ahead, its up, its right
    double hx, hz;
    Heading(heading, hx, hz);
    double ahead[3] = { hx, 0, hz }, lift[3] = { 0, up, 0 }, right[3];
    Cross(ahead, lift, right);
    Unit(right);
    Turn(ahead, right, carPitch), Turn(lift, right, carPitch);
    Turn(lift, ahead, carRoll), Turn(right, ahead, carRoll);
    // GT4's look-back (L1: its chase eye in front of the car): the camera turned about the car
    const bool back = off[0] * hx + off[2] * hz > 0.5;
    const double f = back ? -1 : 1;
    double e[3], dir[3], top[3];
    for (int k = 0; k < 3; k++)
    {
        e[k] = pivotT[k] + f * right[k] * cam.x + lift[k] * cam.y - f * ahead[k] * cam.z;
        dir[k] = f * ahead[k], top[k] = lift[k];
    }
    double side[3] = { f * right[0], f * right[1], f * right[2] };
    Turn(dir, lift, -cam.yaw * kPi / 180), Turn(side, lift, -cam.yaw * kPi / 180);
    Turn(dir, side, cam.pitch * kPi / 180), Turn(top, side, cam.pitch * kPi / 180);
    Turn(top, dir, cam.roll * kPi / 180);
    if (!PutView(m, e, dir, top, off))
        return false;
    g_s.fovScale = cam.fov;
    static unsigned traced = 0;
    if (g_trace && serial % 60 == 0 && serial != traced && (traced = serial, true))
        Log("cameras: %s on, eye %.2f %.2f %.2f dir %.3f %.3f %.3f fov %.0f", cam.name.c_str(), e[0], e[1], e[2], dir[0], dir[1], dir[2], cam.fov);
    return true;
}
}

bool ChaseActive() { return g_active.load(std::memory_order_relaxed); }

void ChaseCamerasFile(const std::filesystem::path& file)
{
    std::lock_guard guard(g_camLock);
    g_camFile = file;
    g_camStamp = ~0ull;
    CamsRefresh();
}

// The cycle after GT4's chase view: the chase camera (when it is in the cycle), then your own cameras in the
// file's order, then on to GT4's next view.
bool ChaseSelectPressed()
{
    {
        std::lock_guard guard(g_camLock);
        CamsRefresh();
    }
    const int count = g_camCount.load();
    const auto custom = [&](int index) {
        if (index >= count)
            return false;
        g_custom = index, g_cs.have = false;
        std::lock_guard guard(g_camLock);
        if (index < int(g_cams.size()))
            Log("cameras: %s (your camera %d of %d)", g_cams[index].name.c_str(), index + 1, count);
        return true;
    };
    if (const int on = g_custom.load(); on >= 0)
    {
        g_custom = -1;
        if (custom(on + 1))
            return true;
        Log("cameras: off (change view: on to GT4's next view)");
        return false;
    }
    if (g_active.load())
    {
        g_active = false;
        if (custom(0))
            return true;
        Log("chase camera: off (change view: on to GT4's next view)");
        return false;
    }
    const bool chaseShown = g_class.load() == 2 && GetTickCount64() - g_classAt.load() < 1000;
    if (!chaseShown)
        return false;
    if (!GetSettings().chase.inCycle)
        return custom(0);
    g_active = true;
    g_s.have = false;
    Log("chase camera: on (after GT4's chase view)");
    return true;
}

// m: the picture's view (world to camera, row vectors: p.x r0 + p.y r1 + p.z r2 + r3), changed in place.
// kind 0: not the player's camera (left alone); 1: the player's, riding the car at pivotT (this
// picture's time) / pivot0 (the step's), the car's body angles ang0/angT (pitch?, ?, heading).
// serial: the step; hfrT: the picture's time before it (0..1).
extern "C" void GT4_GAME_ABI gt4_chase_view(float* m, int kind, const float* pivot0, const float* pivotT, const float* ang0, const float* angT, unsigned serial, float hfrT)
{
    State& s = g_s;
    if (!kind || !pivot0 || !pivotT)
    {
        g_class = 0, g_classAt = GetTickCount64();
        s.fovScale = 0;
        return;
    }
    // GT4's eye: p.x r0 + p.y r1 + p.z r2 + r3 = 0, the rows orthogonal
    double eye[3], len[3];
    for (int r = 0; r < 3; r++)
    {
        double pr = 0, l = 0;
        for (int k = 0; k < 3; k++)
            pr -= double(m[12 + k]) * m[r * 4 + k], l += double(m[r * 4 + k]) * m[r * 4 + k];
        if (l <= 0)
            return;
        eye[r] = pr / l;
    }
    double off[3] = { eye[0] - pivotT[0], eye[1] - pivotT[1], eye[2] - pivotT[2] };
    const int cls = Dot(off, off) > kChaseFrom * kChaseFrom ? 2 : 1;
    g_class = cls, g_classAt = GetTickCount64();
    if (cls == 2 && !s.upKnown && std::fabs(off[1]) > 0.5)
        s.upSign = off[1] > 0 ? 1 : -1, s.upKnown = true, Log("chase camera: the world's up is %+g y (GT4's chase eye %.2f m over the car)", s.upSign, std::fabs(off[1]));
    if (cls == 1 && g_active.load())
        g_active = false, Log("chase camera: off (an in-car view came up)");
    if (cls == 1 && g_custom.load() >= 0)
        g_custom = -1, Log("cameras: off (an in-car view came up)");
    if (const int on = g_custom.load(); on >= 0 && cls == 2)
    {
        {
            std::lock_guard guard(g_camLock);
            CamsRefresh();
        }
        if (!CustomView(m, g_custom.load(), off, pivot0, pivotT, ang0, angT, serial, hfrT, s.upSign))
            s.fovScale = 0;
        s.have = false;
        return;
    }
    static unsigned traced = 0;
    if (g_trace && serial % 60 == 0 && serial != traced && (traced = serial, true))
    {
        const double dx = pivot0[0] - s.px, dz = pivot0[2] - s.pz;
        Log("chase: step %u class %d pivot %.2f %.2f %.2f ang %.3f %.3f %.3f move-dir %.3f eye-off %.2f %.2f %.2f view %.3f %.3f %.3f / %.3f %.3f %.3f / %.3f %.3f %.3f",
            serial, cls, pivot0[0], pivot0[1], pivot0[2], ang0[0], ang0[1], ang0[2], std::atan2(-dz, dx), off[0], off[1], off[2], m[0], m[1], m[2], m[4], m[5],
            m[6], m[8], m[9], m[10]);
    }
    if (!g_active.load() || cls != 2 || !GetSettings().chase.inCycle)
    {
        s.have = false;
        s.fovScale = 0;
        if (g_trace && hfrT == 0)
            s.px = pivot0[0], s.py = pivot0[1], s.pz = pivot0[2];
        return;
    }
    const ChaseCamSettings& c = GetSettings().chase;
    const double yaw0 = ang0[2], yawT = angT[2], pitch0 = ang0[0]; // (+0x66C: the pitch, nose up +)
    // the springs: once a step (pictures come in time order; a new race or a replay's jump starts afresh)
    if (!s.have || serial - s.serial >= 8u)
    {
        Fresh(s, pivot0, yaw0, pitch0);
        s.serial = serial;
        s.lag[0] = s.lag[1] = 0, s.pitches[0] = s.pitches[1] = s.pitch, s.sp[0] = s.sp[1] = 0;
    }
    else if (serial != s.serial)
    {
        const unsigned gap = serial - s.serial;
        Step(s, pivot0, yaw0, pitch0, gap);
        s.serial = serial;
        s.lag[0] = s.lag[1], s.pitches[0] = s.pitches[1], s.sp[0] = s.sp[1];
        s.lag[1] = Wrap(yaw0 - s.camYaw), s.pitches[1] = s.pitch, s.sp[1] = s.speed;
    }
    const double w = std::clamp(double(hfrT), 0.0, 1.0);
    const double lag = s.lag[1] * (1 - w) + s.lag[0] * w;
    const double slope = s.pitches[1] * (1 - w) + s.pitches[0] * w;
    const double speed = s.sp[1] * (1 - w) + s.sp[0] * w;
    const double sp = std::clamp(speed / kTopSpeed, 0.0, 1.0);

    // the heading shown: the car's, less the swing's share of the lag
    const double yaw = yawT - std::clamp(double(c.swing), 0.0, 100.0) / 100.0 * lag;
    double hx, hz, cx, cz;
    Heading(yaw, hx, hz);
    Heading(yawT, cx, cz);
    const double up = s.upSign;
    const double dist = std::max(1.0, double(c.distance) + double(c.speedDistance) * sp);
    // in the car's own frame, from its base: back along its heading and slope, up off its roof line (so
    // a crest or a dip carries the camera with the car instead of leaving it high or at road level)
    const double cp = std::cos(slope), spch = std::sin(slope);
    const double back[3] = { hx * cp, up * spch, hz * cp };       // the camera's heading, on the slope
    const double lift[3] = { -hx * spch, up * cp, -hz * spch };   // the car's up, tipped with the slope
    const double ahead[3] = { cx * cp, up * spch, cz * cp };      // the car's heading, on the slope
    const double liftC[3] = { -cx * spch, up * cp, -cz * spch };
    // looking back (L1 / LB: GT4's own look-back moves its chase eye in front of the car): the same
    // camera mirrored, in front of the car and looking behind it
    const double hdx = off[0], hdz = off[2];
    const bool lookBack = hdx * cx + hdz * cz > 0.5;
    if (lookBack != s.lookBack)
        s.lookBack = lookBack, Log("chase camera: %s", lookBack ? "looking back (GT4's look-back)" : "looking ahead again");
    const double f = lookBack ? -1 : 1;
    double e[3], aim[3];
    for (int k = 0; k < 3; k++)
    {
        // the orbit point: the car's middle (its position), or about its rear or front axle
        const double base = pivotT[k] + ahead[k] * kAxle * (std::clamp(c.orbit, 0, 2) - 1);
        e[k] = base - f * back[k] * dist + lift[k] * c.height;
        aim[k] = base + f * ahead[k] * c.lookAhead + liftC[k] * kAimHeight;
    }
    // the shake: a little pitch and heading jitter and a bob, growing with the square of the speed
    const double amp = std::clamp(double(c.shake), 0.0, 100.0) / 100.0 * sp * sp;
    const double time = (double(serial) - w) / 60.0;
    e[1] += up * amp * 0.05 * Noise(time, 0.7);
    double dir[3] = { aim[0] - e[0], aim[1] - e[1], aim[2] - e[2] };
    if (!Unit(dir))
        return;
    // the tilt: further down by c.tilt (and the shake's pitch), the heading kept
    double pitch = std::asin(std::clamp(dir[1] * up, -1.0, 1.0)) - double(c.tilt) * kPi / 180.0 + amp * 0.006 * Noise(time, 2.3);
    pitch = std::clamp(pitch, -1.45, 1.45);
    double flat = std::atan2(dir[2], dir[0]) + amp * 0.004 * Noise(time, 5.1);
    dir[0] = std::cos(pitch) * std::cos(flat), dir[2] = std::cos(pitch) * std::sin(flat), dir[1] = up * std::sin(pitch);

    if (!PutView(m, e, dir, worldUpOf(up), off))
        return;
    // the field of view: the projection's focal lengths scaled (gt4_chase_projection, the next picture)
    const double fov = std::clamp(double(c.fov) + double(c.speedFov) * sp, 20.0, 120.0);
    s.fovScale = fov;
    if (g_trace && w == 0 && serial % 60 == 0)
        Log("chase: on, yaw %.3f lag %.3f speed %.1f m/s eye %.2f %.2f %.2f fov %.1f", yaw, lag, speed, e[0], e[1], e[2], fov);
}

// A chase view moved along its own line of sight to make up for the field of view (the race draw, after the
// look): a narrower picture than the camera was made for draws the car larger, a wider one smaller. Moved to
// k times the car's distance, k how much larger things are drawn, the car is again as large as it was and at the
// same place in the picture (a dolly zoom: the road and the scenery show the new field of view).
//  - triple screen: the screens' field of view against the camera's (triple_car_size)
//  - this camera's own setting against the standard 54 degrees (chase_fov_distance); not its widening with
//    speed, which is there to be seen
// The in-car views stay where they are: the eye has a place there.
extern "C" void GT4_GAME_ABI gt4_fov_distance(float* m, int kind, const float* pivot)
{
    if (!kind || !pivot || g_class.load() != 2)
        return;
    const auto share = [](double k, float percent) { return 1 + (k - 1) * std::clamp(double(percent), 0.0, 100.0) / 100.0; };
    double k = 1;
    if (TripleOn())
        k *= share(TripleFovRatio(), GetSettings().triple.carSize);
    if (g_active.load() && g_s.fovScale > 0)
    {
        const ChaseCamSettings& c = GetSettings().chase;
        k *= share(std::tan(ChaseCamSettings{}.fov * kPi / 360.0) / std::tan(std::clamp(double(c.fov), 20.0, 120.0) * kPi / 360.0), c.fovDistance);
    }
    if (std::fabs(k - 1) < 1e-3)
        return;
    // the car's place in the camera's space: the view's third axis is the line of sight (either way round)
    const double z = double(pivot[0]) * m[2] + double(pivot[1]) * m[6] + double(pivot[2]) * m[10] + m[14];
    const double unit = std::sqrt(double(m[2]) * m[2] + double(m[6]) * m[6] + double(m[10]) * m[10]);
    if (unit <= 0 || std::fabs(z) / unit < 1.0)
        return;
    // what is seen of the car is its near end, about 2 m this side of its middle: that end keeps its size (the
    // middle kept, the end came out smaller). Never nearer than 1 m to it or further than 30.
    const double far0 = std::fabs(z) / unit, end = std::max(far0 - 2.0, 1.0), far1 = far0 - end + std::clamp(end * k, std::min(end, 1.0), std::max(end, 30.0));
    m[14] = float(m[14] + z * (far1 / far0 - 1));
    static double told = 0;
    if (std::fabs(k - told) > 0.05)
        told = k, Log("chase camera: the field of view draws the car %.2f times its size: the camera %.1f m from it instead of %.1f", k, far1, far0);
}

// The projection (as the camera set it, on the matrix stack's top: p's rows 0 and 1 carry the focal
// lengths), its field of view changed to the chase camera's. GT4's chase view's own vertical field of
// view is worked out from the projection itself (its height over its width is the screen's).
extern "C" void GT4_GAME_ABI gt4_chase_projection(float* p)
{
    struct NoteOnExit
    {
        const float* p;
        ~NoteOnExit() { host::AutomationNoteCameraProj(p); }
    } note{ p };
    if (host::AutomationCameraProj(p))
        return;
    const double fov = g_s.fovScale;
    if (fov <= 0 || (!g_active.load() && g_custom.load() < 0))
        return;
    // GL-style: p[5] = 1 / tan(vertical fov / 2), p[0] that over the aspect (GT4's chase view: 2.254,
    // a 47.8 degree vertical field of view)
    const double fy = std::fabs(double(p[5]));
    if (fy <= 0)
        return;
    static bool told = false;
    if (!told)
        told = true, Log("chase camera: GT4's chase view's vertical field of view %.1f degrees (projection %.3f %.3f)", 2 * std::atan(1.0 / fy) * 180 / kPi, p[0], p[5]);
    const double k = 1.0 / (fy * std::tan(fov * kPi / 360.0));
    p[0] = float(p[0] * k), p[1] = float(p[1] * k);
    p[4] = float(p[4] * k), p[5] = float(p[5] * k);
}

// ---- the settings page

namespace
{
struct Row
{
    const char* label;
    float ChaseCamSettings::*field; // null: the tick box (inCycle), the orbit point's choice or the button
    float lo, hi, step;
    const char* unit;
    int decimals;
};
const Row kRows[] = {
    { "Chase camera in view cycle", nullptr, 0, 0, 0, "", 0 },
    { "Orbit point", nullptr, 0, 0, 0, "", 0 },
    { "Field of view", &ChaseCamSettings::fov, 35, 95, 1, " deg", 0 },
    { "Keep the car's size", &ChaseCamSettings::fovDistance, 0, 100, 5, " %", 0 },
    { "Distance", &ChaseCamSettings::distance, 3, 14, 0.1f, " m", 1 },
    { "Height", &ChaseCamSettings::height, 0.5f, 6, 0.1f, " m", 1 },
    { "Tilt", &ChaseCamSettings::tilt, -10, 25, 0.5f, " deg", 1 },
    { "Turn rotation", &ChaseCamSettings::swing, 0, 100, 5, " %", 0 },
    { "Rotation smoothing", &ChaseCamSettings::smoothing, 0, 100, 5, " %", 0 },
    { "Look ahead", &ChaseCamSettings::lookAhead, 0, 10, 0.25f, " m", 2 },
    { "Speed field of view", &ChaseCamSettings::speedFov, 0, 25, 1, " deg", 0 },
    { "Speed pull-back", &ChaseCamSettings::speedDistance, -2, 4, 0.1f, " m", 1 },
    { "Camera shake", &ChaseCamSettings::shake, 0, 100, 5, " %", 0 },
    { "Reset to defaults", nullptr, 0, 0, 0, "", 0 },
};
constexpr int kRowCount = int(sizeof kRows / sizeof kRows[0]);
constexpr int kOrbitRow = 1;
const char* const kOrbitNames[3] = { "Rear", "Middle", "Front" };

std::atomic<bool> g_open{ false };
std::atomic<int> g_row{ 2 };
std::atomic<uint32_t> g_version{ 1 };
bool g_changed = false;
uint16_t g_lastHeld = 0xFFFF; // (the press that opened the page counts as held)
int g_repeatDir = 0;
ULONGLONG g_repeatAt = 0;

void Adjust(int row, int dir)
{
    ChaseCamSettings& c = GetSettings().chase;
    const Row& r = kRows[row];
    if (row == 0)
        c.inCycle = !c.inCycle;
    else if (row == kOrbitRow)
    {
        const int n = std::clamp(c.orbit + dir, 0, 2);
        if (n == c.orbit)
            return;
        c.orbit = n;
    }
    else if (r.field)
    {
        float& v = c.*r.field;
        const float n = std::round((v + dir * r.step) / r.step) * r.step;
        v = std::clamp(n, r.lo, r.hi);
    }
    else
        return;
    g_changed = true;
    g_version++;
}

void Close()
{
    g_open = false;
    g_version++;
    if (g_changed)
        SaveChaseSettings();
    g_changed = false;
    Log("chase camera: page closed");
}
}

bool ChasePageOpen() { return g_open.load(std::memory_order_relaxed); }

void ChasePageShow()
{
    if (g_open.exchange(true))
        return;
    g_lastHeld = 0xFFFF;
    g_repeatDir = 0;
    g_version++;
    Log("chase camera: page opened");
}

void ChasePageInput(uint16_t held, uint8_t lx, uint8_t ly)
{
    // the left stick as the d-pad
    if (ly < 0x30)
        held |= 1u << 4;
    if (ly > 0xD0)
        held |= 1u << 6;
    if (lx < 0x30)
        held |= 1u << 7;
    if (lx > 0xD0)
        held |= 1u << 5;
    const uint16_t pressed = uint16_t(held & ~g_lastHeld);
    g_lastHeld = held;
    const auto down = [&](int bit) { return (pressed >> bit) & 1; };
    int row = g_row.load();
    if (down(4))
        row = (row + kRowCount - 1) % kRowCount, g_version++;
    if (down(6))
        row = (row + 1) % kRowCount, g_version++;
    g_row = row;
    // left / right: a step, then repeats while held
    const int dir = ((held >> 5) & 1) - ((held >> 7) & 1);
    const ULONGLONG now = GetTickCount64();
    if (dir == 0)
        g_repeatDir = 0;
    else if (dir != g_repeatDir)
        g_repeatDir = dir, g_repeatAt = now + 350, Adjust(row, dir);
    else if (now >= g_repeatAt && row != 0 && row != kOrbitRow)
        g_repeatAt = now + 60, Adjust(row, dir);
    // Cross: the switch or the reset; Square: this row back to its default
    if (down(14))
    {
        if (row == 0)
            Adjust(0, 1);
        else if (row == kOrbitRow)
            Adjust(row, GetSettings().chase.orbit == 2 ? -2 : 1);
        else if (row == kRowCount - 1)
        {
            GetSettings().chase = ChaseCamSettings{};
            g_changed = true, g_version++;
            Log("chase camera: settings reset to defaults");
        }
    }
    if (down(15) && kRows[row].field)
    {
        GetSettings().chase.*kRows[row].field = ChaseCamSettings{}.*kRows[row].field;
        g_changed = true, g_version++;
    }
    if (down(15) && row == kOrbitRow)
        GetSettings().chase.orbit = ChaseCamSettings{}.orbit, g_changed = true, g_version++;
    // Triangle, Circle, Select or Start: back to the pause menu
    if (down(12) || down(13) || down(0) || down(3))
        Close();
}

int ChasePageRows(ChasePageRow* rows, int max, int& selected, uint32_t& version)
{
    const ChaseCamSettings& c = GetSettings().chase;
    selected = g_row.load();
    version = g_version.load();
    const int n = std::min(max, kRowCount);
    for (int i = 0; i < n; i++)
    {
        const Row& r = kRows[i];
        ChasePageRow& o = rows[i];
        strncpy_s(o.label, r.label, _TRUNCATE);
        o.value[0] = 0;
        o.fill = -1;
        o.button = i == kRowCount - 1;
        o.check = i == 0, o.checked = c.inCycle;
        o.choices = 0, o.choice = 0;
        if (i == kOrbitRow)
        {
            o.choices = 3, o.choice = std::clamp(c.orbit, 0, 2);
            for (int k = 0; k < 3; k++)
                strncpy_s(o.names[k], kOrbitNames[k], _TRUNCATE);
        }
        if (i == 0)
            strncpy_s(o.value, c.inCycle ? "On" : "Off", _TRUNCATE);
        else if (r.field)
        {
            const float v = c.*r.field;
            char* end = o.value + sizeof o.value - 8;
            auto res = std::to_chars(o.value, end, double(v), std::chars_format::fixed, r.decimals);
            *res.ptr = 0;
            strncat_s(o.value, r.unit, _TRUNCATE);
            o.fill = (v - r.lo) / (r.hi - r.lo);
        }
    }
    return n;
}

bool ChaseChipShown() { return !g_open.load() && !SeatPageOpen() && PresenterRaceMenuUp(); }
