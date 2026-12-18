// Live localhost TCP automation server for GT4 ReGPU.
// Activated when GT4_CONTROL_PORT=<port> is set (0 = OS-assigned ephemeral port; optionally writes
// the bound port to GT4_CONTROL_PORT_FILE). Protocol: newline-delimited JSON on 127.0.0.1.
#include "host/automation.h"
#include "host/automation_core.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "hal/gs.h"
#include "hal/kernel.h"
#include "hal/memory.h"
#include "host/log.h"
#include "host/png.h"

#pragma comment(lib, "ws2_32.lib")

namespace
{

using auto_json::Value;

constexpr int kMaxCars = 32;
constexpr double kPi = 3.14159265358979323846;

std::atomic<bool> g_active{ false };
std::atomic<uint16_t> g_port{ 0 };
std::atomic<double> g_speedOverride{ 0.0 }; // <= 0 means use env default
std::atomic<int> g_raceStepMode{ -1 };
std::atomic<bool> g_driving{ false };
std::atomic<bool> g_raceExitPending{ false };

// --- Live input state ---
struct PadState
{
    std::mutex m;
    bool active = false;
    bool replace = false;
    uint16_t buttons = 0;
    uint8_t sticks[4] = { 0x80, 0x80, 0x80, 0x80 };
    uint8_t l2 = 0, r2 = 0;
    double expireAt = -1.0; // GameSeconds; <0 = persistent until cleared
    int expireFrames = -1;  // if >0, decremented per WriteReport poll
    std::deque<int> chars;
};
PadState g_pad;

struct MouseState
{
    std::mutex m;
    bool active = false;
    float u = 0.5f, v = 0.5f;
    uint32_t moveSeq = 0;
    unsigned buttons = 0;
    double clickExpireAt = -1.0;
};
MouseState g_mouse;

struct WheelState
{
    std::mutex m;
    bool active = false;
    bool present = false;
    float steer = 0.0f;
    float throttle = 0.0f;
    float brake = 0.0f;
    float handbrake = 0.0f;
    int gear = -1; // -1 = neutral/none
    uint32_t buttons = 0;
    uint8_t hat = 0xFF;
};
WheelState g_wheel;

// --- Per-car control & spline state ---
struct CarAutoSlot
{
    bool directActive = false;
    Gt4AutoCarControl direct{};
    auto_spline::Controller spline;
    auto_spline::Output lastSplineOut{};
    bool hasSplineOut = false;
};

struct CarControlMgr
{
    std::mutex m;
    std::array<CarAutoSlot, kMaxCars> slots;
};
CarControlMgr g_carCtl;

// --- Free camera override ---
struct CamOverride
{
    std::mutex m;
    bool active = false;
    double eye[3] = {};
    double target[3] = {};
    double up[3] = { 0.0, 1.0, 0.0 };
    double fov = 0.0; // <= 0 leaves projection untouched
};
CamOverride g_cam;

// --- Latest race state + deterministic lockstep gate ---
struct RaceStateMgr
{
    std::mutex m;
    std::condition_variable cvGate;
    std::condition_variable cvGateEntered;
    std::condition_variable cvStepDone;

    bool inRace = false;
    bool exitingRace = false;
    bool awaitingNewRace = true;
    uint32_t raceGen = 0;
    unsigned stepSerial = 0;
    unsigned raceClockMs = 0;
    int runMode = -1;
    int countdown = 0;
    float courseLength = 0.0f;
    int carCount = 0;
    std::array<Gt4AutoCarState, kMaxCars> cars{};
    ULONGLONG lastPublishMs = 0;

    // Lockstep stepping
    bool paused = false;
    int stepBudget = 0;       // frames allowed to run while paused
    bool waitingInGate = false;
};
RaceStateMgr g_race;

// --- Synchronous game-thread RPC slots ---
struct PendingCmd
{
    std::mutex m;
    std::condition_variable cv;
    bool hasTeleport = false;
    Gt4AutoTeleportCmd teleport{};
    bool teleportDone = false;
    bool teleportOk = false;
    std::string teleportMsg;

    bool hasAi = false;
    Gt4AutoAiCmd ai{};
    bool aiDone = false;
    bool aiOk = false;
    std::string aiMsg;

    bool hasSample = false;
    Gt4AutoCourseSampleReq sample{};
    uint64_t nextId = 1;
    bool sampleDone = false;
    bool sampleOk = false;
    float sampleCourseLen = 0.0f;
    std::vector<Gt4AutoCoursePoint> samplePts;

    bool hasSnap = false;
    Gt4AutoSnapshotCmd snap{};
    bool snapDone = false;
    bool snapOk = false;
    std::string snapMsg;

    bool hasSkipCountdown = false;
    bool skipCountdownDone = false;
    bool skipCountdownOk = false;

    struct SnapBlob
    {
        std::vector<uint8_t> cond;
        std::vector<uint8_t> ext;
    };
    std::map<std::string, SnapBlob> snapshots;
};
PendingCmd g_cmd;

// --- Screenshot sync slot ---
struct ShotMgr
{
    std::mutex m;
    std::condition_variable cv;
    bool pending = false;
    host::AutoShotReq req{};
    uint64_t nextId = 1;
    bool done = false;
    bool ok = false;
    uint32_t width = 0, height = 0;
    std::string path;
    std::vector<uint8_t> png;
};
ShotMgr g_shot;

// --- UI tree snapshot ---
struct UiWidgetInfo
{
    uint32_t addr, parent, vtable;
    float x, y, w, h;
    bool visible, enabled, focused;
    std::string text;
};
struct RaceMenuNodeInfo
{
    uint32_t addr;
    float x, y;
    bool current;
};
struct UiMgr
{
    std::mutex m;
    uint32_t rootWin = 0, focusWidget = 0, hoverWidget = 0;
    float cursorX = 0, cursorY = 0;
    bool pointerShown = false;
    ULONGLONG uiAtMs = 0;
    std::vector<UiWidgetInfo> building;
    std::vector<UiWidgetInfo> widgets;

    uint32_t raceMenuItem = 0;
    ULONGLONG raceMenuAtMs = 0;
    std::vector<RaceMenuNodeInfo> raceMenuBuilding;
    std::vector<RaceMenuNodeInfo> raceMenu;

    bool hasFocusReq = false;
    uint32_t focusReqWidget = 0;

    std::string projectName;
};
UiMgr g_ui;

// --- Generalized Direct Race Queue ---
struct DirectRaceMgr
{
    std::mutex m;
    bool envLoaded = false;
    std::deque<host::DirectRaceSpec> queue;
    host::DirectRaceSpec current;
    bool hasCurrent = false;
};
DirectRaceMgr g_direct;

// Helper: read entire file via Win32 (avoiding CRT fopen conflicts with PS2 libc symbols)
bool ReadFileAllWin32(const std::string& path, std::string& out)
{
    HANDLE h = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || sz.QuadPart > (16ll << 20))
    {
        CloseHandle(h);
        return false;
    }
    out.resize(size_t(sz.QuadPart));
    DWORD got = 0;
    const bool ok = sz.QuadPart == 0 || (ReadFile(h, out.data(), DWORD(sz.QuadPart), &got, nullptr) && got == DWORD(sz.QuadPart));
    CloseHandle(h);
    return ok;
}

