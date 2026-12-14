#include "hal/game_abi.h"
#include "ui_font.h"

#include <windows.h>
#include <dwrite_3.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>

#include "hal/gs_tex.h"
#include "log.h"
#include "png.h"
#include "settings.h"

using Microsoft::WRL::ComPtr;

namespace
{
// One glyph of a GT4 font (the font's table: 0x14-byte records from code lo to hi): its cell in the atlas
// and where the game puts the cell (yoff: below the pen's top, in texels)
struct Cell
{
    uint16_t code, u, v;
    uint8_t w, h;
    int8_t yoff;
};
struct Table
{
    uintptr_t font = 0;
    uint64_t id = 0;
    uint32_t tw = 0, th = 0;
    std::vector<Cell> cells;
};
// A table's glyphs drawn from the vector font, S times larger: coverage per fitted cell
struct Raster
{
    struct Glyph { size_t cell; std::vector<uint8_t> cov; };
    std::vector<Glyph> glyphs;
    bool valid = false;
};

constexpr uint64_t kTexKey = (1ull << 34) - 1; // TEX0's TBP0, TBW, PSM, TW, TH

std::mutex g_mu;
std::unordered_map<uint64_t, std::shared_ptr<Table>> g_byTex;  // the atlas each TEX0 last drew text from
std::unordered_map<uintptr_t, std::shared_ptr<Table>> g_byFont; // read once per font
std::map<std::pair<uint64_t, uint32_t>, std::shared_ptr<Raster>> g_rasters;
uint64_t g_nextId = 1;

std::filesystem::path ExeDir()
{
    wchar_t buf[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return std::filesystem::path(buf).parent_path();
}

// ---- the vector font ----

ComPtr<IDWriteFactory2> g_dw;
std::vector<ComPtr<IDWriteFontFace>> g_faces; // the family's upright faces (or the one file)
std::vector<std::string> g_faceNames;
bool g_dwTried = false, g_grayscale = true;

std::string Narrow(const std::wstring& w)
{
    std::string s;
    for (wchar_t c : w)
        s += c < 0x80 ? char(c) : '?';
    return s;
}

bool OpenFont()
{
    if (g_dwTried)
        return !g_faces.empty();
    g_dwTried = true;
    const std::wstring& name = UiFontName();
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory2), reinterpret_cast<IUnknown**>(g_dw.GetAddressOf()))))
    {
        Log("ui font: no DirectWrite 2 factory: the upscaled art stays");
        return false;
    }
    // a font file: as given, beside the exe, or in its fonts folder
    std::filesystem::path path(name);
    std::error_code ec;
    for (const std::filesystem::path& p : { path, ExeDir() / path, ExeDir() / "fonts" / path })
        if (p.has_extension() && std::filesystem::is_regular_file(p, ec))
        {
            ComPtr<IDWriteFontFile> file;
            BOOL ok = FALSE;
            DWRITE_FONT_FILE_TYPE ft;
            DWRITE_FONT_FACE_TYPE face;
            UINT32 faces = 0;
            if (SUCCEEDED(g_dw->CreateFontFileReference(p.wstring().c_str(), nullptr, &file)) && SUCCEEDED(file->Analyze(&ok, &ft, &face, &faces)) && ok)
            {
                IDWriteFontFile* files[] = { file.Get() };
                for (UINT32 i = 0; i < faces; i++)
                {
                    ComPtr<IDWriteFontFace> f;
                    if (SUCCEEDED(g_dw->CreateFontFace(face, 1, files, i, DWRITE_FONT_SIMULATIONS_NONE, &f)))
                        g_faces.push_back(f), g_faceNames.push_back(Narrow(p.filename().wstring()) + "#" + std::to_string(i));
                }
            }
            break;
        }
    if (g_faces.empty())
    {
        // a family in the fonts folder beside the exe (the bundled TeX Gyre Adventor): its upright faces
        for (const auto& e : std::filesystem::directory_iterator(ExeDir() / "fonts", ec))
        {
            const std::wstring ext = e.path().extension().wstring();
            if (ext != L".otf" && ext != L".ttf" && ext != L".ttc" && ext != L".OTF" && ext != L".TTF")
                continue;
            ComPtr<IDWriteFontFile> file;
            BOOL ok = FALSE;
            DWRITE_FONT_FILE_TYPE ft;
            DWRITE_FONT_FACE_TYPE type;
            UINT32 faces = 0;
            if (FAILED(g_dw->CreateFontFileReference(e.path().wstring().c_str(), nullptr, &file)) || FAILED(file->Analyze(&ok, &ft, &type, &faces)) || !ok)
                continue;
            IDWriteFontFile* files[] = { file.Get() };
            for (UINT32 i = 0; i < faces; i++)
            {
                ComPtr<IDWriteFontFace> f;
                ComPtr<IDWriteFontFace3> f3;
                ComPtr<IDWriteLocalizedStrings> names;
                if (FAILED(g_dw->CreateFontFace(type, 1, files, i, DWRITE_FONT_SIMULATIONS_NONE, &f)) || FAILED(f.As(&f3)) || FAILED(f3->GetFamilyNames(&names)) ||
                    f3->GetStyle() != DWRITE_FONT_STYLE_NORMAL)
                    continue;
                bool match = false;
                for (UINT32 n = 0; n < names->GetCount() && !match; n++)
                {
                    UINT32 len = 0;
                    names->GetStringLength(n, &len);
                    std::wstring v(len + 1, L'\0');
                    names->GetString(n, v.data(), len + 1);
                    v.resize(len);
                    match = _wcsicmp(v.c_str(), name.c_str()) == 0;
                }
                if (match)
                    g_faces.push_back(f), g_faceNames.push_back(Narrow(e.path().filename().wstring()));
            }
        }
    }
    if (g_faces.empty())
    {
        // an installed family: its upright, normal-width faces (the weight is picked to match GT4's strokes)
        ComPtr<IDWriteFontCollection> coll;
        UINT32 idx = 0;
        BOOL exists = FALSE;
        if (SUCCEEDED(g_dw->GetSystemFontCollection(&coll)) && SUCCEEDED(coll->FindFamilyName(name.c_str(), &idx, &exists)) && exists)
        {
            ComPtr<IDWriteFontFamily> fam;
            coll->GetFontFamily(idx, &fam);
            for (int pass = 0; pass < 2 && g_faces.empty(); pass++)
                for (UINT32 i = 0; i < fam->GetFontCount(); i++)
                {
                    ComPtr<IDWriteFont> font;
                    if (FAILED(fam->GetFont(i, &font)) || font->GetSimulations() != DWRITE_FONT_SIMULATIONS_NONE)
                        continue;
                    if (pass == 0 && (font->GetStyle() != DWRITE_FONT_STYLE_NORMAL || font->GetStretch() != DWRITE_FONT_STRETCH_NORMAL))
                        continue;
                    ComPtr<IDWriteFontFace> f;
                    if (SUCCEEDED(font->CreateFontFace(&f)))
                        g_faces.push_back(f), g_faceNames.push_back(Narrow(name) + " " + std::to_string(int(font->GetWeight())));
                }
        }
    }
    if (g_faces.empty())
        Log("ui font: '%s' is neither a font file nor an installed font family: the upscaled art stays", Narrow(name).c_str());
    else
        Log("ui font: %s (%zu faces)", Narrow(name).c_str(), g_faces.size());
    return !g_faces.empty();
}

