// A steering wheel on the PC through DirectInput 8 (see wheel.h and docs/WHEELS.md). Every wheel maker's
// PC driver (Logitech, Thrustmaster, Fanatec, Simagic, Moza, Simucube, ...) presents its wheel this way,
// with force feedback through the HID PID effects; Wine and Proton do too.
//
// A thread opens the wheel named by gt4.ini (wheel = auto: the first wheel DirectInput lists with force
// feedback) and every other device wheel_bindings.ini names (separate pedals, a shifter, a handbrake,
// a button box), polls them about 500 times a second and keeps the latest sample for the game's reads
// (src/hal/iop_lgdev.cpp, the virtual Driving Force Pro). GT4's force effects (liblgdev descriptors: a
// constant force, a damper and a centring spring) are mapped onto DirectInput effects of the same kinds
// on the wheel and applied on this thread, so the game never waits for the wheel's driver.
//
// wheel_bindings.ini (beside gt4.ini; the launcher's Wheel tab writes it): "<target>=<source>,..." where
// a source is "<device>/<input>": the device as WheelList names it (vid and pid in hex, "#n" for the
// n-th of the same kind) or "keyboard", the input an axis (a0..a7: x y z rx ry rz s0 s1, "-" after it
// reversed), a button (b12), a hat direction (h0u, h0d, h0l, h0r) or a key (k<virtual key>). Several
// sources: any of them (the largest). A target left out keeps its default: the gt4.ini axes and the
// wheel's own buttons in the usual PC order (kDefaultButtons), unless that button is bound elsewhere.
//
// GT4_WHEEL_FAKE = "t:steer,throttle,brake;..." scripts a wheel instead (from t seconds after the first
// read; steer -1..1, pedals 0..1); its keyboard bindings still apply (GT4_INPUT's #KEY presses), for
// tests without one. GT4_WHEEL_FAKE_AXES = "t:x,y,z,rx,ry,rz,s0,s1;..." scripts a DirectInput wheel instead
// (its raw axes, -32768..32767, from t seconds after it is first read; here and in --wheel-watch), for
// tests of how the axes are read. GT4_WHEEL_TRACE=1 logs every effect update and every change of the inputs.
#define DIRECTINPUT_VERSION 0x0800
#include "hal/game_abi.h"
#include <windows.h>
#include <dinput.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "host/automation.h"
#include "host/log.h"
#include "host/presenter.h"
#include "host/settings.h"
#include "host/wheel.h"

bool gt4_scripted_key(int vk); // src/hal/iop_pad.cpp: GT4_INPUT's #KEY presses

namespace
{
using Clock = std::chrono::steady_clock;

// liblgdev effect types (the first byte of a descriptor), as GT4 creates them
constexpr int kConstant = 0, kSpring = 7, kDamper = 0x10;
constexpr int kMaxEffects = 32;

// ---- what can be bound (the names wheel_bindings.ini and the launcher use)
enum Target
{
    tSteer, tSteerLeft, tSteerRight, tThrottle, tBrake, tHandbrake,
    tGear1, tGear2, tGear3, tGear4, tGear5, tGear6, tGear7, tGearR,
    tCross, tSquare, tCircle, tTriangle, tStart, tSelect, tL1, tR1, tL2, tR2, tL3, tR3, tShiftDown, tShiftUp,
    tUp, tDown, tLeft, tRight,
    tCount
};
const char* const kTargetNames[tCount] = {
    "steer", "steerleft", "steerright", "throttle", "brake", "handbrake",
    "gear1", "gear2", "gear3", "gear4", "gear5", "gear6", "gear7", "gearr",
    "cross", "square", "circle", "triangle", "start", "select", "l1", "r1", "l2", "r2", "l3", "r3", "shiftdown", "shiftup",
    "up", "down", "left", "right",
};
// The Driving Force Pro's buttons in lgdev's buttons word, as GT4 reads them (func_005665E8, and the names
// GT4 gives the DFP's controls: D_00623358 with the channel table D_006A65D0). Bits 0..15 are not read
// for a DFP; 30 and 31 GT4 makes from the pedals.
constexpr int kDfpBit[] = { 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29 }; // tCross .. tShiftUp
// A wheel's own buttons with nothing bound: the PC order of Logitech's wheels (G29, G920, G923, and the
// DFP's own on a PC), which most others follow for their first twelve: Cross, Square, Circle, Triangle,
// the right paddle, the left paddle, R2, L2, Share / Select, Options / Start, R3, L3.
constexpr Target kDefaultButtons[] = { tCross, tSquare, tCircle, tTriangle, tR1, tL1, tR2, tL2, tSelect, tStart, tR3, tL3 };

const int kAxisOfs[8] = { DIJOFS_X, DIJOFS_Y, DIJOFS_Z, DIJOFS_RX, DIJOFS_RY, DIJOFS_RZ, DIJOFS_SLIDER(0), DIJOFS_SLIDER(1) };
constexpr int32_t kUnreported = 256; // an axis this near the centre may not have been reported yet (SettleRest)
const char* const kAxisNames[8] = { "x", "y", "z", "rx", "ry", "rz", "s0", "s1" };

struct Source
{
    int dev = -1;     // into g.devs; -1 the keyboard
    char kind = 0;    // 'a' axis, 'b' button, 'h' hat direction, 'k' key
    int index = 0;    // axis 0..7, button, hat, virtual key
    char dir = 0;     // a hat's u d l r
    bool reversed = false;
    std::string devId;
};

struct Effect
{
    bool used = false;
    int type = -1;
    int32_t w[15] = {}; // the descriptor's words: [0] type, [1] duration, [2] delay, [3..8] parameters
    bool dirty = false, run = false;
    // the log: what GT4 sends (first updates, then a summary of the range)
    uint32_t updates = 0;
    int32_t lo[6] = {}, hi[6] = {};
    Clock::time_point summarised{};
};

// a gt4.ini axis (wheel_steer, wheel_throttle, ...): the defaults on the wheel itself
struct Axis
{
    int offset = -1; // into DIJOYSTATE2
    int sign = 0;    // +1 / -1: the way pressed; 0: away from the rest
};

struct Fake
{
    double t;
    float steer, throttle, brake;
};

struct DevInfo
{
    GUID instance{};
    std::string id, name;
    uint16_t vid = 0, pid = 0;
    bool driving = false, ffb = false;
};

struct Device
{
    DevInfo info;
    IDirectInputDevice8W* dev = nullptr;
    bool wheel = false;  // the one GT4 drives with (steering, force feedback)
    bool ffb = false, acquired = false, levelSet = false, ok = false;
    DIJOYSTATE2 s{};
    // where each axis rests (SettleRest)
    int32_t rest[8] = {}, first[8] = {};
    bool moved[8] = {}, seen = false, reported = false;
    uint32_t axes = 0; // which of kAxisOfs it has (bit n)
    int buttons = 0, povs = 0;
};

struct Wheel
{
    std::mutex lock;
    bool started = false, present = false, fake = false;
    std::vector<Fake> script;
    Clock::time_point fakeStart{};
    bool fakeStarted = false;
    WheelInput latest;
    Effect effects[kMaxEffects];
    // the bindings (read once, at start)
    std::vector<Source> bound[tCount];
    std::vector<std::string> boundDevices;
    // DirectInput (the wheel thread's)
    IDirectInput8W* di = nullptr;
    std::vector<Device> devs; // [0] the wheel when there is one
    int wheel = -1;
    Axis steer, throttle, brake, clutch;
    // the wheel thread's own: the DirectInput effect behind each of GT4's
    struct Fx
    {
        IDirectInputEffect* di = nullptr;
        int type = -1;
        bool running = false;
    } fx[kMaxEffects];
} g;

bool Trace()
{
    static const bool on = getenv("GT4_WHEEL_TRACE") != nullptr;
    return on;
}

std::string Lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}

