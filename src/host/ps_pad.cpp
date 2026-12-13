// PlayStation controllers (ps_pad.h). The report layouts are as the Linux kernel's hid-playstation driver
// documents them; what the DualSense's triggers do, and their levels, follow GT3 Revisited's
// (third_party/gt3-revisited, MIT).
#include "host/ps_pad.h"

#include <windows.h>
#include <hidsdi.h>
#include <setupapi.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "host/log.h"

#pragma comment(lib, "hid.lib")
#pragma comment(lib, "setupapi.lib")

namespace pspad
{
namespace
{
uint32_t Crc32(uint8_t seed, const uint8_t* p, size_t n) // a Bluetooth report's, over the seed byte and the report
{
    uint32_t c = ~0u;
    const auto add = [&c](uint8_t b) {
        c ^= b;
        for (int i = 0; i < 8; i++)
            c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
    };
    add(seed);
    for (size_t i = 0; i < n; i++)
        add(p[i]);
    return ~c;
}

// Both controllers' first two button bytes are alike: d-pad and face buttons, then shoulders and the rest
uint16_t Buttons(uint8_t b0, uint8_t b1)
{
    static const uint8_t kHat[8] = { 1, 3, 2, 6, 4, 12, 8, 9 }; // up, up-right ...: bits up 1, right 2, down 4, left 8
    uint16_t out = 0;
    if ((b0 & 15) < 8)
        out |= uint16_t(kHat[b0 & 15] << 4);
    static const struct { int byte, from, to; } kMap[] = {
        { 0, 4, 15 }, { 0, 5, 14 }, { 0, 6, 13 }, { 0, 7, 12 },                             // square, cross, circle, triangle
        { 1, 0, 10 }, { 1, 1, 11 }, { 1, 4, 0 }, { 1, 5, 3 }, { 1, 6, 1 }, { 1, 7, 2 },     // L1, R1, share, options, L3, R3
    };
    for (const auto& m : kMap)
        if (((m.byte ? b1 : b0) >> m.from) & 1)
            out |= uint16_t(1u << m.to);
    return out; // (L2 and R2 are pressed by their travel: iop_pad.cpp)
}
}

bool Parse(const Kind& kind, const uint8_t* r, size_t n, PsPadInput& in)
{
    if (n < 10)
        return false;
    const uint8_t* p = nullptr;
    bool sense = kind.dualsense; // the DualSense's order: sticks, triggers, a counter, buttons
    if (r[0] == 0x01)
    {
        p = r + 1;
        if (kind.bluetooth)
            sense = false; // the short report either sends before it is asked for more: the DualShock 4's order
        else if (kind.dongle && n > 31 && (r[31] & 4))
            return false;
    }
    else if (kind.bluetooth && kind.dualsense && r[0] == 0x31 && n >= 12)
        p = r + 2;
    else if (kind.bluetooth && !kind.dualsense && r[0] == 0x11 && n >= 12)
        p = r + 3;
    if (!p)
        return false;
    in.lx = p[0], in.ly = p[1], in.rx = p[2], in.ry = p[3];
    if (sense)
        in.l2 = p[4], in.r2 = p[5], in.buttons = Buttons(p[7], p[8]);
    else
        in.buttons = Buttons(p[4], p[5]), in.l2 = p[7], in.r2 = p[8];
    return true;
}

size_t Build(const Kind& kind, const Output& out, uint8_t sequence, uint8_t* r)
{
    const size_t size = kind.bluetooth ? 78 : kind.dualsense ? 48 : 32;
    memset(r, 0, size);
    if (kind.dualsense)
    {
        uint8_t* c = r + 1;
        r[0] = 0x02;
        if (kind.bluetooth)
            r[0] = 0x31, r[1] = uint8_t(sequence << 4), r[2] = 0x10, c = r + 3;
        c[0] = 0x02 | 0x04 | 0x08; // the motors (not the audio haptics), both triggers; the lights stay as they are
        if (kind.newVibration)
            c[38] = 0x04;
        else
            c[0] |= 0x01;
        c[2] = out.small, c[3] = out.big;
        memcpy(c + 10, out.right.data(), out.right.size());
        memcpy(c + 21, out.left.data(), out.left.size());
    }
    else
    {
        uint8_t* c = r + 1;
        r[0] = 0x05;
        if (kind.bluetooth)
            r[0] = 0x11, r[1] = 0xC0, c = r + 3;
        c[0] = 0x01; // the motors alone: the light bar stays as it is
        c[3] = out.small, c[4] = out.big;
    }
    if (kind.bluetooth)
    {
        const uint32_t crc = Crc32(0xA2, r, size - 4);
        memcpy(r + size - 4, &crc, 4);
    }
    return size;
}

namespace
{
constexpr Effect kOff{ 0x05 };
// in steps, so that a level that wavers does not send a report every time
float Step(float v, float step) { return std::round(std::clamp(v, 0.0f, 1.0f) / step) * step; }
Effect Vibration(int hz, float amplitude) // past a tenth of the travel
{
    const int a = int(std::lround(amplitude * 63.0f));
    return a > 0 ? Effect{ 0x06, uint8_t(hz), uint8_t(a), 26 } : kOff;
}
}

// The brake: firm past a fifth of its travel, lighter at low speed; the ABS throbs under the finger
Effect BrakeEffect(const PsPadFeel& f)
{
    if (const float a = Step(f.abs, 0.125f); a > 0)
        return Vibration(18, a);
    const float speed = std::clamp(f.speed * 3.6f / 60.0f, 0.3f, 1.0f);
    return { 0x01, 51, uint8_t(std::lround(Step(0.6f * speed, 1 / 16.0f) * 255.0f)) };
}

// The throttle: a buzz as the driven wheels go past their best grip
Effect ThrottleEffect(const PsPadFeel& f) { return Vibration(60, 0.5f * Step(f.traction, 0.125f)); }
}

