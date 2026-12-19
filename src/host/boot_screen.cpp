// The shader precompile screen and the in-game shader compile panel (see boot_screen.h).
//
// Art: advertise/gtloading.img in GT4.VOL, the game's own loading screen pieces: texture 0 is the
// GT mark (128x64, 4-bit), texture 1 the slanted loading blocks (dim and lit). GT4.VOL: a table of
// contents at its start { u32 0xACB990AD, u16 2, u16 2, u32 toc bytes, u32 names at, u32 names
// bytes }, the root directory at 0x14. A directory { u32 name | 1 << 24, u32 n, u32 parent, n - 1
// child offsets }, a file { u32 name | 2 << 24, u32 sector (from the volume's start), u32 bytes,
// u32 ? }; names are bitwise NOT, each ending at 0xFF. A file starting C5 EE F7 FF is deflated:
// { magic, u32 -size, raw deflate }. Tex1: { "Tex1", ..., u16 textures @14, u16 transfers @16,
// u32 their offsets @18 @1C }, a texture 0x28 bytes from its TEX0, a transfer { u32 data offset,
// u16 dbp, u16 dbw, u16 w, u16 h } of PSMCT32 words into GS memory.
#include "boot_screen.h"
#include "hal/cockpit_seat.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

#include "hal/gs_mem.h"
#include "hal/iop.h"
#include "log.h"
#include "png.h"

namespace
{
struct Image
{
    uint32_t w = 0, h = 0;
    std::vector<uint8_t> rgba; // straight alpha
};

uint32_t Le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
uint16_t Le16(const uint8_t* p) { return uint16_t(p[0] | p[1] << 8); }

// ---- raw deflate (RFC 1951), after zlib's puff
struct Inflate
{
    const uint8_t* in;
    size_t n, pos = 0;
    uint32_t buf = 0;
    int cnt = 0;
    bool bad = false;
    std::vector<uint8_t>& out;
    size_t limit;