int AxisOffset(const std::string& name)
{
    for (int i = 0; i < 8; i++)
        if (name == kAxisNames[i])
            return kAxisOfs[i];
    return -1;
}

Axis ParseAxis(std::string spec, const char* fallback)
{
    spec = Lower(spec);
    if (spec.empty())
        spec = fallback;
    Axis a;
    if (!spec.empty() && (spec[0] == '+' || spec[0] == '-'))
        a.sign = spec[0] == '+' ? 1 : -1, spec.erase(0, 1);
    a.offset = AxisOffset(spec);
    if (a.offset < 0 && !spec.empty() && spec != "none")
        Log("wheel: unknown axis '%s' (x y z rx ry rz s0 s1)", spec.c_str());
    return a;
}

int32_t AxisAt(const DIJOYSTATE2& s, int offset)
{
    return offset < 0 ? 0 : *reinterpret_cast<const LONG*>(reinterpret_cast<const uint8_t*>(&s) + offset);
}

// how far a pedal or lever is pressed, 0..1: either way from its rest, so none needs reversing. A pedal
// resting at an end has the whole range to go, a centred axis half.
float FromRest(int32_t v, int32_t rest)
{
    const float span = std::abs(rest) > 16384 ? 65535.0f : 32767.0f;
    return std::clamp(float(std::abs(v - rest)) / span, 0.0f, 1.0f);
}

// a gt4.ini pedal 0..1 pressed: from its rest, or the way its sign says
float Pedal(const Device& d, const Axis& a)
{
    const int i = int(std::find(std::begin(kAxisOfs), std::end(kAxisOfs), a.offset) - std::begin(kAxisOfs));
    if (a.offset < 0 || i >= 8)
        return 0.0f;
    const int32_t v = AxisAt(d.s, a.offset);
    if (!a.sign)
        return FromRest(v, d.rest[i]);
    if (!d.moved[i] && std::abs(v) <= kUnreported)
        return 0.0f; // not reported yet, rather than half pressed
    return std::clamp((float(v) * a.sign + 32768.0f) / 65535.0f, 0.0f, 1.0f);
}

std::string Narrow(const wchar_t* w)
{
    char buf[260];
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, buf, sizeof buf, nullptr, nullptr);
    return n > 0 ? std::string(buf, size_t(n - 1)) : std::string();
}

BOOL CALLBACK OnDevice(LPCDIDEVICEINSTANCEW inst, void* ctx)
{
    static_cast<std::vector<DIDEVICEINSTANCEW>*>(ctx)->push_back(*inst);
    return DIENUM_CONTINUE;
}

std::vector<DIDEVICEINSTANCEW> Enumerate(IDirectInput8W* di, DWORD flags)
{
    std::vector<DIDEVICEINSTANCEW> list;
    di->EnumDevices(DI8DEVCLASS_GAMECTRL, OnDevice, &list, DIEDFL_ATTACHEDONLY | flags);
    return list;
}

bool IsXInput(uint16_t vid) { return vid == 0x045E; } // Microsoft's pads: the port reads them through XInput

// GT4_WHEEL_FAKE_AXES: the scripted wheel, a Logitech G920 by its ids
struct RawStep
{
    double t;
    LONG a[8];
};

const std::vector<RawStep>& RawScript()
{
    static const std::vector<RawStep> script = [] {
        std::vector<RawStep> out;
        const char* c = getenv("GT4_WHEEL_FAKE_AXES");
        while (c && *c)
        {
            RawStep r{};
            char* end;
            r.t = std::strtod(c, &end);
            if (*end != ':')
                break;
            for (int i = 0; i < 8 && (*end == ':' || *end == ','); i++)
                r.a[i] = std::strtol(end + 1, &end, 10);
            out.push_back(r);
            if (*end != ';')
                break;
            c = end + 1;
        }
        return out;
    }();
    return script;
}

void RawState(DIJOYSTATE2& s)
{
    static const Clock::time_point start = Clock::now();
    const double t = std::chrono::duration<double>(Clock::now() - start).count();
    s = DIJOYSTATE2{};
    std::fill(std::begin(s.rgdwPOV), std::end(s.rgdwPOV), DWORD(-1));
    for (const RawStep& r : RawScript())
        if (r.t <= t)
            for (int i = 0; i < 8; i++)
                *reinterpret_cast<LONG*>(reinterpret_cast<uint8_t*>(&s) + kAxisOfs[i]) = r.a[i];
}

// The game controllers DirectInput lists, named as wheel_bindings.ini names them: the same rule here, in
// the game and in the launcher's watch (both are this code), so a binding finds its device again.
std::vector<DevInfo> ListDevices(IDirectInput8W* di)
{
    const auto all = Enumerate(di, 0), withFfb = Enumerate(di, DIEDFL_FORCEFEEDBACK);
    std::vector<DevInfo> out;
    for (const auto& d : all)
    {
        DevInfo i;
        i.instance = d.guidInstance;
        i.vid = LOWORD(d.guidProduct.Data1), i.pid = HIWORD(d.guidProduct.Data1);
        if (IsXInput(i.vid))
            continue;
        i.name = Narrow(d.tszProductName);
        i.driving = GET_DIDEVICE_TYPE(d.dwDevType) == DI8DEVTYPE_DRIVING;
        i.ffb = std::any_of(withFfb.begin(), withFfb.end(), [&](const DIDEVICEINSTANCEW& f) { return f.guidInstance == d.guidInstance; });
        int same = 0;
        for (const DevInfo& o : out)
            same += o.vid == i.vid && o.pid == i.pid;
        char id[32];
        wsprintfA(id, same ? "%04x%04x#%d" : "%04x%04x", i.vid, i.pid, same);
        i.id = id;
        out.push_back(i);
    }
    if (!RawScript().empty())
    {
        DevInfo i;
        i.id = "fake", i.name = "Scripted wheel (GT4_WHEEL_FAKE_AXES)";
        i.vid = 0x046D, i.pid = 0xC262;
        i.driving = true;
        out.insert(out.begin(), i);
    }
    return out;
}

// ---- wheel_bindings.ini