namespace
{
using namespace pspad;

std::mutex g_mutex; // the four below
PsPadInput g_input;
bool g_present = false;
Output g_want;
bool g_stop = false, g_stopped = false;
HANDLE g_wake = nullptr; // something to send, or the end

struct Device
{
    HANDLE file = INVALID_HANDLE_VALUE;
    Kind kind;
    std::string name;
    std::vector<uint8_t> in, out;
    OVERLAPPED reading{};
    HANDLE wrote = nullptr;
    uint8_t sequence = 0;

    void Close()
    {
        if (file != INVALID_HANDLE_VALUE)
        {
            DWORD n;
            if (CancelIoEx(file, &reading) || GetLastError() != ERROR_NOT_FOUND)
                GetOverlappedResult(file, &reading, &n, TRUE); // (the buffer is the driver's until then)
            CloseHandle(file);
        }
        file = INVALID_HANDLE_VALUE;
        if (reading.hEvent)
            CloseHandle(reading.hEvent);
        if (wrote)
            CloseHandle(wrote);
        reading = {}, wrote = nullptr;
    }
    bool StartRead()
    {
        ResetEvent(reading.hEvent);
        return ReadFile(file, in.data(), DWORD(in.size()), nullptr, &reading) || GetLastError() == ERROR_IO_PENDING;
    }
    bool Send(const Output& o)
    {
        std::fill(out.begin(), out.end(), uint8_t(0));
        Build(kind, o, sequence++ & 15, out.data());
        OVERLAPPED ov{};
        ov.hEvent = wrote;
        ResetEvent(wrote);
        if (!WriteFile(file, out.data(), DWORD(out.size()), nullptr, &ov) && GetLastError() != ERROR_IO_PENDING)
            return false;
        DWORD n = 0;
        if (WaitForSingleObject(wrote, 250) != WAIT_OBJECT_0)
            CancelIoEx(file, &ov);
        return GetOverlappedResult(file, &ov, &n, TRUE) != 0;
    }
};

struct Model
{
    uint16_t pid;
    const char* name;
    bool dualsense, dongle;
};
constexpr Model kModels[] = {
    { 0x05C4, "DualShock 4", false, false },
    { 0x09CC, "DualShock 4", false, false },
    { 0x0BA0, "DualShock 4 (USB adapter)", false, true },
    { 0x0CE6, "DualSense", true, false },
    { 0x0DF2, "DualSense Edge", true, false },
};

bool Open(const wchar_t* path, Device& d)
{
    static std::vector<std::wstring> refused; // each logged once
    const auto fail = [&](const char* why) {
        if (std::find(refused.begin(), refused.end(), path) == refused.end())
            refused.push_back(path), Log("pad: a PlayStation controller could not be opened (%s, error %lu)", why, GetLastError());
        d.Close();
        return false;
    };
    d.file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (d.file == INVALID_HANDLE_VALUE)
        return fail("another program may hold it");
    HIDD_ATTRIBUTES a{};
    a.Size = sizeof a;
    PHIDP_PREPARSED_DATA pre = nullptr;
    HIDP_CAPS caps{};
    if (!HidD_GetAttributes(d.file, &a) || !HidD_GetPreparsedData(d.file, &pre))
        return fail("no HID description");
    const bool described = HidP_GetCaps(pre, &caps) == HIDP_STATUS_SUCCESS;
    HidD_FreePreparsedData(pre);
    const Model* model = nullptr;
    for (const Model& m : kModels)
        if (a.VendorID == 0x054C && a.ProductID == m.pid)
            model = &m;
    if (!described || !model || caps.UsagePage != 1 || caps.Usage != 5 || caps.InputReportByteLength < 10)
    {
        d.Close();
        return false;
    }
    d.kind = { model->dualsense, caps.InputReportByteLength != 64, model->dongle, false };
    d.name = std::string(model->name) + (d.kind.bluetooth ? " by Bluetooth" : " by USB");
    d.in.assign(caps.InputReportByteLength, 0);
    // a report of the length the driver expects, zeros past ours
    d.out.assign(std::max<size_t>(caps.OutputReportByteLength, d.kind.bluetooth ? 78 : d.kind.dualsense ? 48 : 32), 0);
    const auto feature = [&](uint8_t id, size_t size) {
        std::vector<uint8_t> b(std::max<size_t>(caps.FeatureReportByteLength, size), 0);
        b[0] = id;
        if (!HidD_GetFeature(d.file, b.data(), ULONG(b.size())))
            b.clear();
        return b;
    };
    if (d.kind.dualsense)
    {
        const auto firmware = feature(0x20, 64);
        const int version = firmware.empty() ? 0 : firmware[44] | firmware[45] << 8;
        d.kind.newVibration = model->pid == 0x0DF2 || version >= 0x0215; // 2.21
    }
    if (d.kind.bluetooth)
        feature(0x05, 41); // (reading this turns on the full reports, and the motors)
    d.reading.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    d.wrote = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    d.sequence = 0;
    if (!d.StartRead())
        return fail("it cannot be read");
    Log("pad: %s connected", d.name.c_str());
    return true;
}

bool Find(Device& d)
{
    GUID hid;
    HidD_GetHidGuid(&hid);
    const HDEVINFO set = SetupDiGetClassDevsW(&hid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE)
        return false;
    bool found = false;
    SP_DEVICE_INTERFACE_DATA i{};
    i.cbSize = sizeof i;
    for (DWORD k = 0; !found && SetupDiEnumDeviceInterfaces(set, nullptr, &hid, k, &i); k++)
    {
        DWORD need = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &i, nullptr, 0, &need, nullptr);
        if (need < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W))
            continue;
        std::vector<uint8_t> buf(need);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buf.data());
        detail->cbSize = sizeof *detail;
        if (!SetupDiGetDeviceInterfaceDetailW(set, &i, detail, need, nullptr, nullptr))
            continue;
        // only Sony's are opened: vid_054c by USB, vid&0002054c by Bluetooth
        std::wstring path = detail->DevicePath;
        std::transform(path.begin(), path.end(), path.begin(), [](wchar_t c) { return c >= L'A' && c <= L'Z' ? wchar_t(c + 32) : c; });
        static const std::wstring only = [] { const char* e = getenv("GT4_PSPAD_PID"); return e ? L"pid_" + std::wstring(e, e + strlen(e)) : std::wstring(); }();
        if (!only.empty() && path.find(only) == std::wstring::npos)
            continue; // (GT4_PSPAD_PID=05c4: test runs with a virtual controller beside a real one)
        if (path.find(L"vid_054c") != std::wstring::npos || path.find(L"vid&0002054c") != std::wstring::npos)
            found = Open(detail->DevicePath, d);
    }
    SetupDiDestroyDeviceInfoList(set);
    return found;
}