    uint32_t Bits(int k)
    {
        while (cnt < k)
        {
            if (pos >= n)
            {
                bad = true;
                return 0;
            }
            buf |= uint32_t(in[pos++]) << cnt;
            cnt += 8;
        }
        const uint32_t v = buf & ((1u << k) - 1);
        buf >>= k;
        cnt -= k;
        return v;
    }
    struct Huff
    {
        uint16_t count[16]{}, sym[320]{};
    };
    static bool Build(Huff& h, const uint8_t* lens, int n)
    {
        memset(h.count, 0, sizeof h.count);
        for (int i = 0; i < n; i++)
            h.count[lens[i]]++;
        uint16_t offs[16]{};
        for (int l = 1; l < 15; l++)
            offs[l + 1] = uint16_t(offs[l] + h.count[l]);
        for (int i = 0; i < n; i++)
            if (lens[i])
                h.sym[offs[lens[i]]++] = uint16_t(i);
        return true;
    }
    int Decode(const Huff& h)
    {
        int code = 0, first = 0, index = 0;
        for (int len = 1; len < 16; len++)
        {
            code |= int(Bits(1));
            const int count = h.count[len];
            if (code - count < first)
                return h.sym[index + (code - first)];
            index += count, first += count;
            first <<= 1, code <<= 1;
            if (bad)
                return -1;
        }
        bad = true;
        return -1;
    }
    bool Codes(const Huff& lit, const Huff& dist)
    {
        static const uint16_t lbase[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
        static const uint8_t lext[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
        static const uint16_t dbase[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
        static const uint8_t dext[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };
        for (;;)
        {
            int s = Decode(lit);
            if (s < 0 || bad)
                return false;
            if (s < 256)
            {
                if (out.size() >= limit)
                    return false;
                out.push_back(uint8_t(s));
            }
            else if (s == 256)
                return true;
            else
            {
                s -= 257;
                if (s >= 29)
                    return false;
                const size_t len = lbase[s] + Bits(lext[s]);
                const int ds = Decode(dist);
                if (ds < 0 || ds >= 30)
                    return false;
                const size_t d = dbase[ds] + Bits(dext[ds]);
                if (bad || d > out.size() || out.size() + len > limit)
                    return false;
                for (size_t i = 0; i < len; i++)
                    out.push_back(out[out.size() - d]);
            }
        }
    }
    bool Run()
    {
        for (int last = 0; !last;)
        {
            last = int(Bits(1));
            const uint32_t type = Bits(2);
            if (bad)
                return false;
            if (type == 0)
            {
                buf = 0, cnt = 0;
                if (pos + 4 > n)
                    return false;
                const uint32_t len = Le16(in + pos);
                pos += 4;
                if (pos + len > n || out.size() + len > limit)
                    return false;
                out.insert(out.end(), in + pos, in + pos + len);
                pos += len;
            }
            else if (type == 1)
            {
                static Huff lit, dist;
                static std::once_flag once;
                std::call_once(once, [] {
                    uint8_t l[288];
                    for (int i = 0; i < 288; i++)
                        l[i] = uint8_t(i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8);
                    Build(lit, l, 288);
                    for (int i = 0; i < 30; i++)
                        l[i] = 5;
                    Build(dist, l, 30);
                });
                if (!Codes(lit, dist))
                    return false;
            }
            else if (type == 2)
            {
                const int nlen = int(Bits(5)) + 257, ndist = int(Bits(5)) + 1, ncode = int(Bits(4)) + 4;
                if (nlen > 286 || ndist > 30)
                    return false;
                static const uint8_t order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
                uint8_t lens[320]{};
                for (int i = 0; i < ncode; i++)
                    lens[order[i]] = uint8_t(Bits(3));
                Huff lencode, lit, dist;
                Build(lencode, lens, 19);
                memset(lens, 0, sizeof lens);
                for (int i = 0; i < nlen + ndist;)
                {
                    int s = Decode(lencode);
                    if (s < 0 || bad)
                        return false;
                    if (s < 16)
                        lens[i++] = uint8_t(s);
                    else
                    {
                        uint8_t v = 0;
                        int rep;
                        if (s == 16)
                        {
                            if (i == 0)
                                return false;
                            v = lens[i - 1], rep = 3 + int(Bits(2));
                        }
                        else if (s == 17)
                            rep = 3 + int(Bits(3));
                        else
                            rep = 11 + int(Bits(7));
                        if (i + rep > nlen + ndist)
                            return false;
                        while (rep--)
                            lens[i++] = v;
                    }
                }
                Build(lit, lens, nlen);
                Build(dist, lens + nlen, ndist);
                if (!Codes(lit, dist))
                    return false;
            }
            else
                return false;
        }
        return !bad;
    }
};

// ---- GT4.VOL
bool ReadDisc(uint64_t at, void* dst, uint32_t n) { return hal::DiscRead(at, dst, n); }

bool VolFile(const char* path, std::vector<uint8_t>& out)
{
    uint64_t base = 0, size = 0;
    if (!hal::DiscLocate("GT4.VOL", 0, 0, base, size) || size < 0x20)
        return false;
    uint8_t head[0x14];
    if (!ReadDisc(base, head, sizeof head) || Le32(head) != 0xACB990ADu)
        return false;
    const uint32_t tocBytes = Le32(head + 8);
    if (tocBytes < 0x20 || tocBytes > (4u << 20) || tocBytes > size)
        return false;
    std::vector<uint8_t> toc(tocBytes);
    if (!ReadDisc(base, toc.data(), tocBytes))
        return false;
    const auto word = [&](uint32_t at) { return at < tocBytes && tocBytes - at >= 4 ? Le32(&toc[at]) : 0u; };
    const auto nameIs = [&](uint32_t at, const std::string& want) {
        for (size_t i = 0;; i++, at++)
        {
            if (at >= tocBytes)
                return false;
            const uint8_t c = uint8_t(~toc[at]);
            if (c == 0)
                return i == want.size();
            if (i >= want.size() || c != uint8_t(want[i]))
                return false;
        }
    };
    uint32_t dir = 0x14;
    std::string rest = path;
    for (;;)
    {
        const size_t slash = rest.find('/');
        const std::string part = rest.substr(0, slash);
        const uint32_t n = word(dir + 4);
        if (n == 0 || n > 100000)
            return false;
        uint32_t found = 0;
        for (uint32_t i = 0; i + 1 < n && !found; i++)
        {
            const uint32_t child = word(dir + 12 + 4 * i);
            if (child && nameIs(word(child) & 0xFFFFFF, part))
                found = child;
        }
        if (!found)
            return false;
        const uint32_t kind = word(found) >> 24;
        if (slash == std::string::npos)
        {
            if (kind != 2)
                return false;
            const uint32_t sector = word(found + 4), bytes = word(found + 8);
            if (bytes == 0 || bytes > (64u << 20) || uint64_t(sector) * 2048 + bytes > size)
                return false;
            std::vector<uint8_t> raw(bytes);
            if (!ReadDisc(base + uint64_t(sector) * 2048, raw.data(), bytes))
                return false;
            if (bytes >= 8 && Le32(raw.data()) == 0xFFF7EEC5u)
            {
                const uint32_t want = 0u - Le32(raw.data() + 4);
                if (want == 0 || want > (64u << 20))
                    return false;
                out.clear();
                out.reserve(want);
                Inflate z{ raw.data() + 8, raw.size() - 8, 0, 0, 0, false, out, want };
                if (!z.Run())
                    return false;
                out.resize(want); // (some streams end early: the rest is zero)
            }
            else
                out = std::move(raw);
            return true;
        }
        if (kind != 1)
            return false;
        dir = found;
        rest = rest.substr(slash + 1);
    }
}

// ---- Tex1: transfers into a scratch GS memory, then each texture read back through its TEX0
bool DecodeTex1(const std::vector<uint8_t>& d, std::vector<Image>& out)
{
    if (d.size() < 0x20 || memcmp(d.data(), "Tex1", 4) != 0)
        return false;
    const uint32_t ntex = Le16(&d[0x14]), nxfer = Le16(&d[0x16]), toff = Le32(&d[0x18]), xoff = Le32(&d[0x1C]);
    if (ntex > 64 || nxfer > 64 || toff + uint64_t(ntex) * 0x28 > d.size() || xoff + uint64_t(nxfer) * 12 > d.size())
        return false;
    std::vector<uint8_t> mem(4u << 20);
    for (uint32_t k = 0; k < nxfer; k++)
    {
        const uint8_t* x = &d[xoff + k * 12];
        const uint32_t off = Le32(x), dbp = Le16(x + 4), dbw = Le16(x + 6), w = Le16(x + 8), h = Le16(x + 10);
        if (off + uint64_t(w) * h * 4 > d.size())
            return false;
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t xx = 0; xx < w; xx++)
                memcpy(&mem[hal::gsmem::Addr32(dbp, dbw, xx, y)], &d[off + (size_t(y) * w + xx) * 4], 4);
    }
    for (uint32_t k = 0; k < ntex; k++)
    {
        uint64_t t0;
        memcpy(&t0, &d[toff + k * 0x28], 8);
        const uint32_t tbp = uint32_t(t0 & 0x3FFF), tbw = uint32_t(t0 >> 14) & 63, psm = uint32_t(t0 >> 20) & 63;
        const uint32_t tw = 1u << std::min(10u, uint32_t(t0 >> 26) & 15), th = 1u << std::min(10u, uint32_t(t0 >> 30) & 15);
        const uint32_t cbp = uint32_t(t0 >> 37) & 0x3FFF;
        Image img;
        img.w = tw, img.h = th;
        img.rgba.resize(size_t(tw) * th * 4);
        for (uint32_t y = 0; y < th; y++)
            for (uint32_t x = 0; x < tw; x++)
            {
                uint32_t c;
                const uint32_t v = hal::gsmem::ReadPixel(mem.data(), psm, tbp, tbw, x, y);
                if (psm == 0x14 || psm == 0x13)
                {
                    uint32_t i = v;
                    // (CSA places the CLUT in the GS's CLUT buffer; it is still read from CBP)
                    if (psm == 0x13)
                        i = (i & 0xE7) | ((i & 8) << 1) | ((i & 16) >> 1);
                    const uint32_t cx = psm == 0x13 ? i & 15 : i & 7, cy = psm == 0x13 ? i >> 4 : i >> 3;
                    c = hal::gsmem::Load32(mem.data(), hal::gsmem::Addr32(cbp, 1, cx, cy));
                }
                else if (psm == 0x00)
                    c = v;
                else
                    return false;
                uint8_t* p = &img.rgba[(size_t(y) * tw + x) * 4];
                p[0] = uint8_t(c), p[1] = uint8_t(c >> 8), p[2] = uint8_t(c >> 16);
                p[3] = uint8_t(std::min(255u, (c >> 24) * 2)); // (0x80 is opaque)
            }
        out.push_back(std::move(img));
    }
    return true;
}

struct Art
{
    std::once_flag once;
    bool ok = false;
    Image mark;  // the GT mark, cropped
    Image block; // the lit loading block's shape (coverage in alpha), cropped
} g_art;

Image Crop(const Image& s, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1)
{
    Image o;
    if (x1 > s.w || y1 > s.h || x0 >= x1 || y0 >= y1)
        return o;
    o.w = x1 - x0, o.h = y1 - y0;
    o.rgba.resize(size_t(o.w) * o.h * 4);
    for (uint32_t y = 0; y < o.h; y++)
        memcpy(&o.rgba[size_t(y) * o.w * 4], &s.rgba[((size_t(y0 + y)) * s.w + x0) * 4], size_t(o.w) * 4);
    return o;
}

// the opaque bounds of an image's part: alpha over a quarter
bool Bounds(const Image& s, uint32_t x0, uint32_t x1, uint32_t& bx0, uint32_t& by0, uint32_t& bx1, uint32_t& by1)
{
    bx0 = by0 = UINT32_MAX, bx1 = by1 = 0;
    for (uint32_t y = 0; y < s.h; y++)
        for (uint32_t x = x0; x < x1 && x < s.w; x++)
            if (s.rgba[(size_t(y) * s.w + x) * 4 + 3] > 64)
                bx0 = std::min(bx0, x), by0 = std::min(by0, y), bx1 = std::max(bx1, x + 1), by1 = std::max(by1, y + 1);
    return bx0 < bx1;
}

bool EnsureArt()
{
    std::call_once(g_art.once, [] {
        std::vector<uint8_t> file;
        std::vector<Image> tex;
        if (!VolFile("advertise/gtloading.img", file) || !DecodeTex1(file, tex) || tex.size() < 2 || tex[0].w != 128 || tex[1].w != 128)
        {
            Log("boot screen: GT4's loading art (advertise/gtloading.img) did not read; drawing without it");
            return;
        }
        uint32_t x0, y0, x1, y1;
        if (Bounds(tex[0], 0, 128, x0, y0, x1, y1))
            g_art.mark = Crop(tex[0], x0 > 0 ? x0 - 1 : 0, y0 > 0 ? y0 - 1 : 0, std::min(128u, x1 + 1), std::min(tex[0].h, y1 + 1));
        // two blocks side by side, dim then lit: the right half's
        if (Bounds(tex[1], 64, 128, x0, y0, x1, y1))
            g_art.block = Crop(tex[1], x0 > 0 ? x0 - 1 : 0, y0 > 0 ? y0 - 1 : 0, std::min(128u, x1 + 1), std::min(tex[1].h, y1 + 1));
        g_art.ok = !g_art.mark.rgba.empty() && !g_art.block.rgba.empty();
        Log("boot screen: GT4 loading art read (mark %ux%u, block %ux%u)", g_art.mark.w, g_art.mark.h, g_art.block.w, g_art.block.h);
    });
    return g_art.ok;
}

// ---- drawing into an RGBA8 picture
struct Canvas
{
    uint32_t w, h;
    std::vector<uint8_t>& px;
    void Blend(int x, int y, float r, float g, float b, float a)
    {
        if (a <= 0.0f || x < 0 || y < 0 || x >= int(w) || y >= int(h))
            return;
        a = std::min(a, 1.0f);
        uint8_t* d = &px[(size_t(y) * w + x) * 4];
        d[0] = uint8_t(d[0] + (r - d[0]) * a + 0.5f);
        d[1] = uint8_t(d[1] + (g - d[1]) * a + 0.5f);
        d[2] = uint8_t(d[2] + (b - d[2]) * a + 0.5f);
    }
    void Fill(float x0, float y0, float x1, float y1, const float rgb[3], float a)
    {
        for (int y = std::max(0, int(std::lround(y0))); y < std::min(int(h), int(std::lround(y1))); y++)
            for (int x = std::max(0, int(std::lround(x0))); x < std::min(int(w), int(std::lround(x1))); x++)
                Blend(x, y, rgb[0], rgb[1], rgb[2], a);
    }
    // src (straight alpha) scaled into (dx, dy, dw, dh), bilinear; magnified edges sharpened to
    // about a pixel (the art is 128 wide: plain bilinear blurs it at 4K). tint: multiplies colour.
    void Image(const ::Image& s, float dx, float dy, float dw, float dh, const float tint[3], float opacity, bool useColour = true)
    {
        if (s.rgba.empty() || dw <= 0 || dh <= 0)
            return;
        const float k = std::max(1.0f, std::min(dw / s.w, dh / s.h)); // window pixels per texel
        for (int y = std::max(0, int(std::floor(dy))); y < std::min(int(h), int(std::ceil(dy + dh))); y++)
            for (int x = std::max(0, int(std::floor(dx))); x < std::min(int(w), int(std::ceil(dx + dw))); x++)
            {
                const float u = (x + 0.5f - dx) * s.w / dw - 0.5f, v = (y + 0.5f - dy) * s.h / dh - 0.5f;
                const int x0 = std::clamp(int(std::floor(u)), 0, int(s.w) - 1), y0 = std::clamp(int(std::floor(v)), 0, int(s.h) - 1);
                const int x1 = std::min(x0 + 1, int(s.w) - 1), y1 = std::min(y0 + 1, int(s.h) - 1);
                const float fx = std::clamp(u - x0, 0.0f, 1.0f), fy = std::clamp(v - y0, 0.0f, 1.0f);
                float c[4];
                for (int ch = 0; ch < 4; ch++)
                {
                    const auto at = [&](int sx, int sy) { return float(s.rgba[(size_t(sy) * s.w + sx) * 4 + ch]); };
                    c[ch] = (at(x0, y0) * (1 - fx) + at(x1, y0) * fx) * (1 - fy) + (at(x0, y1) * (1 - fx) + at(x1, y1) * fx) * fy;
                }
                float a = c[3] / 255.0f;
                if (k > 1.5f)
                    a = std::clamp((a - 0.5f) * k * 0.9f + 0.5f, 0.0f, 1.0f);
                if (!useColour)
                    c[0] = c[1] = c[2] = 255.0f;
                Blend(x, y, c[0] * tint[0], c[1] * tint[1], c[2] * tint[2], a * opacity);
            }
    }
    // text through GDI (greyscale antialiasing used as coverage); align 0 left, 1 centre, 2 right of x.
    // Returns its width.
    int Text(const char* text, float x, float y, float height, int weight, int align, const float rgb[3], float alpha = 1.0f, float spacing = 0.0f)
    {
        static std::mutex gdi;
        std::lock_guard lock(gdi);
        wchar_t wt[160];
        size_t n = 0;
        for (; text[n] && n < 159; n++)
            wt[n] = wchar_t(uint8_t(text[n]) == 0xB7 ? 0xB7 : uint8_t(text[n])); // (Latin-1)
        wt[n] = 0;
        const int hpx = std::max(6, int(std::lround(height)));
        HDC dc = CreateCompatibleDC(nullptr);
        HFONT font = CreateFontW(-hpx, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                                 DEFAULT_PITCH, L"Bahnschrift");
        HGDIOBJ oldFont = SelectObject(dc, font);
        SetTextCharacterExtra(dc, int(std::lround(spacing)));
        SIZE size{};
        GetTextExtentPoint32W(dc, wt, int(n), &size);
        const int bw = std::max(1, int(size.cx) + 4), bh = hpx * 2;
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = bw;
        bi.bmiHeader.biHeight = -bh;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        HGDIOBJ oldBmp = SelectObject(dc, bmp);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        TextOutW(dc, 0, 0, wt, int(n));
        GdiFlush();
        const int left = int(std::lround(align == 1 ? x - size.cx / 2.0f : align == 2 ? x - size.cx : x)), top = int(std::lround(y));
        const uint8_t* p = static_cast<const uint8_t*>(bits);
        if (p)
            for (int ty = 0; ty < bh; ty++)
                for (int tx = 0; tx < bw; tx++)
                {
                    const float a = p[(size_t(ty) * bw + tx) * 4 + 1] / 255.0f * alpha;
                    if (a > 0)
                        Blend(left + tx, top + ty, rgb[0], rgb[1], rgb[2], a);
                }
        SelectObject(dc, oldBmp);
        DeleteObject(bmp);
        SelectObject(dc, oldFont);
        DeleteObject(font);
        DeleteDC(dc);
        return int(size.cx);
    }
    // a slanted block (GT4's loading block shape), lit 0..1
    void Block(float x, float y, float bw, float bh, float lit)
    {
        static const float white[3] = { 1, 1, 1 };
        const float a = 0.16f + 0.80f * std::clamp(lit, 0.0f, 1.0f);
        if (g_art.ok)
            Image(g_art.block, x, y, bw, bh, white, a, false);
        else
        {
            const float slant = bh * 0.3f, rgb[3] = { 255, 255, 255 };
            for (int yy = int(y); yy < int(y + bh); yy++)
            {
                const float s = slant * (1 - (yy - y) / bh);
                Fill(x + s, float(yy), x + bw - slant + s, float(yy + 1), rgb, a);
            }
        }
    }
};

const float kWhite[3] = { 255, 255, 255 }, kGrey[3] = { 168, 176, 190 }, kDim[3] = { 104, 112, 128 }, kRed[3] = { 226, 32, 44 };
const float kOne[3] = { 1, 1, 1 };

// A camera, drawn as a vector shape (signed distances, a pixel of antialiasing): a rounded body, the
// viewfinder's hump on top, a lens ring and a small flash window. (x, y) its top left, size its width.
float SdRoundBox(float px, float py, float cx, float cy, float hx, float hy, float r)
{
    const float qx = std::fabs(px - cx) - hx + r, qy = std::fabs(py - cy) - hy + r;
    const float ox = std::max(qx, 0.0f), oy = std::max(qy, 0.0f);
    return std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - r;
}
void CameraIcon(Canvas& c, float x, float y, float size, const float rgb[3], float alpha)
{
    const float u = size; // shape units: the body 1.0 wide
    const float bodyCx = x + 0.5f * u, bodyCy = y + 0.44f * u;
    for (int py = std::max(0, int(y - 2)); py < std::min(int(c.h), int(y + 0.8f * u + 2)); py++)
        for (int px = std::max(0, int(x - 2)); px < std::min(int(c.w), int(x + u + 2)); px++)
        {
            const float fx = px + 0.5f, fy = py + 0.5f;
            // the body and the hump (a union)
            float d = SdRoundBox(fx, fy, bodyCx, bodyCy, 0.5f * u, 0.3f * u, 0.09f * u);
            d = std::min(d, SdRoundBox(fx, fy, x + 0.38f * u, y + 0.13f * u, 0.16f * u, 0.09f * u, 0.04f * u));
            // the lens: a hole with a ring in it (ring = inside r 0.2, outside r 0.13)
            const float lx = fx - (x + 0.5f * u), ly = fy - (bodyCy + 0.02f * u);
            const float lr = std::sqrt(lx * lx + ly * ly);
            d = std::max(d, -(lr - 0.235f * u));            // the gap round the lens
            d = std::min(d, std::fabs(lr - 0.15f * u) - 0.045f * u); // the lens ring
            d = std::min(d, lr - 0.05f * u);                // its glint
            // the flash window: a hole at the top right
            d = std::max(d, -SdRoundBox(fx, fy, x + 0.82f * u, y + 0.27f * u, 0.07f * u, 0.04f * u, 0.015f * u));
            const float a = std::clamp(0.5f - d, 0.0f, 1.0f);
            if (a > 0)
                c.Blend(px, py, rgb[0], rgb[1], rgb[2], a * alpha);
        }
}

// A little tick box at (x, y), size across: an outline, and when checked a filled box with a tick
// (two strokes, by distance to their segments)
float SdSegment(float px, float py, float ax, float ay, float bx, float by)
{
    const float vx = bx - ax, vy = by - ay, wx = px - ax, wy = py - ay;
    const float t = std::clamp((wx * vx + wy * vy) / (vx * vx + vy * vy), 0.0f, 1.0f);
    const float dx = wx - vx * t, dy = wy - vy * t;
    return std::sqrt(dx * dx + dy * dy);
}
void TickBox(Canvas& c, float x, float y, float size, bool checked, bool hot, float s)
{
    const float line = std::max(1.0f, std::floor(1.5f * s));
    const float* edge = hot ? kWhite : kGrey;
    if (checked)
        c.Fill(x, y, x + size, y + size, kRed, 1.0f);
    else
    {
        c.Fill(x, y, x + size, y + line, edge, 1.0f);
        c.Fill(x, y + size - line, x + size, y + size, edge, 1.0f);
        c.Fill(x, y, x + line, y + size, edge, 1.0f);
        c.Fill(x + size - line, y, x + size, y + size, edge, 1.0f);
        return;
    }
    const float half = std::max(1.0f, 1.1f * s);
    for (int py = int(y); py < int(y + size); py++)
        for (int px = int(x); px < int(x + size); px++)
        {
            const float fx = px + 0.5f, fy = py + 0.5f;
            const float d = std::min(SdSegment(fx, fy, x + 0.22f * size, y + 0.52f * size, x + 0.42f * size, y + 0.72f * size),
                                     SdSegment(fx, fy, x + 0.42f * size, y + 0.72f * size, x + 0.8f * size, y + 0.28f * size)) - half;
            const float al = std::clamp(0.5f - d, 0.0f, 1.0f);
            if (al > 0)
                c.Blend(px, py, 255, 255, 255, al);
        }
}

void PanelFrame(Canvas& c, uint32_t w, uint32_t h, float s)
{
    const float bg[3] = { 9, 12, 20 }, edge[3] = { 70, 80, 100 };
    c.Fill(0, 0, float(w), float(h), bg, 1.0f);
    const float e = std::max(1.0f, std::floor(s));
    c.Fill(0, 0, float(w), e, edge, 1.0f);
    c.Fill(0, h - e, float(w), float(h), edge, 1.0f);
    c.Fill(w - e, 0, float(w), float(h), edge, 1.0f);
    c.Fill(0, 0, 4 * s, float(h), kRed, 1.0f);
}

// the parts that do not change while the screen is up, by size
struct BootBase
{
    std::mutex m;
    uint32_t w = 0, h = 0;
    std::vector<uint8_t> px;
} g_base;

void ComposeBase(uint32_t w, uint32_t h, std::vector<uint8_t>& px)
{
    px.assign(size_t(w) * h * 4, 255);
    Canvas c{ w, h, px };
    const float s = h / 720.0f, cx = w / 2.0f;
    // night blue to black, a glow behind the middle
    for (uint32_t y = 0; y < h; y++)
    {
        const float t = float(y) / h;
        for (uint32_t x = 0; x < w; x++)
        {
            const float dx = (x - cx) / (w * 0.55f), dy = (y - h * 0.46f) / (h * 0.6f);
            const float glow = std::max(0.0f, 1.0f - (dx * dx + dy * dy));
            uint8_t* d = &px[(size_t(y) * w + x) * 4];
            d[0] = uint8_t(std::min(255.0f, 4 + 6 * t + 12 * glow * glow));
            d[1] = uint8_t(std::min(255.0f, 6 + 9 * t + 20 * glow * glow));
            d[2] = uint8_t(std::min(255.0f, 12 + 18 * t + 38 * glow * glow));
            d[3] = 255;
        }
    }
    // the GT mark, large and faint, off to the right
    if (g_art.ok)
    {
        const float mh = 620 * s, mw = mh * g_art.mark.w / g_art.mark.h;
        c.Image(g_art.mark, w - mw * 0.78f, h * 0.5f - mh * 0.52f, mw, mh, kOne, 0.035f);
    }
    // thin rules top and bottom, a red tick at the left
    const float rule[3] = { 255, 255, 255 };
    c.Fill(0, 64 * s, float(w), 64 * s + std::max(1.0f, s), rule, 0.06f);
    c.Fill(0, h - 64 * s, float(w), h - 64 * s + std::max(1.0f, s), rule, 0.06f);
    // the mark and the name
    float y = 150 * s;
    if (g_art.ok)
    {
        const float mw = 168 * s, mh = mw * g_art.mark.h / g_art.mark.w;
        c.Image(g_art.mark, cx - mw / 2, y, mw, mh, kOne, 1.0f);
        y += mh + 22 * s;
    }
    c.Text("GRAN TURISMO 4", cx, y, 21 * s, FW_LIGHT, 1, kGrey, 1.0f, 7 * s);
    c.Text("THE REAL DRIVING SIMULATOR", cx, y + 30 * s, 12 * s, FW_NORMAL, 1, kDim, 1.0f, 4 * s);
}
}

bool BootScreenCompose(uint32_t w, uint32_t h, const char* title, uint32_t done, uint32_t total, const char* detail, double t, std::vector<uint8_t>& rgba)
{
    if (!w || !h)
        return false;
    EnsureArt();
    {
        std::lock_guard lock(g_base.m);
        if (g_base.w != w || g_base.h != h)
        {
            ComposeBase(w, h, g_base.px);
            g_base.w = w, g_base.h = h;
        }
        rgba = g_base.px;
    }
    Canvas c{ w, h, rgba };
    const float s = h / 720.0f, cx = w / 2.0f;
    c.Fill(cx - 20 * s, 352 * s, cx + 20 * s, 355 * s, kRed, 1.0f);
    c.Text(title, cx, 368 * s, 30 * s, FW_SEMIBOLD, 1, kWhite, 1.0f, 3 * s);

    // the loading blocks: lit as the work gets done, the next one pulsing
    const int kBlocks = 20;
    const float bw = 34 * s, bh = 13 * s, gap = 6 * s, total_w = kBlocks * bw + (kBlocks - 1) * gap;
    const float x0 = cx - total_w / 2, by = 428 * s;
    const float progress = total ? std::min(1.0f, float(done) / float(total)) : 0.0f;
    const float litBlocks = progress * kBlocks;
    for (int i = 0; i < kBlocks; i++)
    {
        float lit = std::clamp(litBlocks - i, 0.0f, 1.0f);
        if (i == int(litBlocks) && progress < 1.0f)
            lit = std::max(lit, 0.25f + 0.35f * float(0.5 + 0.5 * std::sin(t * 6.0)));
        c.Block(x0 + i * (bw + gap), by, bw, bh, lit);
    }
    char text[96];
    snprintf(text, sizeof text, "%d%%", int(progress * 100.0f));
    c.Text(text, x0 + total_w + 18 * s, by - 7 * s, 22 * s, FW_SEMIBOLD, 0, kWhite);
    c.Text(detail, cx, by + bh + 22 * s, 16 * s, FW_NORMAL, 1, kGrey);
    c.Text("First start only: the shaders are kept beside the game for next time", cx, h - 52 * s, 13 * s, FW_NORMAL, 1, kDim);
    return true;
}

void BootArtLoad() { EnsureArt(); }

void ShaderPanelCompose(float scale, const ShaderPanelInfo& info, uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba)
{
    EnsureArt();
    const float s = scale;
    w = uint32_t(std::lround(340 * s)), h = uint32_t(std::lround(86 * s));
    rgba.assign(size_t(w) * h * 4, 255);
    Canvas c{ w, h, rgba };
    const float bg[3] = { 9, 12, 20 }, edge[3] = { 70, 80, 100 };
    c.Fill(0, 0, float(w), float(h), bg, 1.0f);
    const float e = std::max(1.0f, std::floor(s));
    c.Fill(0, 0, float(w), e, edge, 1.0f);
    c.Fill(0, h - e, float(w), float(h), edge, 1.0f);
    c.Fill(w - e, 0, float(w), float(h), edge, 1.0f);
    c.Fill(0, 0, 4 * s, float(h), kRed, 1.0f);
    float tx = 14 * s;
    if (g_art.ok)
    {
        const float mh = 16 * s, mw = mh * g_art.mark.w / g_art.mark.h;
        c.Image(g_art.mark, tx, 9 * s, mw, mh, kOne, 1.0f);
        tx += mw + 9 * s;
    }
    c.Text("SHADER COMPILE", tx, 8 * s, 15 * s, FW_SEMIBOLD, 0, kWhite, 1.0f, 1.5f * s);
    c.Text(info.building ? "BUILDING" : "DONE", w - 12 * s, 10 * s, 12 * s, FW_SEMIBOLD, 2, info.building ? kRed : kGrey, 1.0f, 1 * s);

    const int kBlocks = 9;
    const float bw = 14 * s, bh = 7 * s, gap = 4 * s;
    const float progress = info.aheadTotal ? std::min(1.0f, float(info.aheadDone) / info.aheadTotal) : 1.0f;
    for (int i = 0; i < kBlocks; i++)
        c.Block(14 * s + i * (bw + gap), 34 * s, bw, bh, std::clamp(progress * kBlocks - i, 0.0f, 1.0f));
    char text[128];
    snprintf(text, sizeof text, "%u / %u made ahead", info.aheadDone, info.aheadTotal);
    c.Text(text, w - 12 * s, 29 * s, 12 * s, FW_NORMAL, 2, kGrey);
    snprintf(text, sizeof text, "%u made while drawing (%.1f ms in all)", info.drawMade, info.drawMs);
    c.Text(text, 14 * s, 47 * s, 13 * s, FW_NORMAL, 0, info.drawMade ? kWhite : kGrey);
    if (info.lastKey)
        snprintf(text, sizeof text, "last: pipeline %08X, %.2f ms", info.lastKey, info.lastMs);
    else
        snprintf(text, sizeof text, "no pipeline made while drawing");
    c.Text(text, 14 * s, 64 * s, 12 * s, FW_NORMAL, 0, kDim);
}

void MouseToastCompose(float scale, uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba)
{
    EnsureArt();
    const float s = scale;
    w = uint32_t(std::lround(380 * s)), h = uint32_t(std::lround(58 * s));
    rgba.assign(size_t(w) * h * 4, 255);
    Canvas c{ w, h, rgba };
    const float bg[3] = { 9, 12, 20 }, edge[3] = { 70, 80, 100 };
    c.Fill(0, 0, float(w), float(h), bg, 1.0f);
    const float e = std::max(1.0f, std::floor(s));
    c.Fill(0, 0, float(w), e, edge, 1.0f);
    c.Fill(0, h - e, float(w), float(h), edge, 1.0f);
    c.Fill(w - e, 0, float(w), float(h), edge, 1.0f);
    c.Fill(0, 0, 4 * s, float(h), kRed, 1.0f);
    float tx = 14 * s;
    if (g_art.ok)
    {
        const float mh = 16 * s, mw = mh * g_art.mark.w / g_art.mark.h;
        c.Image(g_art.mark, tx, 10 * s, mw, mh, kOne, 1.0f);
        tx += mw + 9 * s;
    }
    c.Text("CLICK TO USE THE MOUSE", tx, 9 * s, 15 * s, FW_SEMIBOLD, 0, kWhite, 1.0f, 1.5f * s);
    c.Text("Any controller button or key switches back", 14 * s, 33 * s, 12 * s, FW_NORMAL, 0, kGrey);
}

void BootScreenPreview(const char* dir)
{
    const std::string d = dir;
    CreateDirectoryA(d.c_str(), nullptr);
    std::vector<uint8_t> file;
    std::vector<Image> tex;
    if (VolFile("advertise/gtloading.img", file) && DecodeTex1(file, tex))
        for (size_t k = 0; k < tex.size(); k++)
            WritePng(d + "/gtloading_" + std::to_string(k) + ".png", tex[k].w, tex[k].h, tex[k].rgba);
    std::vector<uint8_t> px;
    const uint32_t sizes[][2] = { { 1280, 720 }, { 2560, 1440 } };
    for (const auto& sz : sizes)
    {
        if (BootScreenCompose(sz[0], sz[1], "COMPILING SHADERS", 31, 52, "31 / 52  \xB7  pipelines", 0.3, px))
            WritePng(d + "/boot_" + std::to_string(sz[1]) + ".png", sz[0], sz[1], px);
    }
    ShaderPanelInfo info{ 30, 52, 2, 3.4, 0x0007A158, 1.31, true };
    uint32_t w, h;
    ShaderPanelCompose(1.333f, info, w, h, px);
    WritePng(d + "/panel.png", w, h, px);
    MouseToastCompose(1.333f, w, h, px);
    WritePng(d + "/mouse_toast.png", w, h, px);
    Log("boot screen preview written to %s", dir);
}

static void ChipCompose(const char* title, float scale, uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba)
{
    const float s = scale;
    w = uint32_t(std::lround(300 * s)), h = uint32_t(std::lround(52 * s));
    rgba.assign(size_t(w) * h * 4, 255);
    Canvas c{ w, h, rgba };
    PanelFrame(c, w, h, s);
    CameraIcon(c, 16 * s, 12 * s, 36 * s, kWhite, 1.0f);
    c.Text(title, 64 * s, 7 * s, 16 * s, FW_SEMIBOLD, 0, kWhite, 1.0f, 1.5f * s);
    c.Text("Settings: Tab / View (Select)", 64 * s, 28 * s, 12 * s, FW_NORMAL, 0, kGrey);
}

void ChaseChipCompose(float scale, uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba) { ChipCompose("CHASE CAMERA", scale, w, h, rgba); }
void SeatChipCompose(float scale, uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba) { ChipCompose("COCKPIT SEAT", scale, w, h, rgba); }

// A settings page (the chase camera's, the triple screen layout's): its title, status at the right,
// line under the title, the rows, and two lines of help under them
struct PageText { const char *title, *status, *sub, *foot1, *foot2; bool statusOn, triple; };
static void SettingsPageCompose(float scale, const PageText& pt, const ChasePageRow* rows, int n, int selected, uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba)
{
    const float s = scale;
    const float top = 66 * s, rowH = 34 * s, foot = 62 * s;
    w = uint32_t(std::lround(560 * s)), h = uint32_t(std::lround(top + n * rowH + foot));
    rgba.assign(size_t(w) * h * 4, 255);
    Canvas c{ w, h, rgba };
    PanelFrame(c, w, h, s);
    if (pt.triple) // three screens, the sides turned in
    {
        const float x0 = 18 * s, y0 = 22 * s, sw = 12 * s, sh = 16 * s, gap = 2 * s;
        c.Fill(x0, y0 + 4 * s, x0 + sw, y0 + sh + 2 * s, kWhite, 1.0f);
        c.Fill(x0 + sw + gap, y0, x0 + 2 * sw + gap, y0 + sh, kWhite, 1.0f);
        c.Fill(x0 + 2 * (sw + gap), y0 + 4 * s, x0 + 3 * sw + 2 * gap, y0 + sh + 2 * s, kWhite, 1.0f);
    }
    else
        CameraIcon(c, 18 * s, 15 * s, 40 * s, kWhite, 1.0f);
    c.Text(pt.title, 70 * s, 12 * s, 20 * s, FW_SEMIBOLD, 0, kWhite, 1.0f, 2 * s);
    if (pt.status)
        c.Text(pt.status, w - 16 * s, 17 * s, 12 * s, FW_SEMIBOLD, 2, pt.statusOn ? kRed : kDim, 1.0f, 1 * s);
    c.Text(pt.sub, 70 * s, 38 * s, 12 * s, FW_NORMAL, 0, kGrey);
    const float rule[3] = { 70, 80, 100 };
    c.Fill(12 * s, top - 6 * s, w - 12 * s, top - 6 * s + std::max(1.0f, std::floor(s)), rule, 1.0f);
    const float sel[3] = { 30, 38, 56 }, track[3] = { 44, 50, 64 };
    const float barX = 250 * s, barW = 190 * s, barH = 6 * s;
    for (int i = 0; i < n; i++)
    {
        const float y = top + i * rowH;
        const bool on = i == selected;
        if (on)
        {
            c.Fill(8 * s, y, w - 8 * s, y + rowH - 3 * s, sel, 1.0f);
            c.Fill(8 * s, y, 11 * s, y + rowH - 3 * s, kRed, 1.0f);
        }
        const float ty = y + (rowH - 3 * s) / 2 - 9 * s;
        if (rows[i].button)
        {
            c.Text(rows[i].label, w / 2.0f, ty, 15 * s, FW_SEMIBOLD, 1, on ? kWhite : kGrey, 1.0f, 1 * s);
            continue;
        }
        c.Text(rows[i].label, 20 * s, ty, 15 * s, on ? FW_SEMIBOLD : FW_NORMAL, 0, on ? kWhite : kGrey);
        const float box = 15 * s, by = y + (rowH - 3 * s) / 2 - box / 2;
        if (rows[i].check)
        {
            TickBox(c, w - 16 * s - box, by, box, rows[i].checked, on, s);
            continue;
        }
        if (rows[i].choices > 0)
        {
            // the choices from the right: a tick box before each name
            float rx = w - 16 * s;
            for (int k = rows[i].choices - 1; k >= 0; k--)
            {
                const bool picked = k == rows[i].choice;
                const int tw = c.Text(rows[i].names[k], rx, ty, 14 * s, picked ? FW_SEMIBOLD : FW_NORMAL, 2, picked ? kWhite : kGrey);
                rx -= tw + 6 * s + box;
                TickBox(c, rx, by, box, picked, on, s);
                rx -= 16 * s;
            }
            continue;
        }
        if (rows[i].fill >= 0)
        {
            const float by = y + (rowH - 3 * s) / 2 - barH / 2;
            c.Fill(barX, by, barX + barW, by + barH, track, 1.0f);
            const float f = std::clamp(rows[i].fill, 0.0f, 1.0f);
            c.Fill(barX, by, barX + barW * f, by + barH, on ? kRed : kGrey, 1.0f);
            const float knob = barX + barW * f;
            c.Fill(knob - 2 * s, by - 4 * s, knob + 2 * s, by + barH + 4 * s, kWhite, 1.0f);
        }
        c.Text(rows[i].value, w - 16 * s, ty, 15 * s, FW_SEMIBOLD, 2, on ? kWhite : kGrey);
    }
    const float fy = top + n * rowH + 6 * s;
    c.Text(pt.foot1, w / 2.0f, fy, 12 * s, FW_NORMAL, 1, kGrey);
    c.Text(pt.foot2, w / 2.0f, fy + 20 * s, 12 * s, FW_NORMAL, 1, kDim);
}

void ChasePageCompose(float scale, const ChasePageRow* rows, int n, int selected, bool active, uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba)
{
    const PageText pt{ "CHASE CAMERA", active ? "IN VIEW" : "NOT THE VIEW NOW", "Forza-style third-person view, after GT4's chase view",
                       "Up/Down choose   Left/Right change   F / Square default   Esc / Circle back",
                       "Pick the view while driving: V / Tab / View, one press after GT4's chase view", active, false };
    SettingsPageCompose(scale, pt, rows, n, selected, w, h, rgba);
}

void SeatPageCompose(float scale, const ChasePageRow* rows, int n, int selected, uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba)
{
    if (SeatWheelPage())
    {
        const PageText wheel{ "STEERING WHEEL", "LIVE", "Your own: a picture or a 3D model from the steering_wheels folder",
                              "Up/Down choose   Left/Right change   Enter / Cross pick   F / Square undo row   Esc / Circle back",
                              "VR: \"Same always\", then move it onto your real wheel", true, false };
        SettingsPageCompose(scale, wheel, rows, n, selected, w, h, rgba);
        return;
    }
    const PageText pt{ "COCKPIT SEAT", "LIVE", "Counted from each car's own driver's seat",
                       "Up/Down choose   Left/Right change   F / Square undo row   Esc / Circle back",
                       "\"This car\" goes on top of \"All cars\". Saved when you close this", true, false };
    SettingsPageCompose(scale, pt, rows, n, selected, w, h, rgba);
}

void VrHudPageCompose(float scale, const ChasePageRow* rows, int n, int selected, uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba)
{
    const PageText pt{ "VR HUD", "LIVE", "Changes show at once and are saved when you close this",
                       "Up/Down distance   Left/Right size",
                       "F / Square reset   Esc / F7 close", true, false };
    SettingsPageCompose(scale, pt, rows, n, selected, w, h, rgba);
}
void TriplePageCompose(float scale, const ChasePageRow* rows, int n, int selected, uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba)
{
    const PageText pt{ "TRIPLE SCREENS", "LIVE", "Changes show at once and are saved when you close this",
                       "Up/Down choose   Left/Right change   F / Square undo row   Esc / F7 close",
                       "Screens: your monitors' real size, angles and gaps. Simple: one field of view", true, true };
    SettingsPageCompose(scale, pt, rows, n, selected, w, h, rgba);
}

void LiveryPageCompose(float scale, const ChasePageRow* rows, int n, int selected, uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba)
{
    const PageText pt{ "LIVERY", "LIVE", "Saved as you go, in the livery folder beside the game",
                       n > 2 && strcmp(rows[2].value, "Decals") ? "Hold the mouse button on the car and move   Wheel brush size" : "Click the car: the decal goes there   Wheel size   Shift+wheel turn",
                       "Up/Down choose   Left/Right change   Enter pick   F4 close", true, false };
    SettingsPageCompose(scale, pt, rows, n, selected, w, h, rgba);
}
