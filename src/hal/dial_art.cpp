// dial_art.h: the analogue gauges' pictures. Everything is in the HUD's units (640 x 480), from the dial's centre.
#include "hal/game_abi.h"
#include "hal/dial_art.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <map>
#include <mutex>
#include <string_view>
#include <thread>

#include "host/log.h"
#include "host/gs_renderer.h"
#include "host/settings.h"

// texels a HUD unit: the renderer's pixels, up to 4 (the widest picture, 208 units, is then 832 of its 1024 texels)
extern "C" float GT4_GAME_ABI gt4_dial_px(void)
{
    static const float v = std::clamp(GetSettings().renderScale > 0.0f ? std::round(GetSettings().renderScale) : float(GsRendererScale()), 1.0f, 4.0f);
    return v;
}

namespace
{
using hal::GsTexture;
constexpr float kPi = 3.14159265f;

// ---- the lettering: coverage masks, kMask times the game's texels, their edges smoothed
constexpr int kMask = 8;
struct Glyph
{
    int tw = 0, th = 0; // texels, with kPad around them
    std::vector<float> m;
    explicit operator bool() const { return !m.empty(); }
};
constexpr int kPad = 2;

float Cubic(float x)
{
    x = std::fabs(x);
    return x < 1 ? (1.5f * x - 2.5f) * x * x + 1 : x < 2 ? ((-0.5f * x + 2.5f) * x - 4) * x + 2 : 0;
}

// a: w x h coverage texels. blur: in texels; lo, hi: the levels an edge runs between
Glyph MakeGlyph(const std::vector<float>& a, int w, int h, float blur, float lo, float hi)
{
    Glyph g;
    g.tw = w + 2 * kPad, g.th = h + 2 * kPad;
    const int W = g.tw * kMask, H = g.th * kMask;
    std::vector<float> src(size_t(g.tw) * g.th, 0.0f), tmp(size_t(W) * g.th);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            src[size_t(y + kPad) * g.tw + x + kPad] = std::clamp(a[size_t(y) * w + x], 0.0f, 1.0f);
    // bicubic, then a Gaussian, each way in turn
    auto resample = [](const float* in, int n, int stride, float* out, int N, int ostride, float sigma) {
        std::vector<float> up(size_t(N), 0.0f);
        for (int i = 0; i < N; i++)
        {
            const float c = (float(i) + 0.5f) / kMask - 0.5f;
            const int k0 = int(std::floor(c)) - 1;
            for (int k = k0; k < k0 + 4; k++)
                up[size_t(i)] += in[size_t(std::clamp(k, 0, n - 1)) * stride] * Cubic(c - float(k));
        }
        const int r = int(sigma * 3) + 1;
        for (int i = 0; i < N; i++)
        {
            float s = 0, t = 0;
            for (int k = -r; k <= r; k++)
            {
                const float e = std::exp(-float(k * k) / (2 * sigma * sigma));
                s += up[size_t(std::clamp(i + k, 0, N - 1))] * e, t += e;
            }
            out[size_t(i) * ostride] = s / t;
        }
    };
    g.m.resize(size_t(W) * H);
    for (int y = 0; y < g.th; y++)
        resample(&src[size_t(y) * g.tw], g.tw, 1, &tmp[size_t(y) * W], W, 1, blur * kMask);
    for (int x = 0; x < W; x++)
        resample(&tmp[size_t(x)], g.th, W, &g.m[size_t(x)], H, W, blur * kMask);
    for (float& v : g.m)
    {
        const float t = std::clamp((v - lo) / (hi - lo), 0.0f, 1.0f);
        v = t * t * (3 - 2 * t);
    }
    return g;
}

struct Lettering
{
    Glyph lcd[12];  // 0-9 R N
    Glyph dial[10]; // 0-9
    Glyph unit;
    int have = 0; // bits: the sources read
};
std::mutex g_mu;
Lettering g_let;
uint64_t g_unitHash = 0;
unsigned g_round = 0; // the lettering read last changed
std::atomic<int> g_have{ 0 };
std::map<uint64_t, std::shared_ptr<const GsTexture>> g_made;

std::vector<float> Texels(const GsTexture& t, int x0, int y0, int w, int h, float full)
{
    std::vector<float> a(size_t(w) * h, 0.0f);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if (x0 + x >= 0 && y0 + y >= 0 && x0 + x < int(t.w) && y0 + y < int(t.h))
            {
                const uint32_t c = t.pixels[size_t(y0 + y) * t.w + x0 + x];
                a[size_t(y) * w + x] = float(c >> 24) / 255 * (full > 0 ? float(c & 0xFF) / full : 1.0f);
            }
    return a;
}

// the HUD numerals' sheet: two rows, R N D 9 8 7 6 5 and 4 3 2 0 1, clear texels between the characters
bool ReadLcd(const GsTexture& t)
{
    if (t.w < 125 || t.h < 40)
        return false;
    const std::vector<float> a = Texels(t, 0, 0, 125, 40, 255);
    auto on = [&](int x, int y) { return a[size_t(y) * 125 + x] > 0.12f; };
    int row = 0;
    static const char* const kRows[2] = { "RND98765", "43201" };
    Glyph out[12];
    for (int y = 0; y < 40 && row < 2;)
    {
        auto rowOn = [&](int yy) { for (int x = 0; x < 125; x++) if (on(x, yy)) return true; return false; };
        if (!rowOn(y)) { y++; continue; }
        int y1 = y;
        while (y1 < 40 && rowOn(y1)) y1++;
        size_t n = 0;
        const std::string_view chars = kRows[row];
        for (int x = 0; x < 125 && n < chars.size();)
        {
            auto colOn = [&](int xx) { for (int yy = y; yy < y1; yy++) if (on(xx, yy)) return true; return false; };
            if (!colOn(x)) { x++; continue; }
            int x1 = x;
            while (x1 < 125 && colOn(x1)) x1++;
            const char c = chars[n++];
            const int slot = c == 'R' ? 10 : c == 'N' ? 11 : c == 'D' ? -1 : c - '0';
            if (slot >= 0)
                out[slot] = MakeGlyph(Texels(t, x, y, x1 - x, y1 - y, 255), x1 - x, y1 - y, 0.34f, 0.26f, 0.66f);
            x = x1;
        }
        if (n != chars.size() || y1 - y < 8)
            return false;
        row++, y = y1;
    }
    if (row < 2)
        return false;
    for (int i = 0; i < 12; i++)
        g_let.lcd[i] = std::move(out[i]);
    return true;
}

// the bumper dials' numerals, by where they sit on the 7000 and the 9000 rpm faces (y, x, h, w, from digit `first`)
bool ReadDial(const GsTexture& t, bool nine)
{
    static const int k7[8][4] = { { 65, 11, 7, 7 }, { 39, 16, 7, 4 }, { 19, 33, 7, 7 }, { 10, 57, 7, 8 }, { 18, 83, 6, 7 }, { 36, 102, 7, 7 }, { 63, 109, 7, 7 }, { 88, 101, 7, 7 } };
    static const int k9[2][4] = { { 65, 109, 7, 7 }, { 87, 101, 7, 7 } };
    const int n = nine ? 2 : 8;
    Glyph out[8];
    for (int i = 0; i < n; i++)
    {
        const int* r = nine ? k9[i] : k7[i];
        const std::vector<float> a = Texels(t, r[1] - 1, r[0] - 1, r[3] + 2, r[2] + 2, 135);
        if (*std::max_element(a.begin(), a.end()) < 0.3f)
            return false;
        out[i] = MakeGlyph(a, r[3] + 2, r[2] + 2, 0.22f, 0.2f, 0.78f);
    }
    for (int i = 0; i < n; i++)
        g_let.dial[nine ? 8 + i : i] = std::move(out[i]);
    return true;
}

bool ReadUnit(const GsTexture& t)
{
    if (t.w > 64 || t.h > 16)
        return false;
    std::vector<float> a = Texels(t, 0, 0, int(t.w), int(t.h), 0);
    const float top = *std::max_element(a.begin(), a.end());
    if (top < 0.1f)
        return false;
    int w = 0;
    for (size_t i = 0; i < a.size(); i++)
        if ((a[i] /= top) > 0.1f)
            w = std::max(w, int(i % t.w) + 1);
    std::vector<float> c(size_t(w) * t.h);
    for (size_t y = 0; y < t.h; y++)
        for (int x = 0; x < w; x++)
            c[y * w + x] = a[y * t.w + x];
    g_let.unit = MakeGlyph(c, w, int(t.h), 0.2f, 0.12f, 0.7f);
    return true;
}

// ---- drawing
struct Col { float r, g, b, a; };
constexpr Col Hex(uint32_t c, float a = 1) { return { float(c >> 16 & 255) / 255, float(c >> 8 & 255) / 255, float(c & 255) / 255, a }; }
Col Mix(Col a, Col b, float t)
{
    t = std::clamp(t, 0.0f, 1.0f);
    return { a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t };
}
Col Stops(std::initializer_list<std::pair<float, Col>> s, float t)
{
    const std::pair<float, Col>* p = s.begin();
    if (t <= p->first) return p->second;
    for (const auto* n = p + 1; n != s.end(); p = n++)
        if (t <= n->first)
            return Mix(p->second, n->second, (t - p->first) / (n->first - p->first));
    return p->second;
}

struct V2 { float x, y; };
struct Canvas
{
    float ox, oy, s; // the unit at the first pixel's corner, pixels a unit
    int w, h;
    std::vector<Col> px; // premultiplied
    Canvas(float x0, float y0, float x1, float y1, float scale) : ox(x0), oy(y0), s(scale), w(int(std::lround((x1 - x0) * scale))), h(int(std::lround((y1 - y0) * scale)))
    {
        px.assign(size_t(w) * h, Col{});
    }
    // cov(x, y): 0..1 at a unit position; col(x, y): its colour. Within x0..x1, y0..y1
    template <class Cov, class Colour>
    void Fill(float x0, float y0, float x1, float y1, Cov&& cov, Colour&& col)
    {
        const int px0 = std::max(0, int((x0 - ox) * s) - 1), px1 = std::min(w, int((x1 - ox) * s) + 2);
        const int py0 = std::max(0, int((y0 - oy) * s) - 1), py1 = std::min(h, int((y1 - oy) * s) + 2);
        for (int y = py0; y < py1; y++)
            for (int x = px0; x < px1; x++)
            {
                const float ux = ox + (float(x) + 0.5f) / s, uy = oy + (float(y) + 0.5f) / s;
                const float k = cov(ux, uy);
                if (k <= 0) continue;
                Col c = col(ux, uy);
                const float a = c.a * std::min(k, 1.0f);
                Col& d = px[size_t(y) * w + x];
                d = { c.r * a + d.r * (1 - a), c.g * a + d.g * (1 - a), c.b * a + d.b * (1 - a), a + d.a * (1 - a) };
            }
    }
    template <class Dist, class Colour>
    void Shape(float x0, float y0, float x1, float y1, Dist&& dist, Colour&& col, float soft = 0)
    {
        const float edge = std::max(soft, 1 / s); // the width an edge fades over
        Fill(x0 - edge, y0 - edge, x1 + edge, y1 + edge, [&](float x, float y) {
            const float k = std::clamp(0.5f - dist(x, y) / edge, 0.0f, 1.0f);
            return soft > 0 ? k * k * (3 - 2 * k) : k;
        }, col);
    }
    template <class Dist>
    void Shape(float x0, float y0, float x1, float y1, Dist&& dist, Col c) { Shape(x0, y0, x1, y1, dist, [=](float, float) { return c; }); }