// A glyph's coverage (0-255) under the transform: bounds x0,y0 (pixels, y down, baseline at the
// transform's dy) and w x h bytes
struct Cov
{
    int x0 = 0, y0 = 0, w = 0, h = 0;
    std::vector<uint8_t> a;
};
bool Rasterize(IDWriteFontFace* face, UINT16 glyph, float em, float k, float dx, float dy, Cov& out)
{
    out = {};
    // the grayscale analysis where DirectWrite has it; else four times finer aliased, averaged
    const int ss = g_grayscale ? 1 : 4;
    DWRITE_GLYPH_RUN run{};
    FLOAT adv = 0;
    DWRITE_GLYPH_OFFSET off{};
    run.fontFace = face;
    run.fontEmSize = em * float(ss);
    run.glyphCount = 1;
    run.glyphIndices = &glyph;
    run.glyphAdvances = &adv;
    run.glyphOffsets = &off;
    const float fx = dx * float(ss), fy = dy * float(ss);
    // whole pixels of the offset go to the bounds, the fraction to the transform (big offsets cost precision)
    const float ix = std::floor(fx), iy = std::floor(fy);
    const DWRITE_MATRIX m{ k, 0, 0, 1, fx - ix, fy - iy };
    ComPtr<IDWriteGlyphRunAnalysis> an;
    HRESULT hr = g_grayscale
                     ? g_dw->CreateGlyphRunAnalysis(&run, &m, DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC, DWRITE_MEASURING_MODE_NATURAL, DWRITE_GRID_FIT_MODE_DISABLED,
                                                    DWRITE_TEXT_ANTIALIAS_MODE_GRAYSCALE, 0, 0, &an)
                     : g_dw->CreateGlyphRunAnalysis(&run, &m, DWRITE_RENDERING_MODE_ALIASED, DWRITE_MEASURING_MODE_NATURAL, DWRITE_GRID_FIT_MODE_DISABLED,
                                                    DWRITE_TEXT_ANTIALIAS_MODE_GRAYSCALE, 0, 0, &an);
    RECT r{};
    if (FAILED(hr) || FAILED(an->GetAlphaTextureBounds(DWRITE_TEXTURE_ALIASED_1x1, &r)) || r.right <= r.left || r.bottom <= r.top)
        return false;
    const int bw = r.right - r.left, bh = r.bottom - r.top;
    std::vector<uint8_t> raw(size_t(bw) * bh);
    if (FAILED(an->CreateAlphaTexture(DWRITE_TEXTURE_ALIASED_1x1, &r, raw.data(), UINT32(raw.size()))))
        return false;
    if (ss == 1)
    {
        out.x0 = r.left + int(ix), out.y0 = r.top + int(iy), out.w = bw, out.h = bh, out.a = std::move(raw);
        return true;
    }
    // (aliased: 0 or 255) averaged over ss x ss, the bounds widened to whole output pixels
    const int gx = int(ix) + r.left, gy = int(iy) + r.top;
    const auto fl = [ss](int v) { return v >= 0 ? v / ss : -((-v + ss - 1) / ss); };
    out.x0 = fl(gx), out.y0 = fl(gy);
    out.w = fl(gx + bw - 1) - out.x0 + 1, out.h = fl(gy + bh - 1) - out.y0 + 1;
    std::vector<int> sum(size_t(out.w) * out.h);
    for (int y = 0; y < bh; y++)
        for (int x = 0; x < bw; x++)
            if (raw[size_t(y) * bw + x])
                sum[size_t(fl(gy + y) - out.y0) * out.w + (fl(gx + x) - out.x0)] += raw[size_t(y) * bw + x];
    out.a.resize(sum.size());
    for (size_t i = 0; i < sum.size(); i++)
        out.a[i] = uint8_t(std::min(255, sum[i] / (ss * ss)));
    return true;
}

