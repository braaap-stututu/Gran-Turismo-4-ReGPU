// GT4_PHYS_TRACE=path: the race's car state after every simulation frame, for comparing runs and
// physics tick rates (tools/phys_trace.py reads it). Each record: "PHTR", the frame number, the car
// count, the bytes per car, then the conductor's 0x100 bytes at +0xF800 (race clock +0xF898, car
// count, order) and each car's entrant block from the dynamics conductor as it is in memory. GT4_PHYS_TRACE_FRAMES=n stops after n frames (default 7200, two minutes).
// GT4_PHYS_TRACE_EVERY=n keeps one simulation frame in n (long races of many cars).
#include "hal/game_abi.h"
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

#include <atomic>
#include "host/automation.h"
#include "host/log.h"
#include "host/settings.h"

namespace
{
constexpr size_t kBufSize = 9u << 20;
constexpr uint32_t kEntrantBase = 0x6698, kEntrantSize = 0x10A0, kCountOff = 0xF8A0, kClockBase = 0xF800, kClockSize = 0x100;

struct Trace
{
    HANDLE file = INVALID_HANDLE_VALUE;
    uint32_t frames = 0, limit = 7200, every = 1, calls = 0;
    bool tried = false;
    std::vector<uint8_t> buf;

    bool Open()
    {
        if (tried)
            return file != INVALID_HANDLE_VALUE;
        tried = true;
        char path[MAX_PATH];
        DWORD n = GetEnvironmentVariableA("GT4_PHYS_TRACE", path, sizeof path);
        if (n == 0 || n >= sizeof path)
            return false;
        char num[32];
        DWORD m = GetEnvironmentVariableA("GT4_PHYS_TRACE_FRAMES", num, sizeof num);
        if (m > 0 && m < sizeof num)
            limit = (uint32_t)strtoul(num, nullptr, 10);
        m = GetEnvironmentVariableA("GT4_PHYS_TRACE_EVERY", num, sizeof num);
        if (m > 0 && m < sizeof num)
            every = std::max(1ul, strtoul(num, nullptr, 10));
        file = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE)
            Log("phys trace: cannot create %s (%lu)", path, GetLastError());
        else
        {
            buf.reserve(kBufSize); // once: regrowing it in a 32-bit process can fail (bad_alloc)
            Log("phys trace: writing %s, %u frames", path, limit);
        }
        return file != INVALID_HANDLE_VALUE;
    }

    void Flush()
    {
        if (buf.empty())
            return;
        DWORD done = 0;
        WriteFile(file, buf.data(), (DWORD)buf.size(), &done, nullptr);
        buf.clear();
    }
};
Trace g_trace;
}

// The conductor is RaceBase+0x70 (func_0034DB30's self); frame is the port's simulation frame count.
extern "C" void gt4_watch_set(unsigned addr); // main.cpp
#if GT4_SPECII // (races of six)
static void* gt4_grid_slot(void* base, unsigned off, unsigned stride, int i) { return static_cast<uint8_t*>(base) + off + unsigned(i) * stride; }
#else
extern "C" void* GT4_GAME_ABI gt4_grid_slot(void* base, unsigned off, unsigned stride, int i); // src/game/runtime/grid_ext.c
#endif