    void Disc(float cx, float cy, float r, Col c) { Shape(cx - r, cy - r, cx + r, cy + r, [=](float x, float y) { return std::hypot(x - cx, y - cy) - r; }, c); }
    template <class Colour>
    void Ring(float cx, float cy, float r, float width, Colour&& col)
    {
        const float o = r + width;
        Shape(cx - o, cy - o, cx + o, cy + o, [=](float x, float y) { return std::fabs(std::hypot(x - cx, y - cy) - r) - width / 2; }, col);
    }
    template <class Colour>
    void Box(float x0, float y0, float x1, float y1, float r, Colour&& col) { Shape(x0, y0, x1, y1, [=](float x, float y) { return BoxDist(x, y, x0, y0, x1, y1, r); }, col); }
    static float BoxDist(float x, float y, float x0, float y0, float x1, float y1, float r)
    {
        const float qx = std::fabs(x - (x0 + x1) / 2) - (x1 - x0) / 2 + r, qy = std::fabs(y - (y0 + y1) / 2) - (y1 - y0) / 2 + r;
        return std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f)) + std::min(std::max(qx, qy), 0.0f) - r;
    }
    void Line(V2 a, V2 b, float width, Col c)
    {
        const float len = std::hypot(b.x - a.x, b.y - a.y), dx = (b.x - a.x) / len, dy = (b.y - a.y) / len, m = width;
        Shape(std::min(a.x, b.x) - m, std::min(a.y, b.y) - m, std::max(a.x, b.x) + m, std::max(a.y, b.y) + m, [=](float x, float y) {
            const float t = (x - a.x) * dx + (y - a.y) * dy, n = std::fabs((x - a.x) * dy - (y - a.y) * dx);
            return std::max(n - width / 2, std::max(-t, t - len));
        }, c);
    }
    // an arc band round (0, 0), degrees
    void Band(float r0, float r1, float a0, float a1, Col c)
    {
        float x0 = r1, y0 = r1, x1 = -r1, y1 = -r1; // (its box: points along both edges, and what the arc bulges between)
        for (int i = 0; i <= 16; i++)
            for (const float r : { r0, r1 })
            {
                const float a = (a0 + (a1 - a0) * float(i) / 16) * kPi / 180, x = r * std::cos(a), y = r * std::sin(a);
                x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
            }
        const float bulge = r1 * (1 - std::cos((a1 - a0) / 32 * kPi / 180));
        Shape(x0 - bulge, y0 - bulge, x1 + bulge, y1 + bulge, [=](float x, float y) {
            const float r = std::sqrt(x * x + y * y);
            const float off = AngleFrom(x, y, (a0 + a1) / 2), half = (a1 - a0) / 2;
            return std::max(std::max(r0 - r, r - r1), (std::fabs(off) - half) * kPi / 180 * r);
        }, c);
    }
    // the angle from `mid` to (x, y), -180..180
    static float AngleFrom(float x, float y, float mid)
    {
        float a = std::atan2(y, x) * 180 / kPi - mid;
        return a - 360 * std::floor((a + 180) / 360);
    }
    // a glyph, its texel (0, 0) at x, y, texels sx by sy units
    void Draw(const Glyph& g, float x, float y, float sx, float sy, Col c)
    {
        if (!g) return;
        const float gx = x - kPad * sx, gy = y - kPad * sy;
        const float fx = kMask / (sx * s), fy = kMask / (sy * s); // mask pixels under one of ours
        const int nx = std::max(1, int(fx + 0.5f)), ny = std::max(1, int(fy + 0.5f));
        Fill(gx, gy, gx + g.tw * sx, gy + g.th * sy, [&](float ux, float uy) {
            const float mx = (ux - gx) / sx * kMask, my = (uy - gy) / sy * kMask;
            float k = 0;
            for (int j = 0; j < ny; j++)
                for (int i = 0; i < nx; i++)
                {
                    const float px_ = mx + (float(i) - float(nx - 1) / 2) * fx / float(nx) - 0.5f, py_ = my + (float(j) - float(ny - 1) / 2) * fy / float(ny) - 0.5f;
                    const int x0 = int(std::floor(px_)), y0 = int(std::floor(py_));
                    const float tx = px_ - float(x0), ty = py_ - float(y0);
                    auto at = [&](int xx, int yy) { return xx < 0 || yy < 0 || xx >= g.tw * kMask || yy >= g.th * kMask ? 0.0f : g.m[size_t(yy) * g.tw * kMask + xx]; };
                    k += (at(x0, y0) * (1 - tx) + at(x0 + 1, y0) * tx) * (1 - ty) + (at(x0, y0 + 1) * (1 - tx) + at(x0 + 1, y0 + 1) * tx) * ty;
                }
            return k / float(nx * ny);
        }, [=](float, float) { return c; });
    }
    std::shared_ptr<GsTexture> Texture(Col under) const
    {
        auto t = std::make_shared<GsTexture>();
        t->w = 1024, t->h = 512; // (as the TEX0 says)
        t->pixels.assign(size_t(1024) * 512, 0);
        for (size_t i = 0; i < px.size(); i++)
        {
            const Col& c = px[i];
            const float a = c.a, k = a > 0 ? 1 / a : 0; // (where nothing is drawn, the colour a filtered edge fades to)
            const Col o = a > 0 ? Col{ c.r * k, c.g * k, c.b * k, a } : Col{ under.r, under.g, under.b, 0 };
            auto b = [](float v) { return uint32_t(std::clamp(v, 0.0f, 1.0f) * 255 + 0.5f); };
            t->pixels[i / size_t(w) * 1024 + i % size_t(w)] = b(o.r) | b(o.g) << 8 | b(o.b) << 16 | b(o.a) << 24;
        }
        hal::HashTexture(*t);
        return t;
    }
};