// ---- ink measures (coverage 0-1 over a box; positions in its units, from its origin) ----

struct Ink
{
    bool any = false;
    float left = 0, right = 0, top = 0, bottom = 0, cx = 0, mass = 0;
};
template <class At>
Ink Measure(int w, int h, At&& at, float ox = 0, float oy = 0)
{
    constexpr float t = 0.03f;
    Ink k;
    std::vector<float> col(w, 0.0f), row(h, 0.0f);
    double sx = 0, sm = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
        {
            const float a = at(x, y);
            if (a < t)
                continue;
            col[x] = std::max(col[x], a), row[y] = std::max(row[y], a);
            sx += (x + 0.5) * a, sm += a;
        }
    // each side's edge where the ink would end if its soft fringe were solid: the coverage up to the
    // first texel at least half covered, as a width (a blurred edge and a sharp one measure alike)
    const auto edge = [t](const std::vector<float>& p, bool fromEnd) {
        const int n = int(p.size());
        float acc = 0;
        for (int i = 0; i < n; i++)
        {
            const float v = p[fromEnd ? n - 1 - i : i];
            acc += v;
            if (v >= 0.5f)
                return float(i + 1) - acc;
        }
        for (int i = 0; i < n; i++) // (faint all through: the first texel with ink)
            if (p[fromEnd ? n - 1 - i : i] >= t)
                return float(i);
        return 0.0f;
    };
    if (std::none_of(col.begin(), col.end(), [t](float v) { return v >= t; }))
        return k;
    k.any = true;
    k.left = ox + edge(col, false);
    k.right = ox + float(w) - edge(col, true);
    k.top = oy + edge(row, false);
    k.bottom = oy + float(h) - edge(row, true);
    k.cx = ox + float(sx / sm);
    k.mass = float(sm);
    return k;
}
Ink MeasureCov(const Cov& c)
{
    return Measure(c.w, c.h, [&](int x, int y) { return c.a[size_t(y) * c.w + x] / 255.0f; }, float(c.x0), float(c.y0));
}