bool WriteFileAllWin32(const std::string& path, const void* data, size_t n)
{
    HANDLE h = CreateFileA(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    DWORD put = 0;
    const bool ok = n == 0 || (WriteFile(h, data, DWORD(n), &put, nullptr) && put == DWORD(n));
    CloseHandle(h);
    return ok;
}

bool ParseDirectRaceSpec(const Value& obj, host::DirectRaceSpec& spec)
{
    if (!obj.IsObj()) return false;
    spec = host::DirectRaceSpec{};
    if (obj.Has("course")) spec.course = obj.GetStr("course", "nurburgring");
    if (obj.Has("car")) spec.car = obj.GetStr("car", "ka_01");
    if (obj.Has("race")) spec.race = obj.GetStr("race", "sample_entry_6");
    if (obj.Has("mode")) spec.mode = obj.GetStr("mode", "single_race");
    if (obj.Has("camera")) spec.camera = int(obj.GetInt("camera", 2));
    if (obj.Has("grid_cars")) spec.gridCars = int(obj.GetInt("grid_cars", 0));
    if (obj.Has("laps")) spec.laps = int(obj.GetInt("laps", 0));
    if (const Value* st = obj.Find("start_type"))
    {
        if (st->IsStr())
        {
            if (st->s == "rolling") spec.startType = 1;
            else if (st->s == "standing") spec.startType = 2;
            else spec.startType = 0;
        }
        else if (st->IsNum())
            spec.startType = int(st->n);
    }
    if (obj.Has("skip_countdown")) spec.skipCountdown = obj.GetBool("skip_countdown", false);
    if (const Value* opps = obj.Find("opponents"); opps && opps->IsArr())
    {
        for (const Value& o : opps->arr)
            if (o.IsStr() && !o.s.empty())
                spec.opponents.push_back(o.s);
    }
    return true;
}

void EnsureDirectRaceEnvLoadedLocked()
{
    if (g_direct.envLoaded) return;
    g_direct.envLoaded = true;
    const char* env = getenv("GT4_DIRECT_RACE_SPEC");
    if (!env || !*env) return;
    std::string text;
    if (env[0] == '@')
    {
        if (!ReadFileAllWin32(env + 1, text))
        {
            Log("auto: cannot read GT4_DIRECT_RACE_SPEC file '%s'", env + 1);
            return;
        }
    }
    else
        text = env;
    Value root;
    std::string err;
    if (!auto_json::Parse(text, root, &err))
    {
        Log("auto: bad GT4_DIRECT_RACE_SPEC JSON: %s", err.c_str());
        return;
    }
    if (root.IsObj())
    {
        host::DirectRaceSpec s;
        if (ParseDirectRaceSpec(root, s))
            g_direct.queue.push_back(std::move(s));
    }
    else if (root.IsArr())
    {
        for (const Value& item : root.arr)
        {
            host::DirectRaceSpec s;
            if (ParseDirectRaceSpec(item, s))
                g_direct.queue.push_back(std::move(s));
        }
    }
    Log("auto: loaded %zu race spec(s) from GT4_DIRECT_RACE_SPEC", g_direct.queue.size());
}

// Button name to DualShock 2 bit index (0..15)
int ButtonBit(const std::string& name)
{
    static const char* const kNames[16] = {
        "select", "l3", "r3", "start", "up", "right", "down", "left",
        "l2", "r2", "l1", "r1", "triangle", "circle", "cross", "square"
    };
    for (int i = 0; i < 16; i++)
        if (name == kNames[i])
            return i;
    return -1;
}

uint16_t ParseButtons(const Value& req)
{
    uint16_t mask = uint16_t(req.GetInt("mask", 0) & 0xFFFF);
    if (const Value* b = req.Find("button"); b && b->IsStr())
    {
        int bit = ButtonBit(b->s);
        if (bit >= 0) mask |= uint16_t(1u << bit);
    }
    if (const Value* arr = req.Find("buttons"); arr && arr->IsArr())
    {
        for (const Value& e : arr->arr)
            if (e.IsStr())
            {
                int bit = ButtonBit(e.s);
                if (bit >= 0) mask |= uint16_t(1u << bit);
            }
    }
    return mask;
}

uint8_t StickToByte(double v)
{
    return uint8_t(std::clamp(int(std::lround(127.5 + std::clamp(v, -1.0, 1.0) * 127.5)), 0, 255));
}

Value CarStateToJson(const Gt4AutoCarState& c, const CarAutoSlot* slot)
{
    Value o = Value::Object();
    o.Set("index", Value::Int(c.index));
    o.Set("driver_kind", Value::Int(c.driver_kind));
    o.Set("rank", Value::Int(c.rank));
    o.Set("lap", Value::Int(c.lap));
    o.Set("sector", Value::Int(c.sector));
    o.Set("gear", Value::Int(c.gear));
    Value pos = Value::Array(); pos.Push(Value::Num(c.pos[0])); pos.Push(Value::Num(c.pos[1])); pos.Push(Value::Num(c.pos[2]));
    o.Set("pos", std::move(pos));
    Value vel = Value::Array(); vel.Push(Value::Num(c.vel[0])); vel.Push(Value::Num(c.vel[1])); vel.Push(Value::Num(c.vel[2]));
    o.Set("vel", std::move(vel));
    o.Set("speed", Value::Num(c.speed));
    o.Set("pitch", Value::Num(c.pitch));
    o.Set("roll", Value::Num(c.roll));
    o.Set("yaw", Value::Num(c.yaw));
    o.Set("yaw_rate", Value::Num(c.yaw_rate));
    o.Set("pitch_rate", Value::Num(c.pitch_rate));
    o.Set("roll_rate", Value::Num(c.roll_rate));
    o.Set("rpm", Value::Num(c.rpm));
    o.Set("rpm_max", Value::Num(c.rpm_max));
    o.Set("throttle", Value::Num(c.throttle));
    o.Set("brake", Value::Num(c.brake));
    o.Set("handbrake", Value::Num(c.handbrake));
    o.Set("steer", Value::Num(c.steer));
    o.Set("course_v", Value::Num(c.course_v));
    o.Set("fuel", Value::Num(c.fuel));
    o.Set("fuel_max", Value::Num(c.fuel_max));
    o.Set("boost", Value::Num(c.boost));
    Value wheels = Value::Array();
    for (int w = 0; w < 4; w++)
    {
        Value wo = Value::Object();
        wo.Set("ground", Value::Bool(c.wheel[w].ground != 0));
        wo.Set("surface", Value::Int(c.wheel[w].surface));
        wo.Set("press", Value::Num(c.wheel[w].press));
        wo.Set("slip_along", Value::Num(c.wheel[w].slip_along));
        wo.Set("grip", Value::Num(c.wheel[w].grip));
        wheels.Push(std::move(wo));
    }
    o.Set("wheels", std::move(wheels));
    if (slot && slot->spline.Active())
    {
        Value sp = Value::Object();
        sp.Set("active", Value::Bool(true));
        if (slot->hasSplineOut)
        {
            sp.Set("cte", Value::Num(slot->lastSplineOut.cross_track_error));
            sp.Set("heading_err", Value::Num(slot->lastSplineOut.heading_error));
            sp.Set("target_speed", Value::Num(slot->lastSplineOut.target_speed));
            sp.Set("closest_index", Value::Int(slot->lastSplineOut.closest_index));
            sp.Set("finished", Value::Bool(slot->lastSplineOut.finished));
            sp.Set("steer", Value::Num(slot->lastSplineOut.steer));
            sp.Set("throttle", Value::Num(slot->lastSplineOut.throttle));
            sp.Set("brake", Value::Num(slot->lastSplineOut.brake));
        }
        o.Set("spline", std::move(sp));
    }
    return o;
}

Value BuildRaceStateJson()
{
    std::array<Gt4AutoCarState, kMaxCars> carsCopy{};
    int count = 0;
    uint32_t raceGen = 0;
    unsigned stepSerial = 0, clockMs = 0;
    int runMode = -1, countdown = 0;
    float courseLen = 0.0f;
    bool inRace = false, paused = false;
    {
        std::lock_guard lk(g_race.m);
        inRace = g_race.inRace && (g_race.paused || GetTickCount64() - g_race.lastPublishMs < 2000);
        raceGen = g_race.raceGen;
        stepSerial = g_race.stepSerial;
        clockMs = g_race.raceClockMs;
        runMode = g_race.runMode;
        countdown = g_race.countdown;
        courseLen = g_race.courseLength;
        count = std::clamp(g_race.carCount, 0, kMaxCars);
        paused = g_race.paused;
        for (int i = 0; i < count; i++) carsCopy[i] = g_race.cars[i];
    }
    Value res = Value::Object();
    res.Set("ok", Value::Bool(true));
    res.Set("in_race", Value::Bool(inRace));
    res.Set("race_generation", Value::Int(raceGen));
    res.Set("paused", Value::Bool(paused));
    res.Set("race_step", Value::Int(stepSerial));
    res.Set("race_clock_ms", Value::Int(clockMs));
    res.Set("run_mode", Value::Int(runMode));
    res.Set("countdown", Value::Int(countdown));
    res.Set("course_length", Value::Num(courseLen));
    res.Set("car_count", Value::Int(count));
    Value arr = Value::Array();
    {
        std::lock_guard lk(g_carCtl.m);
        for (int i = 0; i < count; i++)
            arr.Push(CarStateToJson(carsCopy[i], &g_carCtl.slots[i]));
    }
    res.Set("cars", std::move(arr));
    return res;
}

Value Error(const std::string& msg)
{
    Value r = Value::Object();
    r.Set("ok", Value::Bool(false));
    r.Set("error", Value::Str(msg));
    return r;
}

Value Ok()
{
    Value r = Value::Object();
    r.Set("ok", Value::Bool(true));
    return r;
}

Value HandleCommand(const Value& req)
{
    if (!req.IsObj()) return Error("request must be a JSON object");
    const std::string cmd = req.GetStr("cmd");
    if (cmd.empty()) return Error("missing 'cmd'");

    if (cmd == "ping")
    {
        Value r = Ok();
        r.Set("pong", Value::Bool(true));
        return r;
    }

    if (cmd == "status")
    {
        Value r = Ok();
#ifdef GT4PC_VERSION
        r.Set("version", Value::Str(GT4PC_VERSION));
#endif
        r.Set("build", Value::Str("retail"));
        r.Set("port", Value::Int(g_port.load()));
        r.Set("game_seconds", Value::Num(hal::GameSeconds()));
        r.Set("frame_seconds", Value::Num(hal::FrameSeconds()));
        r.Set("vsyncs", Value::Int(int64_t(hal::VsyncCount())));
        r.Set("driving", Value::Bool(g_driving.load()));
        r.Set("race_mode", Value::Int(g_raceStepMode.load()));
        r.Set("speed", Value::Num(g_speedOverride.load()));
        {
            std::lock_guard lk(g_race.m);
            const bool live = g_race.inRace && (g_race.paused || GetTickCount64() - g_race.lastPublishMs < 2000);
            r.Set("in_race", Value::Bool(live));
            r.Set("race_generation", Value::Int(g_race.raceGen));
            r.Set("race_step", Value::Int(g_race.stepSerial));
            r.Set("countdown", Value::Int(g_race.countdown));
            r.Set("paused", Value::Bool(g_race.paused));
            r.Set("car_count", Value::Int(g_race.carCount));
        }
        {
            std::lock_guard lk(g_ui.m);
            r.Set("project", Value::Str(g_ui.projectName));
        }
        return r;
    }

    if (cmd == "set_input" || cmd == "tap")
    {
        const uint16_t buttons = ParseButtons(req);
        const bool isTap = (cmd == "tap");
        const double dur = req.GetNum("duration", isTap ? 0.18 : -1.0);
        const int frames = int(req.GetInt("frames", -1));
        const bool replace = req.GetBool("replace", false);
        const bool clear = req.GetBool("clear", false);
        {
            std::lock_guard lk(g_pad.m);
            if (clear)
            {
                g_pad.active = false;
                g_pad.buttons = 0;
                g_pad.l2 = g_pad.r2 = 0;
                memset(g_pad.sticks, 0x80, 4);
                g_pad.expireAt = -1.0;
                g_pad.expireFrames = -1;
            }
            else
            {
                g_pad.active = true;
                g_pad.replace = replace;
                g_pad.buttons = buttons;
                g_pad.sticks[0] = req.Has("rx") ? StickToByte(req.GetNum("rx", 0.0)) : 0x80;
                g_pad.sticks[1] = req.Has("ry") ? StickToByte(req.GetNum("ry", 0.0)) : 0x80;
                g_pad.sticks[2] = req.Has("lx") ? StickToByte(req.GetNum("lx", 0.0)) : 0x80;
                g_pad.sticks[3] = req.Has("ly") ? StickToByte(req.GetNum("ly", 0.0)) : 0x80;
                g_pad.l2 = uint8_t(std::clamp(int(std::lround(req.GetNum("l2", 0.0) * 255.0)), 0, 255));
                g_pad.r2 = uint8_t(std::clamp(int(std::lround(req.GetNum("r2", 0.0) * 255.0)), 0, 255));
                if (g_pad.l2) g_pad.buttons |= uint16_t(1u << 8);
                if (g_pad.r2) g_pad.buttons |= uint16_t(1u << 9);
                g_pad.expireAt = dur > 0.0 ? hal::GameSeconds() + dur : -1.0;
                g_pad.expireFrames = frames > 0 ? frames : -1;
            }
        }
        if (isTap && req.GetBool("wait", false) && dur > 0.0)
        {
            const double until = hal::GameSeconds() + dur + 0.05;
            const ULONGLONG limit = GetTickCount64() + 10000;
            while (hal::GameSeconds() < until && GetTickCount64() < limit)
                Sleep(10);
        }
        return Ok();
    }

    if (cmd == "set_mouse")
    {
        std::lock_guard lk(g_mouse.m);
        if (req.Has("active") && !req.GetBool("active", true))
        {
            g_mouse.active = false;
            g_mouse.buttons = 0;
            g_mouse.clickExpireAt = -1.0;
            return Ok();
        }
        g_mouse.active = true;
        if (req.Has("u") || req.Has("v"))
        {
            g_mouse.u = std::clamp(float(req.GetNum("u", g_mouse.u)), 0.0f, 1.0f);
            g_mouse.v = std::clamp(float(req.GetNum("v", g_mouse.v)), 0.0f, 1.0f);
            g_mouse.moveSeq++;
        }
        const std::string click = req.GetStr("click");
        if (!click.empty())
        {
            const double dur = req.GetNum("duration", 0.12);
            g_mouse.buttons = (click == "right") ? 2u : (click == "middle") ? 4u : 1u;
            g_mouse.clickExpireAt = hal::GameSeconds() + dur;
        }
        else if (req.Has("left") || req.Has("right") || req.Has("middle"))
        {
            unsigned b = 0;
            if (req.GetBool("left", false)) b |= 1u;
            if (req.GetBool("right", false)) b |= 2u;
            if (req.GetBool("middle", false)) b |= 4u;
            g_mouse.buttons = b;
            g_mouse.clickExpireAt = -1.0;
        }
        return Ok();
    }

    if (cmd == "type_text")
    {
        const std::string text = req.GetStr("text");
        std::lock_guard lk(g_pad.m);
        for (unsigned char c : text)
            g_pad.chars.push_back(c);
        return Ok();
    }

    if (cmd == "set_wheel")
    {
        std::lock_guard lk(g_wheel.m);
        const bool active = req.GetBool("active", true);
        g_wheel.active = active;
        if (active) g_wheel.present = true;
        if (req.Has("present")) g_wheel.present = req.GetBool("present", true);
        if (req.Has("steer")) g_wheel.steer = std::clamp(float(req.GetNum("steer", 0.0)), -1.0f, 1.0f);
        if (req.Has("throttle")) g_wheel.throttle = std::clamp(float(req.GetNum("throttle", 0.0)), 0.0f, 1.0f);
        if (req.Has("brake")) g_wheel.brake = std::clamp(float(req.GetNum("brake", 0.0)), 0.0f, 1.0f);
        if (req.Has("handbrake")) g_wheel.handbrake = std::clamp(float(req.GetNum("handbrake", 0.0)), 0.0f, 1.0f);
        if (req.Has("gear")) g_wheel.gear = int(req.GetInt("gear", -1));
        if (req.Has("buttons")) g_wheel.buttons = uint32_t(req.GetInt("buttons", 0));
        if (req.Has("hat")) g_wheel.hat = uint8_t(req.GetInt("hat", 0xFF));
        return Ok();
    }

    if (cmd == "clear_inputs")
    {
        {
            std::lock_guard lk(g_pad.m);
            g_pad.active = false; g_pad.buttons = 0; g_pad.l2 = g_pad.r2 = 0;
            memset(g_pad.sticks, 0x80, 4); g_pad.expireAt = -1.0; g_pad.expireFrames = -1;
            g_pad.chars.clear();
        }
        {
            std::lock_guard lk(g_mouse.m);
            g_mouse.active = false; g_mouse.buttons = 0; g_mouse.clickExpireAt = -1.0;
        }
        {
            std::lock_guard lk(g_wheel.m);
            g_wheel.active = false; g_wheel.steer = g_wheel.throttle = g_wheel.brake = g_wheel.handbrake = 0.0f;
            g_wheel.gear = -1; g_wheel.buttons = 0; g_wheel.hat = 0xFF;
        }
        {
            std::lock_guard lk(g_carCtl.m);
            for (auto& s : g_carCtl.slots)
            {
                s.directActive = false;
                s.spline.Clear();
                s.hasSplineOut = false;
            }
        }
        return Ok();
    }

    if (cmd == "set_speed")
    {
        const double sp = req.GetNum("speed", 1.0);
        g_speedOverride.store(sp > 0.0 ? std::clamp(sp, 0.05, 50.0) : 0.0);
        Value r = Ok();
        r.Set("speed", Value::Num(g_speedOverride.load()));
        return r;
    }

    if (cmd == "get_ui_state")
    {
        std::lock_guard lk(g_ui.m);
        Value r = Ok();
        const ULONGLONG now = GetTickCount64();
        r.Set("driving", Value::Bool(g_driving.load()));
        r.Set("race_mode", Value::Int(g_raceStepMode.load()));
        r.Set("project", Value::Str(g_ui.projectName));
        r.Set("ui_active", Value::Bool(now - g_ui.uiAtMs < 500));
        r.Set("root_window", Value::Int(g_ui.rootWin));
        r.Set("focused_widget", Value::Int(g_ui.focusWidget));
        r.Set("hovered_widget", Value::Int(g_ui.hoverWidget));
        r.Set("pointer_shown", Value::Bool(g_ui.pointerShown));
        Value cur = Value::Array(); cur.Push(Value::Num(g_ui.cursorX)); cur.Push(Value::Num(g_ui.cursorY));
        r.Set("cursor", std::move(cur));
        Value warr = Value::Array();
        for (const auto& w : g_ui.widgets)
        {
            Value wo = Value::Object();
            wo.Set("addr", Value::Int(w.addr));
            wo.Set("parent", Value::Int(w.parent));
            wo.Set("vtable", Value::Int(w.vtable));
            wo.Set("x", Value::Num(w.x));
            wo.Set("y", Value::Num(w.y));
            wo.Set("w", Value::Num(w.w));
            wo.Set("h", Value::Num(w.h));
            wo.Set("visible", Value::Bool(w.visible));
            wo.Set("enabled", Value::Bool(w.enabled));
            wo.Set("focused", Value::Bool(w.focused || (w.addr != 0 && w.addr == g_ui.focusWidget)));
            if (!w.text.empty()) wo.Set("text", Value::Str(w.text));
            warr.Push(std::move(wo));
        }
        r.Set("widgets", std::move(warr));
        r.Set("race_menu_active", Value::Bool(now - g_ui.raceMenuAtMs < 500));
        Value rm = Value::Array();
        for (const auto& n : g_ui.raceMenu)
        {
            Value no = Value::Object();
            no.Set("addr", Value::Int(n.addr));
            no.Set("x", Value::Num(n.x));
            no.Set("y", Value::Num(n.y));
            no.Set("current", Value::Bool(n.current));
            rm.Push(std::move(no));
        }
        r.Set("race_menu", std::move(rm));
        return r;
    }

    if (cmd == "focus_widget")
    {
        const uint32_t addr = uint32_t(req.GetInt("addr", 0));
        if (!addr) return Error("missing widget 'addr'");
        std::lock_guard lk(g_ui.m);
        g_ui.focusReqWidget = addr;
        g_ui.hasFocusReq = true;
        return Ok();
    }

    if (cmd == "click_widget")
    {
        const uint32_t addr = uint32_t(req.GetInt("addr", 0));
        if (!addr) return Error("missing widget 'addr'");
        float cx = -1.0f, cy = -1.0f;
        {
            std::lock_guard lk(g_ui.m);
            for (const auto& w : g_ui.widgets)
                if (w.addr == addr) { cx = (w.x + w.w * 0.5f) / 640.0f; cy = (w.y + w.h * 0.5f) / 480.0f; break; }
            if (cx < 0.0f)
                for (const auto& n : g_ui.raceMenu)
                    if (n.addr == addr) { cx = n.x / 640.0f; cy = n.y / 480.0f; break; }
        }
        if (cx < 0.0f) return Error("widget addr not found in latest UI snapshot");
        {
            std::lock_guard lk(g_mouse.m);
            g_mouse.active = true;
            g_mouse.u = std::clamp(cx, 0.0f, 1.0f);
            g_mouse.v = std::clamp(cy, 0.0f, 1.0f);
            g_mouse.moveSeq++;
            g_mouse.buttons = 1u;
            g_mouse.clickExpireAt = hal::GameSeconds() + req.GetNum("duration", 0.14);
        }
        Value r = Ok();
        r.Set("u", Value::Num(cx));
        r.Set("v", Value::Num(cy));
        return r;
    }

    if (cmd == "screenshot")
    {
        if (getenv("GT4_HEADLESS"))
            return Error("screenshots unavailable in GT4_HEADLESS=1 mode (use GT4_HIDDEN=1 instead)");
        const int timeoutMs = int(std::clamp<int64_t>(req.GetInt("timeout_ms", 10000), 100, 60000));
        const bool includeData = req.GetBool("include_data", true);
        uint64_t id = 0;
        {
            std::unique_lock lk(g_shot.m);
            id = g_shot.nextId++;
            g_shot.req.id = id;
            g_shot.req.window = (req.GetStr("source") == "window");
            g_shot.req.alpha = req.GetBool("alpha", false);
            g_shot.req.path = req.GetStr("path");
            g_shot.done = false;
            g_shot.ok = false;
            g_shot.png.clear();
            g_shot.pending = true;
            if (!g_shot.cv.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&] { return g_shot.done && g_shot.req.id == id; }))
            {
                g_shot.pending = false;
                return Error("screenshot timed out waiting for rendered frame");
            }
            if (!g_shot.ok)
                return Error("screenshot capture failed");
            Value r = Ok();
            r.Set("width", Value::Int(g_shot.width));
            r.Set("height", Value::Int(g_shot.height));
            if (!g_shot.path.empty()) r.Set("path", Value::Str(g_shot.path));
            if (includeData && !g_shot.png.empty())
                r.Set("png_base64", Value::Str(auto_b64::Encode(g_shot.png.data(), g_shot.png.size())));
            r.Set("bytes", Value::Int(int64_t(g_shot.png.size())));
            return r;
        }
    }

    if (cmd == "get_race_state")
        return BuildRaceStateJson();

    if (cmd == "set_car_control")
    {
        const int car = int(req.GetInt("car", 0));
        if (car < 0 || car >= kMaxCars) return Error("car index out of range");
        std::lock_guard lk(g_carCtl.m);
        auto& s = g_carCtl.slots[car];
        const bool active = req.GetBool("active", true);
        s.directActive = active;
        s.direct.active = active ? 1 : 0;
        if (active)
        {
            if (req.Has("steer")) s.direct.steer = std::clamp(float(req.GetNum("steer", 0.0)), -1.0f, 1.0f);
            if (req.Has("throttle")) s.direct.throttle = std::clamp(float(req.GetNum("throttle", 0.0)), 0.0f, 1.0f);
            if (req.Has("brake")) s.direct.brake = std::clamp(float(req.GetNum("brake", 0.0)), 0.0f, 1.0f);
            if (req.Has("handbrake")) s.direct.handbrake = std::clamp(float(req.GetNum("handbrake", 0.0)), 0.0f, 1.0f);
            if (req.Has("boost")) s.direct.boost = req.GetBool("boost", false) ? 1 : 0;
            if (req.Has("gear")) { s.direct.set_gear = 1; s.direct.gear = int(req.GetInt("gear", 1)); }
            else if (req.GetBool("clear_gear", false)) s.direct.set_gear = 0;
            if (req.GetBool("clear_spline", true)) { s.spline.Clear(); s.hasSplineOut = false; }
        }
        return Ok();
    }

    if (cmd == "set_spline")
    {
        const int car = int(req.GetInt("car", 0));
        if (car < 0 || car >= kMaxCars) return Error("car index out of range");
        const Value* ptsV = req.Find("points");
        if (!ptsV || !ptsV->IsArr() || ptsV->arr.size() < 2)
            return Error("'points' must be an array of at least 2 waypoints");
        std::vector<auto_spline::Waypoint> wps;
        wps.reserve(ptsV->arr.size());
        for (const Value& p : ptsV->arr)
        {
            auto_spline::Waypoint w{};
            if (p.IsArr() && p.arr.size() >= 2)
            {
                w.x = float(p.arr[0].n);
                if (p.arr.size() == 2) { w.z = float(p.arr[1].n); }
                else
                {
                    w.y = float(p.arr[1].n);
                    w.z = float(p.arr[2].n);
                    if (p.arr.size() >= 4) { w.speed = float(p.arr[3].n); w.has_speed = true; }
                }
            }
            else if (p.IsObj())
            {
                w.x = float(p.GetNum("x", 0.0));
                w.y = float(p.GetNum("y", 0.0));
                w.z = float(p.GetNum("z", 0.0));
                if (p.Has("speed")) { w.speed = float(p.GetNum("speed", 0.0)); w.has_speed = true; }
            }
            else
                return Error("each waypoint must be [x,y,z(,speed)] or {x,y,z,speed?}");
            wps.push_back(w);
        }
        auto_spline::Config cfg;
        if (req.Has("loop")) cfg.loop = req.GetBool("loop", true);
        if (req.Has("lookahead_min")) cfg.lookahead_min = float(req.GetNum("lookahead_min", cfg.lookahead_min));
        if (req.Has("lookahead_gain")) cfg.lookahead_gain = float(req.GetNum("lookahead_gain", cfg.lookahead_gain));
        if (req.Has("lookahead_max")) cfg.lookahead_max = float(req.GetNum("lookahead_max", cfg.lookahead_max));
        if (req.Has("wheelbase")) cfg.wheelbase = float(req.GetNum("wheelbase", cfg.wheelbase));
        if (req.Has("max_steer_rad")) cfg.max_steer_rad = float(req.GetNum("max_steer_rad", cfg.max_steer_rad));
        if (req.Has("k_stanley")) cfg.k_stanley = float(req.GetNum("k_stanley", cfg.k_stanley));
        if (req.Has("stanley_weight")) cfg.stanley_weight = float(req.GetNum("stanley_weight", cfg.stanley_weight));
        if (req.Has("max_speed")) cfg.max_speed = float(req.GetNum("max_speed", cfg.max_speed));
        if (req.Has("min_speed")) cfg.min_speed = float(req.GetNum("min_speed", cfg.min_speed));
        if (req.Has("max_lat_accel")) cfg.max_lat_accel = float(req.GetNum("max_lat_accel", cfg.max_lat_accel));
        if (req.Has("max_brake_decel")) cfg.max_brake_decel = float(req.GetNum("max_brake_decel", cfg.max_brake_decel));
        if (req.Has("kp_throttle")) cfg.kp_throttle = float(req.GetNum("kp_throttle", cfg.kp_throttle));
        if (req.Has("kp_brake")) cfg.kp_brake = float(req.GetNum("kp_brake", cfg.kp_brake));
        if (req.Has("stop_at_end")) cfg.stop_at_end = req.GetBool("stop_at_end", cfg.stop_at_end);

        {
            std::lock_guard lk(g_carCtl.m);
            auto& s = g_carCtl.slots[car];
            s.directActive = false;
            s.spline.SetPath(std::move(wps), cfg);
            s.hasSplineOut = false;
        }
        Value r = Ok();
        r.Set("car", Value::Int(car));
        r.Set("waypoints", Value::Int(int64_t(ptsV->arr.size())));
        return r;
    }

    if (cmd == "clear_spline")
    {
        const int car = int(req.GetInt("car", -1));
        std::lock_guard lk(g_carCtl.m);
        if (car < 0)
        {
            for (auto& s : g_carCtl.slots) { s.spline.Clear(); s.hasSplineOut = false; }
        }
        else if (car < kMaxCars)
        {
            g_carCtl.slots[car].spline.Clear();
            g_carCtl.slots[car].hasSplineOut = false;
        }
        else
            return Error("car index out of range");
        return Ok();
    }

    if (cmd == "teleport_car")
    {
        const int car = int(req.GetInt("car", 0));
        if (car < 0 || car >= kMaxCars) return Error("car index out of range");
        Gt4AutoTeleportCmd tc{};
        tc.car = car;
        if (req.Has("distance"))
        {
            tc.by_track = 1;
            tc.distance = float(req.GetNum("distance", 0.0));
            tc.lane = int(req.GetInt("lane", -1));
            tc.lateral = float(req.GetNum("lateral_offset", 0.0));
        }
        else
        {
            tc.by_track = 0;
            if (const Value* pos = req.Find("pos"); pos && pos->IsArr() && pos->arr.size() >= 3)
            {
                tc.x = float(pos->arr[0].n);
                tc.y = float(pos->arr[1].n);
                tc.z = float(pos->arr[2].n);
            }
            else
            {
                tc.x = float(req.GetNum("x", 0.0));
                tc.y = float(req.GetNum("y", 0.0));
                tc.z = float(req.GetNum("z", 0.0));
            }
            tc.heading = float(req.GetNum("heading", 0.0));
        }
        if (req.Has("speed")) { tc.set_speed = 1; tc.speed = float(req.GetNum("speed", 0.0)); }
        if (req.Has("lap")) { tc.set_lap = 1; tc.lap = int(req.GetInt("lap", 1)); }
        tc.sync_sector = req.GetBool("sync_sector", true) ? 1 : 0;
        tc.skip_countdown = req.GetBool("skip_countdown", true) ? 1 : 0;

        const int timeoutMs = int(std::clamp<int64_t>(req.GetInt("timeout_ms", 5000), 100, 30000));
        std::unique_lock lk(g_cmd.m);
        g_cmd.teleport = tc;
        g_cmd.teleportDone = false;
        g_cmd.teleportOk = false;
        g_cmd.teleportMsg.clear();
        g_cmd.hasTeleport = true;
        // If paused inside race gate, wake the gate to process queued commands without advancing physics.
        g_race.cvGate.notify_all();
        if (!g_cmd.cv.wait_for(lk, std::chrono::milliseconds(timeoutMs), [] { return g_cmd.teleportDone; }))
        {
            g_cmd.hasTeleport = false;
            return Error("teleport_car timed out (is a race running?)");
        }
        if (!g_cmd.teleportOk)
            return Error(g_cmd.teleportMsg.empty() ? "teleport_car failed" : g_cmd.teleportMsg);
        return Ok();
    }

    if (cmd == "set_car_ai")
    {
        const int car = int(req.GetInt("car", 0));
        if (car < 0 || car >= kMaxCars) return Error("car index out of range");
        Gt4AutoAiCmd ac{};
        ac.car = car;
        if (const Value* m = req.Find("mode"))
        {
            ac.set_mode = 1;
            if (m->IsStr())
            {
                if (m->s == "human") ac.driver_mode = 0;
                else if (m->s == "bspec") ac.driver_mode = 1;
                else if (m->s == "ai") ac.driver_mode = 2;
                else return Error("unknown mode (expected human, bspec, ai)");
            }
            else
                ac.driver_mode = int(m->n);
        }
        if (req.Has("lane")) { ac.set_lane = 1; ac.lane = int(req.GetInt("lane", -1)); }
        if (req.Has("bspec_cmd"))
        {
            ac.send_bspec = 1;
            ac.bspec_cmd = int(req.GetInt("bspec_cmd", 0));
            ac.bspec_arg = int(req.GetInt("bspec_arg", 0));
        }
        const int timeoutMs = int(std::clamp<int64_t>(req.GetInt("timeout_ms", 5000), 100, 30000));
        std::unique_lock lk(g_cmd.m);
        g_cmd.ai = ac;
        g_cmd.aiDone = false;
        g_cmd.aiOk = false;
        g_cmd.aiMsg.clear();
        g_cmd.hasAi = true;
        g_race.cvGate.notify_all();
        if (!g_cmd.cv.wait_for(lk, std::chrono::milliseconds(timeoutMs), [] { return g_cmd.aiDone; }))
        {
            g_cmd.hasAi = false;
            return Error("set_car_ai timed out (is a race running?)");
        }
        if (!g_cmd.aiOk)
            return Error(g_cmd.aiMsg.empty() ? "set_car_ai failed" : g_cmd.aiMsg);
        return Ok();
    }

    if (cmd == "sample_course_spline")
    {
        const int lane = int(req.GetInt("lane", -1));
        const float stepM = std::clamp(float(req.GetNum("step_m", 10.0)), 1.0f, 200.0f);
        const int timeoutMs = int(std::clamp<int64_t>(req.GetInt("timeout_ms", 5000), 100, 30000));
        std::unique_lock lk(g_cmd.m);
        const uint64_t id = g_cmd.nextId++;
        g_cmd.sample = { id, lane, stepM };
        g_cmd.sampleDone = false;
        g_cmd.sampleOk = false;
        g_cmd.samplePts.clear();
        g_cmd.hasSample = true;
        g_race.cvGate.notify_all();
        if (!g_cmd.cv.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&] { return g_cmd.sampleDone && g_cmd.sample.id == id; }))
        {
            g_cmd.hasSample = false;
            return Error("sample_course_spline timed out (is a race running?)");
        }
        if (!g_cmd.sampleOk)
            return Error("sample_course_spline failed");
        Value r = Ok();
        r.Set("course_length", Value::Num(g_cmd.sampleCourseLen));
        r.Set("lane", Value::Int(lane));
        Value arr = Value::Array();
        for (const auto& p : g_cmd.samplePts)
        {
            Value po = Value::Object();
            po.Set("d", Value::Num(p.d));
            po.Set("x", Value::Num(p.x));
            po.Set("y", Value::Num(p.y));
            po.Set("z", Value::Num(p.z));
            po.Set("heading", Value::Num(p.heading));
            po.Set("point_id", Value::Int(p.point_id));
            arr.Push(std::move(po));
        }
        r.Set("points", std::move(arr));
        return r;
    }

    if (cmd == "save_snapshot" || cmd == "load_snapshot")
    {
        const std::string slot = req.GetStr("slot", "default");
        const int timeoutMs = int(std::clamp<int64_t>(req.GetInt("timeout_ms", 5000), 100, 30000));
        std::unique_lock lk(g_cmd.m);
        const uint64_t id = g_cmd.nextId++;
        g_cmd.snap.id = id;
        g_cmd.snap.save = (cmd == "save_snapshot") ? 1 : 0;
        snprintf(g_cmd.snap.slot, sizeof g_cmd.snap.slot, "%s", slot.c_str());
        g_cmd.snapDone = false;
        g_cmd.snapOk = false;
        g_cmd.snapMsg.clear();
        g_cmd.hasSnap = true;
        g_race.cvGate.notify_all();
        if (!g_cmd.cv.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&] { return g_cmd.snapDone && g_cmd.snap.id == id; }))
        {
            g_cmd.hasSnap = false;
            return Error(cmd + " timed out (is a race running?)");
        }
        if (!g_cmd.snapOk)
            return Error(g_cmd.snapMsg.empty() ? (cmd + " failed") : g_cmd.snapMsg);
        Value r = Ok();
        r.Set("slot", Value::Str(slot));
        return r;
    }

    if (cmd == "skip_countdown")
    {
        const int timeoutMs = int(std::clamp<int64_t>(req.GetInt("timeout_ms", 5000), 100, 30000));
        std::unique_lock lk(g_cmd.m);
        g_cmd.skipCountdownDone = false;
        g_cmd.skipCountdownOk = false;
        g_cmd.hasSkipCountdown = true;
        g_race.cvGate.notify_all();
        if (!g_cmd.cv.wait_for(lk, std::chrono::milliseconds(timeoutMs), [] { return g_cmd.skipCountdownDone; }))
        {
            g_cmd.hasSkipCountdown = false;
            return Error("skip_countdown timed out (is a race running?)");
        }
        return g_cmd.skipCountdownOk ? Ok() : Error("skip_countdown failed");
    }

    if (cmd == "pause")
    {
        const int timeoutMs = int(std::clamp<int64_t>(req.GetInt("timeout_ms", 3000), 50, 30000));
        std::unique_lock lk(g_race.m);
        g_race.paused = true;
        g_race.stepBudget = 0;
        const bool live = g_race.inRace && (GetTickCount64() - g_race.lastPublishMs < 2000);
        if (live && !g_race.waitingInGate)
        {
            g_race.cvGateEntered.wait_for(lk, std::chrono::milliseconds(timeoutMs),
                                          [] { return g_race.waitingInGate || !g_race.inRace; });
        }
        Value r = Ok();
        r.Set("paused", Value::Bool(true));
        r.Set("in_gate", Value::Bool(g_race.waitingInGate));
        r.Set("race_step", Value::Int(g_race.stepSerial));
        return r;
    }

    if (cmd == "resume")
    {
        std::lock_guard lk(g_race.m);
        g_race.paused = false;
        g_race.stepBudget = 0;
        g_race.cvGate.notify_all();
        Value r = Ok();
        r.Set("paused", Value::Bool(false));
        r.Set("race_step", Value::Int(g_race.stepSerial));
        return r;
    }

    if (cmd == "step")
    {
        const int frames = int(std::clamp<int64_t>(req.GetInt("frames", 1), 1, 6000));
        const int timeoutMs = int(std::clamp<int64_t>(req.GetInt("timeout_ms", 15000), 100, 120000));
        unsigned targetStep = 0;
        {
            std::unique_lock lk(g_race.m);
            g_race.paused = true;
            targetStep = g_race.stepSerial + unsigned(frames);
            g_race.stepBudget += frames;
            g_race.cvGate.notify_all();
            if (!g_race.cvStepDone.wait_for(lk, std::chrono::milliseconds(timeoutMs),
                                            [&] { return g_race.stepSerial >= targetStep && g_race.stepBudget == 0; }))
                return Error("step timed out waiting for race frames");
        }
        if (req.GetBool("include_state", false))
            return BuildRaceStateJson();
        Value r = Ok();
        r.Set("race_step", Value::Int(targetStep));
        return r;
    }

    if (cmd == "set_camera")
    {
        const Value* eye = req.Find("eye");
        const Value* target = req.Find("target");
        if (!eye || !eye->IsArr() || eye->arr.size() < 3 || !target || !target->IsArr() || target->arr.size() < 3)
            return Error("set_camera requires eye:[x,y,z] and target:[x,y,z]");
        std::lock_guard lk(g_cam.m);
        for (int k = 0; k < 3; k++)
        {
            g_cam.eye[k] = eye->arr[k].n;
            g_cam.target[k] = target->arr[k].n;
        }
        if (const Value* up = req.Find("up"); up && up->IsArr() && up->arr.size() >= 3)
            for (int k = 0; k < 3; k++) g_cam.up[k] = up->arr[k].n;
        else
            g_cam.up[0] = 0.0, g_cam.up[1] = 1.0, g_cam.up[2] = 0.0;
        g_cam.fov = req.GetNum("fov", 0.0);
        g_cam.active = true;
        return Ok();
    }

    if (cmd == "clear_camera")
    {
        std::lock_guard lk(g_cam.m);
        g_cam.active = false;
        g_cam.fov = 0.0;
        return Ok();
    }

    if (cmd == "launch_race")
    {
        host::DirectRaceSpec spec;
        if (!ParseDirectRaceSpec(req, spec))
            return Error("invalid launch_race spec");
        {
            std::lock_guard lk(g_direct.m);
            EnsureDirectRaceEnvLoadedLocked();
            g_direct.queue.push_back(spec);
        }
        // If currently in a race (and paused, unpause it), request clean exit so main loop re-enters func_0010B290.
        if (req.GetBool("exit_current", true))
        {
            {
                std::lock_guard lk(g_race.m);
                if (g_race.paused) { g_race.paused = false; g_race.cvGate.notify_all(); }
            }
            g_raceExitPending.store(true);
        }
        Value r = Ok();
        r.Set("course", Value::Str(spec.course));
        r.Set("car", Value::Str(spec.car));
        return r;
    }

    if (cmd == "read_mem")
    {
        const uint64_t addr = uint64_t(req.GetInt("addr", 0));
        const uint64_t size = uint64_t(req.GetInt("size", 4));
        const uint64_t limit = hal::GuestRamSize();
        if (addr < hal::kRamFirst || size == 0 || size > 65536 || addr + size > limit)
            return Error("address/size out of mapped guest RAM bounds");
        const uint8_t* p = hal::Ptr(uint32_t(addr));
        Value r = Ok();
        r.Set("addr", Value::Int(int64_t(addr)));
        r.Set("size", Value::Int(int64_t(size)));
        r.Set("data_base64", Value::Str(auto_b64::Encode(p, size_t(size))));
        if (size == 4)
        {
            uint32_t u = 0; float f = 0;
            memcpy(&u, p, 4); memcpy(&f, p, 4);
            r.Set("u32", Value::Int(u));
            r.Set("f32", Value::Num(f));
        }
        return r;
    }

    if (cmd == "write_mem")
    {
        const uint64_t addr = uint64_t(req.GetInt("addr", 0));
        std::vector<uint8_t> bytes;
        if (req.Has("data_base64"))
        {
            if (!auto_b64::Decode(req.GetStr("data_base64"), bytes))
                return Error("invalid data_base64");
        }
        else if (req.Has("u32"))
        {
            uint32_t u = uint32_t(req.GetInt("u32", 0));
            bytes.resize(4); memcpy(bytes.data(), &u, 4);
        }
        else if (req.Has("f32"))
        {
            float f = float(req.GetNum("f32", 0.0));
            bytes.resize(4); memcpy(bytes.data(), &f, 4);
        }
        else
            return Error("provide data_base64, u32, or f32");
        const uint64_t limit = hal::GuestRamSize();
        if (addr < hal::kRamFirst || bytes.empty() || bytes.size() > 65536 || addr + bytes.size() > limit)
            return Error("address/size out of mapped guest RAM bounds");
        memcpy(hal::Ptr(uint32_t(addr)), bytes.data(), bytes.size());
        return Ok();
    }

    if (cmd == "get_logs")
    {
        const size_t n = size_t(std::clamp<int64_t>(req.GetInt("lines", 100), 1, 2000));
        const auto lines = LogTail(n);
        Value r = Ok();
        Value arr = Value::Array();
        for (const auto& l : lines) arr.Push(Value::Str(l));
        r.Set("lines", std::move(arr));
        return r;
    }

    if (cmd == "quit")
    {
        std::thread([] {
            Sleep(40);
            Log("auto: quit command received, exiting");
            LogFlush();
            TerminateProcess(GetCurrentProcess(), 0);
        }).detach();
        return Ok();
    }

    return Error("unknown command: " + cmd);
}