void Loop()
{
    Device d;
    Output sent;
    bool fresh = false;                // just opened: what it was left doing is not known
    ULONGLONG sentAt = 0, heardAt = 0; // a send, a report
    for (;;)
    {
        Output want;
        bool stop;
        {
            std::lock_guard lock(g_mutex);
            stop = g_stop;
            want = stop ? Output{} : g_want;
        }
        if (d.file == INVALID_HANDLE_VALUE)
        {
            if (!stop && Find(d))
                fresh = true, heardAt = GetTickCount64();
            else if (!stop)
                WaitForSingleObject(g_wake, 2000);
        }
        bool lost = false;
        if (d.file != INVALID_HANDLE_VALUE)
        {
            if (!d.kind.dualsense)
                want.left = want.right = Output{}.left;
            const ULONGLONG now = GetTickCount64();
            const bool running = want.big || want.small; // (sent again each second: a lost report, a motor's own time-out)
            DWORD wait = 500;
            if (fresh || stop || want != sent || (running && now - sentAt >= 1000))
            {
                if (fresh || stop || now - sentAt >= 10)
                {
                    lost = !d.Send(want);
                    sent = want, sentAt = now, fresh = false;
                }
                else
                    wait = 10;
            }
            const HANDLE events[] = { d.reading.hEvent, g_wake };
            if (!stop && !lost && WaitForMultipleObjects(2, events, FALSE, wait) == WAIT_OBJECT_0)
            {
                DWORD n = 0;
                PsPadInput in;
                if (!GetOverlappedResult(d.file, &d.reading, &n, FALSE))
                    lost = true;
                else if (Parse(d.kind, d.in.data(), n, in))
                {
                    heardAt = GetTickCount64();
                    std::lock_guard lock(g_mutex);
                    g_input = in, g_present = true;
                }
                lost = lost || !d.StartRead();
            }
            if (lost || stop || GetTickCount64() - heardAt > 1000) // (silent: the adapter's controller is off, or out of reach)
            {
                std::lock_guard lock(g_mutex);
                g_present = false, g_input = {};
            }
            if (lost && !stop)
                Log("pad: %s disconnected", d.name.c_str());
            if (lost || stop)
                d.Close();
        }
        if (stop)
        {
            std::lock_guard lock(g_mutex);
            g_stopped = true;
            return;
        }
    }
}

