// The cockpit view's seat (cockpit_seat.h). GT4's own camera stays at the car's seat (src/game/runtime/cockpit.c); the race
// draw (src/game/override/race/RaceBGMPS2_RacePS2Base/func_0033EAB8.cpp) hands each picture's view here: moved in the
// car's frame before the look stick turns it, tilted after (so the horizon stays level to the side), before triple
// screens and VR place their views about it. In VR the tilt and the field of view are the headset's.
#include "hal/game_abi.h"
#include "cockpit_seat.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <utility>
#include <vector>

#include "chase_camera.h"
#include "host/livery.h"
#include "host/log.h"
#include "host/settings.h"
#include "triple.h"

namespace
{
constexpr double kPi = 3.14159265358979323846;
constexpr int kMount = 21; // the cockpit's place in GT4's table of cameras (src/game/include/cockpit.h)

struct Field
{
    const char *label, *key;
    float SeatSettings::*at;
    float lo, hi, step;
};
const Field kFields[] = {
    { "Height", "cockpit_height", &SeatSettings::up, -0.30f, 0.30f, 0.01f },
    { "Forward / back", "cockpit_forward", &SeatSettings::ahead, -0.25f, 0.40f, 0.01f }, // (further back is the seat's own back)
    { "Left / right", "cockpit_right", &SeatSettings::right, -0.30f, 0.30f, 0.01f },
    { "Tilt", "cockpit_tilt", &SeatSettings::tilt, -20.0f, 20.0f, 0.5f },
    { "Field of view", "cockpit_fov", &SeatSettings::fov, -30.0f, 30.0f, 1.0f },
};
constexpr int kFieldCount = int(sizeof kFields / sizeof kFields[0]);
constexpr int kRowCount = kFieldCount + 2; // which cars, the fields, reset
constexpr char kCarKey[] = "cockpit_car_"; // + the car's name: its five numbers, in kFields' order

std::mutex g_lock; // the settings
SeatSettings g_all;
std::map<std::string, SeatSettings> g_cars;

std::atomic<bool> g_shown{ false };
std::atomic<ULONGLONG> g_shownAt{ 0 };
std::atomic<float> g_ownFov{ 0 }; // GT4's camera's, degrees
const bool g_trace = std::getenv("GT4_SEATLOG") != nullptr;

// the car's name as a key: small letters, digits and _
std::string CarKey()
{
    std::string o;
    for (const char ch : livery::PlayerCar())
        if (isalnum((unsigned char)ch) && !(ch & 0x80))
            o += char(tolower((unsigned char)ch));
        else if (!o.empty() && o.back() != '_')
            o += '_';
    while (!o.empty() && o.back() == '_')
        o.pop_back();
    return o;
}

float Clamp(const Field& f, float v) { return std::clamp(v, f.lo, f.hi); }

// what the picture is drawn with: every car's and this one's together
SeatSettings Now()
{
    std::lock_guard lock(g_lock);
    SeatSettings s = g_all;
    if (g_cars.empty())
        return s;
    if (const auto car = g_cars.find(CarKey()); car != g_cars.end())
        for (const Field& f : kFields)
            s.*f.at = Clamp(f, s.*f.at + car->second.*f.at);
    return s;
}

// --- the page
std::atomic<bool> g_open{ false };
std::atomic<int> g_row{ 1 };
std::atomic<bool> g_thisCar{ false };
std::atomic<uint32_t> g_version{ 1 };
bool g_changed = false;
uint16_t g_lastHeld = 0xFFFF; // (the press that opened the page counts as held)
int g_repeatDir = 0;
ULONGLONG g_repeatAt = 0;

// the settings being changed. Under g_lock
SeatSettings& Edited()
{
    if (g_thisCar.load())
        if (const std::string car = CarKey(); !car.empty())
            return g_cars[car];
    return g_all;
}

void Adjust(int row, int dir)
{
    if (row == 0)
    {
        if (g_thisCar.exchange(dir > 0) != (dir > 0))
            g_version++;
        return;
    }
    if (row > kFieldCount)
        return;
    const Field& f = kFields[row - 1];
    std::lock_guard lock(g_lock);
    float& v = Edited().*f.at;
    const float n = Clamp(f, float(std::lround(v / f.step) + dir) * f.step);
    if (n != v)
        v = n, g_changed = true, g_version++;
}

std::string Number(float v)
{
    char t[32];
    snprintf(t, sizeof t, "%.2f", double(v));
    return t;
}

void Save()
{
    std::vector<std::pair<std::string, std::string>> want;
    {
        std::lock_guard lock(g_lock);
        for (const Field& f : kFields)
            want.emplace_back(f.key, Number(g_all.*f.at));
        for (const auto& [car, s] : g_cars)
        {
            std::string v;
            for (const Field& f : kFields)
                v += (v.empty() ? "" : " ") + Number(s.*f.at);
            want.emplace_back(kCarKey + car, v);
        }
    }
    SaveSettings(want, "# the cockpit view's seat, from each car's own (its page: the race pause menu, Select / Tab)");
}

void Close()
{
    g_open = false;
    g_version++;
    if (g_changed)
        Save();
    g_changed = false;
    Log("cockpit seat: page closed");
}
}