// ---- the three gauges (dial_hud.c has the same centres, regions and angles)
constexpr Col kIce = Hex(0x9fc0ea), kLilac = Hex(0xc9c0d2), kRed = Hex(0xc9151b), kInk = Hex(0x0f1012), kUnitCol = Hex(0xa79fb2);
struct Style { float x0, y0, x1, y1, a0, sweep, R; int segs; };
constexpr Style kStyles[3] = { { -110, -64, 64, 64, 152, 236, 60, 44 }, { -84, -84, 84, 36, 184, 172, 80, 56 }, { -80, -64, 66, 64, 140, 245, 60, 0 } };
constexpr int kMax[9] = { 4, 5, 6, 7, 8, 9, 10, 12, 18 };

V2 At(float r, float deg) { return { r * std::cos(deg * kPi / 180), r * std::sin(deg * kPi / 180) }; }

void Rim(Canvas& c, float cx, float cy, float r, float width, std::initializer_list<std::pair<float, Col>> stops)
{
    c.Ring(cx, cy, r, width, [=](float, float y) { return Stops(stops, (y - (cy - r)) / (2 * r)); });
}
const std::initializer_list<std::pair<float, Col>> kGlint = { { 0.0f, Hex(0xe6e9ee, 0.95f) }, { 1.0f, Hex(0xe6e9ee, 0.12f) } };
const std::initializer_list<std::pair<float, Col>> kSilver = { { 0.0f, Hex(0xeef1f5) }, { 0.35f, Hex(0x8b8f97) }, { 0.7f, Hex(0x4b4e54) }, { 1.0f, Hex(0x9ca1aa) } };

