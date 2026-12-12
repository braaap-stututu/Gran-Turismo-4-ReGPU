// hud_art.h: the race HUD's pictures, drawn as shapes. All measures are in the originals' texels; each shape was
// fitted so that, averaged back down to those texels, it gives the original picture.
#include "hal/hud_art.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <thread>
#include <unordered_map>
#include <vector>

#include "host/log.h"

namespace
{
using hal::GsTexture;
constexpr int N = int(hal::kHudArtScale);

// A stroke: a line through points, each corner rounded by its radius, cut square at its ends and to a box.
// The horizontal parts of the numerals are kPen wide, the upright ones a little more (Glyph::pen)
struct Point { float x, y, r = 0; };
struct Box { float x0, y0, x1, y1; };
struct Stroke { std::vector<Point> p; Box clip{ 0, 0.94f, 82, 17.06f }; };
struct Glyph { char c; int x, y; float pen; std::vector<Stroke> strokes; }; // x, y: its cell in the font's picture
constexpr float kPen = 2.34f;
constexpr int kCellW = 14, kCellH = 18;

// The race numerals' font (one picture, two rows of 14 x 18 cells), in each cell's texels
const Glyph kNumeralGlyphs[] = {
    { 'R', 1, 1, 2.34f, { { { { 2.51f, 0.94f }, { 2.51f, 17.06f } } },
                           { { { 2.51f, 2.11f }, { 11.5f, 2.11f, 2.2f }, { 11.5f, 9.07f, 2.2f }, { 2.51f, 9.07f } } },
                           { { { 4.67f, 9.27f }, { 12.16f, 18.2f } }, { 0, 9.07f, 14, 17.06f } } } },
    { 'N', 16, 1, 2.33f, { { { { 2.92f, 0.94f }, { 2.92f, 17.06f } } },
                           { { { 11.09f, 0.94f }, { 11.09f, 17.06f } } },
                           { { { 3.43f, -0.5f }, { 10.62f, 18.5f } }, { 1.75f, 0.94f, 12.26f, 17.06f } } } },
    { 'D', 31, 1, 2.33f, { { { { 2.51f, 0.94f }, { 2.51f, 17.06f } } },
                           { { { 2.51f, 2.11f }, { 11.11f, 2.11f, 2.52f }, { 11.11f, 15.89f, 2.52f }, { 2.51f, 15.89f } } } } },
    { '9', 46, 1, 2.45f, { { { { 11.44f, 7 }, { 11.44f, 2.11f, 2.52f }, { 2.5f, 2.11f, 2.52f }, { 2.5f, 10.09f, 2.52f }, { 11.44f, 10.09f } } },
                           { { { 11.44f, 6 }, { 11.44f, 15.89f, 2.52f }, { 2.42f, 15.89f } } } } },
    { '8', 61, 1, 2.55f, { { { { 7, 8.78f }, { 2.31f, 8.78f, 2.65f }, { 2.31f, 2.11f, 2.65f }, { 11.29f, 2.11f, 2.65f }, { 11.29f, 8.78f, 2.65f }, { 7, 8.78f } } },
                           { { { 7, 8.78f }, { 2.32f, 8.78f, 2.65f }, { 2.32f, 15.89f, 2.65f }, { 11.31f, 15.89f, 2.65f }, { 11.31f, 8.78f, 2.65f }, { 7, 8.78f } } } } },
    { '7', 76, 1, 2.49f, { { { { 1.01f, 2.11f }, { 11.19f, 2.11f, 0.59f }, { 11.19f, 3.01f, 0.59f }, { 4.76f, 17.6f }, { 4.33f, 18.6f } } } } },
    { '6', 91, 1, 2.65f, { { { { 2.34f, 11 }, { 2.34f, 15.89f, 2.48f }, { 11.33f, 15.89f, 2.48f }, { 11.33f, 7.88f, 2.48f }, { 2.34f, 7.88f } } },
                           { { { 2.34f, 12 }, { 2.34f, 2.11f, 2.48f }, { 11.59f, 2.11f } } } } },
    { '5', 106, 1, 2.62f, { { { { 11.47f, 2.11f }, { 2.33f, 2.11f } } },
                           { { { 2.33f, 0.94f }, { 2.33f, 9.05f } } },
                           { { { 2.33f, 7.88f }, { 11.3f, 7.88f, 2.44f }, { 11.3f, 15.89f, 2.44f }, { 1.05f, 15.89f } } } } },
    { '4', 1, 20, 2.39f, { { { { 6.8f, -0.5f }, { 1.77f, 12.02f } }, { 1, 0.94f, 14, 12.29f } },
                           { { { 1, 11.12f }, { 12.59f, 11.12f } } },
                           { { { 10.11f, 0.94f }, { 10.11f, 17.06f } } } } },
    { '3', 16, 20, 2.56f, { { { { 1.75f, 2.11f }, { 11.3f, 2.11f, 2.43f }, { 11.3f, 8.85f, 2.43f }, { 2.35f, 8.85f } } },
                           { { { 2.35f, 8.85f }, { 11.3f, 8.85f, 2.43f }, { 11.3f, 15.89f, 2.43f }, { 1.01f, 15.89f } } } } },
    { '2', 31, 20, 2.58f, { { { { 1.76f, 2.11f }, { 11.26f, 2.11f, 2.34f }, { 11.26f, 8.83f, 2.34f }, { 2.32f, 8.83f, 2.34f }, { 2.32f, 17.06f } } },
                           { { { 1.82f, 15.89f }, { 12.58f, 15.89f } } } } },
    { '0', 46, 20, 2.62f, { { { { 2.36f, 9 }, { 2.36f, 2.11f, 2.93f }, { 11.35f, 2.11f, 2.93f }, { 11.35f, 15.89f, 2.93f }, { 2.36f, 15.89f, 2.93f }, { 2.36f, 9 } } } } },
    { '1', 61, 20, 2.33f, { { { { 5.1f, 0.94f }, { 5.1f, 17.06f } } },
                           { { { 1.41f, 2.11f }, { 5.1f, 2.11f } } } } },
};
// the speed panel's unit, in the panel's texels
const std::vector<Stroke> kMph{
    { { { 54.76f, 6.59f }, { 54.76f, 10.75f } } },
    { { { 54.76f, 7.09f }, { 58.25f, 7.09f, 1.04f }, { 58.25f, 10.75f } } },
    { { { 58.25f, 8.69f }, { 58.25f, 7.09f, 1.04f }, { 61.62f, 7.09f, 1.04f }, { 61.62f, 10.75f } } },
    { { { 64.77f, 6.59f }, { 64.77f, 12 } } },
    { { { 64.77f, 7.09f }, { 68.62f, 7.09f, 1.04f }, { 68.62f, 10.25f, 1.04f }, { 64.77f, 10.25f } } },
    { { { 71.51f, 5 }, { 71.51f, 10.75f } } },
    { { { 71.51f, 7.09f }, { 75.37f, 7.09f, 1.04f }, { 75.37f, 10.75f } } },
};
const std::vector<Stroke> kKmh{
    { { { 53.76f, 5 }, { 53.76f, 10.75f } } },
    { { { 54.06f, 8.9f }, { 58.31f, 5.78f } }, { 0, 6.54f, 82, 10.75f } },
    { { { 54.66f, 8.4f }, { 58.47f, 11.46f } }, { 0, 6.54f, 82, 10.75f } },
    { { { 59.86f, 6.58f }, { 59.86f, 10.75f } } },
    { { { 59.86f, 7.08f }, { 63.27f, 7.08f, 1.07f }, { 63.27f, 10.75f } } },
    { { { 63.27f, 8.68f }, { 63.27f, 7.08f, 1.07f }, { 66.76f, 7.08f, 1.07f }, { 66.76f, 10.75f } } },
    { { { 72.03f, 4.25f }, { 68.18f, 12.1f } }, { 0, 5, 82, 11.35f } },
    { { { 73.76f, 5 }, { 73.76f, 10.75f } } },
    { { { 73.76f, 7.08f }, { 77.51f, 7.08f, 1.07f }, { 77.51f, 10.75f } } },
};

// the strokes' points with the corners' arcs worked out, x scaled
std::vector<Point> Flatten(const Stroke& s, float sx)
{
    std::vector<Point> in = s.p, out;
    for (Point& p : in)
        p.x *= sx;
    for (size_t i = 0; i < in.size(); i++)
    {
        const Point p = in[i];
        if (i == 0 || i + 1 == in.size() || p.r <= 0)
        {
            out.push_back(p);
            continue;
        }
        float ax = in[i - 1].x - p.x, ay = in[i - 1].y - p.y, bx = in[i + 1].x - p.x, by = in[i + 1].y - p.y;
        const float la = std::hypot(ax, ay), lb = std::hypot(bx, by);
        ax /= la, ay /= la, bx /= lb, by /= lb;
        const float half = 0.5f * std::acos(std::clamp(ax * bx + ay * by, -1.0f, 1.0f));
        const float along = std::min({ p.r / std::tan(half), la, lb }), r = along * std::tan(half);
        const float mx = ax + bx, my = ay + by, ml = std::hypot(mx, my), d = r / std::sin(half);
        const float cx = p.x + mx / ml * d, cy = p.y + my / ml * d;
        const float a0 = std::atan2(p.y + ay * along - cy, p.x + ax * along - cx);
        const float turn = std::remainder(std::atan2(p.y + by * along - cy, p.x + bx * along - cx) - a0, 6.2831853f);
        for (int k = 0; k <= 16; k++)
            out.push_back({ cx + r * std::cos(a0 + turn * k / 16), cy + r * std::sin(a0 + turn * k / 16) });
    }
    return out;
}

float Outside(const Box& b, float x, float y) { return std::max({ b.x0 - x, x - b.x1, b.y0 - y, y - b.y1 }); }
float Coverage(float outside) { return std::clamp(0.5f - outside * N, 0.0f, 1.0f); }

// strokes over a w x h part: how much of each of its N x N finer texels they cover
std::vector<float> Draw(const std::vector<Stroke>& strokes, float pen, float penX, int w, int h)
{
    std::vector<float> out(size_t(w) * N * h * N, 0.0f);
    const float sx = pen / penX; // (an upright line penX wide: drawn pen wide in a picture this much narrower)
    const float reach = pen / 2 + 1.0f / N;
    for (const Stroke& s : strokes)
    {
        const std::vector<Point> p = Flatten(s, sx);
        for (size_t i = 0; i + 1 < p.size(); i++)
        {
            const Point a = p[i], b = p[i + 1];
            const float l = std::hypot(b.x - a.x, b.y - a.y);
            if (l < 1e-5f)
                continue;
            const float lx = (b.x - a.x) / l, ly = (b.y - a.y) / l;
            // only the finer texels this piece can reach
            const int x0 = std::max(0, int(std::floor((std::min(a.x, b.x) - reach) / sx * N))), x1 = std::min(w * N, int(std::ceil((std::max(a.x, b.x) + reach) / sx * N)));
            const int y0 = std::max(0, int(std::floor((std::min(a.y, b.y) - reach) * N))), y1 = std::min(h * N, int(std::ceil((std::max(a.y, b.y) + reach) * N)));
            for (int y = y0; y < y1; y++)
                for (int x = x0; x < x1; x++)
                {
                    float& o = out[size_t(y) * w * N + x];
                    if (o >= 1)
                        continue;
                    const float tx = (float(x) + 0.5f) / N, ty = (float(y) + 0.5f) / N, dx = tx * sx - a.x, dy = ty - a.y;
                    const float u = dx * lx + dy * ly, v = std::fabs(dx * ly - dy * lx), before = std::max(-u, 0.0f), after = std::max(u - l, 0.0f), past = before + after;
                    float d = v - pen / 2;
                    if ((i == 0 && before > 0) || (i + 2 == p.size() && after > 0))
                        d = std::max(d, past); // an end: cut square
                    else if (past > 0)
                        d = std::sqrt(v * v + past * past) - pen / 2; // a joint: round
                    o = std::max(o, Coverage(std::max(d, Outside(s.clip, tx, ty))));
                }
        }
    }
    return out;
}

// a w x h box with rounded corners, one texel in from 0, 0
float Rounded(float w, float h, float r, float x, float y)
{
    const float dx = std::fabs(x - 1 - w / 2) - w / 2 + r, dy = std::fabs(y - 1 - h / 2) - h / 2 + r;
    return Coverage(std::hypot(std::max(dx, 0.0f), std::max(dy, 0.0f)) + std::min(std::max(dx, dy), 0.0f) - r);
}

uint32_t Texel(float r, float g, float b, float a)
{
    const auto c = [](float v) { return uint32_t(std::clamp(v, 0.0f, 255.0f) + 0.5f); };
    return c(r) | c(g) << 8 | c(b) << 16 | c(a) << 24;
}
// every finer texel from fn(x, y), in the original's texels
template <class F> void Fill(GsTexture& t, int w, int h, F&& fn)
{
    for (int y = 0; y < h * N; y++)
        for (int x = 0; x < w * N; x++)
            t.pixels[size_t(y) * t.w + x] = fn((float(x) + 0.5f) / N, (float(y) + 0.5f) / N);
}

void Numerals(GsTexture& t)
{
    std::fill(t.pixels.begin(), t.pixels.end(), 0x00FFFFFFu);
    for (const Glyph& g : kNumeralGlyphs)
    {
        const std::vector<float> m = Draw(g.strokes, kPen, g.pen, kCellW, kCellH);
        for (int y = 0; y < kCellH * N; y++)
            for (int x = 0; x < kCellW * N; x++)
                t.pixels[size_t(g.y * N + y) * t.w + g.x * N + x] = Texel(255, 255, 255, 255 * m[size_t(y) * kCellW * N + x]);
    }
}

// the dark panel behind the speed, deeper at the top, with the unit on it
void SpeedPanel(GsTexture& t, const std::vector<Stroke>& unit, float pen)
{
    static const float kShade[24] = { 147, 146, 145, 144, 142, 140, 137, 133, 129, 123, 118, 111, 104, 97, 90, 84, 78, 73, 71, 68, 66, 65, 63, 62 }; // rows 1 to 24
    const std::vector<float> m = Draw(unit, pen, pen, 82, 26);
    Fill(t, 82, 26, [&](float x, float y) {
        const float row = std::clamp(y - 1.5f, 0.0f, 23.0f);
        const int i = std::min(int(row), 22);
        const float back = (kShade[i] + (kShade[i + 1] - kShade[i]) * (row - float(i))) / 255 * Rounded(80, 24, 1.45f, x, y);
        const float ink = m[size_t(y * N) * 82 * N + size_t(x * N)], a = ink + back * (1 - ink);
        const float grey = a > 0 ? 70 * ink / a : 0;
        return Texel(grey, grey, grey, 255 * a);
    });
}

void GearBox(GsTexture& t)
{
    Fill(t, 24, 26, [](float x, float y) { return Texel(148, 182, 225, 128 * Rounded(22, 24, 1.53f, x, y)); });
}

// 40 bars, 28 blue and 12 red
void RevBar(GsTexture& t)
{
    Fill(t, 160, 10, [](float x, float y) {
        const float in = std::fmod(x, 4.0f), a = 255 * Coverage(Outside(Box{ 0.75f, 1, 3, 7.25f }, in, y));
        return x < 112 ? Texel(148, 182, 225, a) : Texel(168, 0, 0, a);
    });
}

void ShiftLamp(GsTexture& t)
{
    Fill(t, 8, 8, [](float x, float y) {
        const float glow = std::max(0.0f, 1 - ((x - 3.6f) * (x - 3.6f) + (y - 3.1f) * (y - 3.1f)) / 8.5f);
        return Texel(251 + 2 * glow, 84 * glow, 0, 255 * Coverage(std::hypot(x - 4, y - 4) - 3.39f));
    });
}

// the pictures: the texture's size, the part of it the game draws from (CLAMP's region, from 0, 0) and that part's hash
const struct Known { uint32_t tw, th; int w, h; uint64_t hash; const char* name; void (*draw)(GsTexture&); } kKnown[] = {
    { 128, 64, 128, 39, 0x823E2C8721357B82ull, "numerals", Numerals },
    { 128, 32, 82, 26, 0xDAEA05C8840D2115ull, "speed panel, mph", [](GsTexture& t) { SpeedPanel(t, kMph, 1.09f); } },
    { 128, 32, 82, 26, 0x94EFDF02245966FDull, "speed panel, km/h", [](GsTexture& t) { SpeedPanel(t, kKmh, 1.05f); } },
    { 256, 16, 160, 10, 0x65C4CA834B2EE8AFull, "rev bar", RevBar },
    { 32, 32, 24, 26, 0x2A440934CD0D153Full, "gear box", GearBox },
    { 8, 8, 8, 8, 0x9C6F9070F070CADDull, "shift lamp", ShiftLamp },
};

GsTexture g_made[std::size(kKnown)];
std::atomic<bool> g_ready{ false };

// all of them, once, on a thread of their own (40 ms at a race's first picture otherwise)
void DrawAll()
{
    const auto t0 = std::chrono::steady_clock::now();
    for (size_t i = 0; i < std::size(kKnown); i++)
    {
        GsTexture& t = g_made[i];
        t.w = kKnown[i].tw * N, t.h = kKnown[i].th * N;
        t.pixels.assign(size_t(t.w) * t.h, 0);
        kKnown[i].draw(t);
        HashTexture(t);
    }
    g_ready.store(true, std::memory_order_release);
    Log("hud art: %zu pictures drawn in %.0f ms", std::size(kKnown), std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
}

uint64_t HashPart(const GsTexture& tx, int w, int h)
{
    uint64_t v = 0xCBF29CE484222325ull ^ uint64_t(w << 16 | h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            v = (v ^ tx.pixels[size_t(y) * tx.w + x]) * 0x100000001B3ull;
    return v;
}
}

const GsTexture* hal::HudArt(const GsTexture& tx, uint64_t clamp)
{
    static const bool started = [] { std::thread(DrawAll).detach(); return true; }();
    if (!started || !g_ready.load(std::memory_order_acquire))
        return nullptr;
    const int w = int((clamp >> 14) & 0x3FF) + 1, h = int((clamp >> 34) & 0x3FF) + 1;
    if ((clamp & 15) != 10 || (clamp & 0x3FF0) || ((clamp >> 24) & 0x3FF)) // (a region from 0, 0)
        return nullptr;
    bool size = false;
    for (const Known& k : kKnown)
        size = size || (k.w == w && k.h == h && k.tw == tx.w && k.th == tx.h);
    if (!size)
        return nullptr;
    // (by the whole texture's hash: what lies past the part drawn is whatever local memory held)
    static bool told[std::size(kKnown)];
    static std::unordered_map<uint64_t, int> seen; // an index in kKnown, or -1
    if (seen.size() > 4096)
        seen.clear();
    const auto [it, first] = seen.try_emplace(tx.hash ^ clamp * 0x9E3779B97F4A7C15ull, -1);
    if (first)
    {
        const uint64_t hash = HashPart(tx, w, h);
        for (int i = 0; i < int(std::size(kKnown)); i++)
            if (kKnown[i].w == w && kKnown[i].h == h && kKnown[i].hash == hash)
                it->second = i;
    }
    if (first && it->second >= 0 && !told[it->second])
        told[it->second] = true, Log("hud art: %s found", kKnown[it->second].name);
    return it->second < 0 ? nullptr : &g_made[it->second];
}