void SendAll(SOCKET s, const std::string& data)
{
    size_t sent = 0;
    while (sent < data.size())
    {
        int n = send(s, data.data() + sent, int(std::min<size_t>(data.size() - sent, 65536)), 0);
        if (n <= 0) break;
        sent += size_t(n);
    }
}

void ClientLoop(SOCKET client)
{
    int one = 1;
    setsockopt(client, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof one);
    std::string buf;
    char tmp[4096];
    for (;;)
    {
        int n = recv(client, tmp, sizeof tmp, 0);
        if (n <= 0) break;
        buf.append(tmp, size_t(n));
        for (;;)
        {
            const size_t nl = buf.find('\n');
            if (nl == std::string::npos) break;
            std::string line = buf.substr(0, nl);
            buf.erase(0, nl + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty()) continue;

            Value req;
            std::string err;
            Value resp;
            if (!auto_json::Parse(line, req, &err))
                resp = Error("JSON parse error: " + err);
            else
            {
                resp = HandleCommand(req);
                if (const Value* id = req.Find("id"))
                    resp.Set("id", *id);
            }
            std::string wire = auto_json::Dump(resp);
            wire.push_back('\n');
            SendAll(client, wire);
        }
    }
    closesocket(client);
}

void ServerThread(SOCKET listenSock)
{
    for (;;)
    {
        SOCKET c = accept(listenSock, nullptr, nullptr);
        if (c == INVALID_SOCKET)
        {
            Sleep(50);
            continue;
        }
        std::thread(ClientLoop, c).detach();
    }
}

} // namespace