extern "C" void GT4_GAME_ABI gt4_phys_trace(const void* conductor, unsigned frame)
{
    Trace& t = g_trace;
    // GT4_PHYS_WATCH=<hex offset in car 0>[@frame]: write-watch that field (needs GT4_WATCH_VPTR=0:0:0)
    static int watched = 0;
    if (!watched && conductor)
    {
        char w[32];
        DWORD n = GetEnvironmentVariableA("GT4_PHYS_WATCH", w, sizeof w);
        if (n == 0 || n >= sizeof w)
            watched = 1;
        else
        {
            const char* at = strchr(w, '@');
            if (!at || frame >= (unsigned)atoi(at + 1))
            {
                watched = 1;
                gt4_watch_set((unsigned)(uintptr_t)conductor + kEntrantBase + (unsigned)strtoul(w, nullptr, 16));
            }
        }
    }
    if (!conductor || !t.Open() || t.frames >= t.limit)
        return;
    if (t.frames == 0)
        Log("phys trace: conductor at %08X", (unsigned)(uintptr_t)conductor);
    // GT4_PHYS_KICK=<trace frame>[,scale[,car]]: scale that car's velocity (default car 0) by
    // 1 + scale (default 1e-6) there: a chaos test, and a way to draw independent races
    static int kick = -2, kickCar = 0;
    static float kickScale = 1e-6f;
    if (kick == -2)
    {
        char w[48];
        DWORD n = GetEnvironmentVariableA("GT4_PHYS_KICK", w, sizeof w);
        kick = -1;
        if (n && n < sizeof w)
        {
            kick = atoi(w);
            if (const char* a = strchr(w, ','))
            {
                kickScale = (float)atof(a + 1);
                if (const char* b = strchr(a + 1, ','))
                    kickCar = atoi(b + 1) & 63;
            }
        }
    }
    if (kick >= 0 && t.frames == (unsigned)kick)
    {
        float* v = (float*)((uint8_t*)gt4_grid_slot(const_cast<void*>(conductor), kEntrantBase, kEntrantSize, kickCar) + 0x648);
        v[0] *= 1.0f + kickScale;
        v[1] *= 1.0f + kickScale;
        Log("phys kick: car %d velocity by 1%+g at trace frame %d", kickCar, kickScale, kick);
    }
    if (t.calls++ % t.every != 0)
        return;
    const uint8_t* c = (const uint8_t*)conductor;
    int32_t count;
    memcpy(&count, c + kCountOff, 4);
    if (count < 0 || count > 64) // (GT4_GRID_MAX)
        count = 0;
    const uint32_t head[4] = {0x52544850u /* PHTR */, frame, (uint32_t)count, kEntrantSize};
    const size_t rec = sizeof head + kClockSize + (size_t)count * kEntrantSize;
    if (t.buf.size() + rec > kBufSize)
        t.Flush();
    const size_t at = t.buf.size();
    t.buf.resize(at + sizeof head + kClockSize + (size_t)count * kEntrantSize);
    memcpy(t.buf.data() + at, head, sizeof head);
    memcpy(t.buf.data() + at + sizeof head, c + kClockBase, kClockSize);
    for (int i = 0; i < count; i++) // (cars past the sixth are in the grid's overflow storage)
        memcpy(t.buf.data() + at + sizeof head + kClockSize + (size_t)i * kEntrantSize,
               gt4_grid_slot(const_cast<void*>(conductor), kEntrantBase, kEntrantSize, i), kEntrantSize);
    if (++t.frames >= t.limit)
        t.Flush();
    if (t.frames == t.limit)
    {
        CloseHandle(t.file);
        t.file = INVALID_HANDLE_VALUE;
        Log("phys trace: done, %u frames", t.frames);
    }
}

// The race's car physics in n ticks a 60 Hz frame (func_0034DB30); 6 is 360 Hz. gt4.ini's physics_hz
// (the launcher's Physics rate) sets it; GT4_PHYS_DIV=n overrides it for test runs. 1: the PS2's one
// step a frame.
extern "C" int gt4_phys_probe_forced(void);
// GT4_PHYS_AI_FULL=1: with more than six cars, the computer cars step at the full physics rate too
// (default: 120 Hz, race func_0034DB30) -- for A/B tests
extern "C" int GT4_GAME_ABI gt4_phys_car_div_env(void)
{
    static const int on = GetEnvironmentVariableA("GT4_PHYS_AI_FULL", nullptr, 0) == 0;
    return on;
}

extern "C" int GT4_GAME_ABI gt4_phys_div_env(void)
{
    static int env = -1, last = 0;
    if (const int f = gt4_phys_probe_forced())
        return f;
    if (env < 0)
    {
        char num[16];
        DWORD n = GetEnvironmentVariableA("GT4_PHYS_DIV", num, sizeof num);
        env = n > 0 && n < sizeof num ? std::clamp(atoi(num), 1, 16) : 0;
    }
    // (the setting can change between races: the game's Options screen, regpu_menu.cpp)
    const int div = env ? env : std::clamp(int(GetSettings().physicsHz / 60), 1, 16);
    if (div != last && (div > 1 || last))
        Log("physics: %d ticks a frame (%d Hz)", div, div * 60);
    last = div;
    return div;
}