void FaceDisc(Canvas& c, float R)
{
    c.Shape(-R, -R, R, R, [=](float x, float y) { return std::sqrt(x * x + y * y) - R; }, [=](float x, float y) {
        const float t = std::hypot(x, y + 0.24f * R) / (1.36f * R);
        return Stops({ { 0.0f, Hex(0x2b2d31, 0.74f) }, { 0.75f, Hex(0x121315, 0.86f) }, { 1.0f, Hex(0x08090a, 0.92f) } }, t);
    });
}

void Tile(Canvas& c, float x, float y, float w, float h)
{
    c.Box(x - w / 2, y - h / 2, x + w / 2, y + h / 2, 1.6f, [=](float, float uy) { return Mix(Hex(0xb6d0f2), Hex(0x86a9d6), (uy - y + h / 2) / h); });
    c.Shape(x - w / 2, y - h / 2, x + w / 2, y + h / 2, [=](float ux, float uy) {
        return std::fabs(Canvas::BoxDist(ux, uy, x - w / 2 + 0.5f, y - h / 2 + 0.5f, x + w / 2 - 0.5f, y + h / 2 - 0.5f, 1.3f)) - 0.3f;
    }, Hex(0xdbe9fb, 0.45f));
}

void Unit(Canvas& c, const Lettering& let, float x, float y, float k)
{
    const Glyph& g = let.unit;
    c.Draw(g, x - float(g.tw - 2 * kPad) / 2 * k, y - float(g.th - 2 * kPad) / 2 * k, k, k, kUnitCol);
}