std::filesystem::path BindingsFile()
{
    if (const char* e = getenv("GT4_WHEEL_BINDINGS"); e && *e)
        return e;
    if (const char* e = getenv("GT4_INI"); e && *e)
        return std::filesystem::path(e).parent_path() / "wheel_bindings.ini";
    // beside gt4pc.exe; Spec II's (gt4pc-specii.exe, in the specii folder) shares the retail game's, as it
    // does the Wheel tab's other settings
    wchar_t exe[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const std::filesystem::path dir = std::filesystem::path(std::wstring(exe, n)).parent_path();
    std::error_code ec;
    if (!std::filesystem::exists(dir / "wheel_bindings.ini", ec) && std::filesystem::exists(dir.parent_path() / "gt4pc.exe", ec))
        return dir.parent_path() / "wheel_bindings.ini";
    return dir / "wheel_bindings.ini";
}

bool ParseSource(std::string s, Source& out)
{
    const size_t slash = s.find('/');
    if (slash == std::string::npos || slash == 0 || slash + 2 > s.size())
        return false;
    out = Source{};
    out.devId = Lower(s.substr(0, slash));
    const std::string in = Lower(s.substr(slash + 1));
    out.kind = in[0];
    const char* p = in.c_str() + 1;
    char* end = nullptr;
    const long n = std::strtol(p, &end, 10);
    if (end == p || n < 0)
        return false;
    out.index = int(n);
    switch (out.kind)
    {
    case 'a':
        out.reversed = *end == '-';
        return n < 8 && (*end == 0 || (*end == '-' && end[1] == 0)) && out.devId != "keyboard";
    case 'b':
        return n < 128 && *end == 0 && out.devId != "keyboard";
    case 'h':
        out.dir = *end;
        return n < 4 && end[0] && std::strchr("udlr", end[0]) && end[1] == 0 && out.devId != "keyboard";
    case 'k':
        return out.devId == "keyboard" && n > 0 && n < 256 && *end == 0;
    }
    return false;
}

void LoadBindings()
{
    const std::filesystem::path file = BindingsFile();
    HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return;
    std::string text;
    char buf[4096];
    DWORD got = 0;
    while (ReadFile(h, buf, sizeof buf, &got, nullptr) && got)
        text.append(buf, got);
    CloseHandle(h);
    int count = 0;
    for (size_t at = 0; at < text.size();)
    {
        size_t eol = text.find('\n', at);
        if (eol == std::string::npos)
            eol = text.size();
        std::string line = text.substr(at, eol - at);
        at = eol + 1;
        line.erase(std::remove(line.begin(), line.end(), '\r'), line.end());
        if (line.empty() || line[0] == '#' || line[0] == ';')
            continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        std::string key = Lower(line.substr(0, eq));
        key.erase(std::remove(key.begin(), key.end(), ' '), key.end());
        const int t = int(std::find_if(std::begin(kTargetNames), std::end(kTargetNames), [&](const char* n) { return key == n; }) - std::begin(kTargetNames));
        if (t >= tCount)
            continue;
        std::string list = line.substr(eq + 1);
        for (size_t p = 0; p <= list.size();)
        {
            size_t comma = list.find(',', p);
            if (comma == std::string::npos)
                comma = list.size();
            std::string item = list.substr(p, comma - p);
            p = comma + 1;
            item.erase(std::remove(item.begin(), item.end(), ' '), item.end());
            Source src;
            if (item.empty())
                continue;
            if (!ParseSource(item, src))
            {
                Log("wheel: %s: '%s' isn't a source this game reads", kTargetNames[t], item.c_str());
                continue;
            }
            // steering takes axes and keys; the rest anything
            if (t == tSteer && src.kind != 'a')
                continue;
            g.bound[t].push_back(src);
            count++;
            if (src.devId != "keyboard" && std::find(g.boundDevices.begin(), g.boundDevices.end(), src.devId) == g.boundDevices.end())
                g.boundDevices.push_back(src.devId);
        }
    }
    Log("wheel: %d bindings from %s", count, file.string().c_str());
}

// ---- devices

bool OpenDevice(const DevInfo& info, bool wheel)
{
    Device d;
    d.info = info;
    d.wheel = wheel;
    if (info.id == "fake")
    {
        d.axes = 0xFF, d.acquired = true; // no DirectInput device behind it
        g.devs.push_back(d);
        return true;
    }
    if (FAILED(g.di->CreateDevice(info.instance, &d.dev, nullptr)) || FAILED(d.dev->SetDataFormat(&c_dfDIJoystick2)))
    {
        Log("wheel: could not open '%s'", info.name.c_str());
        if (d.dev)
            d.dev->Release();
        return false;
    }
    d.ffb = wheel && info.ffb;
    // every axis -32768..32767, no driver deadzone
    DIPROPRANGE range{ { sizeof(DIPROPRANGE), sizeof(DIPROPHEADER), 0, DIPH_DEVICE }, -32768, 32767 };
    d.dev->SetProperty(DIPROP_RANGE, &range.diph);
    DIPROPDWORD dz{ { sizeof(DIPROPDWORD), sizeof(DIPROPHEADER), 0, DIPH_DEVICE }, 0 };
    d.dev->SetProperty(DIPROP_DEADZONE, &dz.diph);
    DIDEVCAPS caps{ sizeof caps };
    if (SUCCEEDED(d.dev->GetCapabilities(&caps)))
        d.buttons = int(std::min<DWORD>(caps.dwButtons, 128)), d.povs = int(std::min<DWORD>(caps.dwPOVs, 4));
    for (int i = 0; i < 8; i++)
    {
        DIDEVICEOBJECTINSTANCEW oi{ sizeof oi };
        if (SUCCEEDED(d.dev->GetObjectInfo(&oi, DWORD(kAxisOfs[i]), DIPH_BYOFFSET)))
            d.axes |= 1u << i;
    }
    g.devs.push_back(d);
    return true;
}

// the wheel gt4.ini names (auto: a wheel with force feedback, else any wheel, else anything with force
// feedback), then the devices the bindings name
bool Open()
{
    const WheelSettings& ws = GetSettings().wheel;
    const std::string want = Lower(ws.device);
    if (want == "off" || want == "none")
        return false;
    if (FAILED(DirectInput8Create(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION, IID_IDirectInput8W, reinterpret_cast<void**>(&g.di), nullptr)))
    {
        Log("wheel: DirectInput is not available");
        return false;
    }
    LoadBindings();
    const auto list = ListDevices(g.di);
    const DevInfo* pick = nullptr;
    for (const auto& d : list)
        Log("wheel: found '%s' (%s)%s%s", d.name.c_str(), d.id.c_str(), d.driving ? ", a wheel" : "", d.ffb ? ", force feedback" : "");
    if (want == "auto")
    {
        for (int pass = 0; pass < 3 && !pick; pass++)
            for (const auto& d : list)
                if (pass == 0 ? d.driving && d.ffb : pass == 1 ? d.driving : d.ffb)
                {
                    pick = &d;
                    break;
                }
    }
    else
        for (const auto& d : list)
            if (Lower(d.name).find(want) != std::string::npos)
            {
                pick = &d;
                break;
            }
    if (pick && OpenDevice(*pick, true))
    {
        g.wheel = 0;
        const Device& w = g.devs[0];
        g.steer = ParseAxis(ws.steer, "x");
        g.throttle = ParseAxis(ws.throttle, "y");
        g.brake = ParseAxis(ws.brake, "rz");
        g.clutch = ParseAxis(ws.clutch, "s0");
        Log("wheel: using '%s'%s, rotation %.0f, force feedback gain %.0f %% (spring %.0f, damper %.0f, constant %.0f%s)", w.info.name.c_str(), w.ffb ? " with force feedback" : "",
            ws.rotation, ws.gain, ws.spring, ws.damper, ws.constant, ws.invert ? ", inverted" : "");
    }
    else
        Log(want == "auto" ? "wheel: no wheel connected" : "wheel: no device matches wheel = %s", ws.device.c_str());
    for (const std::string& id : g.boundDevices)
    {
        if (std::any_of(g.devs.begin(), g.devs.end(), [&](const Device& d) { return d.info.id == id; }))
            continue;
        const auto it = std::find_if(list.begin(), list.end(), [&](const DevInfo& d) { return d.id == id; });
        if (it == list.end())
            Log("wheel: %s, named in the bindings, isn't plugged in", id.c_str());
        else if (OpenDevice(*it, false))
            Log("wheel: also reading '%s' (%s) for its bindings", it->name.c_str(), id.c_str());
    }
    // the sources point at their devices
    for (auto& list2 : g.bound)
        for (Source& s : list2)
            if (s.devId != "keyboard")
            {
                s.dev = -2; // not plugged in: reads nothing
                for (size_t i = 0; i < g.devs.size(); i++)
                    if (g.devs[i].info.id == s.devId)
                        s.dev = int(i);
            }
    // steering bound to an axis of the wheel itself: the forces go along that axis, turned round with it
    if (g.wheel >= 0)
        for (const Source& s : g.bound[tSteer])
            if (s.kind == 'a' && s.dev == g.wheel)
            {
                g.steer.offset = kAxisOfs[s.index];
                g.steer.sign = s.reversed ? -1 : 1;
                break;
            }
    return g.wheel >= 0;
}

// a wheel's force feedback needs exclusive access; the rest is read in the background, once the game
// window exists
bool Acquire(Device& d)
{
    if (d.acquired)
        return true;
    if (!d.levelSet)
    {
        HWND hwnd = static_cast<HWND>(PresenterWindow());
        if (!hwnd)
            return false;
        if (FAILED(d.dev->SetCooperativeLevel(hwnd, (d.ffb ? DISCL_EXCLUSIVE : DISCL_NONEXCLUSIVE) | DISCL_BACKGROUND)))
            d.dev->SetCooperativeLevel(hwnd, DISCL_NONEXCLUSIVE | DISCL_BACKGROUND), d.ffb = false;
        d.levelSet = true;
        if (d.ffb)
        {
            DIPROPDWORD off{ { sizeof(DIPROPDWORD), sizeof(DIPROPHEADER), 0, DIPH_DEVICE }, DIPROPAUTOCENTER_OFF }; // GT4 centres it itself
            d.dev->SetProperty(DIPROP_AUTOCENTER, &off.diph);
            DIPROPDWORD gain{ { sizeof(DIPROPDWORD), sizeof(DIPROPHEADER), 0, DIPH_DEVICE }, DWORD(GetSettings().wheel.gain * 100.0f) };
            d.dev->SetProperty(DIPROP_FFGAIN, &gain.diph);
        }
    }
    if (FAILED(d.dev->Acquire()))
        return false;
    d.acquired = true;
    d.seen = d.reported = false; // and nothing is reported again until it moves
    if (d.wheel)
        // effects do not survive losing the device: send them again
        for (Wheel::Fx& f : g.fx)
            if (f.di)
            {
                f.di->Download();
                if (f.running)
                    f.di->Start(1, 0);
            }
    return true;
}

// Where each axis rests. DirectInput reads an axis as its centre until the device has reported it, and a
// wheel reports only when something on it moves: a Logitech G920 left alone reads 0 on its pedals for as
// long as nobody touches it, then jumps to their real rest at an end. So the first value stands only
// until the axis moves, and a first move that is such a jump gives the rest. (Taking 0 for the rest, as
// this did after 3 s, left both pedals floored for good.) A pedal held down at the start has its rest
// move out as it is let go.
void SettleRest(Device& d)
{
    int32_t v[8];
    for (int i = 0; i < 8; i++)
        v[i] = AxisAt(d.s, kAxisOfs[i]);
    if (!d.seen)
    {
        std::copy(std::begin(v), std::end(v), d.first);
        std::copy(std::begin(v), std::end(v), d.rest);
        std::fill(std::begin(d.moved), std::end(d.moved), false);
        d.seen = true;
        return;
    }
    const bool report = !d.reported && std::memcmp(v, d.first, sizeof v) != 0; // the device's first
    d.reported |= report;
    for (int i = 0; i < 8; i++)
    {
        if (!d.moved[i])
        {
            if (v[i] == d.first[i])
                continue;
            d.moved[i] = true;
            const int32_t from = d.first[i];
            if (std::abs(from) <= kUnreported)
            {
                if (report || std::abs(v[i] - from) > 4096)
                    d.rest[i] = v[i];
            }
            // a driver that starts them at the other end instead: only the first report can cross over at once
            else if (report && std::abs(from) > 28000 && std::abs(v[i]) > 28000 && (v[i] > 0) != (from > 0))
                d.rest[i] = v[i];
        }
        else if (std::abs(d.rest[i]) > 4096 && (v[i] > 0) == (d.rest[i] > 0) && std::abs(v[i]) > std::abs(d.rest[i]))
            d.rest[i] = v[i];
    }
}

void PollDevice(Device& d)
{
    d.ok = false;
    if (!Acquire(d))
        return;
    HRESULT hr = DI_OK;
    if (d.dev)
        d.dev->Poll(), hr = d.dev->GetDeviceState(sizeof d.s, &d.s);
    else
        RawState(d.s);
    if (hr == DIERR_INPUTLOST || hr == DIERR_NOTACQUIRED)
    {
        d.acquired = false;
        return;
    }
    d.ok = SUCCEEDED(hr);
    if (d.ok)
        SettleRest(d);
}

bool KeyDown(int vk)
{
    static const bool scripted = getenv("GT4_INPUT") != nullptr;
    if (scripted && gt4_scripted_key(vk))
        return true;
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId() && (GetAsyncKeyState(vk) & 0x8000);
}

bool HatDir(DWORD pov, char dir)
{
    if (LOWORD(pov) == 0xFFFF)
        return false;
    const double a = double(pov % 36000) / 100.0; // degrees clockwise from up: the diagonals are both ways
    switch (dir)
    {
    case 'u': return a >= 292.5 || a <= 67.5;
    case 'r': return a >= 22.5 && a <= 157.5;
    case 'd': return a >= 112.5 && a <= 247.5;
    case 'l': return a >= 202.5 && a <= 337.5;
    }
    return false;
}

// a source as 0..1 (steering's axes -1..1)
float Value(const Source& s, bool centred)
{
    if (s.kind == 'k')
        return KeyDown(s.index) ? 1.0f : 0.0f;
    if (s.dev < 0 || s.dev >= int(g.devs.size()) || !g.devs[s.dev].ok)
        return 0.0f;
    const Device& d = g.devs[s.dev];
    switch (s.kind)
    {
    case 'b':
        return s.index < 128 && (d.s.rgbButtons[s.index] & 0x80) ? 1.0f : 0.0f;
    case 'h':
        return HatDir(d.s.rgdwPOV[s.index], s.dir) ? 1.0f : 0.0f;
    case 'a':
    {
        const int32_t v = AxisAt(d.s, kAxisOfs[s.index]);
        if (centred)
            return std::clamp(float(v) / 32767.0f, -1.0f, 1.0f) * (s.reversed ? -1.0f : 1.0f);
        return FromRest(v, d.rest[s.index]); // ("-" is for steering)
    }
    }
    return 0.0f;
}

float Bound(Target t, float none = 0.0f)
{
    if (g.bound[t].empty())
        return none;
    float best = 0.0f;
    for (const Source& s : g.bound[t])
        best = std::max(best, Value(s, false));
    return best;
}

bool Pressed(Target t) { return Bound(t) >= 0.5f; }

// the wheel's own button n, unless a binding uses it (then it does only that)
bool WheelButton(int n)
{
    if (g.wheel < 0 || !g.devs[g.wheel].ok)
        return false;
    for (const auto& list : g.bound)
        for (const Source& s : list)
            if (s.dev == g.wheel && s.kind == 'b' && s.index == n)
                return false;
    return (g.devs[g.wheel].s.rgbButtons[n] & 0x80) != 0;
}

bool WheelHat(char dir)
{
    if (g.wheel < 0 || !g.devs[g.wheel].ok || g.devs[g.wheel].povs < 1)
        return false;
    for (const auto& list : g.bound)
        for (const Source& s : list)
            if (s.dev == g.wheel && s.kind == 'h' && s.index == 0 && s.dir == dir)
                return false;
    return HatDir(g.devs[g.wheel].s.rgdwPOV[0], dir);
}

uint8_t HatOf(bool up, bool down, bool left, bool right)
{
    if (up && down) up = down = false;
    if (left && right) left = right = false;
    if (up) return right ? 1 : left ? 7 : 0;
    if (down) return right ? 3 : left ? 5 : 4;
    if (right) return 2;
    if (left) return 6;
    return 8;
}

// The buttons, d-pad, handbrake and gear lever, from the bindings (and the wheel's own buttons for the
// targets left unbound); the steering and pedals are the caller's.
void Buttons(WheelInput& in)
{
    for (int t = tCross; t <= tShiftUp; t++)
    {
        bool on = Pressed(Target(t));
        if (g.bound[t].empty())
            for (size_t n = 0; n < std::size(kDefaultButtons); n++)
                if (kDefaultButtons[n] == t && WheelButton(int(n)))
                    on = true;
        if (on)
            in.buttons |= 1u << kDfpBit[t - tCross];
    }
    auto dpad = [&](Target t, char dir) { return g.bound[t].empty() ? WheelHat(dir) : Pressed(t); };
    in.hat = HatOf(dpad(tUp, 'u'), dpad(tDown, 'd'), dpad(tLeft, 'l'), dpad(tRight, 'r'));
    in.handbrake = Bound(tHandbrake);
    in.gear = 0;
    for (int t = tGear1; t <= tGearR; t++)
        if (Pressed(Target(t)))
            in.gear = int8_t(t == tGearR ? -1 : t - tGear1 + 1);
}

// keys on the steering: full lock either way
float KeySteer()
{
    return (g.bound[tSteerRight].empty() ? 0.0f : Bound(tSteerRight)) - (g.bound[tSteerLeft].empty() ? 0.0f : Bound(tSteerLeft));
}

LONG Scale(int32_t v, int32_t full, float pct = 100.0f)
{
    return LONG(std::clamp(double(v) * 10000.0 / full * pct / 100.0, -10000.0, 10000.0));
}

// a liblgdev descriptor as DirectInput parameters; false: a type GT4 is not known to send
bool Params(const Effect& e, GUID& guid, DICONSTANTFORCE& cf, DICONDITION& cond, DIEFFECT& de)
{
    const WheelSettings& ws = GetSettings().wheel;
    const int32_t* p = e.w + 3;
    const LONG steerSign = g.steer.sign < 0 ? -1 : 1; // wheel_steer = -x: the forces turn round too
    std::memset(&cond, 0, sizeof cond);
    if (e.type == kConstant)
    {
        // +-255, positive pushing the wheel left (the DFP's way: lgdev gives the effect direction 90, and
        // GT4's force while steering left is negative, centring it); DirectInput's positive is right
        guid = GUID_ConstantForce;
        // ffb_invert: some wheels' drivers take DirectInput's direction the other way (a Thrustmaster T300 RS
        // was reported the wrong way round); the springs and dampers centre on the position either way
        cf.lMagnitude = -Scale(p[0], 255, ws.constant) * steerSign * (ws.invert ? -1 : 1);
        de.cbTypeSpecificParams = sizeof cf, de.lpvTypeSpecificParams = &cf;
        return true;
    }
    if (e.type == kSpring || e.type == kDamper)
    {
        // offset +-0x7FFF, deadband 0..0x10000, coefficients and saturations 0..255 (lgdev.irx clamps)
        const float pct = e.type == kSpring ? ws.spring : ws.damper;
        guid = e.type == kSpring ? GUID_Spring : GUID_Damper;
        cond.lOffset = Scale(p[0], 32767) * steerSign;
        cond.lDeadBand = Scale(std::clamp(p[1], 0, 65536), 65536);
        cond.lPositiveCoefficient = Scale(std::clamp(p[2], 0, 255), 255, pct);
        cond.lNegativeCoefficient = Scale(std::clamp(p[3], 0, 255), 255, pct);
        cond.dwPositiveSaturation = DWORD(Scale(std::clamp(p[4], 0, 255), 255));
        cond.dwNegativeSaturation = DWORD(Scale(std::clamp(p[5], 0, 255), 255));
        de.cbTypeSpecificParams = sizeof cond, de.lpvTypeSpecificParams = &cond;
        return true;
    }
    return false;
}

std::atomic<bool> g_resend{ false }; // WheelSettingsChanged

// GT4's effects as they stand, taken under the lock; the DirectInput calls (which can wait on the
// wheel's USB) happen after, on this thread only
void ApplyEffects()
{
    if (g.wheel < 0)
        return;
    Device& w = g.devs[g.wheel];
    if (!w.ffb || !w.acquired)
        return;
    const bool resend = g_resend.exchange(false);
    if (resend)
    {
        DIPROPDWORD gain{ { sizeof(DIPROPDWORD), sizeof(DIPROPHEADER), 0, DIPH_DEVICE }, DWORD(GetSettings().wheel.gain * 100.0f) };
        w.dev->SetProperty(DIPROP_FFGAIN, &gain.diph);
    }
    Effect snap[kMaxEffects];
    {
        std::lock_guard<std::mutex> l(g.lock);
        for (Effect& e : g.effects)
            e.dirty |= resend;
        for (int i = 0; i < kMaxEffects; i++)
            snap[i] = g.effects[i], g.effects[i].dirty = false;
    }
    for (int i = 0; i < kMaxEffects; i++)
    {
        const Effect& e = snap[i];
        Wheel::Fx& f = g.fx[i];
        if (f.di && (!e.used || f.type != e.type))
            f.di->Stop(), f.di->Release(), f = Wheel::Fx{};
        if (!e.used || (!e.dirty && e.run == f.running && f.di))
            continue;
        GUID guid;
        DICONSTANTFORCE cf{};
        DICONDITION cond{};
        DWORD axes[1] = { DWORD(g.steer.offset < 0 ? DIJOFS_X : g.steer.offset) };
        LONG dir[1] = { 1 }; // along +X: a positive force pushes the wheel right
        DIEFFECT de{ sizeof(DIEFFECT) };
        de.dwFlags = DIEFF_CARTESIAN | DIEFF_OBJECTOFFSETS;
        de.dwDuration = INFINITE;
        de.dwGain = DI_FFNOMINALMAX;
        de.dwTriggerButton = DIEB_NOTRIGGER;
        de.cAxes = 1, de.rgdwAxes = axes, de.rglDirection = dir;
        if (!Params(e, guid, cf, cond, de))
            continue;
        if (!f.di)
        {
            if (FAILED(w.dev->CreateEffect(guid, &de, &f.di, nullptr)))
            {
                static int told;
                if (told++ < 4)
                    Log("wheel: the wheel refused a type %d effect", e.type);
                f.di = nullptr;
                continue;
            }
            f.type = e.type;
        }
        else if (e.dirty)
            f.di->SetParameters(&de, DIEP_TYPESPECIFICPARAMS);
        if (e.run != f.running)
            e.run ? f.di->Start(1, 0) : f.di->Stop();
        f.running = e.run;
    }
}

void TraceInput(const WheelInput& in)
{
    static WheelInput last;
    static bool first = true;
    if (!Trace())
        return;
    if (first || in.buttons != last.buttons || in.hat != last.hat || in.gear != last.gear || (in.handbrake >= 0.5f) != (last.handbrake >= 0.5f) ||
        in.throttle / 16384 != last.throttle / 16384 || in.brake / 16384 != last.brake / 16384)
        Log("wheel: buttons %08X hat %u gear %d handbrake %.2f steer %d throttle %u brake %u", in.buttons, in.hat, in.gear, in.handbrake, in.steer, in.throttle, in.brake);
    last = in, first = false;
}

void Poll()
{
    for (Device& d : g.devs)
        PollDevice(d);
    const WheelSettings& ws = GetSettings().wheel;
    WheelInput in;
    const Device* w = g.wheel >= 0 && g.devs[g.wheel].ok ? &g.devs[g.wheel] : nullptr;
    // steering: the bound axes summed, else gt4.ini's axis on the wheel
    float steer = 0.0f;
    if (!g.bound[tSteer].empty())
        for (const Source& s : g.bound[tSteer])
            steer += Value(s, true);
    else if (w)
        steer = float(AxisAt(w->s, g.steer.offset)) / 32767.0f * (g.steer.sign < 0 ? -1.0f : 1.0f);
    steer = std::clamp(steer, -1.0f, 1.0f);
    const float dz = ws.deadzone / 100.0f;
    steer = std::fabs(steer) <= dz ? 0.0f : std::copysign((std::fabs(steer) - dz) / (1.0f - dz), steer);
    steer *= ws.rotation / 900.0f; // the driver's lock onto the Driving Force Pro's 900 degrees
    steer += KeySteer();
    in.steer = int16_t(std::lround(std::clamp(steer, -1.0f, 1.0f) * 32767.0f));
    auto pedal = [&](Target t, const Axis& a) {
        const float f = !g.bound[t].empty() ? Bound(t) : w ? Pedal(*w, a) : 0.0f;
        return uint16_t(std::clamp(f, 0.0f, 1.0f) * 65535.0f + 0.5f);
    };
    in.throttle = pedal(tThrottle, g.throttle);
    in.brake = pedal(tBrake, g.brake);
    in.clutch = w ? uint16_t(Pedal(*w, g.clutch) * 65535.0f + 0.5f) : 0;
    Buttons(in);
    TraceInput(in);
    {
        std::lock_guard<std::mutex> l(g.lock);
        g.latest = in;
    }
    ApplyEffects();
}

void Thread()
{
    for (;;)
    {
        Poll();
        Sleep(2);
    }
}

// GT4_WHEEL_FAKE: "t:steer,throttle,brake;..."
bool StartFake(const char* spec)
{
    for (const char* c = spec; *c;)
    {
        Fake f{};
        char* end;
        f.t = std::strtod(c, &end);
        if (*end != ':')
            break;
        f.steer = float(std::strtod(end + 1, &end));
        if (*end == ',') f.throttle = float(std::strtod(end + 1, &end));
        if (*end == ',') f.brake = float(std::strtod(end + 1, &end));
        g.script.push_back(f);
        c = *end == ';' ? end + 1 : end;
        if (*end != ';')
            break;
    }
    Log("wheel: a scripted wheel (GT4_WHEEL_FAKE, %zu steps)", g.script.size());
    return !g.script.empty();
}

void Start()
{
    g.started = true;
    if (const char* fake = getenv("GT4_WHEEL_FAKE"); fake && *fake)
    {
        LoadBindings(); // its keys still apply
        g.present = g.fake = StartFake(fake);
        return;
    }
    if (!Open())
        return;
    g.present = true;
    std::thread(Thread).detach();
}

void LogEffect(Effect& e, int id, const char* what)
{
    const int32_t* p = e.w + 3;
    if (e.updates <= 24 || Trace())
        Log("wheel: effect %d (type %d) %s: duration %d, delay %d, params %d %d %d %d %d %d", id, e.type, what, e.w[1], e.w[2], p[0], p[1], p[2], p[3], p[4], p[5]);
    if (Trace() && e.type == kConstant) // what DirectInput is sent (ffb_invert turns it round; the fake wheel tests it)
    {
        GUID guid;
        DICONSTANTFORCE cf{};
        DICONDITION cond{};
        DIEFFECT de{ sizeof(DIEFFECT) };
        if (Params(e, guid, cf, cond, de))
            Log("wheel: effect %d constant force %d to DirectInput (+: right)", id, int(cf.lMagnitude));
    }
    const auto now = Clock::now();
    if (e.updates > 24 && now - e.summarised > std::chrono::seconds(10))
    {
        e.summarised = now;
        Log("wheel: effect %d (type %d): %u updates; params from %d %d %d %d %d %d to %d %d %d %d %d %d", id, e.type, e.updates, e.lo[0], e.lo[1], e.lo[2], e.lo[3], e.lo[4], e.lo[5], e.hi[0], e.hi[1],
            e.hi[2], e.hi[3], e.hi[4], e.hi[5]);
    }
}

// ---- the H-shifter: GT4 has a sequential gearbox only (the DFP's stick and paddles), so a lever's gear
// is put in by GT4's own shift functions (SHIFTUP 3, SHIFTDOWN 2, REVERSEGEAR 7: the ids its controller
// set-up names, D_00622E28), a press at a time, until the gear the race display shows (the panels'
// setGear, car +0x624) is the lever's. Nothing happens until the lever moves, so a car in automatic or a
// pad shift in between is left alone; a gear that won't come is given up after a few tries.
struct Shifter
{
    std::mutex lock;
    int seen = -100;              // the display's gear (GT4's: 0 reverse, 1.. the gears)
    Clock::time_point seenAt{};
    int lever = 0, want = 0;      // 0 nothing to do
    int tries = 0;
    Clock::time_point nextAt{};
} s_shift;

constexpr int kShiftDown = 2, kShiftUp = 3, kReverseGear = 7;
} // namespace