// the decoded atlas's alpha (0-255: GS 0x80 is 255)
inline uint32_t AlphaAt(const hal::GsTexture& tx, uint32_t x, uint32_t y) { return tx.pixels[size_t(y) * tx.w + x] >> 24; }

// Does tx hold this table's glyphs? Nearly every cell inked, next to nothing outside the cells.
bool Holds(const Table& t, const hal::GsTexture& tx)
{
    std::vector<uint8_t> in(size_t(tx.w) * tx.h, 0);
    unsigned cells = 0, inked = 0;
    for (const Cell& c : t.cells)
    {
        bool ink = false;
        for (uint32_t y = c.v; y < uint32_t(c.v + c.h); y++)
            for (uint32_t x = c.u; x < uint32_t(c.u + c.w); x++)
                in[size_t(y) * tx.w + x] = 1, ink |= AlphaAt(tx, x, y) >= 0x40;
        if (c.w >= 2 && c.h >= 2 && c.code > 0x20)
            cells++, inked += ink;
    }
    size_t outside = 0, all = 0;
    for (uint32_t y = 0; y < tx.h; y++)
        for (uint32_t x = 0; x < tx.w; x++)
            if (AlphaAt(tx, x, y) >= 0x40)
                all++, outside += !in[size_t(y) * tx.w + x];
    return cells && inked * 10 >= cells * 9 && all && outside * 50 <= all;
}

const Cell* Find(const Table& t, uint16_t code)
{
    for (const Cell& c : t.cells)
        if (c.code == code)
            return &c;
    return nullptr;
}

Ink CellInk(const hal::GsTexture& tx, const Cell& c, float amax)
{
    return Measure(c.w, c.h, [&](int x, int y) { return AlphaAt(tx, c.u + x, c.v + y) / amax; });
}