namespace host
{

void AutomationStart()
{
    {
        std::lock_guard lk(g_direct.m);
        EnsureDirectRaceEnvLoadedLocked();
    }
    const char* portEnv = getenv("GT4_CONTROL_PORT");
    if (!portEnv || !*portEnv)
        return;
    const int wantPort = atoi(portEnv);
    if (wantPort < 0 || wantPort > 65535)
    {
        Log("auto: invalid GT4_CONTROL_PORT '%s'", portEnv);
        return;
    }
    if (const char* aw = getenv("GT4_AUTO_WHEEL"); aw && atoi(aw) != 0)
    {
        std::lock_guard lk(g_wheel.m);
        g_wheel.present = true;
    }

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
    {
        Log("auto: WSAStartup failed");
        return;
    }
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET)
    {
        Log("auto: socket() failed (%d)", WSAGetLastError());
        return;
    }
    int reuse = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof reuse);

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(uint16_t(wantPort));
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0 || listen(s, 8) != 0)
    {
        Log("auto: bind/listen on 127.0.0.1:%d failed (%d)", wantPort, WSAGetLastError());
        closesocket(s);
        return;
    }
    int len = sizeof addr;
    getsockname(s, reinterpret_cast<sockaddr*>(&addr), &len);
    const uint16_t bound = ntohs(addr.sin_port);
    g_port.store(bound);
    g_active.store(true);
    Log("auto: control server listening on 127.0.0.1:%u", unsigned(bound));
    if (const char* pf = getenv("GT4_CONTROL_PORT_FILE"); pf && *pf)
    {
        char buf[32];
        int n = snprintf(buf, sizeof buf, "%u\n", unsigned(bound));
        WriteFileAllWin32(pf, buf, size_t(n));
    }
    std::thread(ServerThread, s).detach();
}