extern "C" void GT4_GAME_ABI gt4_wheel_gear_shown(int gear)
{
    std::lock_guard<std::mutex> l(s_shift.lock);
    if (gear != s_shift.seen && Trace())
        Log("wheel: the display shows gear %d", gear);
    s_shift.seen = gear, s_shift.seenAt = Clock::now();
}

// GT4's race input (src/game/override/race/unit_004271E8/func_0043CF90.cpp), for a DFP: the function to
// give this call (the handbrake's SIDEBRAKE while it is held), and a shift for the lever
extern "C" int GT4_GAME_ABI gt4_wheel_handbrake(void)
{
    if (!g.present)
        return 0;
    std::lock_guard<std::mutex> l(g.lock);
    return g.latest.handbrake >= 0.5f;
}

extern "C" int GT4_GAME_ABI gt4_wheel_shift(void)
{
    if (!g.present)
        return -1;
    int lever;
    {
        std::lock_guard<std::mutex> l(g.lock);
        lever = g.latest.gear;
    }
    std::lock_guard<std::mutex> l(s_shift.lock);
    Shifter& s = s_shift;
    const auto now = Clock::now();
    if (lever != s.lever)
    {
        s.lever = lever, s.tries = 0;
        s.want = lever > 0 ? lever : 0;
        if (Trace())
            Log("wheel: the lever is in %d (gear %d shown)", lever, s.seen);
    }
    // reverse is GT4's REVERSEGEAR held (as a DFP's Triangle is by default): out of it when let go
    if (lever < 0)
        return kReverseGear;
    if (!s.want || now - s.seenAt > std::chrono::seconds(1))
        return -1;
    const int shown = s.seen == 0 ? -1 : s.seen; // the display's 0 is reverse
    if (shown == s.want || now < s.nextAt)
    {
        if (shown == s.want)
            s.want = 0;
        return -1;
    }
    if (++s.tries > 10)
    {
        Log("wheel: gear %d didn't go in (gear %d shown): left alone until the lever moves", s.want, shown);
        s.want = 0;
        return -1;
    }
    s.nextAt = now + std::chrono::milliseconds(120);
    const int id = s.want > shown ? kShiftUp : kShiftDown;
    if (Trace())
        Log("wheel: shift %s for gear %d (gear %d shown)", id == kShiftUp ? "up" : "down", s.want, shown);
    return id;
}