// A replay's physics rate as func_0034DB30 picks it (the rate it was recorded at), logged when it changes.
extern "C" void GT4_GAME_ABI gt4_phys_replay_log(int div)
{
    static int last = 0;
    if (div == last)
        return;
    last = div;
    Log("physics: replay at %d Hz (its recorded rate)", div * 60);
}

namespace hal
{
std::atomic<double> g_physLastUs{ 0.0 };
std::atomic<double> g_physMaxUs{ 0.0 };
std::atomic<double> g_physSumUs{ 0.0 };
std::atomic<uint64_t> g_physSamples{ 0 };

void PhysStepStats(double& lastUs, double& meanUs, double& maxUs, uint64_t& samples)
{
    samples = g_physSamples.load(std::memory_order_relaxed);
    lastUs = g_physLastUs.load(std::memory_order_relaxed);
    maxUs = g_physMaxUs.load(std::memory_order_relaxed);
    meanUs = samples ? g_physSumUs.load(std::memory_order_relaxed) / double(samples) : 0.0;
}
} // namespace hal

// The physics step's cost on the game thread (RaceBase__updateRace around func_0034DB30), logged every
// 600 frames as "physics: step mean/max us" whenever GT4_PHYS_DIV or GT4_PHYS_TRACE is set.
extern "C" void GT4_GAME_ABI gt4_phys_time(int end)
{
    static LARGE_INTEGER freq, start;
    static double sum = 0, peak = 0;
    static unsigned count = 0;
    static int on = -1;
    if (on < 0)
    {
        on = GetEnvironmentVariableA("GT4_PHYS_DIV", nullptr, 0) > 0 || GetEnvironmentVariableA("GT4_PHYS_TRACE", nullptr, 0) > 0;
        QueryPerformanceFrequency(&freq);
    }
    const bool autoOn = host::AutomationActive();
    if (!on && !autoOn)
        return;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (!end)
    {
        start = now;
        return;
    }
    const double us = (double)(now.QuadPart - start.QuadPart) * 1e6 / (double)freq.QuadPart;
    hal::g_physLastUs.store(us, std::memory_order_relaxed);
    double prevMax = hal::g_physMaxUs.load(std::memory_order_relaxed);
    if (us > prevMax) hal::g_physMaxUs.store(us, std::memory_order_relaxed);
    hal::g_physSumUs.store(hal::g_physSumUs.load(std::memory_order_relaxed) + us, std::memory_order_relaxed);
    hal::g_physSamples.fetch_add(1, std::memory_order_relaxed);
    if (!on)
        return;
    sum += us;
    if (us > peak)
        peak = us;
    if (++count == 600)
    {
        Log("physics: step mean %.0f us, max %.0f us (%d ticks)", sum / count, peak, gt4_phys_div_env());
        sum = peak = 0;
        count = 0;
    }
}

// GT4_PHYS_PROBE=from,to,every (frames): on those frames the step runs twice from the same state,
// at GT4_PHYS_PROBE_DIV ticks (default 6) and at the race's own n (GT4_PHYS_DIV, default 1), and the conductor (cars included) is compared.
// For every float whose change over the frame is clear in both, the log of (change at n) /
// (change at 1) is summed per offset; at the last probe the offsets whose changes differ most
// (a ratio near n or 1/n is per-call logic not yet converted) go to gt4.log as "phys probe:".
// The race goes on from the second result. "at 1" below means at the race's own n.
namespace
{
constexpr uint32_t kConductorSize = 0x10140;
struct Probe
{
    int from = -1, to = -1, every = 1, div = 6;
    int forced = 0; // the div gt4_phys_div_env returns while probing (0: none)
    std::vector<uint8_t> before, atN;
    std::vector<double> logSum;
    std::vector<uint32_t> count, flips;
    double vAlong[8] = {}, vLat[8] = {}, vLatRef[8] = {}, vSide[8] = {}, vSideAbs[8] = {};
    uint32_t vAlongN[8] = {}, vLatN[8] = {};
    unsigned probes = 0;
    bool parsed = false;
    void Parse()
    {
        if (parsed)
            return;
        parsed = true;
        char v[64];
        DWORD n = GetEnvironmentVariableA("GT4_PHYS_PROBE", v, sizeof v);
        if (n == 0 || n >= sizeof v)
            return;
        from = atoi(v);
        const char* c = strchr(v, ',');
        to = c ? atoi(c + 1) : from;
        c = c ? strchr(c + 1, ',') : nullptr;
        every = c ? atoi(c + 1) : 1;
        if (every < 1)
            every = 1;
        char d[16];
        n = GetEnvironmentVariableA("GT4_PHYS_PROBE_DIV", d, sizeof d);
        if (n > 0 && n < sizeof d)
            div = atoi(d);
        logSum.assign(kConductorSize / 4, 0.0);
        count.assign(kConductorSize / 4, 0);
        flips.assign(kConductorSize / 4, 0);
        Log("phys probe: frames %d..%d every %d, %d ticks against 1", from, to, every, div);
    }
};
Probe g_probe;
}

