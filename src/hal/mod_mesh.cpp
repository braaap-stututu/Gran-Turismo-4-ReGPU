#include "hal/mod_mesh.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <numeric>
#include <queue>
#include <unordered_map>

using Microsoft::WRL::ComPtr;

namespace mods
{
// ---- pictures
Image ReadImage(const uint8_t* data, size_t size)
{
    Image out;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    {
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICFormatConverter> rgba;
        UINT w = 0, h = 0;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) &&
            SUCCEEDED(factory->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromMemory(const_cast<BYTE*>(data), DWORD(size))) &&
            SUCCEEDED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) &&
            SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(factory->CreateFormatConverter(&rgba)) &&
            SUCCEEDED(rgba->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) &&
            SUCCEEDED(rgba->GetSize(&w, &h)) && w && h && w <= 8192 && h <= 8192)
        {
            out.rgba.resize(size_t(w) * h * 4);
            if (SUCCEEDED(rgba->CopyPixels(nullptr, w * 4, UINT(out.rgba.size()), out.rgba.data())))
                out.w = w, out.h = h;
            else
                out.rgba.clear();
        }
    }
    if (SUCCEEDED(com))
        CoUninitialize();
    return out;
}

Image Resize(const Image& from, uint32_t w, uint32_t h)
{
    if (from.empty() || (from.w == w && from.h == h))
        return from;
    Image out{ w, h, Bytes(size_t(w) * h * 4) };
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++)
        {
            // the mean of the area a pixel covers, its colours weighed by their alpha
            const double x0 = double(x) * from.w / w, x1 = double(x + 1) * from.w / w, y0 = double(y) * from.h / h, y1 = double(y + 1) * from.h / h;
            double c[4] = {}, plain[3] = {}, area = 0;
            for (uint32_t v = uint32_t(y0); v < from.h && v < y1; v++)
                for (uint32_t u = uint32_t(x0); u < from.w && u < x1; u++)
                {
                    const double part = (std::min(x1, u + 1.0) - std::max(x0, double(u))) * (std::min(y1, v + 1.0) - std::max(y0, double(v)));
                    const uint8_t* p = &from.rgba[(size_t(v) * from.w + u) * 4];
                    for (int k = 0; k < 3; k++)
                        c[k] += part * p[k] * p[3], plain[k] += part * p[k];
                    c[3] += part * p[3], area += part;
                }
            uint8_t* q = &out.rgba[(size_t(y) * w + x) * 4];
            for (int k = 0; k < 3; k++)
                q[k] = uint8_t(std::lround(c[3] > 0 ? c[k] / c[3] : plain[k] / area));
            q[3] = uint8_t(std::lround(c[3] / area));
        }
    return out;
}