bool WheelPresent()
{
    if (host::AutomationWheelPresent())
        return true;
    std::lock_guard<std::mutex> l(g.lock);
    if (!g.started)
        Start();
    return g.present;
}

bool WheelRead(WheelInput& in)
{
    float as = 0, at = 0, ab = 0, ah = 0;
    int agear = -1;
    uint32_t abtn = 0;
    uint8_t ahat = 0xFF;
    if (host::AutomationWheelOverride(as, at, ab, ah, agear, abtn, ahat))
    {
        in = WheelInput{};
        in.steer = int16_t(std::lround(std::clamp(as, -1.0f, 1.0f) * 32767.0f));
        in.throttle = uint16_t(std::clamp(at, 0.0f, 1.0f) * 65535.0f);
        in.brake = uint16_t(std::clamp(ab, 0.0f, 1.0f) * 65535.0f);
        in.handbrake = std::clamp(ah, 0.0f, 1.0f);
        in.gear = agear;
        in.buttons = abtn;
        in.hat = ahat;
        return true;
    }
    if (!WheelPresent())
        return false;
    if (g.fake)
    {
        // the script's steering and pedals, the bindings' keys for the rest
        WheelInput keys;
        Buttons(keys);
        const float ks = KeySteer();
        std::lock_guard<std::mutex> l(g.lock);
        const auto now = Clock::now();
        if (!g.fakeStarted)
            g.fakeStart = now, g.fakeStarted = true;
        const double t = std::chrono::duration<double>(now - g.fakeStart).count();
        Fake f = g.script.front();
        for (const Fake& k : g.script)
            if (k.t <= t)
                f = k;
        keys.steer = int16_t(std::lround(std::clamp(f.steer + ks, -1.0f, 1.0f) * 32767.0f));
        keys.throttle = uint16_t(std::clamp(std::max(f.throttle, Bound(tThrottle)), 0.0f, 1.0f) * 65535.0f);
        keys.brake = uint16_t(std::clamp(std::max(f.brake, Bound(tBrake)), 0.0f, 1.0f) * 65535.0f);
        TraceInput(keys);
        g.latest = keys;
    }
    std::lock_guard<std::mutex> l(g.lock);
    in = g.latest;
    return true;
}