// 1 when this frame is probed: the state is kept and the next step runs at the probe's n
extern "C" int GT4_GAME_ABI gt4_phys_probe_begin(const void* conductor, unsigned frame)
{
    Probe& p = g_probe;
    p.Parse();
    if (p.from < 0 || (int)frame < p.from || (int)frame > p.to || ((int)frame - p.from) % p.every)
        return 0;
    const uint8_t* c = (const uint8_t*)conductor;
    p.before.assign(c, c + kConductorSize);
    p.forced = p.div;
    return 1;
}

// after the probe's n-tick step: keep its result, put the state back, the next step runs at 1
extern "C" void GT4_GAME_ABI gt4_phys_probe_mid(void* conductor)
{
    Probe& p = g_probe;
    uint8_t* c = (uint8_t*)conductor;
    p.atN.assign(c, c + kConductorSize);
    memcpy(c, p.before.data(), kConductorSize);
    p.forced = 0;
    p.forced = gt4_phys_div_env(); // the race's own n (GT4_PHYS_DIV): the race goes on from this step
}

extern "C" void GT4_GAME_ABI gt4_phys_probe_end(const void* conductor, unsigned frame)
{
    Probe& p = g_probe;
    p.forced = 0;
    const uint8_t* one = (const uint8_t*)conductor;
    for (uint32_t w = 0; w < kConductorSize / 4; w++)
    {
        float s, a, b;
        memcpy(&s, p.before.data() + w * 4, 4);
        memcpy(&a, p.atN.data() + w * 4, 4);
        memcpy(&b, one + w * 4, 4);
        uint32_t bits;
        memcpy(&bits, &s, 4);
        if (bits >= 0x00100000u && bits < 0x02000000u) // a guest pointer, not a float
            continue;
        if (!(fabsf(s) < 1e7f && fabsf(a) < 1e7f && fabsf(b) < 1e7f))
            continue;
        const float da = a - s, db = b - s;
        const float scale = fabsf(s) * 1e-5f + 1e-6f;
        if (fabsf(da) < scale || fabsf(db) < scale)
            continue;
        if ((da > 0) != (db > 0))
        {
            p.flips[w]++;
            continue;
        }
        p.logSum[w] += log((double)fabsf(da) / (double)fabsf(db));
        p.count[w]++;
    }
    // each car's velocity change over the frame at n against at 1: along the velocity (drive and
    // drag) and across it, toward where the n = 1 step turned the car (cornering grip)
    for (int who = 0; who < 8; who++)
    {
        int car = who;
        const uint32_t vo = 0x6698 + (uint32_t)car * 0x10A0 + 0x648;
        float v0[3], vn[3], v1[3];
        memcpy(v0, p.before.data() + vo, 12);
        memcpy(vn, p.atN.data() + vo, 12);
        memcpy(v1, one + vo, 12);
        const double sp = sqrt((double)v0[0] * v0[0] + (double)v0[1] * v0[1] + (double)v0[2] * v0[2]);
        if (!(sp > 10 && sp < 200))
            continue;
        double u[3], d1[3], dd[3], lat[3], l2 = 0, along1 = 0;
        for (int k = 0; k < 3; k++)
            u[k] = v0[k] / sp, d1[k] = (double)v1[k] - v0[k], dd[k] = (double)vn[k] - v1[k];
        for (int k = 0; k < 3; k++)
            along1 += d1[k] * u[k];
        for (int k = 0; k < 3; k++)
            lat[k] = d1[k] - along1 * u[k], l2 += lat[k] * lat[k];
        double ddAlong = 0, ddLat = 0;
        for (int k = 0; k < 3; k++)
            ddAlong += dd[k] * u[k];
        // where the car is: 0 in clear air, 1 within 8 m of another car, 2 behind one 8-40 m ahead
        // within 3 m of its line (in its slipstream)
        int32_t cars;
        memcpy(&cars, p.before.data() + kCountOff, 4);
        int bin = 0;
        float me[3];
        memcpy(me, p.before.data() + 0x6698 + (uint32_t)car * 0x10A0 + 0x104, 12);
        for (int o = 0; o < cars && o < 8; o++)
        {
            if (o == car)
                continue;
            float him[3];
            memcpy(him, p.before.data() + 0x6698 + (uint32_t)o * 0x10A0 + 0x104, 12);
            double r[3], d2 = 0, ahead = 0;
            for (int k = 0; k < 3; k++)
                r[k] = (double)him[k] - me[k], d2 += r[k] * r[k], ahead += r[k] * u[k];
            const double side = sqrt(fmax(d2 - ahead * ahead, 0.0));
            if (d2 < 64)
                bin = 1;
            else if (bin == 0 && ahead > 8 && ahead < 40 && side < 3)
                bin = 2;
        }
        // 3: any wheel off the tarmac (its surface byte, wheel+0x89, not 0), whatever the traffic
        for (int w = 0; w < 4; w++)
            if (p.before[0x6698 + (uint32_t)who * 0x10A0 + 0x164 + (uint32_t)w * 0xEC + 0x89] != 0)
                bin = 3;
        // 4: braking in clear air (the brake command, entrant+0x104+0x48C, on)
        float brake;
        memcpy(&brake, p.before.data() + 0x6698 + (uint32_t)who * 0x10A0 + 0x104 + 0x48C, 4);
        if (bin == 0 && brake > 0.5f)
            bin = 4;
        car = bin; // accumulate by where the car is, over all cars
        p.vAlong[car] += ddAlong;
        p.vAlongN[car]++;
        // signed across: toward the car's left (z up), whatever the cornering
        {
            const double hl = sqrt(u[0] * u[0] + u[1] * u[1]);
            const double side = hl > 0 ? (-dd[0] * u[1] + dd[1] * u[0]) / hl : 0.0;
            p.vSide[car] += side;
            p.vSideAbs[car] += fabs(side);
        }
        const double ln = sqrt(l2);
        if (ln * 60 < 3) // under 3 m/s/s of cornering
            continue;
        for (int k = 0; k < 3; k++)
            ddLat += dd[k] * lat[k] / ln;
        p.vLat[car] += ddLat;
        p.vLatRef[car] += ln;
        p.vLatN[car]++;
    }
    p.probes++;
    if ((int)frame + p.every > p.to)
    {
        static const char* const where[5] = {"clear air", "within 8 m", "slipstream", "off the tarmac", "braking"};
        for (int car = 0; car < 5; car++)
            if (p.vAlongN[car])
                Log("phys probe: %s: velocity change at n minus at 1: along %+.5f m/s/s (%u frames), across toward the turn %+.5f m/s/s "
                    "against %.3f m/s/s of cornering (%u frames)",
                    where[car], p.vAlong[car] * 60 / p.vAlongN[car], p.vAlongN[car], p.vLatN[car] ? p.vLat[car] * 60 / p.vLatN[car] : 0.0,
                    p.vLatN[car] ? p.vLatRef[car] * 60 / p.vLatN[car] : 0.0, p.vLatN[car]);
        for (int car = 0; car < 5; car++)
            if (p.vAlongN[car])
                Log("phys probe: %s: toward the left %+.5f m/s/s, mean size %.5f m/s/s", where[car], p.vSide[car] * 60 / p.vAlongN[car],
                    p.vSideAbs[car] * 60 / p.vAlongN[car]);
        struct Row { double mean; uint32_t w, n, flips; };
        std::vector<Row> rows;
        for (uint32_t w = 0; w < kConductorSize / 4; w++)
            if (p.count[w] >= p.probes / 4 + 1)
                rows.push_back({p.logSum[w] / p.count[w], w, p.count[w], p.flips[w]});
        std::sort(rows.begin(), rows.end(), [](const Row& x, const Row& y) { return fabs(x.mean) > fabs(y.mean); });
        Log("phys probe: %u probes; offsets by mean change ratio (n/1), conductor-relative; cars at 0x6698 + i*0x10A0", p.probes);
        for (size_t i = 0; i < rows.size() && i < 120; i++)
        {
            const uint32_t off = rows[i].w * 4;
            const int car = off >= 0x6698 && off < 0x6698 + 8 * 0x10A0 ? (int)((off - 0x6698) / 0x10A0) : -1;
            const uint32_t rel = car >= 0 ? off - 0x6698 - (uint32_t)car * 0x10A0 : off;
            Log("phys probe: %s%d+%04X ratio %.3f (%u frames, %u sign flips)", car >= 0 ? "car" : "cond", car >= 0 ? car : 0,
                rel, exp(rows[i].mean), rows[i].n, rows[i].flips);
        }
    }
}