void Numerals(Canvas& c, const Lettering& let, float r, float a0, float sweep, int mx, float red)
{
    const int step = mx > 10 ? 2 : 1;
    const float h = mx <= 9 ? 9.6f : 8.6f, u = h / 9;
    for (int i = 0; i <= mx; i += step)
    {
        const V2 p = At(r, a0 + sweep * float(i) / float(mx));
        const Glyph* g[2] = { &let.dial[i >= 10 ? i / 10 : i], i >= 10 ? &let.dial[i % 10] : nullptr };
        float tot = 0; // (a glyph's texels: the numeral, one more round it, the mask's pad)
        for (const Glyph* k : g)
            if (k) tot += float(k->tw - 2 * kPad - 2) * u + (tot > 0 ? 1.2f : 0);
        float x = p.x - tot / 2;
        for (const Glyph* k : g)
            if (k)
            {
                c.Draw(*k, x - u, p.y - float(k->th - 2 * kPad) * u / 2, u, u, float(i) >= red ? Hex(0xffb0aa) : Hex(0xddd6e4));
                x += float(k->tw - 2 * kPad - 2) * u + 1.2f;
            }
    }
}

void Ticks(Canvas& c, float r, float a0, float sweep, int mx, float red, float major, float minor, float mw, float nw)
{
    const int sub = mx > 10 ? 2 : 4;
    for (int i = 0; i <= mx * sub; i++)
    {
        const bool whole = i % sub == 0, half = i % sub == sub / 2;
        const float l = whole ? major : half ? major * 0.75f : minor, w = whole ? mw : half ? mw * 0.75f : nw;
        const float v = float(i) / float(sub), a = a0 + sweep * v / float(mx);
        c.Line(At(r, a), At(r - l, a), w, v >= red ? Hex(0xff8d87) : kLilac);
    }
}

