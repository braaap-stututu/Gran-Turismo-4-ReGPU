// The cockpit view's dashboard (cockpit_dash.h).
#include "hal/game_abi.h"
#include "cockpit_dash.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <utility>

#include "cockpit_wheel.h"
#include "hal/cockpit_seat.h"
#include "log.h"
#include "wheel.h"

namespace
{
constexpr float kPi = 3.14159265f;
struct V3
{
    float x = 0, y = 0, z = 0;
    V3 operator+(V3 b) const { return { x + b.x, y + b.y, z + b.z }; }
    V3 operator-(V3 b) const { return { x - b.x, y - b.y, z - b.z }; }
    V3 operator*(float s) const { return { x * s, y * s, z * s }; }
};
float Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 Cross(V3 a, V3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
V3 Unit(V3 a)
{
    const float l = std::sqrt(Dot(a, a));
    return l > 1e-9f ? a * (1 / l) : V3{ 0, 1, 0 };
}

std::mutex g_lock;
struct Car { V3 wheel, normal, eye; float radius = 0; bool known = false; } g_car;
struct Scale // as the race's own panel marks the car's dials
{
    bool miles = false;
    int speed = 0, red = 0, revs = 0;
    bool operator==(const Scale&) const = default;
    int RevStep() const { return revs > 10000 ? 2000 : 1000; }
    int RevTop() const { return (revs + RevStep() - 1) / RevStep() * RevStep(); }
    int SpeedStep() const { return miles ? (speed > 160 ? 20 : 10) : speed > 240 ? 40 : 20; }
    int SpeedTop() const { return (speed + SpeedStep() - 1) / SpeedStep() * SpeedStep(); }
} g_scale;
float g_rpm = 0, g_speed = 0, g_steer = 0;
int g_gear = 0;
std::atomic<ULONGLONG> g_ownAt{ 0 }, g_valuesAt{ 0 }, g_carAt{ 0 };
std::atomic<int> g_mode{ dash::kFull };
std::atomic<bool> g_shown{ false };
std::atomic<ULONGLONG> g_insteadAt{ 0 }; // a wheel of ours drawn in an open car, in place of its own and its driver

// --- the meshes. A part's own space: x right, y up, z towards the driver
enum { kRim, kSpokes, kHub, kColumn, kFace, kHood, kNeedle, kCap, kGear, kMeshes = kGear + 16 };
struct Range { uint32_t mesh, index, verts, indices; } g_range[kMeshes];
std::vector<uint8_t> g_bytes;
uint32_t g_made = 0;
size_t g_builtIn = 0; // the bytes of g_bytes that are ours; after them the player's wheel's
std::shared_ptr<const ownwheel::Model> g_own;
std::vector<Range> g_ownRange;

struct Vertex { V3 p; float u, v; V3 n; };
struct Mesh
{
    std::vector<Vertex> v;
    std::vector<uint16_t> i;
    void Grid(int across, int along, bool closed) // the last across * along vertices joined up
    {
        const int from = int(v.size()) - across * along;
        for (int a = 0; a + (closed ? 0 : 1) < along; a++)
            for (int c = 0; c + 1 < across; c++)
            {
                const int b = (a + 1) % along, q[4] = { from + a * across + c, from + a * across + c + 1, from + b * across + c, from + b * across + c + 1 };
                for (const int k : { q[0], q[1], q[2], q[1], q[3], q[2] })
                    i.push_back(uint16_t(k));
            }
    }
    // a tube round a line: `wide` half across in the line's plane (z its normal), `deep` half along z
    template <class P> void Tube(int steps, bool closed, P&& path, float wide, float deep, float widen = 0)
    {
        constexpr int kRound = 13;
        for (int s = 0; s < steps; s++)
        {
            const float t = float(s) / float(closed ? steps : steps - 1), e = 1e-3f;
            const V3 p = path(t), dir = Unit(path(t + e) - path(t - e)), side = Unit(Cross(dir, { 0, 0, 1 })), up = Cross(side, dir);
            const float w = wide * (1 + widen * (1 - t));
            for (int k = 0; k < kRound; k++)
            {
                const float a = 2 * kPi * float(k) / (kRound - 1), c = std::cos(a), z = std::sin(a);
                v.push_back({ p + side * (c * w) + up * (z * deep), 0, 0, Unit(side * (c / w) + up * (z / deep)) });
            }
        }
        Grid(kRound, steps, closed);
    }
    // a shape turned round z: its outline's radius and height, from the middle out
    void Turned(const std::vector<std::pair<float, float>>& line, int steps)
    {
        for (int s = 0; s <= steps; s++)
            for (size_t k = 0; k < line.size(); k++)
            {
                const auto& a = line[k ? k - 1 : 0];
                const auto& b = line[k + 1 < line.size() ? k + 1 : k];
                const float t = 2 * kPi * float(s) / float(steps), c = std::cos(t), d = std::sin(t), nr = -(b.second - a.second), nz = b.first - a.first;
                v.push_back({ { c * line[k].first, d * line[k].first, line[k].second }, 0, 0, Unit({ c * nr, d * nr, nz }) });
            }
        Grid(int(line.size()), steps + 1, false);
    }
    void Quad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1)
    {
        for (int k = 0; k < 4; k++)
            v.push_back({ { k & 1 ? x1 : x0, k & 2 ? y1 : y0, 0 }, k & 1 ? u1 : u0, k & 2 ? v1 : v0, { 0, 0, 1 } });
        Grid(2, 2, false);
    }
};

// The face: its picture's shape and the dials' places on it (its height is 1, its middle 0)
constexpr int kFaceW = 1024, kFaceH = 512, kCellW = 64, kCellH = 64, kCells = 16; // (powers of two, as the GS has its textures)
constexpr float kWide = float(kFaceW) / kFaceH, kDialX = 0.53f, kDialR = 0.42f, kSweep = 120; // (degrees each side of straight up)

void Keep(int n, const Mesh& m)
{
    const bool own = n == kFace || n == kNeedle || n >= kGear; // (a colour, whole numbers, where the lit ones have a normal)
    const int32_t full[4] = { 128, 128, 128, 128 }, red[4] = { 235, 62, 22, 128 };
    Range& r = g_range[n];
    r.verts = uint32_t(m.v.size()), r.indices = uint32_t(m.i.size()), r.mesh = uint32_t(g_bytes.size());
    for (const Vertex& v : m.v)
    {
        const float uv[3] = { v.u, v.v, 1 }, normal[4] = { v.n.x, v.n.y, v.n.z, 0 };
        uint8_t b[40];
        memcpy(b, &v.p, 12), memcpy(b + 12, uv, 12);
        memcpy(b + 24, !own ? static_cast<const void*>(normal) : n == kNeedle ? red : full, 16);
        g_bytes.insert(g_bytes.end(), b, b + 40);
    }
    r.index = uint32_t(g_bytes.size());
    const uint8_t* at = reinterpret_cast<const uint8_t*>(m.i.data());
    g_bytes.insert(g_bytes.end(), at, at + m.i.size() * 2);
    g_bytes.resize((g_bytes.size() + 15) & ~size_t(15));
}

void MakeMeshes()
{
    g_bytes.clear();
    // the wheel, its rim's radius 1
    Mesh rim;
    rim.Tube(72, true, [](float t) { return V3{ std::cos(2 * kPi * t), std::sin(2 * kPi * t), 0 }; }, 0.085f, 0.085f);
    Keep(kRim, rim);
    Mesh spokes;
    for (const float a : { -4.0f, 184.0f, 270.0f })
    {
        const float c = std::cos(a * kPi / 180), s = std::sin(a * kPi / 180);
        // (the hub lies deeper than the rim)
        spokes.Tube(10, false, [&](float t) { const float r = 0.16f + 0.83f * t; return V3{ c * r, s * r, -0.14f * (1 - t) * (1 - t) }; }, 0.075f, 0.024f, 0.6f);
    }
    Keep(kSpokes, spokes);
    Mesh hub;
    hub.Turned({ { 0.0f, -0.05f }, { 0.10f, -0.053f }, { 0.17f, -0.065f }, { 0.215f, -0.095f }, { 0.23f, -0.15f }, { 0.23f, -0.26f } }, 40);
    Keep(kHub, hub);
    Mesh column;
    column.Turned({ { 0.16f, -0.22f }, { 0.20f, -0.50f }, { 0.24f, -1.2f } }, 24);
    Keep(kColumn, column);
    Mesh face;
    face.Quad(-kWide / 2, -0.5f, kWide / 2, 0.5f, 0, 1, 1, 0);
    Keep(kFace, face);
    // the hood over the dials: an arch with a rolled lip; its section from the face's edge out and towards the driver
    Mesh hood;
    constexpr int kAlong = 49;
    const float line[][2] = { { 0.00f, -0.02f }, { 0.02f, 0.28f }, { 0.035f, 0.325f }, { 0.06f, 0.34f }, { 0.085f, 0.325f }, { 0.10f, 0.28f }, { 0.12f, -0.30f } };
    constexpr int kAcross = int(std::size(line));
    const auto edge = [](float t, float out) { // up the left side, over, down the right
        const float a = kPi * (1.06f - 1.12f * t), c = std::cos(a), s = std::sin(a), p = 0.4f;
        return V3{ std::copysign(std::pow(std::fabs(c), p), c) * (kWide / 2 + out), std::copysign(std::pow(std::fabs(s), p), s) * (0.5f + out), 0 };
    };
    for (int s = 0; s < kAlong; s++)
        for (int k = 0; k < kAcross; k++)
        {
            const float t = float(s) / (kAlong - 1);
            const V3 p = edge(t, line[k][0]), along = Unit(edge(t + 0.01f, line[k][0]) - edge(t - 0.01f, line[k][0]));
            const float* a = line[k ? k - 1 : 0];
            const float* b = line[k + 1 < kAcross ? k + 1 : k];
            const V3 out = Unit(Cross(along, { 0, 0, -1 })), section = Unit(out * (b[0] - a[0]) + V3{ 0, 0, b[1] - a[1] });
            // (outwards at the outer side, towards the driver at the lip, inwards inside)
            hood.v.push_back({ { p.x, p.y, line[k][1] }, 0, 0, Unit(Cross(section, along)) });
        }
    hood.Grid(kAcross, kAlong, false);
    Keep(kHood, hood);
    // a needle, pointing up, the dial's radius 1; and its middle's cap
    Mesh needle;
    for (const auto& [x, y] : { std::pair{ -0.030f, -0.16f }, { 0.030f, -0.16f }, { -0.010f, 0.84f }, { 0.010f, 0.84f } })
        needle.v.push_back({ { x, y, 0 }, 0, 0, { 0, 0, 1 } });
    needle.Grid(2, 2, false);
    Keep(kNeedle, needle);
    Mesh cap;
    cap.Turned({ { 0, 0.045f }, { 0.09f, 0.04f }, { 0.12f, 0.02f }, { 0.125f, 0 } }, 24);
    Keep(kCap, cap);
    for (int k = 0; k < kCells; k++) // the gear: R, 1, 2 ... (its picture's cells)
    {
        Mesh m;
        m.Quad(-0.5f * kCellW / kCellH, -0.5f, 0.5f * kCellW / kCellH, 0.5f, float(k) / kCells, 1, float(k + 1) / kCells, 0);
        Keep(kGear + k, m);
    }
    g_builtIn = g_bytes.size();
    g_made++;
}

// The player's own wheel's after them
void TakeOwn()
{
    const auto m = ownwheel::Chosen();
    if (m == g_own)
        return;
    g_own = m, g_ownRange.clear();
    g_bytes.resize(g_builtIn);
    if (m)
        for (const ownwheel::Piece& p : m->pieces)
        {
            Range r{ uint32_t(g_bytes.size()), 0, uint32_t(p.vertices.size()), uint32_t(p.indices.size()) };
            if (g_bytes.size() + p.vertices.size() * 40 + p.indices.size() * 2 + 16 > dash::kBytes)
            {
                Log("steering wheel: %s: too large, some of it left out", m->file.c_str());
                break;
            }
            for (const ownwheel::Vertex& v : p.vertices)
            {
                const float uv[3] = { v.uv[0], v.uv[1], 1 }, normal[4] = { v.n[0], v.n[1], v.n[2], 0 };
                const int32_t full[4] = { 128, 128, 128, 128 };
                uint8_t b[40];
                memcpy(b, v.p, 12), memcpy(b + 12, uv, 12), memcpy(b + 24, p.flat ? static_cast<const void*>(full) : normal, 16);
                g_bytes.insert(g_bytes.end(), b, b + 40);
            }
            r.index = uint32_t(g_bytes.size());
            const uint8_t* at = reinterpret_cast<const uint8_t*>(p.indices.data());
            g_bytes.insert(g_bytes.end(), at, at + p.indices.size() * 2);
            g_bytes.resize((g_bytes.size() + 15) & ~size_t(15));
            g_ownRange.push_back(r);
        }
    g_made++;
}

// --- the pictures
struct Canvas
{
    int w, h;
    std::vector<float> c; // red, green, blue
    Canvas(int w_, int h_) : w(w_), h(h_), c(size_t(w_) * size_t(h_) * 3) {}
    void Mix(int x, int y, const float* rgb, float a)
    {
        if (a <= 0 || x < 0 || y < 0 || x >= w || y >= h)
            return;
        float* p = &c[(size_t(y) * size_t(w) + size_t(x)) * 3];
        for (int k = 0; k < 3; k++)
            p[k] += (rgb[k] - p[k]) * std::min(a, 1.0f);
    }
    // text with its middle at x, y, `size` high: drawn four times as large by Windows, averaged
    void Text(const std::string& s, float x, float y, float size, const float* rgb, int weight = FW_SEMIBOLD)
    {
        constexpr int K = 4;
        const int tw = (int(size * float(s.size())) + 8) * K, th = int(size * 1.6f) * K;
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof bi.bmiHeader, bi.bmiHeader.biWidth = tw, bi.bmiHeader.biHeight = -th;
        bi.bmiHeader.biPlanes = 1, bi.bmiHeader.biBitCount = 32, bi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        const HDC dc = CreateCompatibleDC(nullptr);
        const HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        const HFONT font = CreateFontA(-int(size * K), 0, 0, 0, weight, 0, 0, 0, ANSI_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, "Bahnschrift");
        if (dc && bmp && font && bits)
        {
            const HGDIOBJ ob = SelectObject(dc, bmp), of = SelectObject(dc, font);
            SetBkMode(dc, TRANSPARENT), SetTextColor(dc, RGB(255, 255, 255));
            RECT r{ 0, 0, tw, th };
            DrawTextA(dc, s.c_str(), int(s.size()), &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOCLIP);
            GdiFlush();
            const uint8_t* px = static_cast<const uint8_t*>(bits);
            const int x0 = int(std::lround(x)) - tw / K / 2, y0 = int(std::lround(y)) - th / K / 2;
            for (int j = 0; j < th / K; j++)
                for (int i = 0; i < tw / K; i++)
                {
                    int sum = 0;
                    for (int b = 0; b < K; b++)
                        for (int a = 0; a < K; a++)
                            sum += px[(size_t(j * K + b) * size_t(tw) + size_t(i * K + a)) * 4 + 1];
                    Mix(x0 + i, y0 + j, rgb, float(sum) / (255.0f * K * K));
                }
            SelectObject(dc, ob), SelectObject(dc, of);
        }
        DeleteObject(font), DeleteObject(bmp), DeleteDC(dc);
    }
    std::shared_ptr<const hal::GsTexture> Out(uint64_t hash) const
    {
        auto t = std::make_shared<hal::GsTexture>();
        t->w = uint32_t(w), t->h = uint32_t(h), t->hash = hash, t->pixels.resize(size_t(w) * size_t(h));
        for (size_t i = 0; i < t->pixels.size(); i++)
        {
            uint32_t p = 0xFF000000u;
            for (size_t k = 0; k < 3; k++)
                p |= uint32_t(std::clamp(c[i * 3 + k], 0.0f, 1.0f) * 255 + 0.5f) << (8 * k);
            t->pixels[i] = p;
        }
        return t;
    }
};
constexpr int kOurPictures = 2;
std::shared_ptr<const hal::GsTexture> g_picture[kOurPictures];
Scale g_pictured;

constexpr float kWhite[3] = { 0.93f, 0.94f, 0.92f }, kRed[3] = { 0.90f, 0.11f, 0.06f }, kGrey[3] = { 0.55f, 0.57f, 0.58f };

void Dial(Canvas& c, float cx, float cy, float r, int top, int each, int parts, float red, int divide, const char* unit)
{
    const float steps = float(top) / float(each), fine = steps * float(parts);
    for (int y = int(cy - r - 8); y <= int(cy + r + 8); y++)
        for (int x = int(cx - r - 8); x <= int(cx + r + 8); x++)
        {
            const float dx = float(x) + 0.5f - cx, dy = cy - float(y) - 0.5f, d = std::sqrt(dx * dx + dy * dy), a = std::atan2(dx, dy) * 180 / kPi;
            const float ground = 0.030f + 0.025f * std::clamp(dy / r, -1.0f, 1.0f), g[3] = { ground, ground, ground * 1.08f };
            c.Mix(x, y, g, r - d + 0.5f);
            const float lit = 0.26f + 0.18f * (dx * -0.4f + dy) / (d + 1), m[3] = { lit, lit, lit * 1.03f };
            c.Mix(x, y, m, 4.5f - std::fabs(d - r - 2)); // (the ring)
            if (a < -kSweep - 3 || a > kSweep + 3)
                continue;
            // the nearest mark, and how far from it
            const float at = (a + kSweep) / (2 * kSweep) * fine, n = std::round(at), off = std::fabs(at - n) / fine * 2 * kSweep * kPi / 180 * d;
            const bool big = int(n) % parts == 0, half = parts % 2 == 0 && int(n) % (parts / 2) == 0;
            const float value = n / fine * float(top), in = r * (big ? 0.79f : half ? 0.84f : 0.87f), wide = r * (big ? 0.016f : 0.009f);
            c.Mix(x, y, red > 0 && value >= red - 1 ? kRed : kWhite, std::min({ wide - off + 0.5f, d - in + 0.5f, r * 0.94f - d + 0.5f }));
            if (red > 0 && a >= red / float(top) * 2 * kSweep - kSweep && a <= kSweep)
                c.Mix(x, y, kRed, std::min(d - r * 0.90f + 0.5f, r * 0.94f - d + 0.5f));
        }
    for (int k = 0; k <= int(steps); k++)
    {
        const float a = (float(k) / steps * 2 * kSweep - kSweep) * kPi / 180;
        c.Text(std::to_string(k * each / divide), cx + std::sin(a) * r * 0.64f, cy - std::cos(a) * r * 0.64f, r * (steps > 10 ? 0.16f : 0.20f), red > 0 && float(k * each) >= red ? kRed : kWhite);
    }
    c.Text(unit, cx, cy + r * 0.34f, r * 0.125f, kGrey, FW_NORMAL);
}

void MakePictures(const Scale& s)
{
    const ULONGLONG t0 = GetTickCount64();
    Canvas c(kFaceW, kFaceH);
    for (int y = 0; y < kFaceH; y++)
        for (int x = 0; x < kFaceW; x++)
        {
            const float g = 0.020f + 0.012f * (1 - float(y) / kFaceH), p[3] = { g, g, g };
            c.Mix(x, y, p, 1);
        }
    const float r = kDialR * kFaceH;
    Dial(c, kFaceW * 0.5f - kDialX * kFaceH, kFaceH * 0.5f, r, s.RevTop(), s.RevStep(), 4, float(s.red), 1000, "x1000 rpm");
    Dial(c, kFaceW * 0.5f + kDialX * kFaceH, kFaceH * 0.5f, r, s.SpeedTop(), s.SpeedStep(), s.SpeedStep() == 40 ? 4 : 2, 0, 1, s.miles ? "mph" : "km/h");
    constexpr uint64_t kMixed = 0x9E3779B97F4A7C15ull;
    g_picture[0] = c.Out((0xDA5B0A2D00000000ull ^ (uint64_t(s.miles) << 44) ^ (uint64_t(s.speed) << 24) ^ (uint64_t(s.red / 100) << 12) ^ uint64_t(s.revs / 100)) * kMixed);
    if (!g_picture[1])
    {
        Canvas g(kCellW * kCells, kCellH);
        std::fill(g.c.begin(), g.c.end(), 0.028f);
        for (int k = 0; k < 10; k++)
            g.Text(k ? std::to_string(k) : "R", (float(k) + 0.5f) * kCellW, kCellH * 0.5f, kCellH * 0.85f, kWhite);
        g_picture[1] = g.Out(0xDA5B0A2D6EA20000ull * kMixed);
    }
    g_pictured = s;
    Log("cockpit dashboard: dials to %d rpm (red from %d) and %d %s, drawn in %llu ms", s.revs, s.red, s.speed, s.miles ? "mph" : "km/h", GetTickCount64() - t0);
}
}

