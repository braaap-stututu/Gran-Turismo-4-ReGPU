// Telemetry out (gt4.ini telemetry = true): the player's car sent over UDP 60 times a second while a race
// runs, in Forza Motorsport 7's "Data Out" layout (the 311-byte "Dash" packet; telemetry_format = horizon:
// Forza Horizon 4/5's 324 bytes), so SimHub, dashboards, shakers and motion rigs that read Forza's read GT4 as
// they are: the packet the FM3 and PGR3 ports send. telemetry_target = <ipv4>:<port> (127.0.0.1:5300).
//
// The values come from src/game/runtime/telemetry.c, once a simulation step. Paused, in menus and in replays
// no step comes: "race off" packets then go out a few times a second, as Forza's do.
//
// Axes: GT4's world is right-handed (y up), Forza's left-handed: z is turned round. In the car: x right, y up,
// z forward. Not in GT4, or not found (sent as 0): tyre temperatures, rumble strips, puddles, power, torque.
// GT4_TELEMETRY_LOG=1 writes a line a second to gt4.log.
#include "hal/game_abi.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#include "game/include/telemetry.h"
#include "host/livery.h"
#include "host/log.h"
#include "host/settings.h"

#pragma comment(lib, "ws2_32.lib")

namespace
{
struct Out
{
    SOCKET s = INVALID_SOCKET;
    sockaddr_in to{};
    bool horizon = false;
    bool ok = false;
};

// The target, opened once (the first step that asks)
Out Open()
{
    Out o;
    const Settings& set = GetSettings();
    if (!set.telemetry)
        return o;
    std::string host = "127.0.0.1", spec = set.telemetryTarget;
    int port = 5300;
    if (const size_t colon = spec.rfind(':'); colon != std::string::npos)
        host = spec.substr(0, colon), port = atoi(spec.c_str() + colon + 1);
    else if (spec.find('.') != std::string::npos)
        host = spec;
    else if (!spec.empty())
        port = atoi(spec.c_str());
    WSADATA wsa;
    o.to.sin_family = AF_INET;
    o.to.sin_port = htons(uint16_t(port));
    if (port <= 0 || port > 65535 || WSAStartup(MAKEWORD(2, 2), &wsa) != 0 || inet_pton(AF_INET, host.c_str(), &o.to.sin_addr) != 1)
    {
        Log("telemetry: can't send to '%s' (an IPv4 address and a port, as 127.0.0.1:5300): off", spec.c_str());
        return o;
    }
    o.horizon = set.telemetryHorizon;
    o.s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (o.s == INVALID_SOCKET)
    {
        Log("telemetry: no socket (error %d): off", WSAGetLastError());
        return o;
    }
    u_long nonBlocking = 1;
    ioctlsocket(o.s, FIONBIO, &nonBlocking);
    o.ok = true;
    Log("telemetry: Forza %s packets to %s:%d", o.horizon ? "Horizon (324-byte)" : "Motorsport 7 (311-byte)", host.c_str(), port);
    return o;
}
const Out& Target()
{
    static const Out out = Open();
    return out;
}

// The packet, little endian, field after field in FM7's published order
struct Packet
{
    uint8_t b[324] = {};
    size_t n = 0;
    void f(float v)
    {
        if (!std::isfinite(v))
            v = 0;
        memcpy(b + n, &v, 4), n += 4;
    }
    void i(int32_t v) { memcpy(b + n, &v, 4), n += 4; }
    void u16(int v)
    {
        const uint16_t w = uint16_t(std::clamp(v, 0, 65535));
        memcpy(b + n, &w, 2), n += 2;
    }
    void u8(int v) { b[n++] = uint8_t(v); }
    void unit(float v) { u8(int(std::lround(std::clamp(std::isfinite(v) ? v : 0.0f, 0.0f, 1.0f) * 255.0f))); }
};

void Send(const Packet& p)
{
    const Out& o = Target();
    sendto(o.s, reinterpret_cast<const char*>(p.b), int(p.n), 0, reinterpret_cast<const sockaddr*>(&o.to), int(sizeof o.to));
}

// What the steps before say: accelerations, wheel sizes, lap times
struct State
{
    bool have = false;
    unsigned step = 0;
    float local[3] = {};         // the last step's velocity in the world (turned into the car's axes of now)
    float accel[3] = {};
    float angle[4] = {};
    float radius[4] = { 0.3f, 0.3f, 0.3f, 0.3f };
    float low[4] = {}, high[4] = {}, rest[4] = {};
    float distance = 0;
    int lap = 0;
    unsigned lapStart = 0, clock = 0;
    float last = 0, best = 0;
} g_st;

std::mutex g_lock;               // the packet's sender: a step, or the idle thread
ULONGLONG g_stepAt = 0;          // when the last step came (GetTickCount64)

void IdleLoop()
{
    for (;;)
    {
        Sleep(200);
        std::lock_guard lock(g_lock);
        if (GetTickCount64() - g_stepAt < 300)
            continue;
        Packet p;
        p.i(0);
        p.i(int32_t(GetTickCount()));
        p.n = Target().horizon ? 324 : 311;
        Send(p);
    }
}

float Wrapped(float d) // an angle's change, the short way round
{
    const float turn = 6.28318531f;
    return d - turn * std::round(d / turn);
}
}