// The table's glyphs fitted from the vector font (the atlas tx gives the originals' measures)
std::shared_ptr<Raster> Build(const Table& t, const hal::GsTexture& tx, uint32_t S)
{
    auto out = std::make_shared<Raster>();
    if (!OpenFont())
        return out;
    if (getenv("GT4_UI_FONT_DUMP")) // (debug: the atlas as the GS holds it)
    {
        std::vector<uint8_t> px(tx.pixels.size() * 4);
        memcpy(px.data(), tx.pixels.data(), px.size());
        WritePng("ui_font_" + std::to_string(t.id) + ".png", tx.w, tx.h, px);
    }
    float amax = 1;
    for (uint32_t p : tx.pixels)
        amax = std::max(amax, float(p >> 24));
    // the cap height and baseline from H. The weight: the face whose letters hold as much ink for their
    // height as GT4's (ink area over cap height squared: the PS2 art's soft edges don't change it)
    const Cell* H = Find(t, 'H');
    if (!H)
        return out;
    const Ink h0 = CellInk(tx, *H, amax);
    if (!h0.any || h0.bottom - h0.top < 3)
        return out;
    const float cap0 = h0.bottom - h0.top, base = float(H->yoff) + h0.bottom; // baseline below the pen's top
    static const char kWeigh[] = "HIoaenE";
    float ink0[sizeof(kWeigh) - 1] = {};
    for (size_t i = 0; i + 1 < sizeof(kWeigh); i++)
        if (const Cell* c = Find(t, uint8_t(kWeigh[i])))
            ink0[i] = CellInk(tx, *c, amax).mass / (cap0 * cap0);

    constexpr float kRef = 256.0f;
    IDWriteFontFace* face = nullptr;
    float capRef = 0, best = 1e9f;
    size_t faceIdx = 0;
    for (size_t i = 0; i < g_faces.size(); i++)
    {
        UINT32 cp = 'H';
        UINT16 gi = 0;
        g_faces[i]->GetGlyphIndices(&cp, 1, &gi);
        Cov ch;
        if (!gi || !Rasterize(g_faces[i].Get(), gi, kRef, 1, 0, 0, ch))
            continue;
        const Ink hk = MeasureCov(ch);
        if (!hk.any)
            continue;
        const float capV = hk.bottom - hk.top;
        float d = 0;
        for (size_t j = 0; j + 1 < sizeof(kWeigh); j++)
        {
            UINT32 cj = uint8_t(kWeigh[j]);
            UINT16 gj = 0;
            Cov cv;
            g_faces[i]->GetGlyphIndices(&cj, 1, &gj);
            if (ink0[j] > 0 && gj && Rasterize(g_faces[i].Get(), gj, kRef, 1, 0, 0, cv))
                d += std::fabs(std::log(MeasureCov(cv).mass / (capV * capV) / ink0[j])); // (ratios: each letter counts the same)
        }
        if (d < best)
            best = d, face = g_faces[i].Get(), capRef = hk.bottom - hk.top, faceIdx = i;
    }
    if (!face)
        return out;
    // (the grayscale analysis: real grey levels, or only 0 and 255 where DirectWrite can't)
    static bool probed = false;
    if (!probed)
    {
        probed = true;
        UINT32 cp = 'O';
        UINT16 gi = 0;
        face->GetGlyphIndices(&cp, 1, &gi);
        Cov c;
        if (gi && Rasterize(face, gi, 40.0f, 1, 0.3f, 0, c))
            g_grayscale = std::any_of(c.a.begin(), c.a.end(), [](uint8_t v) { return v > 0 && v < 255; });
        if (!g_grayscale)
            Log("ui font: no grayscale glyph analysis: 4x4 supersampled");
    }
    const float em = kRef * cap0 * float(S) / capRef;

    unsigned fitted = 0, tried = 0;
    for (size_t ci = 0; ci < t.cells.size(); ci++)
    {
        const Cell& c = t.cells[ci];
        if (c.code <= 0x20 || c.code == 0x7F || c.code > 0xFF)
            continue;
        const Ink o = CellInk(tx, c, amax);
        if (!o.any)
            continue;
        tried++;
        UINT32 cp = c.code;
        UINT16 gi = 0;
        face->GetGlyphIndices(&cp, 1, &gi);
        Cov v;
        if (!gi || !Rasterize(face, gi, em, 1, 0, 0, v))
            continue;
        const Ink vk = MeasureCov(v);
        if (!vk.any)
            continue;
        const float s = float(S), ow = (o.right - o.left) * s, oh = (o.bottom - o.top) * s;
        const float vw = vk.right - vk.left, vh = vk.bottom - vk.top;
        // the same character? (a code GT4 uses for something else fails these)
        if (vh < oh * 0.7f - s || vh > oh * 1.4f + s || vw < ow * 0.55f - 1.5f * s || vw > ow * 1.8f + 1.5f * s)
            continue;
        // the original's ink box across: its width (within 25%), its middle
        const float k = std::clamp(vw > 1 ? ow / vw : 1.0f, 0.8f, 1.25f);
        const float dx = (o.left + o.right) * 0.5f * s - k * (vk.left + vk.right) * 0.5f, dy = (base - float(c.yoff)) * s;
        if (std::fabs(vk.top + dy - o.top * s) > 0.35f * cap0 * s || std::fabs(vk.bottom + dy - o.bottom * s) > 0.35f * cap0 * s)
            continue;
        Cov f;
        if (!Rasterize(face, gi, em, k, dx, dy, f))
            continue;
        const uint32_t W = c.w * S, Hh = c.h * S;
        std::vector<uint8_t> cov(size_t(W) * Hh, 0);
        for (int y = 0; y < f.h; y++)
            for (int x = 0; x < f.w; x++)
            {
                const int X = f.x0 + x, Y = f.y0 + y;
                if (X >= 0 && Y >= 0 && X < int(W) && Y < int(Hh))
                    cov[size_t(Y) * W + X] = f.a[size_t(y) * f.w + x];
            }
        // and drawn, does it cover what the original did? (overlap of the two at GS texels)
        double both = 0, either = 0;
        for (uint32_t y = 0; y < c.h; y++)
            for (uint32_t x = 0; x < c.w; x++)
            {
                double m = 0;
                for (uint32_t j = 0; j < S; j++)
                    for (uint32_t i = 0; i < S; i++)
                        m += cov[size_t(y * S + j) * W + x * S + i];
                m /= 255.0 * S * S;
                const double a = AlphaAt(tx, c.u + x, c.v + y) / amax;
                both += std::min(a, m), either += std::max(a, m);
            }
        if (either <= 0 || both / either < 0.45)
            continue;
        out->glyphs.push_back({ ci, std::move(cov) });
        fitted++;
    }
    out->valid = !out->glyphs.empty();
    Log("ui font: %ux%u atlas (font %08X): %u of %u glyphs from %s at %.1f px (cap %.2f texels, %ux)", t.tw, t.th, unsigned(t.font), fitted, tried,
        g_faceNames[faceIdx].c_str(), em, cap0, S);
    return out;
}
}