namespace dash
{
const char* const kModes[4] = { "off", "dials", "full", "wheel" };
int Mode() { return g_mode.load(); }
void SetMode(int mode) { g_mode = std::clamp(mode, 0, 3); }
bool SettingsKey(const std::string& key, const std::string& value)
{
    if (key != "cockpit_dash")
        return false;
    g_mode = value == "dials" ? kDials : value == "wheel" ? kWheelOnly : value == "off" || value == "false" || value == "0" || value == "no" ? kOff : kFull;
    return true;
}

bool Meshes(std::vector<uint8_t>& out, uint32_t& seen)
{
    std::lock_guard lock(g_lock);
    if (g_made == seen || g_bytes.empty())
        return false;
    seen = g_made, out = g_bytes;
    return true;
}
bool Shown() { return g_shown.load(); }
bool OwnFigure() { return GetTickCount64() - g_ownAt.load() < 1000; }
std::shared_ptr<const hal::GsTexture> Picture(int n)
{
    std::lock_guard lock(g_lock);
    if (n < kOurPictures)
        return n >= 0 ? g_picture[n] : nullptr;
    return g_own && size_t(n - kOurPictures) < g_own->pictures.size() ? g_own->pictures[size_t(n - kOurPictures)] : nullptr;
}
bool Replacing() { return GetTickCount64() - g_insteadAt.load() < 500; }
bool Replaced(const float at[3])
{
    std::lock_guard lock(g_lock);
    const V3 d = V3{ at[0], at[1], at[2] } - g_car.wheel;
    return Dot(d, d) < 0.09f * 0.09f;
}

void Parts(std::vector<Part>& out, const float eyeNow[3], float light, bool& turned)
{
    out.clear();
    g_shown = false;
    const ULONGLONG now = GetTickCount64();
    static const bool trace = std::getenv("GT4_DASH_LOG") != nullptr;
    if (static ULONGLONG at = 0; trace && now - at > 2000)
        at = now, Log("cockpit dashboard: on %d, values %lld ms ago, own figure %lld ms ago, car %lld ms ago, known %d, revs %d speed %d, light %.2f, eye %.3f %.3f %.3f, rpm %.0f speed %.1f gear %d steer %.2f", g_mode.load(), now - g_valuesAt.load(),
                      now - g_ownAt.load(), now - g_carAt.load(), int(g_car.known), g_scale.revs, g_scale.speed, light, eyeNow[0], eyeNow[1], eyeNow[2], g_rpm, g_speed, g_gear, g_steer);
    const int mode = g_mode.load();
    if (mode == kOff || !g_valuesAt.load() || now - g_carAt.load() < 300)
        return;
    const ownwheel::Settings set = ownwheel::Get();
    const bool open = OwnFigure(); // (GT4 has its wheel and dashboard)
    float moved[3];
    SeatMoved(moved);
    std::lock_guard lock(g_lock);
    if (!g_made)
        MakeMeshes();
    TakeOwn();
    const bool dials = mode != kWheelOnly && !open && g_car.known && g_scale.revs >= 1000 && g_scale.speed >= 20;
    bool steering = mode != kDials && (g_car.known || set.fixed) && (!open || (set.open && (g_own || set.fixed)));
    if (!dials && !steering)
        return;
    const V3 own = g_car.eye;
    const auto off = [&](float s) { return std::fabs(eyeNow[0] * s - own.x) + std::fabs(eyeNow[2] * s - own.z); };
    turned = off(-1) < off(1);
    const float side = turned ? -1.0f : 1.0f;
    const V3 eye{ side * eyeNow[0], eyeNow[1], side * eyeNow[2] };

    // the car's wheel: where GT4 has it; its rim's top no higher than 8 degrees under the driver's eyes
    const float r = std::clamp(g_car.radius, 0.12f, 0.24f);
    V3 n = g_car.normal.z < 0 ? g_car.normal * -1 : g_car.normal;
    if (!(n.z > 0.2f))
        n = { 0, 0.42f, 0.91f };
    n = Unit({ 0, n.y, n.z });
    const V3 x{ 1, 0, 0 }, up = Unit(Cross(n, x));
    V3 wheel = g_car.wheel;
    const V3 rimTop = wheel + up * (r * 1.08f);
    wheel.y -= std::max(0.0f, rimTop.y - (own.y - 0.14f * (own.z - rimTop.z)));
    const bool past = eye.z - rimTop.z < 0.20f; // (a seat moved up to the windscreen)
    if (past && !set.fixed)
        return;

    const float b = 0.10f + 0.90f * std::clamp(light, 0.0f, 1.0f);
    const auto add = [&](const Range& g, V3 ax, V3 ay, V3 az, V3 at, float size) -> Part& {
        Part p;
        p.mesh = g.mesh, p.index = g.index, p.verts = g.verts, p.indices = g.indices;
        const float rows[3][4] = { { ax.x, ay.x, az.x, at.x }, { ax.y, ay.y, az.y, at.y }, { ax.z, ay.z, az.z, at.z } };
        for (int i = 0; i < 3; i++)
            for (int k = 0; k < 4; k++)
                p.at[i][k] = rows[i][k] * (k < 3 ? size : 1.0f);
        out.push_back(p);
        return out.back();
    };
    const auto part = [&](int mesh, V3 ax, V3 ay, V3 az, V3 at, float size) -> Part& { return add(g_range[mesh], ax, ay, az, at, size); };
    const auto lit = [&](Part& p, float dark, float key, float fill, float shine, float blue = 1.04f) {
        for (int k = 0; k < 3; k++)
        {
            const float s = b * (k == 2 ? blue : 1.0f);
            p.dark[k] = dark * s, p.key[k] = key * s, p.fill[k] = fill * s, p.shine[k] = shine * s;
        }
    };
    const float glow = 0.62f + 0.30f * std::clamp(light, 0.0f, 1.0f);
    if (dials && !past)
    {
        if (!g_picture[0] || !(g_pictured == g_scale))
            MakePictures(g_scale);
        // behind the wheel, seen through its upper half and facing the driver
        const V3 hole = wheel + up * (r * 0.585f);
        const float away = std::max(own.z - hole.z, 0.15f), s = (away + 0.15f) / away;
        const V3 face = own + (hole - own) * s, fz = Unit(own - face), fx = Unit(Cross({ 0, 1, 0 }, fz)), fy = Cross(fz, fx);
        const float high = std::min(0.70f * r * s, 0.19f);
        lit(part(kHood, fx, fy, fz, face, high), 3, 20, 6, 10);
        Part& f = part(kFace, fx, fy, fz, face, high);
        f.picture = 0, f.own = glow;
        const auto hand = [&](float to, float share) {
            const float a = (std::clamp(share, -0.01f, 1.03f) * 2 - 1) * kSweep * kPi / 180, c = std::cos(a), d = std::sin(a), size = kDialR * high;
            const V3 at = face + fx * (to * kDialX * high) + fz * (0.030f * high);
            part(kNeedle, fx * c - fy * d, fx * d + fy * c, fz, at, size).own = glow * 1.15f;
            lit(part(kCap, fx, fy, fz, at, size), 5, 26, 8, 20);
        };
        hand(-1, g_rpm / float(g_scale.RevTop()));
        hand(1, std::fabs(g_speed) / float(g_scale.SpeedTop()));
        if (g_gear >= 0 && g_gear < 10)
        {
            Part& g = part(kGear + g_gear, fx, fy, fz, face + fy * (0.31f * high) + fz * (0.004f * high), 0.24f * high);
            g.picture = 1, g.own = glow;
        }
    }
    g_shown = !open;
    if (!steering)
        return;
    if (open)
        g_insteadAt = now;

    // the wheel's place: the car's, or the same before the driver's eyes in every car, where the player's own is
    V3 at = wheel, wn = n;
    if (set.fixed)
        at = own + V3{ moved[0], moved[1], -moved[2] } + V3{ 0, -ownwheel::kBelow, -ownwheel::kAhead }, wn = { 0, 0.342f, 0.940f };
    at = at + V3{ set.right, set.up, -set.ahead };
    if (const float a = -set.tilt * kPi / 180; a != 0) // (its top towards the driver)
        wn = Unit({ 0, wn.y * std::cos(a) + wn.z * std::sin(a), wn.z * std::cos(a) - wn.y * std::sin(a) });
    const V3 wu = Unit(Cross(wn, x));
    // turned to the right: clockwise as the driver sees it
    float turn = -g_steer * 2.1f;
    if (WheelInput in; !set.withCar && WheelRead(in))
        turn = -float(in.steer) / 32767.0f * 450.0f * kPi / 180; // (900 degrees from end to end: wheel.h)
    const float c = std::cos(turn), d = std::sin(turn);
    const V3 wx = x * c + wu * d, wy = wu * c - x * d;
    const float outer = r * 1.085f; // (the built-in one's rim and all)
    const float radius = set.size > 0 ? set.size / 2 : g_own && g_own->size > 0 ? g_own->size / 2 : outer;
    if (g_own)
    {
        for (size_t k = 0; k < g_ownRange.size(); k++)
        {
            const ownwheel::Piece& from = g_own->pieces[k];
            Part& p = add(g_ownRange[k], wx, wy, wn, at, radius);
            p.picture = from.picture >= 0 ? kOurPictures + from.picture : -1, p.blend = from.blend, p.cut = from.cut, p.repeat = from.repeat;
            if (from.flat)
            {
                p.own = 0.22f + 0.21f * std::clamp(light, 0.0f, 1.0f); // (GT4's colour curve makes it as bright as the picture, by day)
                continue;
            }
            // (with a picture 128 is as bright as it is, without one 255)
            const float most = (from.picture >= 0 ? 0.55f : 1.0f) * b;
            for (int k2 = 0; k2 < 3; k2++)
                p.dark[k2] = 46 * most * from.color[k2], p.key[k2] = 130 * most * from.color[k2], p.fill[k2] = 62 * most * from.color[k2], p.shine[k2] = 16 * most;
        }
        return;
    }
    const float rim = radius / 1.085f;
    lit(part(kColumn, x, wu, wn, at, rim), 3, 16, 5, 6);
    lit(part(kSpokes, wx, wy, wn, at, rim), 4, 26, 9, 46);
    lit(part(kHub, wx, wy, wn, at, rim), 3, 19, 6, 16);
    lit(part(kRim, wx, wy, wn, at, rim), 2, 20, 6, 26, 1.0f);
}
}