// the rev ribbon's segments, lit or not
void Ribbon(Canvas& c, int style, int mx, float red, bool lit)
{
    const Style& st = kStyles[style];
    for (int i = 0; i < st.segs; i++)
    {
        const float k = float(i) / float(st.segs), gap = style == 0 ? 0.55f : 0.3f;
        const float b0 = st.a0 + st.sweep * k + gap, b1 = st.a0 + st.sweep * float(i + 1) / float(st.segs) - gap;
        const bool hot = (float(i) + 0.5f) / float(st.segs) * float(mx) >= red;
        const Col col = lit ? (hot ? kRed : kIce) : hot ? Hex(0x7a1a1c) : style == 0 ? Hex(0x3a3d43, 0.75f) : Hex(0x44474d);
        if (style == 0)
            c.Band(st.R - 6.6f, st.R - 2.6f, b0, b1, col);
        else
            c.Band(st.R - 2 - (3.5f + 5 * k), st.R - 2, b0, b1, col);
    }
}

void Cubic3(std::vector<V2>& p, V2 a, V2 b, V2 c, V2 d)
{
    for (int i = 1; i <= 16; i++)
    {
        const float t = float(i) / 16, s = 1 - t;
        p.push_back({ s * s * s * a.x + 3 * s * s * t * b.x + 3 * s * t * t * c.x + t * t * t * d.x, s * s * s * a.y + 3 * s * s * t * b.y + 3 * s * t * t * c.y + t * t * t * d.y });
    }
}
float ToLine(const std::vector<V2>& p, float x, float y, bool closed, bool* inside)
{
    float best = 1e9f;
    bool in = false;
    for (size_t i = 0; i + (closed ? 0 : 1) < p.size(); i++)
    {
        const V2 a = p[i], b = p[(i + 1) % p.size()];
        const float ex = b.x - a.x, ey = b.y - a.y, len = ex * ex + ey * ey;
        const float t = len > 0 ? std::clamp(((x - a.x) * ex + (y - a.y) * ey) / len, 0.0f, 1.0f) : 0;
        const float px_ = x - a.x - t * ex, py_ = y - a.y - t * ey;
        best = std::min(best, px_ * px_ + py_ * py_);
        if ((a.y > y) != (b.y > y) && x < a.x + (y - a.y) / (b.y - a.y) * ex)
            in = !in;
    }
    if (inside) *inside = in;
    return std::sqrt(best);
}