extern "C" int GT4_GAME_ABI gt4_telemetry_on(void)
{
    static const bool on = [] {
        if (!Target().ok)
            return false;
        std::thread(IdleLoop).detach();
        return true;
    }();
    return on || livery::WantsCarName() ? 1 : 0; // (the livery finds the player's car by where it is: host/livery.h)
}

extern "C" void GT4_GAME_ABI gt4_telemetry_out(const Gt4Telemetry* tp)
{
    const Gt4Telemetry& t = *tp;
    livery::SetPlayerPlace(t.position);
    if (!Target().ok)
        return;
    std::lock_guard lock(g_lock);
    g_stepAt = GetTickCount64();
    State& s = g_st;
    // a new race (the clock went back, or no step came for a while): everything afresh
    const unsigned gap = t.step - s.step;
    if (!s.have || t.clock < s.clock || gap == 0 || gap > 30)
    {
        const bool race = !s.have || t.clock < s.clock;
        for (int k = 0; k < 3; k++)
            s.local[k] = t.velocity[k], s.accel[k] = 0;
        for (int w = 0; w < 4; w++)
            s.angle[w] = t.wheel[w].angle;
        if (race)
        {
            for (int w = 0; w < 4; w++)
                s.radius[w] = 0.3f, s.rest[w] = t.wheel[w].press, s.low[w] = s.rest[w] - 0.02f, s.high[w] = s.rest[w] + 0.02f;
            s.distance = s.last = s.best = 0;
            s.lap = t.lap, s.lapStart = t.lapStart;
        }
        s.have = true;
    }
    const float dt = float(std::clamp(gap, 1u, 30u)) / 60.0f;

    // the car's axes in the world (GT4's): forward from its heading and slope, right level but for the roll
    const float cy = cosf(t.yaw), sy = sinf(t.yaw), cp = cosf(t.pitch), sp = sinf(t.pitch), cr = cosf(t.roll), sr = sinf(t.roll);
    const float fwd[3] = { -sy * cp, sp, -cy * cp };
    const float side[3] = { cy, 0, -sy };             // right, before the roll
    const float lift[3] = { sy * sp, cp, cy * sp };   // up, before the roll
    float right[3], up[3];
    for (int k = 0; k < 3; k++)
        right[k] = side[k] * cr - lift[k] * sr, up[k] = lift[k] * cr + side[k] * sr;
    const auto dot = [](const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
    float dv[3];
    for (int k = 0; k < 3; k++)
        dv[k] = (t.velocity[k] - s.local[k]) / dt, s.local[k] = t.velocity[k];
    const float a[3] = { dot(dv, right), dot(dv, up), dot(dv, fwd) };
    for (int k = 0; k < 3; k++) // (a step's difference is rough: eased over about three)
        s.accel[k] += (std::clamp(a[k], -100.0f, 100.0f) - s.accel[k]) * 0.5f;

    // lap times from the lap's start on the race clock, where the lap counter goes up
    if (t.lap != s.lap)
    {
        if (t.lap == s.lap + 1 && s.lap >= 1)
        {
            const unsigned end = t.lapStart > s.lapStart ? t.lapStart : t.clock;
            s.last = float(end - s.lapStart) / 1000.0f;
            if (s.best <= 0 || s.last < s.best)
                s.best = s.last;
            Log("telemetry: lap %d in %.3f s", s.lap, s.last);
        }
        s.lap = t.lap;
    }
    s.lapStart = t.lapStart;
    s.clock = t.clock;
    s.step = t.step;
    s.distance += std::fabs(t.speed) * (gap <= 30 ? dt : 0.0f);

    float spin[4], travel[4], share[4];
    for (int w = 0; w < 4; w++)
    {
        // a wheel's radius from its tread's speed and how far it turned in the step (below half a turn)
        const float turned = std::fabs(Wrapped(t.wheel[w].angle - s.angle[w])) / dt, v = std::fabs(t.wheel[w].speed);
        s.angle[w] = t.wheel[w].angle;
        if (gap == 1 && v > 3 && v < 30 && turned > 5)
            if (const float r = v / turned; r > 0.2f && r < 0.5f)
                s.radius[w] += (r - s.radius[w]) * 0.1f;
        spin[w] = t.wheel[w].speed / s.radius[w];
        travel[w] = t.wheel[w].press;
        s.low[w] = std::min(s.low[w], travel[w]), s.high[w] = std::max(s.high[w], travel[w]);
        share[w] = (travel[w] - s.low[w]) / (s.high[w] - s.low[w]);
    }

    Packet p;
    p.i(1);
    p.i(int32_t(GetTickCount()));
    p.f(t.rpmMax), p.f(t.rpmIdle), p.f(t.rpm);
    p.f(s.accel[0]), p.f(s.accel[1]), p.f(s.accel[2]);
    p.f(dot(t.velocity, right)), p.f(dot(t.velocity, up)), p.f(dot(t.velocity, fwd));
    p.f(-t.pitchRate), p.f(-t.yawRate), p.f(-t.rollRate);            // (left-handed: about x nose down, y right, z right side up)
    p.f(atan2f(fwd[0], -fwd[2])), p.f(t.pitch), p.f(-t.roll);
    for (int w = 0; w < 4; w++)
        p.f(share[w]);                                               // suspension travel, 0 stretched .. 1 pressed
    for (int w = 0; w < 4; w++)
        p.f(t.wheel[w].ground ? -t.wheel[w].slipAlong : 0.0f);       // slip ratio: 1 and over, no grip
    for (int w = 0; w < 4; w++)
        p.f(spin[w]);
    for (int w = 0; w < 4; w++)
        p.i(0);                                                      // on a rumble strip
    for (int w = 0; w < 4; w++)
        p.f(0);                                                      // in a puddle
    for (int w = 0; w < 4; w++)
        p.f(0);                                                      // the surface's rumble
    for (int w = 0; w < 4; w++)
        p.f(t.wheel[w].ground ? std::copysign(t.wheel[w].grip, s.accel[0]) : 0.0f); // slip angle: the grip used
    for (int w = 0; w < 4; w++)
        p.f(t.wheel[w].ground ? std::max(std::fabs(t.wheel[w].slipAlong), t.wheel[w].grip) : 0.0f); // combined
    for (int w = 0; w < 4; w++)
        p.f(travel[w] - s.rest[w]);
    p.i(int32_t(t.engine & 0x7FFFFFFF));                             // the car (its engine's number)
    p.i(0), p.i(0);                                                  // class, performance index
    p.i(t.drivetrain);
    p.i(0);                                                          // cylinders
    if (Target().horizon)
        p.n += 12;
    p.f(t.position[0]), p.f(t.position[1]), p.f(-t.position[2]);
    p.f(std::fabs(t.speed));
    p.f(0), p.f(0);                                                  // power, torque
    for (int w = 0; w < 4; w++)
        p.f(0);                                                      // tyre temperatures
    p.f(t.boost);
    p.f(t.fuelMax > 0 ? std::clamp(t.fuel / t.fuelMax, 0.0f, 1.0f) : 1.0f);
    p.f(s.distance);
    p.f(s.best), p.f(s.last);
    p.f(t.clock > t.lapStart ? float(t.clock - t.lapStart) / 1000.0f : 0.0f);
    p.f(float(t.clock) / 1000.0f);
    p.u16(std::max(0, t.lap - 1));                                   // laps done
    p.u8(std::clamp(t.rank, 0, 255));
    p.unit(t.throttle), p.unit(t.brake), p.unit(0), p.unit(t.handbrake);
    p.u8(std::clamp(t.gear, 0, 10));                                 // (Forza's too: 0 reverse, 1 first)
    p.u8(uint8_t(int8_t(std::lround(std::clamp(t.steer, -1.0f, 1.0f) * 127.0f))));
    p.u8(0), p.u8(0);                                                // the driving line, the braking assist
    if (Target().horizon)
        p.n = 324;
    Send(p);

    static const bool trace = getenv("GT4_TELEMETRY_LOG") != nullptr;
    if (trace && t.step % 60 == 0)
        Log("telemetry: %zu bytes, %.0f rpm of %.0f, gear %d, %.1f m/s, accel %.1f %.1f %.1f, steer %.2f, yaw rate %.2f, lap %d, place %d of %d, radius %.3f", p.n, t.rpm, t.rpmMax, t.gear, t.speed,
            s.accel[0], s.accel[1], s.accel[2], t.steer, -t.yawRate, t.lap, t.rank, t.cars, s.radius[0]);
}