bool AutomationActive() { return g_active.load(std::memory_order_relaxed); }
uint16_t AutomationPort() { return g_port.load(std::memory_order_relaxed); }

bool AutomationPadOverride(uint16_t& buttons, uint8_t sticks[4], uint8_t& l2, uint8_t& r2, bool& replace)
{
    if (!AutomationActive()) return false;
    std::lock_guard lk(g_pad.m);
    if (!g_pad.active) return false;
    if (g_pad.expireAt >= 0.0 && hal::GameSeconds() >= g_pad.expireAt)
    {
        g_pad.active = false;
        return false;
    }
    if (g_pad.expireFrames == 0)
    {
        g_pad.active = false;
        return false;
    }
    if (g_pad.expireFrames > 0) g_pad.expireFrames--;
    buttons = g_pad.buttons;
    memcpy(sticks, g_pad.sticks, 4);
    l2 = g_pad.l2;
    r2 = g_pad.r2;
    replace = g_pad.replace;
    return true;
}

int AutomationTakeChar()
{
    if (!AutomationActive()) return 0;
    std::lock_guard lk(g_pad.m);
    if (g_pad.chars.empty()) return 0;
    int ch = g_pad.chars.front();
    g_pad.chars.pop_front();
    return ch;
}

bool AutomationMouseOverride(bool& active, float& u, float& v, uint32_t& moveSeq, unsigned& buttons)
{
    if (!AutomationActive()) return false;
    std::lock_guard lk(g_mouse.m);
    if (!g_mouse.active) return false;
    if (g_mouse.clickExpireAt >= 0.0 && hal::GameSeconds() >= g_mouse.clickExpireAt)
    {
        g_mouse.buttons = 0;
        g_mouse.clickExpireAt = -1.0;
    }
    active = true;
    u = g_mouse.u;
    v = g_mouse.v;
    moveSeq = g_mouse.moveSeq;
    buttons = g_mouse.buttons;
    return true;
}