bool SeatKey(const std::string& key, const std::string& value)
{
    std::lock_guard lock(g_lock);
    const auto num = [](const char* at, char** end) { const double v = std::strtod(at, end); return std::isfinite(v) ? float(v) : 0.0f; };
    for (const Field& f : kFields)
        if (key == f.key)
        {
            g_all.*f.at = Clamp(f, num(value.c_str(), nullptr));
            return true;
        }
    if (key.rfind(kCarKey, 0) != 0)
        return false;
    SeatSettings s;
    const char* at = value.c_str();
    for (const Field& f : kFields)
    {
        char* end = nullptr;
        s.*f.at = Clamp(f, num(at, &end));
        at = end;
    }
    g_cars[key.substr(sizeof kCarKey - 1)] = s;
    return true;
}

bool SeatViewShown() { return g_shown.load() && GetTickCount64() - g_shownAt.load() < 1000; }
bool SeatPageOpen() { return g_open.load(std::memory_order_relaxed); }

void SeatPageShow()
{
    if (g_open.exchange(true))
        return;
    g_lastHeld = 0xFFFF, g_repeatDir = 0;
    g_version++;
    Log("cockpit seat: page opened (%s)", CarKey().c_str());
}

void SeatPageInput(uint16_t held, uint8_t lx, uint8_t ly)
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
    else if (now >= g_repeatAt && row != 0)
        g_repeatAt = now + 60, Adjust(row, dir);
    // Cross: the other choice, or the reset; Square: this row back to none
    if (down(14) && row == 0)
        Adjust(0, g_thisCar.load() ? -1 : 1);
    if (down(14) && row == kRowCount - 1)
    {
        std::lock_guard lock(g_lock);
        Edited() = SeatSettings{};
        g_changed = true, g_version++;
    }
    if (down(15) && row >= 1 && row <= kFieldCount)
    {
        std::lock_guard lock(g_lock);
        Edited().*kFields[row - 1].at = 0;
        g_changed = true, g_version++;
    }
    // Triangle, Circle, Select or Start: back to the pause menu
    if (down(12) || down(13) || down(0) || down(3))
        Close();
}