void Face(Canvas& c, int style, int mx, float red, const Lettering& let)
{
    const Style& st = kStyles[style];
    const float R = st.R;
    if (style == 0)
    {
        // the console: a bar out of the dial, its top edge scooped round the rim
        const float x = -106, y = 31, yb = 59.4f;
        std::vector<V2> top{ { x, yb - 3 }, { x, y + 3 } };
        Cubic3(top, { x, y + 3 }, { x, y + 1 }, { x + 1, y }, { x + 3, y });
        top.push_back({ -76, y });
        Cubic3(top, { -76, y }, { -66, y }, { -62, y - 9 }, { -58.6f, y - 19 });
        std::vector<V2> body = top;
        body.push_back({ 0, 0 }), body.push_back({ 0, yb }), body.push_back({ x + 3, yb });
        Cubic3(body, { x + 3, yb }, { x + 1, yb }, { x, yb - 1 }, { x, yb - 3 });
        auto beyond = [=](float ux, float uy) { return R - std::hypot(ux, uy); };
        c.Shape(x, 0, 0, yb, [&](float ux, float uy) { const float out = beyond(ux, uy); if (out > 2) return out; bool in; const float d = ToLine(body, ux, uy, true, &in); return std::max(in ? -d : d, out); }, Hex(0x0f1012, 0.82f));
        c.Shape(x, 0, 0, yb, [&](float ux, float uy) { const float out = beyond(ux, uy); return out > 2 ? out : std::max(ToLine(top, ux, uy, false, nullptr) - 0.5f, out); }, Hex(0xe6e9ee, 0.5f));
        FaceDisc(c, R);
        Rim(c, 0, 0, R - 0.5f, 1.3f, kGlint);
        Ribbon(c, style, mx, red, false);
        Ticks(c, R - 8.6f, st.a0, st.sweep, mx, red, 5.5f, 3, 1.5f, 0.8f);
        Numerals(c, let, R - 20, st.a0, st.sweep, mx, red);
        c.Disc(0, -20, 3.65f, Hex(0x3a3d42));
        c.Disc(0, -20, 3.15f, Hex(0x050505));
        Unit(c, let, 0, 43, 0.9f);
        Tile(c, -71.5f, 45.2f, 19, 20.5f);
    }
    else if (style == 1)
    {
        c.Band(R - 25, R + 1, 180, 360, Hex(0x0f1012, 0.72f));
        c.Shape(-R - 2, -R - 2, R + 2, 0, [=](float x, float y) { return std::max(std::fabs(std::sqrt(x * x + y * y) - R - 1) - 0.6f, y); },
                [=](float, float y) { return Mix(Hex(0xe6e9ee, 0.95f), Hex(0xe6e9ee, 0.12f), (y + R) / R); });
        Ribbon(c, style, mx, red, false);
        Numerals(c, let, R - 18, st.a0 + 3, st.sweep - 6, mx, red);
        const float x0 = -81, x1 = 81, y = 1;
        c.Box(x0, y, x1, y + 32, 2.5f, [](float, float) { return Hex(0x0f1012, 0.72f); });
        c.Line({ x0 + 2, y + 0.4f }, { x1 - 2, y + 0.4f }, 0.8f, Hex(0xdfe3ea, 0.45f));
        Tile(c, x0 + 46, y + 16, 22, 23);
        Unit(c, let, x1 - 19, y + 21, 1);
        c.Line({ x0 + 68, y + 6 }, { x0 + 68, y + 26 }, 0.8f, Hex(0xffffff, 0.16f));
    }
    else
    {
        c.Shape(-R - 4, -R - 4, R + 4, R + 4, [=](float x, float y) { return std::hypot(x - 1, y - 2) - R - 1; }, [](float, float) { return Hex(0, 0.45f); }, 5);
        FaceDisc(c, R);
        Rim(c, 0, 0, R - 1.2f, 2.6f, kSilver);
        c.Ring(0, 0, R - 3, 1, [](float, float) { return Hex(0, 0.6f); });
        if (red < float(mx))
            c.Band(R - 8.5f, R - 4.2f, st.a0 + st.sweep * red / float(mx), st.a0 + st.sweep, kRed);
        Ticks(c, R - 4.5f, st.a0, st.sweep, mx, 99, 8, 4.5f, 1.7f, 0.8f);
        Numerals(c, let, R - 20, st.a0, st.sweep, mx, 99);
        c.Box(-21.4f, 14.6f, 21.4f, 35.4f, 2.4f, [](float, float) { return Hex(0x54585f); });
        c.Box(-20.6f, 15.4f, 20.6f, 34.6f, 1.6f, [](float, float) { return Hex(0x05070a); });
        Unit(c, let, 0, 44, 0.85f);
        c.Disc(-55, 38, 20, Hex(0x0c0d0f, 0.95f));
        Rim(c, -55, 38, 19, 2, kSilver);
        Tile(c, -55, 38, 18, 20);
    }
}

// The moving parts. Needle: along x from (4, 6), 0 at its tail; hub round (100, 8); lamp round (120, 8); the numerals 0-9 R N
// in 17 x 22 cells from (0, 16), each glyph's texel (0, 0) two units in.
constexpr float kSpriteW = 208, kSpriteH = 40;
void Sprites(Canvas& c, int style, const Lettering& let)
{
    static const float kNeedle[3][4] = { { -8, 51, 1.7f, 0.75f }, { 53, 83, 1.3f, 0.9f }, { -11, 53, 1.9f, 0.7f } };
    const float len = kNeedle[style][1] - kNeedle[style][0], w0 = kNeedle[style][2], w1 = kNeedle[style][3];
    auto needle = [=](float x, float y) { return std::max(std::max(-x, x - len), std::fabs(y) - (w0 + (w1 - w0) * x / len)); };
    c.Shape(0, 0, len + 8, 12, [=](float x, float y) { return needle(x - 5, y - 7.6f); }, [](float, float) { return Hex(0, 0.45f); }, 4);
    c.Shape(0, 0, len + 8, 12, [=](float x, float y) { return needle(x - 4, y - 6); }, [=](float x, float y) {
        const float hw = w0 + (w1 - w0) * std::clamp((x - 4) / len, 0.0f, 1.0f);
        return Stops({ { 0.0f, Hex(0xff4b40) }, { 0.5f, Hex(0xe0171b) }, { 1.0f, Hex(0x8d0b0e) } }, ((y - 6) / hw + 1) / 2);
    });
    if (style == 0)
    {
        c.Disc(100, 8, 5.6f, Hex(0x6d7178));
        c.Disc(100, 8, 4.8f, Hex(0x17181b));
    }
    else if (style == 2)
    {
        c.Disc(100, 8, 6, Hex(0x222428));
        Rim(c, 100, 8, 6, 1.2f, kSilver);
    }
    c.Shape(112, 0, 128, 16, [](float x, float y) { return std::hypot(x - 120, y - 8) - 3.6f; }, [](float, float) { return Hex(0xff2a22, 0.5f); }, 6);
    c.Disc(120, 8, 3.4f, Hex(0xff2a22));
    for (int i = 0; i < 12; i++)
        c.Draw(let.lcd[i], float(i) * 17 + 2, 18, 1, 1, Hex(0xffffff));
}
}