bool AutomationWheelPresent()
{
    if (!AutomationActive()) return false;
    std::lock_guard lk(g_wheel.m);
    return g_wheel.present || g_wheel.active;
}

bool AutomationWheelOverride(float& steer, float& throttle, float& brake, float& handbrake,
                             int& gear, uint32_t& buttons, uint8_t& hat)
{
    if (!AutomationActive()) return false;
    std::lock_guard lk(g_wheel.m);
    if (!g_wheel.active) return false;
    steer = g_wheel.steer;
    throttle = g_wheel.throttle;
    brake = g_wheel.brake;
    handbrake = g_wheel.handbrake;
    gear = g_wheel.gear;
    buttons = g_wheel.buttons;
    hat = g_wheel.hat;
    return true;
}

double AutomationSpeedOverride(double fallback)
{
    const double sp = g_speedOverride.load(std::memory_order_relaxed);
    return sp > 0.0 ? sp : fallback;
}

bool AutomationTakeShotReq(AutoShotReq& out)
{
    if (!AutomationActive()) return false;
    std::lock_guard lk(g_shot.m);
    if (!g_shot.pending) return false;
    out = g_shot.req;
    g_shot.pending = false;
    return true;
}

void AutomationFinishShot(uint64_t id, bool ok, uint32_t width, uint32_t height,
                          const std::vector<uint8_t>& rgba, const std::string& path)
{
    std::vector<uint8_t> png;
    if (ok && width > 0 && height > 0 && rgba.size() >= size_t(width) * height * 4)
    {
        png = EncodePng(width, height, rgba);
        if (!path.empty())
            ok = WriteFileAllWin32(path, png.data(), png.size());
    }
    {
        std::lock_guard lk(g_shot.m);
        if (g_shot.req.id == id)
        {
            g_shot.ok = ok;
            g_shot.width = width;
            g_shot.height = height;
            g_shot.path = path;
            g_shot.png = std::move(png);
            g_shot.done = true;
        }
    }
    g_shot.cv.notify_all();
}

bool AutomationCameraActive()
{
    if (!AutomationActive()) return false;
    std::lock_guard lk(g_cam.m);
    return g_cam.active;
}