int SeatPageRows(ChasePageRow* rows, int max, int& selected, uint32_t& version)
{
    selected = g_row.load();
    version = g_version.load();
    if (max < kRowCount)
        return 0;
    const bool thisCar = g_thisCar.load();
    SeatSettings s;
    {
        std::lock_guard lock(g_lock);
        s = Edited();
    }
    for (int i = 0; i < kRowCount; i++)
        rows[i] = ChasePageRow{}, rows[i].fill = -1;
    strncpy_s(rows[0].label, "Change it for", _TRUNCATE);
    rows[0].choices = 2, rows[0].choice = thisCar ? 1 : 0;
    strncpy_s(rows[0].names[0], "All cars", _TRUNCATE);
    strncpy_s(rows[0].names[1], "This car", _TRUNCATE);
    const TripleSettings& t = GetSettings().triple;
    const bool vr = MultiviewVr(), screens = !vr && TripleOn() && (t.physical || t.fov > 1.0f);
    for (int k = 0; k < kFieldCount; k++)
    {
        const Field& f = kFields[k];
        ChasePageRow& r = rows[k + 1];
        const float v = s.*f.at;
        strncpy_s(r.label, f.label, _TRUNCATE);
        const bool fov = f.at == &SeatSettings::fov, tilt = f.at == &SeatSettings::tilt;
        if (vr && (fov || tilt))
        {
            strncpy_s(r.value, "Your headset's", _TRUNCATE);
            continue;
        }
        if (fov && screens)
        {
            strncpy_s(r.value, "Set on the F7 page", _TRUNCATE);
            continue;
        }
        if (fov && !thisCar)
            snprintf(r.value, sizeof r.value, "%.0f deg", double(g_ownFov.load() + v));
        else if (fov || tilt)
            snprintf(r.value, sizeof r.value, v == 0 ? "0 deg" : "%+.*f deg", fov ? 0 : 1, double(v));
        else
            snprintf(r.value, sizeof r.value, v == 0 ? "0 cm" : "%+.0f cm", double(v) * 100);
        r.fill = (v - f.lo) / (f.hi - f.lo);
    }
    strncpy_s(rows[kRowCount - 1].label, thisCar ? "Reset this car" : "Reset all cars' setting", _TRUNCATE);
    rows[kRowCount - 1].button = true;
    return kRowCount;
}

// --- from the race draw. m: the picture's view (world to camera, row vectors: p.x r0 + p.y r1 + p.z r2 + r3); mount: the
// player's camera's place in GT4's table, -1 not the player's camera; ang: the car's body angles (pitch, roll, heading:
// chase_camera.cpp)
extern "C" void GT4_GAME_ABI gt4_seat_move(float* m, int mount, const float* ang)
{
    g_shown = mount == kMount, g_shownAt = GetTickCount64();
    if (mount != kMount || !ang)
        return;
    const SeatSettings s = Now();
    if (s.up == 0 && s.ahead == 0 && s.right == 0)
        return;
    // the cockpit's camera is fixed to the car, level in it: its own axes are the car's (camera space: x right, y up,
    // forward -z); looking back (L1) it faces the other way along the car's heading (chase_camera.cpp)
    const double forward = std::sin(double(ang[2])) * m[2] + std::cos(double(ang[2])) * m[10];
    const float f = forward < 0 ? -1.0f : 1.0f;
    if (static ULONGLONG at = 0; g_trace && GetTickCount64() - at > 1000)
        at = GetTickCount64(), Log("seat: ang %.3f %.3f %.3f camera's right %.3f %.3f %.3f up %.3f %.3f %.3f facing %.3f", ang[0], ang[1], ang[2], m[0], m[4], m[8], m[1], m[5], m[9], forward);
    m[12] -= f * s.right, m[13] -= s.up, m[14] += f * s.ahead;
}

// after the look: the view turned up by the tilt about its own across axis
extern "C" void GT4_GAME_ABI gt4_seat_tilt(float* m, int mount)
{
    if (mount != kMount || MultiviewVr())
        return;
    const double a = double(Now().tilt) * kPi / 180;
    if (a == 0)
        return;
    const double c = std::cos(a), s = std::sin(a);
    for (int r = 0; r < 4; r++)
    {
        // (camera space: y up, forward -z)
        const double y = m[r * 4 + 1], z = m[r * 4 + 2];
        m[r * 4 + 1] = float(y * c + z * s), m[r * 4 + 2] = float(z * c - y * s);
    }
}

// the projection (gt4_chase_projection has its form), before the window's shape widens it
extern "C" void GT4_GAME_ABI gt4_seat_projection(float* p, int mount)
{
    const double fy = std::fabs(double(p[5]));
    if (mount != kMount || fy <= 0)
        return;
    const double own = 2 * std::atan(1 / fy) * 180 / kPi;
    g_ownFov = float(own);
    const double wider = Now().fov;
    if (wider == 0)
        return;
    const double k = 1 / (fy * std::tan(std::clamp(own + wider, 15.0, 120.0) * kPi / 360));
    p[0] = float(p[0] * k), p[1] = float(p[1] * k);
    p[4] = float(p[4] * k), p[5] = float(p[5] * k);
}