Paletted Quantise(const Image& image, uint32_t colours)
{
    Paletted out{ image.w, image.h, Bytes(size_t(image.w) * image.h), {} };
    struct Entry
    {
        std::array<uint8_t, 4> c;
        uint32_t n;
    };
    std::unordered_map<uint32_t, uint32_t> counts;
    const auto at = [&](size_t i) {
        uint32_t v;
        memcpy(&v, &image.rgba[i * 4], 4);
        return v >> 24 ? v : 0; // what is clear has no colour
    };
    for (size_t i = 0; i < out.pixels.size(); i++)
        counts[at(i)]++;
    std::vector<Entry> all;
    for (const auto& [v, n] : counts)
        all.push_back({ { uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24) }, n });
    // median cut: the box with the most spread (weighed by its pixels) is cut at its middle
    struct Box
    {
        size_t from, to;
        int channel;
        double score;
    };
    const auto measure = [&](size_t from, size_t to) {
        Box b{ from, to, 0, 0 };
        double weight = 0;
        for (size_t i = from; i < to; i++)
            weight += all[i].n;
        for (int k = 0; k < 4; k++)
        {
            double mean = 0, spread = 0;
            for (size_t i = from; i < to; i++)
                mean += double(all[i].c[k]) * all[i].n;
            mean /= std::max(1.0, weight);
            for (size_t i = from; i < to; i++)
                spread += (all[i].c[k] - mean) * (all[i].c[k] - mean) * all[i].n;
            if (spread > b.score)
                b.score = spread, b.channel = k;
        }
        return b;
    };
    std::vector<Box> boxes{ measure(0, all.size()) };
    while (boxes.size() < colours)
    {
        const auto widest = std::max_element(boxes.begin(), boxes.end(), [](const Box& a, const Box& b) { return a.score < b.score; });
        if (widest->score <= 0 || widest->to - widest->from < 2)
            break;
        const Box b = *widest;
        std::sort(all.begin() + b.from, all.begin() + b.to, [&](const Entry& x, const Entry& y) { return x.c[b.channel] < y.c[b.channel]; });
        uint64_t total = 0, half = 0;
        for (size_t i = b.from; i < b.to; i++)
            total += all[i].n;
        size_t cut = b.from;
        while (cut < b.to - 1 && half + all[cut].n <= total / 2)
            half += all[cut++].n;
        cut = std::clamp(cut, b.from + 1, b.to - 1);
        *widest = measure(b.from, cut);
        boxes.push_back(measure(cut, b.to));
    }
    std::unordered_map<uint32_t, uint8_t> place;
    for (const Box& b : boxes)
    {
        double sum[4] = {}, weight = 0;
        for (size_t i = b.from; i < b.to; i++)
        {
            for (int k = 0; k < 4; k++)
                sum[k] += double(all[i].c[k]) * all[i].n;
            weight += all[i].n;
            uint32_t v;
            memcpy(&v, all[i].c.data(), 4);
            place[v] = uint8_t(out.palette.size());
        }
        std::array<uint8_t, 4> c{};
        for (int k = 0; k < 4; k++)
            c[k] = uint8_t(std::lround(sum[k] / std::max(1.0, weight)));
        out.palette.push_back(c);
    }
    for (size_t i = 0; i < out.pixels.size(); i++)
        out.pixels[i] = place[at(i)];
    return out;
}

// ---- JSON, as much as glTF needs
namespace
{
struct Json
{
    enum Kind { Null, Bool, Number, String, Array, Object } kind = Null;
    double number = 0;
    std::string text;
    std::vector<Json> items;
    std::vector<std::pair<std::string, Json>> members;

    const Json& operator[](const char* key) const
    {
        static const Json none;
        for (const auto& m : members)
            if (m.first == key)
                return m.second;
        return none;
    }
    const Json& operator[](size_t i) const
    {
        static const Json none;
        return i < items.size() ? items[i] : none;
    }
    double num(double otherwise) const { return kind == Number || kind == Bool ? number : otherwise; }
    int index() const { return kind == Number && number >= 0 && number < 1e9 ? int(number) : -1; }
};

struct Parser
{
    const char *p, *end;
    bool good = true;
    int depth = 0;

    void Space()
    {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || !*p))
            p++;
    }
    bool Take(char c)
    {
        Space();
        return p < end && *p == c ? (p++, true) : false;
    }
    std::string Text()
    {
        std::string s;
        while (p < end && *p != '"')
        {
            char c = *p++;
            if (c == '\\' && p < end)
            {
                c = *p++;
                if (c == 'u')
                {
                    const unsigned v = end - p >= 4 ? strtoul(std::string(p, p + 4).c_str(), nullptr, 16) : 0;
                    p = end - p >= 4 ? p + 4 : end;
                    if (v >= 0x800)
                        s += char(0xE0 | v >> 12), s += char(0x80 | (v >> 6 & 63)), s += char(0x80 | (v & 63));
                    else if (v >= 0x80)
                        s += char(0xC0 | v >> 6), s += char(0x80 | (v & 63));
                    else
                        s += char(v);
                    continue;
                }
                c = c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c;
            }
            s += c;
        }
        good = good && p < end;
        if (p < end)
            p++;
        return s;
    }
    Json Value()
    {
        Json j;
        Space();
        if (p >= end || depth > 64)
        {
            good = false;
            return j;
        }
        depth++;
        if (*p == '{')
        {
            j.kind = Json::Object, p++;
            while (good && !Take('}'))
            {
                if (!Take('"')) { good = false; break; }
                std::string key = Text();
                if (!Take(':')) { good = false; break; }
                j.members.emplace_back(std::move(key), Value());
                if (!Take(',')) { good = good && Take('}'); break; }
            }
        }
        else if (*p == '[')
        {
            j.kind = Json::Array, p++;
            while (good && !Take(']'))
            {
                j.items.push_back(Value());
                if (!Take(',')) { good = good && Take(']'); break; }
            }
        }
        else if (*p == '"')
            p++, j.kind = Json::String, j.text = Text();
        else if (end - p >= 4 && !memcmp(p, "true", 4))
            p += 4, j.kind = Json::Bool, j.number = 1;
        else if (end - p >= 5 && !memcmp(p, "false", 5))
            p += 5, j.kind = Json::Bool;
        else if (end - p >= 4 && !memcmp(p, "null", 4))
            p += 4;
        else
        {
            const char* from = p;
            while (p < end && (strchr("+-.eE", *p) || (*p >= '0' && *p <= '9')) && *p)
                p++;
            j.kind = Json::Number, j.number = strtod(std::string(from, p).c_str(), nullptr), good = good && p > from;
        }
        depth--;
        return j;
    }
};