// --- from the game: the car as the cockpit becomes the view (src/game/runtime/cockpit.c)
extern "C" void GT4_GAME_ABI gt4_dash_car(const float* wheel, const float* normal, float radius, const float* eye)
{
    std::lock_guard lock(g_lock);
    g_car.wheel = { wheel[0], wheel[1], wheel[2] }, g_car.normal = { normal[0], normal[1], normal[2] }, g_car.eye = { eye[0], eye[1], eye[2] };
    g_car.radius = radius;
    const float ahead = eye[2] - wheel[2], under = eye[1] - wheel[1];
    g_car.known = ahead > 0.2f && ahead < 1.0f && under > 0.0f && under < 0.7f && std::fabs(eye[0] - wheel[0]) < 0.15f;
    g_carAt = GetTickCount64(), g_valuesAt = 0; // (paused, the race says nothing new: the last stays; but not another car's)
    Log("cockpit dashboard: wheel %.3f %.3f %.3f normal %.2f %.2f %.2f radius %.3f, eye %.3f %.3f %.3f%s", wheel[0], wheel[1], wheel[2], normal[0], normal[1], normal[2], radius, eye[0], eye[1], eye[2],
        g_car.known ? "" : ": none");
}
// its driver's whole figure is being drawn (an open car: GT4 has its wheel and dashboard)
extern "C" void GT4_GAME_ABI gt4_dash_own() { g_ownAt = GetTickCount64(); }
// whether he is to be left out: a wheel of ours is there in place of the one he holds
extern "C" int GT4_GAME_ABI gt4_dash_instead() { return GetTickCount64() - g_insteadAt.load() < 500; }
// each step of the race (src/game/runtime/telemetry.c)
extern "C" void GT4_GAME_ABI gt4_dash_values(const float* v)
{
    std::lock_guard lock(g_lock);
    g_rpm = v[0], g_speed = v[1], g_gear = int(v[2]), g_steer = std::clamp(v[3], -1.0f, 1.0f);
    g_scale = { v[4] != 0, int(v[5]), int(v[6]), int(v[7]) };
    g_valuesAt = GetTickCount64();
}