const std::wstring& UiFontName()
{
    static const std::wstring name = [] {
        std::string v = GetSettings().uiFont;
        if (const char* e = getenv("GT4_UI_FONT"))
            v = e;
        std::wstring w;
        int n = MultiByteToWideChar(CP_UTF8, 0, v.c_str(), int(v.size()), nullptr, 0);
        w.resize(n);
        MultiByteToWideChar(CP_UTF8, 0, v.c_str(), int(v.size()), w.data(), n);
        return w;
    }();
    return name;
}

// From the glyph routine (font_natives.c), as each glyph is drawn: font is the game's font, tex0 its
// atlas as the GS will read it.
extern "C" void GT4_GAME_ABI gt4_ui_font_seen(const void* font, uint64_t tex0)
{
    static const bool on = [] {
        const char* e = getenv("GT4_UI_UPSCALE");
        return !UiFontName().empty() && (e ? ParseUiUpscale(e) : GetSettings().uiUpscale) > 1; // (the font needs the sharp UI's scale)
    }();
    static const void* lastFont = nullptr;
    static uint64_t lastTex = 0;
    if (!on || (font == lastFont && tex0 == lastTex))
        return;
    lastFont = font, lastTex = tex0;
    const uint32_t tw = 1u << ((tex0 >> 26) & 15), th = 1u << ((tex0 >> 30) & 15);
    std::lock_guard<std::mutex> lock(g_mu);
    std::shared_ptr<Table>& t = g_byFont[uintptr_t(font)];
    if (!t || t->tw != tw || t->th != th)
    {
        // the font: +4 its glyph records, +8/+0xA the first and last code
        const uint8_t* f = static_cast<const uint8_t*>(font);
        uint32_t recs;
        uint16_t lo, hi;
        memcpy(&recs, f + 4, 4), memcpy(&lo, f + 8, 2), memcpy(&hi, f + 0xA, 2);
        auto n = std::make_shared<Table>();
        n->font = uintptr_t(font), n->id = g_nextId++, n->tw = tw, n->th = th;
        if (recs && hi >= lo && hi - lo < 0x400)
            for (uint32_t c = lo; c <= std::min<uint32_t>(hi, 0x2FF); c++)
            {
                // a record: +1 y offset, +2/+3 width and height, +8/+0xA the cell's u and v
                const uint8_t* g = reinterpret_cast<const uint8_t*>(uintptr_t(recs) + (c - lo) * 0x14);
                Cell cell{};
                cell.code = uint16_t(c), cell.w = g[2], cell.h = g[3], cell.yoff = int8_t(g[1]);
                memcpy(&cell.u, g + 8, 2), memcpy(&cell.v, g + 0xA, 2);
                if (cell.w && cell.h && cell.u + cell.w <= tw && cell.v + cell.h <= th)
                    n->cells.push_back(cell);
            }
        t = n;
    }
    g_byTex[tex0 & kTexKey] = t;
}