// Rewrites GT4's row-vector world-to-camera matrix m[16] to place the camera at eye looking at target.
// Preserves GT4's column lengths and camera-axis handedness (matching chase_camera.cpp::PutView).
bool AutomationCameraView(float m[16])
{
    if (!AutomationActive()) return false;
    double eye[3], target[3], upv[3];
    {
        std::lock_guard lk(g_cam.m);
        if (!g_cam.active) return false;
        memcpy(eye, g_cam.eye, sizeof eye);
        memcpy(target, g_cam.target, sizeof target);
        memcpy(upv, g_cam.up, sizeof upv);
    }
    auto dot = [](const double a[3], const double b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
    auto cross = [](const double a[3], const double b[3], double o[3]) {
        o[0] = a[1] * b[2] - a[2] * b[1];
        o[1] = a[2] * b[0] - a[0] * b[2];
        o[2] = a[0] * b[1] - a[1] * b[0];
    };
    auto unit = [&](double a[3]) {
        double n = std::sqrt(dot(a, a));
        if (n < 1e-9) return false;
        a[0] /= n; a[1] /= n; a[2] /= n;
        return true;
    };
    double dir[3] = { target[0] - eye[0], target[1] - eye[1], target[2] - eye[2] };
    if (!unit(dir)) return false;

    // Derive axis lengths and handedness from m (fallback to standard right-handed OpenGL/GT4: +X right, +Y up, -Z forward).
    double a[3][3], len[3];
    for (int j = 0; j < 3; j++)
        for (int i = 0; i < 3; i++)
            a[j][i] = m[i * 4 + j];
    for (int j = 0; j < 3; j++)
    {
        len[j] = std::sqrt(dot(a[j], a[j]));
        if (len[j] < 1e-6) len[j] = 1.0;
    }
    // In GT4 camera space, forward is -Z (look_camera.cpp:28), up is +Y, right is +X.
    double n2[3] = { -dir[0], -dir[1], -dir[2] };
    double u[3] = { upv[0] - dot(upv, dir) * dir[0], upv[1] - dot(upv, dir) * dir[1], upv[2] - dot(upv, dir) * dir[2] };
    if (!unit(u))
    {
        double alt[3] = { 0.0, 0.0, 1.0 };
        u[0] = alt[0] - dot(alt, dir) * dir[0];
        u[1] = alt[1] - dot(alt, dir) * dir[1];
        u[2] = alt[2] - dot(alt, dir) * dir[2];
        if (!unit(u)) return false;
    }
    double n1[3] = { u[0], u[1], u[2] };
    double n0[3];
    cross(n1, n2, n0);
    if (!unit(n0)) return false;
    const double* n[3] = { n0, n1, n2 };
    for (int j = 0; j < 3; j++)
    {
        for (int i = 0; i < 3; i++)
            m[i * 4 + j] = float(n[j][i] * len[j]);
        m[12 + j] = float(-dot(eye, n[j]) * len[j]);
    }
    m[3] = m[7] = m[11] = 0.0f;
    m[15] = 1.0f;
    return true;
}

bool AutomationCameraProj(float p[16])
{
    if (!AutomationActive()) return false;
    double fov = 0.0;
    {
        std::lock_guard lk(g_cam.m);
        if (!g_cam.active || g_cam.fov <= 0.0) return false;
        fov = std::clamp(g_cam.fov, 10.0, 150.0);
    }
    const double fy = std::fabs(double(p[5]));
    if (fy <= 1e-6) return false;
    const double k = 1.0 / (fy * std::tan(fov * kPi / 360.0));
    p[0] = float(p[0] * k); p[1] = float(p[1] * k);
    p[4] = float(p[4] * k); p[5] = float(p[5] * k);
    return true;
}

void AutomationNoteRaceStepMode(int mode, bool driving)
{
    g_raceStepMode.store(mode, std::memory_order_relaxed);
    g_driving.store(driving, std::memory_order_relaxed);
}

void AutomationNoteProject(const char* name)
{
    if (!name) return;
    std::lock_guard lk(g_ui.m);
    g_ui.projectName = name;
}

bool AutomationPopDirectRace(DirectRaceSpec& out)
{
    std::lock_guard lk(g_direct.m);
    EnsureDirectRaceEnvLoadedLocked();
    if (g_direct.queue.empty())
    {
        g_direct.hasCurrent = false;
        return false;
    }
    out = std::move(g_direct.queue.front());
    g_direct.queue.pop_front();
    g_direct.current = out;
    g_direct.hasCurrent = true;
    {
        std::lock_guard rlk(g_race.m);
        g_race.inRace = false;
        g_race.exitingRace = false;
        g_race.awaitingNewRace = true;
    }
    if (out.skipCountdown)
    {
        std::lock_guard clk(g_cmd.m);
        g_cmd.hasSkipCountdown = true;
        g_cmd.skipCountdownDone = false;
    }
    return true;
}

int AutomationDirectRaceLaps()
{
    std::lock_guard lk(g_direct.m);
    return g_direct.hasCurrent ? g_direct.current.laps : 0;
}

int AutomationDirectRaceStartType()
{
    std::lock_guard lk(g_direct.m);
    return g_direct.hasCurrent ? g_direct.current.startType : -1;
}

int AutomationDirectRaceGridCars()
{
    std::lock_guard lk(g_direct.m);
    return g_direct.hasCurrent ? g_direct.current.gridCars : 0;
}

bool AutomationHasQueuedDirectRace()
{
    std::lock_guard lk(g_direct.m);
    EnsureDirectRaceEnvLoadedLocked();
    return !g_direct.queue.empty();
}

} // namespace host

// ===================================================================================================
// C ABI bridges called from game-side code (GT4_GAME_ABI = sysv_abi on x64)
// ===================================================================================================

extern "C" int GT4_GAME_ABI gt4_auto_active(void)
{
    return host::AutomationActive() ? 1 : 0;
}

extern "C" int GT4_GAME_ABI gt4_auto_race_gate_wait(unsigned step_serial)
{
    (void)step_serial;
    if (!host::AutomationActive()) return 1;
    std::unique_lock lk(g_race.m);
    if (!g_race.paused || g_race.stepBudget > 0) return 1;

    auto hasPendingCmd = []() {
        std::lock_guard ck(g_cmd.m);
        return g_cmd.hasSkipCountdown || g_cmd.hasTeleport || g_cmd.hasAi ||
               g_cmd.hasSample || g_cmd.hasSnap || g_raceExitPending.load();
    };
    if (hasPendingCmd()) return 0;

    g_race.waitingInGate = true;
    g_race.cvGateEntered.notify_all();
    hal::ClockWaitBegin();
    g_race.cvGate.wait(lk, [&] {
        return !g_race.paused || g_race.stepBudget > 0 || hasPendingCmd();
    });
    hal::ClockWaitEnd();
    g_race.waitingInGate = false;
    return (!g_race.paused || g_race.stepBudget > 0) ? 1 : 0;
}

extern "C" void GT4_GAME_ABI gt4_auto_race_gate_end(unsigned step_serial)
{
    if (!host::AutomationActive()) return;
    bool notify = false;
    {
        std::lock_guard lk(g_race.m);
        g_race.stepSerial = step_serial;
        if (g_race.paused && g_race.stepBudget > 0)
        {
            g_race.stepBudget--;
            if (g_race.stepBudget == 0) notify = true;
        }
    }
    if (notify) g_race.cvStepDone.notify_all();
}

extern "C" void GT4_GAME_ABI gt4_auto_publish_race(unsigned step_serial, unsigned race_clock_ms, int run_mode,
                                                   int countdown, float course_length, int car_count, const Gt4AutoCarState* cars)
{
    if (!host::AutomationActive()) return;
    std::lock_guard lk(g_race.m);
    if (g_race.exitingRace)
    {
        if (step_serial >= g_race.stepSerial)
            return; // Ignore trailing frames of the race currently tearing down
        g_race.exitingRace = false;
        g_race.awaitingNewRace = true;
    }
    const bool restarted = g_race.awaitingNewRace || !g_race.inRace ||
                           (step_serial < g_race.stepSerial) ||
                           (GetTickCount64() - g_race.lastPublishMs > 3000 && !g_race.paused);
    if (restarted)
    {
        g_race.raceGen++;
        g_race.awaitingNewRace = false;
    }
    g_race.inRace = true;
    g_race.stepSerial = step_serial;
    g_race.raceClockMs = race_clock_ms;
    g_race.runMode = run_mode;
    g_race.countdown = countdown;
    g_race.courseLength = course_length;
    g_race.carCount = std::clamp(car_count, 0, kMaxCars);
    g_race.lastPublishMs = GetTickCount64();
    if (cars && g_race.carCount > 0)
        memcpy(g_race.cars.data(), cars, size_t(g_race.carCount) * sizeof(Gt4AutoCarState));
}

extern "C" int GT4_GAME_ABI gt4_auto_take_skip_countdown(void)
{
    if (!host::AutomationActive()) return 0;
    std::lock_guard lk(g_cmd.m);
    if (!g_cmd.hasSkipCountdown) return 0;
    g_cmd.hasSkipCountdown = false;
    return 1;
}

extern "C" void GT4_GAME_ABI gt4_auto_finish_skip_countdown(int ok)
{
    {
        std::lock_guard lk(g_cmd.m);
        g_cmd.skipCountdownOk = ok != 0;
        g_cmd.skipCountdownDone = true;
    }
    g_cmd.cv.notify_all();
}

extern "C" int GT4_GAME_ABI gt4_auto_take_teleport(Gt4AutoTeleportCmd* out)
{
    if (!host::AutomationActive() || !out) return 0;
    std::lock_guard lk(g_cmd.m);
    if (!g_cmd.hasTeleport) return 0;
    *out = g_cmd.teleport;
    g_cmd.hasTeleport = false;
    return 1;
}

extern "C" void GT4_GAME_ABI gt4_auto_finish_teleport(int ok, const char* msg)
{
    {
        std::lock_guard lk(g_cmd.m);
        g_cmd.teleportOk = ok != 0;
        g_cmd.teleportMsg = msg ? msg : "";
        g_cmd.teleportDone = true;
    }
    g_cmd.cv.notify_all();
}