using Matrix = std::array<double, 16>; // columns
Matrix Multiply(const Matrix& a, const Matrix& b)
{
    Matrix m{};
    for (int c = 0; c < 4; c++)
        for (int r = 0; r < 4; r++)
            for (int k = 0; k < 4; k++)
                m[c * 4 + r] += a[k * 4 + r] * b[c * 4 + k];
    return m;
}

float Srgb(double v)
{
    v = std::clamp(v, 0.0, 1.0);
    return float(v <= 0.0031308 ? v * 12.92 : 1.055 * std::pow(v, 1 / 2.4) - 0.055);
}

std::string Lower(std::string s)
{
    for (char& c : s)
        c = char(tolower((unsigned char)c));
    return s;
}
}

bool ReadGlb(const Bytes& f, Model& out, std::string& error)
{
    const auto fail = [&](const char* why) { error = why; return false; };
    const auto u32 = [&](size_t at) { uint32_t v = 0; if (at + 4 <= f.size()) memcpy(&v, &f[at], 4); return v; };
    if (f.size() < 20 || u32(0) != 0x46546C67 || u32(4) != 2)
        return fail("not a binary glTF 2.0 file (.glb)");
    const size_t jsonSize = u32(12), binHead = 20 + jsonSize;
    if (u32(16) != 0x4E4F534A || binHead > f.size())
        return fail("the glTF file is cut short");
    size_t bin = 0, binSize = 0;
    if (binHead + 8 <= f.size() && u32(binHead + 4) == 0x004E4942)
        bin = binHead + 8, binSize = std::min<size_t>(u32(binHead), f.size() - bin);
    Parser parser{ reinterpret_cast<const char*>(&f[20]), reinterpret_cast<const char*>(&f[20]) + jsonSize };
    const Json j = parser.Value();
    if (!parser.good)
        return fail("the glTF file's JSON can't be read");
    for (const Json& e : j["extensionsRequired"].items)
        if (e.text.find("draco") != std::string::npos || e.text.find("meshopt") != std::string::npos)
            return fail("the glTF file is compressed (Draco or meshopt): save it without");

    const auto view = [&](int i, size_t& at, size_t& size) {
        const Json& v = j["bufferViews"][size_t(i)];
        if (i < 0 || v.kind != Json::Object || v["buffer"].num(0) != 0)
            return false;
        const double o = v["byteOffset"].num(0), n = v["byteLength"].num(0);
        if (o < 0 || n < 0 || o + n > double(binSize))
            return false;
        at = bin + size_t(o), size = size_t(n);
        return true;
    };
    // an accessor's numbers, each element's first `parts`
    const auto read = [&](int i, int parts, std::vector<float>* floats, std::vector<uint32_t>* ints) {
        const Json& a = j["accessors"][size_t(i)];
        size_t at = 0, size = 0;
        if (i < 0 || a.kind != Json::Object || a["sparse"].kind != Json::Null || !view(a["bufferView"].index(), at, size))
            return false;
        const std::string& type = a["type"].text;
        const int have = type == "SCALAR" ? 1 : type == "VEC2" ? 2 : type == "VEC3" ? 3 : type == "VEC4" ? 4 : 0, kind = a["componentType"].index();
        const size_t width = kind == 5126 || kind == 5125 ? 4 : kind == 5122 || kind == 5123 ? 2 : kind == 5120 || kind == 5121 ? 1 : 0;
        const size_t stride = size_t(j["bufferViews"][size_t(a["bufferView"].index())]["byteStride"].num(double(width * have)));
        const double countNumber = a["count"].num(0), offset = a["byteOffset"].num(0);
        if (!have || !width || have < parts || countNumber < 0 || countNumber > 4e6 || offset < 0 || !stride)
            return false;
        const size_t count = size_t(countNumber);
        if (count && size_t(offset) + (count - 1) * stride + width * have > size)
            return false;
        const bool normal = a["normalized"].num(0) != 0;
        for (size_t k = 0; k < count; k++)
            for (int c = 0; c < parts; c++)
            {
                const uint8_t* p = &f[at + size_t(offset) + k * stride + c * width];
                double v = 0;
                switch (kind)
                {
                case 5126: { float x; memcpy(&x, p, 4); v = std::isfinite(x) ? x : 0; break; }
                case 5125: { uint32_t x; memcpy(&x, p, 4); if (ints) { ints->push_back(x); continue; } v = x; break; }
                case 5123: { uint16_t x; memcpy(&x, p, 2); v = normal ? x / 65535.0 : x; break; }
                case 5122: { int16_t x; memcpy(&x, p, 2); v = normal ? std::max(-1.0, x / 32767.0) : x; break; }
                case 5121: v = normal ? *p / 255.0 : *p; break;
                default: v = normal ? std::max(-1.0, int8_t(*p) / 127.0) : int8_t(*p);
                }
                if (floats)
                    floats->push_back(float(v));
                else
                    ints->push_back(uint32_t(v));
            }
        return true;
    };

    for (const Json& image : j["images"].items)
    {
        size_t at = 0, size = 0;
        out.images.push_back(view(image["bufferView"].index(), at, size) ? ReadImage(&f[at], size) : Image{});
    }
    for (const Json& m : j["materials"].items)
    {
        Material to;
        to.name = Lower(m["name"].text);
        const Json& pbr = m["pbrMetallicRoughness"];
        for (size_t k = 0; k < 4; k++)
        {
            const double v = pbr["baseColorFactor"][k].num(1);
            to.color[k] = k < 3 ? Srgb(v) : float(std::clamp(v, 0.0, 1.0));
        }
        const Json& emissive = m["emissiveFactor"];
        for (size_t k = 0; k < 3; k++)
            to.color[k] = std::max(to.color[k], pbr["baseColorTexture"].kind == Json::Null ? Srgb(emissive[k].num(0)) : 0.0f);
        if (const int t = pbr["baseColorTexture"]["index"].index(); t >= 0)
            if (const int s = j["textures"][size_t(t)]["source"].index(); s >= 0 && size_t(s) < out.images.size() && !out.images[s].empty())
                to.image = s;
        to.alpha = m["alphaMode"].text == "BLEND" ? Material::Blend : m["alphaMode"].text == "MASK" ? Material::Mask : Material::Opaque;
        to.doubleSided = m["doubleSided"].num(0) != 0;
        out.materials.push_back(std::move(to));
    }
    out.materials.emplace_back(); // what has no material

    std::map<std::pair<int, int>, size_t> found; // { material, level }: meshes
    size_t triangles = 0;
    bool good = true;
    const auto walk = [&](auto&& self, int i, Matrix m, int level, int depth) -> void {
        const Json& node = j["nodes"][size_t(i)];
        if (i < 0 || node.kind != Json::Object || depth > 64)
            return;
        Matrix own{ 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
        if (node["matrix"].items.size() == 16)
            for (size_t k = 0; k < 16; k++)
                own[k] = node["matrix"][k].num(0);
        else
        {
            const Json &t = node["translation"], &r = node["rotation"], &s = node["scale"];
            const double x = r[size_t(0)].num(0), y = r[1].num(0), z = r[2].num(0), w = r[3].num(1);
            const double turn[9] = { 1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w), 2 * (x * y - z * w), 1 - 2 * (x * x + z * z),
                2 * (y * z + x * w), 2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y) };
            for (size_t c = 0; c < 3; c++)
            {
                for (size_t k = 0; k < 3; k++)
                    own[c * 4 + k] = turn[c * 3 + k] * s[c].num(1);
                own[12 + c] = t[c].num(0);
            }
        }
        m = Multiply(m, own);
        if (const std::string name = Lower(node["name"].text); name.size() >= 4 && name.compare(0, 3, "lod") == 0)
        {
            const size_t digit = name.find_first_of("0123456789");
            if (digit != std::string::npos && digit <= 4)
                level = name[digit] - '0';
        }
        const Json& mesh = j["meshes"][size_t(std::max(0, node["mesh"].index()))];
        if (node["mesh"].index() >= 0 && level < 3)
            for (const Json& part : mesh["primitives"].items)
            {
                if (part["mode"].num(4) != 4)
                    continue; // points and lines are not a car's
                std::vector<float> p, n, uv;
                std::vector<uint32_t> index;
                const Json& a = part["attributes"];
                if (!read(a["POSITION"].index(), 3, &p, nullptr)) { good = false; return; }
                const size_t count = p.size() / 3;
                if (a["NORMAL"].kind != Json::Null) read(a["NORMAL"].index(), 3, &n, nullptr);
                if (a["TEXCOORD_0"].kind != Json::Null) read(a["TEXCOORD_0"].index(), 2, &uv, nullptr);
                if (part["indices"].kind != Json::Null) { if (!read(part["indices"].index(), 1, nullptr, &index)) { good = false; return; } }
                else { index.resize(count); std::iota(index.begin(), index.end(), 0u); }
                index.resize(index.size() / 3 * 3);
                const bool normals = n.size() == count * 3;
                const int given = part["material"].index(), material = given >= 0 && size_t(given) + 1 < out.materials.size() ? given : int(out.materials.size()) - 1;
                const auto [where, fresh] = found.emplace(std::make_pair(material, level), out.meshes.size());
                if (fresh)
                    out.meshes.push_back({ material, level, {}, {} });
                Mesh& to = out.meshes[where->second];
                const uint32_t base = uint32_t(to.vertices.size());
                for (size_t k = 0; k < count; k++)
                {
                    Vertex v{};
                    for (int r = 0; r < 3; r++)
                    {
                        v.p[r] = float(m[r] * p[k * 3] + m[4 + r] * p[k * 3 + 1] + m[8 + r] * p[k * 3 + 2] + m[12 + r]);
                        if (normals)
                            v.n[r] = float(m[r] * n[k * 3] + m[4 + r] * n[k * 3 + 1] + m[8 + r] * n[k * 3 + 2]);
                    }
                    if (uv.size() == count * 2)
                        v.uv[0] = uv[k * 2], v.uv[1] = uv[k * 2 + 1];
                    to.vertices.push_back(v);
                }
                const double det = m[0] * (m[5] * m[10] - m[6] * m[9]) - m[4] * (m[1] * m[10] - m[2] * m[9]) + m[8] * (m[1] * m[6] - m[2] * m[5]);
                for (size_t k = 0; k + 2 < index.size(); k += 3)
                {
                    uint32_t t[3] = { index[k], index[k + 1], index[k + 2] };
                    if (t[0] >= count || t[1] >= count || t[2] >= count) { good = false; return; }
                    if (det < 0) std::swap(t[1], t[2]); // mirrored
                    if (!normals) // flat ones, summed
                    {
                        Vertex *v[3] = { &to.vertices[base + t[0]], &to.vertices[base + t[1]], &to.vertices[base + t[2]] };
                        float e[3], g[3];
                        for (int r = 0; r < 3; r++) e[r] = v[1]->p[r] - v[0]->p[r], g[r] = v[2]->p[r] - v[0]->p[r];
                        for (Vertex* x : v)
                            x->n[0] += e[1] * g[2] - e[2] * g[1], x->n[1] += e[2] * g[0] - e[0] * g[2], x->n[2] += e[0] * g[1] - e[1] * g[0];
                    }
                    for (uint32_t x : t) to.indices.push_back(base + x);
                    triangles++;
                }
                out.levels = std::max(out.levels, level + 1);
            }
        for (const Json& child : node["children"].items)
            self(self, child.index(), m, level, depth + 1);
    };
    const Matrix one{ 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    const Json& scene = j["scenes"][size_t(std::max(0, j["scene"].index()))];
    for (const Json& n : scene["nodes"].items)
        walk(walk, n.index(), one, 0, 0);
    if (!good)
        return fail("the glTF file's triangles can't be read");
    if (!triangles)
        return fail("the glTF file has no triangles");
    if (triangles > 2000000)
        return fail("the glTF file has more than 2 million triangles");
    for (Mesh& m : out.meshes)
        for (Vertex& v : m.vertices)
        {
            const float l = std::sqrt(v.n[0] * v.n[0] + v.n[1] * v.n[1] + v.n[2] * v.n[2]);
            for (float& x : v.n) x = l > 1e-12f ? x / l : 0;
            if (l <= 1e-12f) v.n[1] = 1;
        }
    return true;
}