void WheelEffectSet(int id, const uint8_t* desc)
{
    if (id < 0 || id >= kMaxEffects)
        return;
    std::lock_guard<std::mutex> l(g.lock);
    Effect& e = g.effects[id];
    int32_t w[15];
    std::memcpy(w, desc, sizeof w);
    const int type = desc[0];
    const bool fresh = !e.used || e.type != type;
    if (fresh)
    {
        e = Effect{};
        e.used = true, e.type = type;
        for (int i = 0; i < 6; i++)
            e.lo[i] = e.hi[i] = w[3 + i];
    }
    const bool changed = fresh || std::memcmp(e.w, w, sizeof w) != 0;
    std::memcpy(e.w, w, sizeof w);
    e.w[0] = type;
    for (int i = 0; i < 6; i++)
        e.lo[i] = std::min(e.lo[i], w[3 + i]), e.hi[i] = std::max(e.hi[i], w[3 + i]);
    if (changed)
    {
        e.updates++;
        e.dirty = true;
        LogEffect(e, id, fresh ? "created" : "updated");
    }
}

void WheelEffectRun(int id, bool on)
{
    if (id < 0 || id >= kMaxEffects)
        return;
    std::lock_guard<std::mutex> l(g.lock);
    Effect& e = g.effects[id];
    if (e.used && e.run != on)
    {
        e.run = on;
        if (e.updates <= 24)
            Log("wheel: effect %d (type %d) %s", id, e.type, on ? "started" : "stopped");
    }
}