extern "C" int GT4_GAME_ABI gt4_auto_take_ai(Gt4AutoAiCmd* out)
{
    if (!host::AutomationActive() || !out) return 0;
    std::lock_guard lk(g_cmd.m);
    if (!g_cmd.hasAi) return 0;
    *out = g_cmd.ai;
    g_cmd.hasAi = false;
    return 1;
}

extern "C" void GT4_GAME_ABI gt4_auto_finish_ai(int ok, const char* msg)
{
    {
        std::lock_guard lk(g_cmd.m);
        g_cmd.aiOk = ok != 0;
        g_cmd.aiMsg = msg ? msg : "";
        g_cmd.aiDone = true;
    }
    g_cmd.cv.notify_all();
}

extern "C" int GT4_GAME_ABI gt4_auto_take_course_sample(Gt4AutoCourseSampleReq* out)
{
    if (!host::AutomationActive() || !out) return 0;
    std::lock_guard lk(g_cmd.m);
    if (!g_cmd.hasSample) return 0;
    *out = g_cmd.sample;
    g_cmd.hasSample = false;
    return 1;
}

extern "C" void GT4_GAME_ABI gt4_auto_finish_course_sample(uint64_t id, int ok, float course_length,
                                                           int count, const Gt4AutoCoursePoint* pts)
{
    {
        std::lock_guard lk(g_cmd.m);
        if (g_cmd.sample.id == id)
        {
            g_cmd.sampleOk = ok != 0;
            g_cmd.sampleCourseLen = course_length;
            g_cmd.samplePts.clear();
            if (ok && pts && count > 0)
                g_cmd.samplePts.assign(pts, pts + count);
            g_cmd.sampleDone = true;
        }
    }
    g_cmd.cv.notify_all();
}

extern "C" int GT4_GAME_ABI gt4_auto_take_snapshot(Gt4AutoSnapshotCmd* out)
{
    if (!host::AutomationActive() || !out) return 0;
    std::lock_guard lk(g_cmd.m);
    if (!g_cmd.hasSnap) return 0;
    *out = g_cmd.snap;
    g_cmd.hasSnap = false;
    return 1;
}

extern "C" void GT4_GAME_ABI gt4_auto_save_snapshot_data(uint64_t id, const char* slot,
                                                         const void* cond, unsigned cond_size,
                                                         const void* ext, unsigned ext_size)
{
    {
        std::lock_guard lk(g_cmd.m);
        PendingCmd::SnapBlob blob;
        if (cond && cond_size)
            blob.cond.assign(static_cast<const uint8_t*>(cond), static_cast<const uint8_t*>(cond) + cond_size);
        if (ext && ext_size)
            blob.ext.assign(static_cast<const uint8_t*>(ext), static_cast<const uint8_t*>(ext) + ext_size);
        g_cmd.snapshots[slot ? slot : "default"] = std::move(blob);
        if (g_cmd.snap.id == id)
        {
            g_cmd.snapOk = true;
            g_cmd.snapMsg.clear();
            g_cmd.snapDone = true;
        }
    }
    g_cmd.cv.notify_all();
}

extern "C" int GT4_GAME_ABI gt4_auto_load_snapshot_data(uint64_t id, const char* slot,
                                                        void* cond, unsigned cond_size,
                                                        void* ext, unsigned ext_size)
{
    bool ok = false;
    {
        std::lock_guard lk(g_cmd.m);
        auto it = g_cmd.snapshots.find(slot ? slot : "default");
        if (it == g_cmd.snapshots.end())
        {
            if (g_cmd.snap.id == id) { g_cmd.snapOk = false; g_cmd.snapMsg = "snapshot slot not found"; g_cmd.snapDone = true; }
        }
        else if (it->second.cond.size() != cond_size)
        {
            if (g_cmd.snap.id == id) { g_cmd.snapOk = false; g_cmd.snapMsg = "snapshot conductor size mismatch"; g_cmd.snapDone = true; }
        }
        else
        {
            if (cond && cond_size) memcpy(cond, it->second.cond.data(), cond_size);
            if (ext && ext_size && it->second.ext.size() == ext_size)
                memcpy(ext, it->second.ext.data(), ext_size);
            ok = true;
            if (g_cmd.snap.id == id) { g_cmd.snapOk = true; g_cmd.snapMsg.clear(); g_cmd.snapDone = true; }
        }
    }
    g_cmd.cv.notify_all();
    return ok ? 1 : 0;
}

extern "C" int GT4_GAME_ABI gt4_auto_take_race_exit(void)
{
    if (!g_raceExitPending.exchange(false))
        return 0;
    std::lock_guard lk(g_race.m);
    g_race.inRace = false;
    g_race.exitingRace = true;
    g_race.cvGateEntered.notify_all();
    return 1;
}

extern "C" int GT4_GAME_ABI gt4_auto_car_control(int car_index, float x, float y, float z,
                                                 float vx, float vy, float vz, float yaw, float speed,
                                                 Gt4AutoCarControl* out)
{
    if (!host::AutomationActive() || !out || car_index < 0 || car_index >= kMaxCars)
        return 0;
    std::lock_guard lk(g_carCtl.m);
    auto& slot = g_carCtl.slots[car_index];
    if (slot.spline.Active())
    {
        auto_spline::CarPose pose{ x, y, z, vx, vy, vz, yaw, speed };
        auto_spline::Output so = slot.spline.Step(pose);
        slot.lastSplineOut = so;
        slot.hasSplineOut = true;
        out->active = 1;
        out->steer = so.steer;
        out->throttle = so.throttle;
        out->brake = so.brake;
        out->handbrake = 0.0f;
        out->boost = 0;
        out->set_gear = 0;
        out->gear = 0;
        return 1;
    }
    if (slot.directActive)
    {
        *out = slot.direct;
        return 1;
    }
    return 0;
}

extern "C" void GT4_GAME_ABI gt4_auto_ui_begin_frame(uint32_t root_win, uint32_t focus_widget, uint32_t hover_widget,
                                                     float cursor_x, float cursor_y, int pointer_shown)
{
    if (!host::AutomationActive()) return;
    std::lock_guard lk(g_ui.m);
    g_ui.widgets.swap(g_ui.building);
    g_ui.building.clear();
    g_ui.rootWin = root_win;
    g_ui.focusWidget = focus_widget;
    g_ui.hoverWidget = hover_widget;
    g_ui.cursorX = cursor_x;
    g_ui.cursorY = cursor_y;
    g_ui.pointerShown = pointer_shown != 0;
    g_ui.uiAtMs = GetTickCount64();
}

extern "C" void GT4_GAME_ABI gt4_auto_ui_widget(uint32_t widget, uint32_t parent, uint32_t vtable,
                                                float x, float y, float w, float h,
                                                int visible, int enabled, int focused, const char* text)
{
    if (!host::AutomationActive()) return;
    std::lock_guard lk(g_ui.m);
    if (g_ui.building.size() >= 512) return;
    g_ui.building.push_back({ widget, parent, vtable, x, y, w, h, visible != 0, enabled != 0, focused != 0, text ? text : "" });
}

extern "C" void GT4_GAME_ABI gt4_auto_race_menu_begin(uint32_t item)
{
    if (!host::AutomationActive()) return;
    std::lock_guard lk(g_ui.m);
    g_ui.raceMenu.swap(g_ui.raceMenuBuilding);
    g_ui.raceMenuBuilding.clear();
    g_ui.raceMenuItem = item;
    g_ui.raceMenuAtMs = GetTickCount64();
}

extern "C" void GT4_GAME_ABI gt4_auto_race_menu_node(uint32_t node, float x, float y, int current)
{
    if (!host::AutomationActive()) return;
    std::lock_guard lk(g_ui.m);
    if (g_ui.raceMenuBuilding.size() >= 128) return;
    g_ui.raceMenuBuilding.push_back({ node, x, y, current != 0 });
}

extern "C" int GT4_GAME_ABI gt4_auto_ui_take_focus(uint32_t* out_widget)
{
    if (!host::AutomationActive() || !out_widget) return 0;
    std::lock_guard lk(g_ui.m);
    if (!g_ui.hasFocusReq) return 0;
    *out_widget = g_ui.focusReqWidget;
    g_ui.hasFocusReq = false;
    return 1;
}

extern "C" int GT4_GAME_ABI gt4_auto_direct_race_next(char* course, int cn, char* car, int carn,
                                                      char* race, int rn, char* mode, int mn,
                                                      int* camera, int* grid_cars, int* opp_count)
{
    host::DirectRaceSpec spec;
    if (!host::AutomationPopDirectRace(spec))
        return 0;
    if (course && cn > 0) snprintf(course, size_t(cn), "%s", spec.course.c_str());
    if (car && carn > 0) snprintf(car, size_t(carn), "%s", spec.car.c_str());
    if (race && rn > 0) snprintf(race, size_t(rn), "%s", spec.race.c_str());
    if (mode && mn > 0) snprintf(mode, size_t(mn), "%s", spec.mode.c_str());
    if (camera) *camera = spec.camera;
    if (grid_cars) *grid_cars = spec.gridCars;
    if (opp_count) *opp_count = int(spec.opponents.size());
    return 1;
}

extern "C" int GT4_GAME_ABI gt4_auto_direct_race_opponent(int index, char* out, int n)
{
    if (!out || n <= 0) return 0;
    std::lock_guard lk(g_direct.m);
    if (!g_direct.hasCurrent || index < 0 || size_t(index) >= g_direct.current.opponents.size())
        return 0;
    snprintf(out, size_t(n), "%s", g_direct.current.opponents[size_t(index)].c_str());
    return 1;
}

extern "C" int GT4_GAME_ABI gt4_auto_direct_race_laps(void) { return host::AutomationDirectRaceLaps(); }
extern "C" int GT4_GAME_ABI gt4_auto_direct_race_start_type(void) { return host::AutomationDirectRaceStartType(); }
extern "C" int GT4_GAME_ABI gt4_auto_direct_race_grid_cars(void) { return host::AutomationDirectRaceGridCars(); }