namespace hal
{
std::shared_ptr<const GsTexture> DialTexture(uint64_t tex0, const std::shared_ptr<const GsTexture>& before)
{
    const uint32_t lo = uint32_t(tex0), what = lo & 7, style = (lo >> 3) & 3, scale = (lo >> 5) & 15, red50 = uint32_t(tex0 >> 37) & 0x3FFF;
    std::lock_guard lock(g_mu);
    if (what == kDialCapture)
    {
        // (the sheets' spare texels are whatever else is in GS memory, so only the unit label's content tells a change)
        if (!before || (style < 3 ? (g_let.have >> style & 1) != 0 : before->hash == g_unitHash))
            return nullptr;
        const bool ok = style == 0 ? ReadLcd(*before) : style == 3 ? ReadUnit(*before) : ReadDial(*before, style == 2);
        if (ok)
        {
            if (style == 3)
                g_unitHash = before->hash;
            g_let.have |= 1 << style;
            g_made.clear(), g_round++;
            g_have = g_let.have;
        }
        static int said[4];
        if (!said[style]++)
            Log("race gauge: lettering %u %s (%ux%u)", style, ok ? "read" : "not found", before->w, before->h);
        return nullptr;
    }
    static const std::shared_ptr<const GsTexture> none = [] { // (nothing, until a picture is made)
        auto t = std::make_shared<GsTexture>();
        t->w = t->h = 4;
        t->pixels.assign(16, 0);
        HashTexture(*t);
        return t;
    }();
    if (g_let.have != 15 || style > 2 || scale > 8)
        return none;
    const auto it = g_made.find(tex0);
    if (it != g_made.end())
        return it->second ? it->second : none;
    // Made on a thread of its own (a face takes over 100 ms, and this one draws the race); nothing shows until then
    g_made[tex0] = nullptr;
    std::thread([=, let = g_let, round = g_round] {
        const auto t0 = std::chrono::steady_clock::now();
        const float s = gt4_dial_px();
        std::shared_ptr<GsTexture> t;
        if (what == kDialSprites)
        {
            Canvas c(0, 0, kSpriteW, kSpriteH, s);
            Sprites(c, int(style), let);
            t = c.Texture(Hex(0xffffff));
        }
        else
        {
            const Style& st = kStyles[style];
            Canvas c(st.x0, st.y0, st.x1, st.y1, s);
            const float red = red50 ? float(red50) / 20 : 99.0f;
            if (what == kDialFace)
                Face(c, int(style), kMax[scale], red, let);
            else
                Ribbon(c, int(style), kMax[scale], red, true);
            t = c.Texture(what == kDialFace ? kInk : kIce);
        }
        Log("race gauge: picture %u of %s made, %.0f ms", what, style == 0 ? "Console" : style == 1 ? "Sweep" : "Heritage",
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
        std::lock_guard lock(g_mu);
        if (round == g_round)
            g_made[tex0] = t;
    }).detach();
    return none;
}
}

// gt4.ini race_gauge (GT4_RACE_GAUGE over it): 0 the game's own readout, 1 Console, 2 Sweep, 3 Heritage
extern "C" int GT4_GAME_ABI gt4_dial_style(void)
{
    static const int forced = [] {
        const char* e = getenv("GT4_RACE_GAUGE");
        return e ? int(ParseRaceGauge(e)) : -1;
    }();
    return forced >= 0 ? forced : int(GetSettings().raceGauge);
}
// the lettering has been read
extern "C" int GT4_GAME_ABI gt4_dial_ready(void) { return g_have == 15; }