bool Start()
{
    static const bool on = [] {
        const char* e = getenv("GT4_PSPAD");
        if ((e && e[0] == '0') || (getenv("GT4_HIDDEN") && !PsPadTest()))
            return false;
        g_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        std::thread(Loop).detach();
        return true;
    }();
    return on;
}

template <class F> void Want(F change)
{
    if (!g_wake)
        return;
    std::lock_guard lock(g_mutex);
    const Output before = g_want;
    change(g_want);
    if (g_want != before)
        SetEvent(g_wake);
}
}

bool PsPadTest()
{
    static const bool test = [] { const char* e = getenv("GT4_PSPAD_TEST"); return e && e[0] == '1'; }();
    return test;
}

bool PsPadRead(PsPadInput& in)
{
    if (!Start())
        return false;
    std::lock_guard lock(g_mutex);
    in = g_input;
    return g_present;
}

void PsPadRumble(uint8_t big, uint8_t small)
{
    Want([&](Output& o) { o.big = big, o.small = small; });
}

void PsPadDrive(const PsPadFeel& feel, int brake, int throttle)
{
    Want([&](Output& o) {
        const auto effect = [&](int side) { return side == brake ? BrakeEffect(feel) : side == throttle ? ThrottleEffect(feel) : Output{}.left; };
        const Output before = o;
        o.left = effect(0), o.right = effect(1);
        static const bool logged = getenv("GT4_PSPAD_LOG") != nullptr; // test runs
        if (logged && o != before)
            Log("pad: triggers L2 %d (%d %d %d), R2 %d (%d %d %d)", o.left[0], o.left[1], o.left[2], o.left[3], o.right[0], o.right[1], o.right[2], o.right[3]);
    });
}

void PsPadDriveStop()
{
    Want([](Output& o) { o.left = o.right = Output{}.left; });
}

void PsPadStop()
{
    if (!g_wake)
        return;
    {
        std::lock_guard lock(g_mutex);
        g_stop = true;
    }
    SetEvent(g_wake);
    for (int i = 0; i < 40; i++)
    {
        {
            std::lock_guard lock(g_mutex);
            if (g_stopped)
                return;
        }
        Sleep(10);
    }
}