void WheelSettingsChanged() { g_resend = true; }

void WheelEffectDestroy(int id)
{
    if (id < 0 || id >= kMaxEffects)
        return;
    std::lock_guard<std::mutex> l(g.lock);
    g.effects[id].used = false, g.effects[id].run = false; // the wheel thread releases it
}

std::vector<WheelDeviceInfo> WheelList()
{
    std::vector<WheelDeviceInfo> out;
    IDirectInput8W* di = nullptr;
    if (FAILED(DirectInput8Create(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION, IID_IDirectInput8W, reinterpret_cast<void**>(&di), nullptr)))
        return out;
    for (const DevInfo& d : ListDevices(di))
    {
        WheelDeviceInfo w;
        w.name = d.name, w.id = d.id;
        w.vid = d.vid, w.pid = d.pid;
        w.driving = d.driving;
        w.forceFeedback = d.ffb;
        out.push_back(w);
    }
    di->Release();
    return out;
}

namespace
{
std::string JsonString(const std::string& s)
{
    std::string out = "\"";
    for (unsigned char c : s)
        if (c == '"' || c == '\\') out += '\\', out += char(c);
        else if (c >= 0x20) out += char(c);
    return out + "\"";
}

std::string DeviceJson(const DevInfo& d, const Device* open)
{
    char ids[64];
    wsprintfA(ids, ",\"vid\":%u,\"pid\":%u", d.vid, d.pid);
    std::string json = "{\"id\":" + JsonString(d.id) + ",\"name\":" + JsonString(d.name) + ids + ",\"wheel\":" + (d.driving ? "true" : "false") +
        ",\"forceFeedback\":" + (d.ffb ? "true" : "false");
    if (open)
    {
        json += ",\"axes\":[";
        bool first = true;
        for (int i = 0; i < 8; i++)
            if (open->axes & (1u << i))
                json += std::string(first ? "" : ",") + std::to_string(i), first = false;
        json += "],\"buttons\":" + std::to_string(open->buttons) + ",\"hats\":" + std::to_string(open->povs);
    }
    return json + "}";
}
} // namespace