std::vector<UiGlyphImage> UiFontGlyphs(uint64_t tex0, const hal::GsTexture& tx, uint32_t S, uint64_t& id)
{
    std::vector<UiGlyphImage> out;
    id = 0;
    if (UiFontName().empty() || tx.pixels.size() != size_t(tx.w) * tx.h)
        return out;
    std::lock_guard<std::mutex> lock(g_mu);
    const auto it = g_byTex.find(tex0 & kTexKey);
    if (it == g_byTex.end() || it->second->cells.empty() || it->second->tw != tx.w || it->second->th != tx.h)
        return out;
    const Table& t = *it->second;
    if (!Holds(t, tx))
        return out;
    std::shared_ptr<Raster>& r = g_rasters[{ t.id, S }];
    if (!r)
        r = Build(t, tx, S);
    if (!r->valid)
        return out;
    id = t.id;
    // the atlas's colour at each alpha (its CLUT may darken the edges): the glyphs take the same
    uint32_t amax = 1;
    double sum[256][3] = {};
    unsigned cnt[256] = {};
    for (const Cell& c : t.cells)
        for (uint32_t y = c.v; y < uint32_t(c.v + c.h); y++)
            for (uint32_t x = c.u; x < uint32_t(c.u + c.w); x++)
            {
                const uint32_t p = tx.pixels[size_t(y) * tx.w + x], a = p >> 24;
                amax = std::max(amax, a);
                sum[a][0] += p & 0xFF, sum[a][1] += (p >> 8) & 0xFF, sum[a][2] += (p >> 16) & 0xFF, cnt[a]++;
            }
    uint32_t lut[256];
    for (int a = 0; a < 256; a++)
    {
        int b = -1;
        for (int d = 0; d < 256 && b < 0; d++)
            b = a + d < 256 && cnt[a + d] ? a + d : a - d >= 0 && cnt[a - d] ? a - d : -1;
        const uint32_t rgb = b < 0 ? 0xFFFFFF
                                   : uint32_t(sum[b][0] / cnt[b] + 0.5) | uint32_t(sum[b][1] / cnt[b] + 0.5) << 8 | uint32_t(sum[b][2] / cnt[b] + 0.5) << 16;
        lut[a] = rgb;
    }
    for (const Raster::Glyph& g : r->glyphs)
    {
        const Cell& c = t.cells[g.cell];
        UiGlyphImage im;
        im.x = c.u * S, im.y = c.v * S, im.w = c.w * S, im.h = c.h * S;
        im.rgba.resize(g.cov.size());
        for (size_t i = 0; i < g.cov.size(); i++)
        {
            const uint32_t a = (g.cov[i] * amax + 127) / 255;
            im.rgba[i] = lut[a] | a << 24;
        }
        out.push_back(std::move(im));
    }
    return out;
}