extern "C" int gt4_phys_probe_forced(void) { return g_probe.forced; }

// GT4_PHYS_TICKLOG=<trace frame>[,frames]: after every physics tick of those frames, log the first
// car's wheel 0 contact inputs (func_0034DB30 calls this at the end of each tick)
extern "C" void GT4_GAME_ABI gt4_phys_tick_log(const void* car, int tick)
{
    static int from = -2, count = 3;
    if (from == -2)
    {
        char v[32];
        DWORD n = GetEnvironmentVariableA("GT4_PHYS_TICKLOG", v, sizeof v);
        from = -1;
        if (n && n < sizeof v)
        {
            from = atoi(v);
            if (const char* c = strchr(v, ','))
                count = atoi(c + 1);
        }
    }
    if (from < 0 || !car)
        return;
    const int frame = (int)g_trace.frames;
    if (frame < from || frame >= from + count)
        return;
    // ,frames,1: per tick index, the mean over those frames of the four wheels' load (+0x48), spring
    // (+0x9C) and damper (+0xA0), and the body's vertical velocity change
    static int mean = -1;
    if (mean < 0)
    {
        char v[32];
        DWORD n = GetEnvironmentVariableA("GT4_PHYS_TICKLOG", v, sizeof v);
        const char* c = n && n < sizeof v ? strchr(v, ',') : nullptr;
        c = c ? strchr(c + 1, ',') : nullptr;
        mean = c ? atoi(c + 1) : 0;
    }
    if (mean)
    {
        static double sum[16][4];
        static float lastVz;
        static int samples[16];
        const uint8_t* q = (const uint8_t*)car;
        auto g = [q](uint32_t o) { float x; memcpy(&x, q + o, 4); return x; };
        if (tick < 16)
        {
            for (int w = 0; w < 4; w++)
            {
                sum[tick][0] += g(0x164 + w * 0xEC + 0x48);
                sum[tick][1] += g(0x164 + w * 0xEC + 0x9C);
                sum[tick][2] += g(0x164 + w * 0xEC + 0xA0);
            }
            sum[tick][3] += (g(0x650) - lastVz) / g(0x54C);
            samples[tick]++;
        }
        lastVz = g(0x650);
        if (frame == from + count - 1 && tick == gt4_phys_div_env() - 1)
            for (int k = 0; k < 16 && samples[k]; k++)
                Log("tick mean %d: load %.1f spring %.1f damper %+.1f vertical accel %+.4f (%d)", k, sum[k][0] / samples[k],
                    sum[k][1] / samples[k], sum[k][2] / samples[k], sum[k][3] / samples[k], samples[k]);
        return;
    }
    const uint8_t* p = (const uint8_t*)car;
    auto f = [p](uint32_t o) { float x; memcpy(&x, p + o, 4); return x; };
    const uint32_t w = 0x164;
    Log("tick %d.%d: ground %.5f probe %.5f x %.6f pos %.6f vel %+.5f spring %.2f damper %+.2f z %.5f vz %+.5f dt %.6f",
        frame, tick, f(w + 0x8C), f(0x7B8 + 0x10), f(0x514), f(w + 0x94), f(w + 0x98), f(w + 0x9C), f(w + 0xA0), f(0x10C), f(0x650),
        f(0x54C));
}