int WheelProbe(const wchar_t* file, double seconds)
{
    std::string json = "{\"devices\":[";
    bool first = true;
    if (SUCCEEDED(DirectInput8Create(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION, IID_IDirectInput8W, reinterpret_cast<void**>(&g.di), nullptr)))
        for (const DevInfo& d : ListDevices(g.di))
            json += std::string(first ? "" : ",") + DeviceJson(d, nullptr), first = false;
    json += "]";
    if (g.di)
        g.di->Release(), g.di = nullptr;
    if (seconds > 0 && Open() && g.wheel >= 0 && g.devs[g.wheel].dev)
    {
        Device& w = g.devs[g.wheel];
        // no game window here: a hidden one of our own for DirectInput
        HWND hwnd = CreateWindowExW(0, L"STATIC", L"gt4pc wheel probe", WS_OVERLAPPED, 0, 0, 1, 1, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        w.dev->SetCooperativeLevel(hwnd, DISCL_NONEXCLUSIVE | DISCL_BACKGROUND);
        w.dev->Acquire();
        LONG start[8] = {}, best[8] = {};
        bool started = false;
        const auto until = Clock::now() + std::chrono::duration<double>(seconds);
        while (Clock::now() < until)
        {
            DIJOYSTATE2 s{};
            w.dev->Poll();
            if (SUCCEEDED(w.dev->GetDeviceState(sizeof s, &s)))
                for (int i = 0; i < 8; i++)
                {
                    const LONG v = AxisAt(s, kAxisOfs[i]);
                    if (!started)
                        start[i] = v;
                    else if (std::labs(v - start[i]) > std::labs(best[i]))
                        best[i] = v - start[i];
                }
            started = true;
            MSG m;
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE))
                DispatchMessageW(&m);
            Sleep(5);
        }
        int pick = -1;
        for (int i = 0; i < 8; i++)
            if (std::labs(best[i]) >= 16384 && (pick < 0 || std::labs(best[i]) > std::labs(best[pick])))
                pick = i;
        json += ",\"device\":" + JsonString(w.info.name) + ",\"axis\":" + JsonString(pick < 0 ? "" : std::string(best[pick] > 0 ? "+" : "-") + kAxisNames[pick]);
        w.dev->Unacquire();
        DestroyWindow(hwnd);
    }
    json += "}";
    HANDLE h = CreateFileW(file, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return 1;
    DWORD wrote = 0;
    WriteFile(h, json.data(), DWORD(json.size()), &wrote, nullptr);
    CloseHandle(h);
    return 0;
}

int WheelWatch()
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!out || out == INVALID_HANDLE_VALUE)
        return 1;
    if (FAILED(DirectInput8Create(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION, IID_IDirectInput8W, reinterpret_cast<void**>(&g.di), nullptr)))
        return 1;
    HWND hwnd = CreateWindowExW(0, L"STATIC", L"gt4pc wheel watch", WS_OVERLAPPED, 0, 0, 1, 1, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    auto write = [&](const std::string& line) {
        DWORD wrote = 0;
        const std::string l = line + "\n";
        return WriteFile(out, l.data(), DWORD(l.size()), &wrote, nullptr) && wrote == l.size();
    };
    Clock::time_point listed{}, wrote{};
    for (;;)
    {
        const auto now = Clock::now();
        if (now - listed > std::chrono::seconds(2))
        {
            listed = now;
            const auto list = ListDevices(g.di);
            // gone ones closed, new ones opened (read in the background, never exclusive)
            for (size_t i = g.devs.size(); i-- > 0;)
                if (std::none_of(list.begin(), list.end(), [&](const DevInfo& d) { return d.instance == g.devs[i].info.instance && d.id == g.devs[i].info.id; }))
                {
                    if (g.devs[i].dev)
                        g.devs[i].dev->Unacquire(), g.devs[i].dev->Release();
                    g.devs.erase(g.devs.begin() + std::ptrdiff_t(i));
                }
            for (const DevInfo& d : list)
                if (std::none_of(g.devs.begin(), g.devs.end(), [&](const Device& o) { return o.info.instance == d.instance && o.info.id == d.id; }) && OpenDevice(d, false))
                {
                    Device& o = g.devs.back();
                    if (o.dev)
                        o.dev->SetCooperativeLevel(hwnd, DISCL_NONEXCLUSIVE | DISCL_BACKGROUND);
                    o.levelSet = true;
                }
            std::string json = "{\"devices\":[";
            for (const DevInfo& d : list)
            {
                const auto it = std::find_if(g.devs.begin(), g.devs.end(), [&](const Device& o) { return o.info.id == d.id; });
                json += std::string(&d == &list.front() ? "" : ",") + DeviceJson(d, it == g.devs.end() ? nullptr : &*it);
            }
            if (!write(json + "]}"))
                break;
        }
        // read as often as the game does, for the rests; written about 30 times a second
        for (Device& d : g.devs)
            PollDevice(d);
        if (now - wrote < std::chrono::milliseconds(33))
        {
            Sleep(2);
            continue;
        }
        wrote = now;
        std::string json = "{\"state\":{";
        bool first = true;
        for (Device& d : g.devs)
        {
            if (!d.ok)
                continue;
            json += std::string(first ? "" : ",") + JsonString(d.info.id) + ":{\"a\":[";
            first = false;
            for (int i = 0; i < 8; i++)
                json += std::string(i ? "," : "") + std::to_string(AxisAt(d.s, kAxisOfs[i]));
            json += "],\"r\":[";
            for (int i = 0; i < 8; i++)
                json += std::string(i ? "," : "") + std::to_string(d.rest[i]);
            json += "],\"b\":\"";
            for (int i = 0; i < d.buttons; i++)
                json += (d.s.rgbButtons[i] & 0x80) ? '1' : '0';
            json += "\",\"h\":[";
            for (int i = 0; i < d.povs; i++)
                json += std::string(i ? "," : "") + std::to_string(LOWORD(d.s.rgdwPOV[i]) == 0xFFFF ? -1 : int(d.s.rgdwPOV[i]));
            json += "]}";
        }
        if (!write(json + "}}"))
            break;
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE))
            DispatchMessageW(&m);
    }
    DestroyWindow(hwnd);
    return 0;
}