// ---- fewer triangles: quadric edge collapse onto one of the edge's own ends, so every vertex left is one of the model's
void Simplify(Mesh& mesh, size_t target)
{
    if (mesh.indices.size() / 3 <= target)
        return;
    // places: vertices at one position move together, whatever their normals and texture places
    std::map<std::array<float, 3>, uint32_t> places;
    std::vector<uint32_t> placeOf(mesh.vertices.size());
    std::vector<std::array<double, 3>> at;
    for (size_t i = 0; i < mesh.vertices.size(); i++)
    {
        const float* p = mesh.vertices[i].p;
        const auto [it, fresh] = places.emplace(std::array<float, 3>{ p[0], p[1], p[2] }, uint32_t(at.size()));
        if (fresh)
            at.push_back({ p[0], p[1], p[2] });
        placeOf[i] = it->second;
    }
    struct Quadric
    {
        double q[10] = {};
        void Plane(double a, double b, double c, double d, double w)
        {
            const double v[10] = { a * a, a * b, a * c, a * d, b * b, b * c, b * d, c * c, c * d, d * d };
            for (int i = 0; i < 10; i++) q[i] += v[i] * w;
        }
        double At(const std::array<double, 3>& p) const
        {
            return q[0] * p[0] * p[0] + 2 * q[1] * p[0] * p[1] + 2 * q[2] * p[0] * p[2] + 2 * q[3] * p[0] + q[4] * p[1] * p[1] + 2 * q[5] * p[1] * p[2] +
                2 * q[6] * p[1] + q[7] * p[2] * p[2] + 2 * q[8] * p[2] + q[9];
        }
    };
    using Tri = std::array<uint32_t, 3>; // vertices
    std::vector<Tri> tris;
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
        tris.push_back({ mesh.indices[i], mesh.indices[i + 1], mesh.indices[i + 2] });
    std::vector<char> gone(tris.size());
    std::vector<std::vector<uint32_t>> around(at.size());
    std::vector<Quadric> quadric(at.size());
    std::map<std::pair<uint32_t, uint32_t>, int> edges;
    size_t left = 0;
    const auto normal = [&](uint32_t a, uint32_t b, uint32_t c) {
        std::array<double, 3> e, g;
        for (int k = 0; k < 3; k++) e[k] = at[b][k] - at[a][k], g[k] = at[c][k] - at[a][k];
        return std::array<double, 3>{ e[1] * g[2] - e[2] * g[1], e[2] * g[0] - e[0] * g[2], e[0] * g[1] - e[1] * g[0] };
    };
    for (uint32_t t = 0; t < tris.size(); t++)
    {
        const uint32_t p[3] = { placeOf[tris[t][0]], placeOf[tris[t][1]], placeOf[tris[t][2]] };
        if (p[0] == p[1] || p[1] == p[2] || p[0] == p[2]) { gone[t] = 1; continue; }
        left++;
        auto n = normal(p[0], p[1], p[2]);
        const double l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        for (int k = 0; k < 3; k++)
        {
            around[p[k]].push_back(t);
            edges[std::minmax(p[k], p[(k + 1) % 3])]++;
            if (l > 0)
                quadric[p[k]].Plane(n[0] / l, n[1] / l, n[2] / l, -(n[0] * at[p[0]][0] + n[1] * at[p[0]][1] + n[2] * at[p[0]][2]) / l, l);
        }
    }
    std::vector<char> border(at.size());
    for (const auto& [e, n] : edges)
        if (n == 1)
            border[e.first] = border[e.second] = 1;
    // an open edge keeps its line: a plane through it, upright on its triangle (else flat pieces, a mirror's glass say,
    // would cost nothing to take away)
    for (uint32_t t = 0; t < tris.size(); t++)
    {
        if (gone[t]) continue;
        const uint32_t p[3] = { placeOf[tris[t][0]], placeOf[tris[t][1]], placeOf[tris[t][2]] };
        const auto n = normal(p[0], p[1], p[2]);
        for (int k = 0; k < 3; k++)
        {
            const uint32_t a = p[k], b = p[(k + 1) % 3];
            if (edges[std::minmax(a, b)] != 1) continue;
            const std::array<double, 3> e{ at[b][0] - at[a][0], at[b][1] - at[a][1], at[b][2] - at[a][2] };
            const std::array<double, 3> u{ e[1] * n[2] - e[2] * n[1], e[2] * n[0] - e[0] * n[2], e[0] * n[1] - e[1] * n[0] };
            const double l = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
            if (l <= 0) continue;
            for (uint32_t x : { a, b })
                quadric[x].Plane(u[0] / l, u[1] / l, u[2] / l, -(u[0] * at[a][0] + u[1] * at[a][1] + u[2] * at[a][2]) / l, e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
        }
    }
    struct Step
    {
        double cost;
        uint32_t from, to, stampFrom, stampTo;
        bool operator<(const Step& o) const { return cost > o.cost; }
    };
    std::vector<uint32_t> stamp(at.size());
    std::priority_queue<Step> steps;
    const auto offer = [&](uint32_t a, uint32_t b) {
        for (int turn = 0; turn < 2; turn++, std::swap(a, b))
        {
            if (border[a] && !border[b]) continue; // a border only moves along itself
            Quadric q = quadric[a];
            for (int i = 0; i < 10; i++) q.q[i] += quadric[b].q[i];
            double d = 0;
            for (int k = 0; k < 3; k++) d += (at[a][k] - at[b][k]) * (at[a][k] - at[b][k]);
            steps.push({ std::max(0.0, q.At(at[b])) * (border[a] ? 20 : 1) + d * (border[a] ? 1e-4 : 1e-7), a, b, stamp[a], stamp[b] });
        }
    };
    for (const auto& e : edges)
        offer(e.first.first, e.first.second);
    while (left > target && !steps.empty())
    {
        const Step s = steps.top();
        steps.pop();
        if (s.stampFrom != stamp[s.from] || s.stampTo != stamp[s.to])
            continue;
        // no triangle may turn over
        bool turns = false;
        for (uint32_t t : around[s.from])
        {
            if (gone[t]) continue;
            uint32_t p[3] = { placeOf[tris[t][0]], placeOf[tris[t][1]], placeOf[tris[t][2]] };
            if (p[0] == s.to || p[1] == s.to || p[2] == s.to) continue;
            const auto a = normal(p[0], p[1], p[2]);
            for (uint32_t& x : p) if (x == s.from) x = s.to;
            const auto b = normal(p[0], p[1], p[2]);
            const double dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
            const double la = a[0] * a[0] + a[1] * a[1] + a[2] * a[2], lb = b[0] * b[0] + b[1] * b[1] + b[2] * b[2];
            if (dot <= 0.2 * std::sqrt(la * lb)) { turns = true; break; }
        }
        if (turns)
            continue;
        // each corner takes the vertex at the new place that is most like its own
        std::vector<uint32_t> there;
        for (uint32_t t : around[s.to])
            if (!gone[t])
                for (uint32_t v : tris[t])
                    if (placeOf[v] == s.to) there.push_back(v);
        for (uint32_t t : around[s.from])
        {
            if (gone[t]) continue;
            bool flat = false;
            for (uint32_t v : tris[t]) flat |= placeOf[v] == s.to;
            if (flat) { gone[t] = 1, left--; continue; }
            for (uint32_t& v : tris[t])
            {
                if (placeOf[v] != s.from) continue;
                const Vertex& was = mesh.vertices[v];
                double best = 1e30;
                uint32_t pick = v;
                for (uint32_t c : there)
                {
                    const Vertex& x = mesh.vertices[c];
                    const double du = x.uv[0] - was.uv[0], dv = x.uv[1] - was.uv[1];
                    const double score = 4 * (du * du + dv * dv) + 1 - (x.n[0] * was.n[0] + x.n[1] * was.n[1] + x.n[2] * was.n[2]);
                    if (score < best) best = score, pick = c;
                }
                v = pick;
            }
            around[s.to].push_back(t);
        }
        around[s.from].clear();
        for (int i = 0; i < 10; i++) quadric[s.to].q[i] += quadric[s.from].q[i];
        stamp[s.from]++, stamp[s.to]++;
        auto& list = around[s.to];
        std::erase_if(list, [&](uint32_t t) { return gone[t] != 0; });
        std::vector<uint32_t> nearest;
        for (uint32_t t : list)
            for (uint32_t v : tris[t])
                if (placeOf[v] != s.to) nearest.push_back(placeOf[v]);
        std::sort(nearest.begin(), nearest.end());
        nearest.erase(std::unique(nearest.begin(), nearest.end()), nearest.end());
        for (uint32_t n : nearest)
            offer(n, s.to);
    }
    mesh.indices.clear();
    for (size_t t = 0; t < tris.size(); t++)
        if (!gone[t])
            mesh.indices.insert(mesh.indices.end(), tris[t].begin(), tris[t].end());
}

std::vector<std::vector<uint32_t>> Strips(const Mesh& mesh)
{
    // one number for vertices that are the same in everything
    std::map<std::array<float, 8>, uint32_t> seen;
    std::vector<uint32_t> one(mesh.vertices.size());
    for (uint32_t i = 0; i < mesh.vertices.size(); i++)
    {
        std::array<float, 8> k;
        memcpy(k.data(), &mesh.vertices[i], sizeof k);
        one[i] = seen.emplace(k, i).first->second;
    }
    std::vector<std::array<uint32_t, 3>> tris;
    std::unordered_map<uint64_t, std::vector<uint32_t>> edge; // a directed edge: the triangles that have it
    const auto key = [](uint32_t a, uint32_t b) { return uint64_t(a) << 32 | b; };
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
    {
        const std::array<uint32_t, 3> t{ one[mesh.indices[i]], one[mesh.indices[i + 1]], one[mesh.indices[i + 2]] };
        if (t[0] == t[1] || t[1] == t[2] || t[0] == t[2])
            continue;
        for (int k = 0; k < 3; k++)
            edge[key(t[k], t[(k + 1) % 3])].push_back(uint32_t(tris.size()));
        tris.push_back(t);
    }
    std::vector<char> used(tris.size());
    const auto next = [&](uint32_t a, uint32_t b, const std::vector<char>& taken) {
        const auto it = edge.find(key(a, b));
        if (it != edge.end())
            for (uint32_t t : it->second)
                if (!taken[t]) return int(t);
        return -1;
    };
    std::vector<std::vector<uint32_t>> strips;
    for (uint32_t first = 0; first < tris.size(); first++)
    {
        if (used[first])
            continue;
        std::vector<uint32_t> best, bestTris;
        for (int turn = 0; turn < 3; turn++)
        {
            std::vector<uint32_t> s{ tris[first][turn], tris[first][(turn + 1) % 3], tris[first][(turn + 2) % 3] }, mine{ first };
            used[first] = 1;
            for (;;)
            {
                // triangle n of a strip has its first two corners swapped when n is odd
                const uint32_t a = s[s.size() - 2], b = s[s.size() - 1];
                const bool odd = (s.size() - 2) & 1;
                const int t = odd ? next(b, a, used) : next(a, b, used);
                if (t < 0)
                    break;
                for (uint32_t v : tris[t])
                    if (v != a && v != b) { s.push_back(v); break; }
                used[t] = 1, mine.push_back(uint32_t(t));
            }
            for (uint32_t t : mine) used[t] = 0;
            if (s.size() > best.size())
                best = std::move(s), bestTris = std::move(mine);
        }
        for (uint32_t t : bestTris) used[t] = 1;
        strips.push_back(std::move(best));
    }
    return strips;
}
}
