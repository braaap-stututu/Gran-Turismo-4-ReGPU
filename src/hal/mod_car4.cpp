// The file layouts are described in mod_car4.h's notes and were read from the game's own files and loaders:
// func_00454410 (a model set's pointers), func_0057A680 (its relocation list), func_00458400 (a car file's parts).
#include "hal/mod_car4.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <map>
#include <set>

#include "host/log.h"

namespace mods
{
namespace
{
uint16_t U16(const Bytes& b, size_t at) { return at + 2 <= b.size() ? uint16_t(b[at] | b[at + 1] << 8) : 0; }
uint32_t U32(const Bytes& b, size_t at)
{
    uint32_t v = 0;
    if (at + 4 <= b.size())
        memcpy(&v, &b[at], 4);
    return v;
}
float F32(const Bytes& b, size_t at)
{
    const uint32_t v = U32(b, at);
    float f;
    memcpy(&f, &v, 4);
    return f;
}
template <class T> void Set(Bytes& b, size_t at, T v)
{
    if (at + sizeof v <= b.size())
        memcpy(&b[at], &v, sizeof v);
}
template <class T> void Add(Bytes& b, T v)
{
    b.insert(b.end(), reinterpret_cast<const uint8_t*>(&v), reinterpret_cast<const uint8_t*>(&v) + sizeof v);
}
void Add(Bytes& b, std::initializer_list<uint8_t> v) { b.insert(b.end(), v); }
void Align(Bytes& b, size_t to) { b.resize((b.size() + to - 1) / to * to); }

// ---- textures ("Tex1")
struct Texture
{
    Paletted image; // 64 pixels a side or more, or 16
    float alpha = 1; // its palette's alpha times this
    int same = -1;   // the pixels of an earlier one, with a palette of its own
    bool clamp = false;
    std::array<uint64_t, 5> record{}; // when it is one of the disc's: its own settings
};

uint32_t Log2(uint32_t v)
{
    uint32_t n = 0;
    while (1u << n < v) n++;
    return n;
}

Bytes MakeTextures(const std::vector<Texture>& all, uint32_t* blocksOut = nullptr)
{
    struct Buffer
    {
        Bytes data;
        uint32_t block, width, format, w, h;
    };
    std::vector<Buffer> buffers;
    std::vector<uint32_t> pixelsAt(all.size());
    Bytes records;
    uint32_t block = 0;
    for (size_t i = 0; i < all.size(); i++)
    {
        const Texture& t = all[i];
        const bool four = t.image.palette.size() <= 16;
        const uint32_t tw = 1u << Log2(t.image.w), th = 1u << Log2(t.image.h), wide = std::max(2u, (t.image.w + 127) / 128 * 2);
        if (t.same >= 0)
            pixelsAt[i] = pixelsAt[size_t(t.same)];
        else
        {
            Bytes data;
            uint32_t w = t.image.w;
            if (four)
            {
                w = (w + 1) & ~1u;
                data.resize(size_t(w) * t.image.h / 2);
                for (uint32_t y = 0; y < t.image.h; y++)
                    for (uint32_t x = 0; x < t.image.w; x++)
                        data[(size_t(y) * w + x) / 2] |= t.image.pixels[size_t(y) * t.image.w + x] << (x & 1 ? 4 : 0);
            }
            else
                data = t.image.pixels;
            pixelsAt[i] = block;
            buffers.push_back({ std::move(data), block, wide, four ? 0x14u : 0x13u, w, t.image.h });
            // whole pages (128 x 64 of 8 bits, 128 x 128 of 4: 32 blocks), but for the small ones
            const uint32_t pw = 128, ph = four ? 128 : 64;
            block += tw <= 16 && th <= 16 ? 1 : tw <= 64 && th <= 64 ? (four ? 8 : 16) : wide * 64 / pw * ((t.image.h + ph - 1) / ph) * 32;
        }
        const uint32_t clut = block;
        Bytes palette((four ? 16 : 256) * 4);
        for (size_t k = 0; k < t.image.palette.size(); k++)
        {
            const size_t to = four ? k : (k & ~size_t(0x18)) | (k & 8) << 1 | (k & 16) >> 1; // CSM1's order
            const auto& c = t.image.palette[k];
            palette[to * 4] = c[0], palette[to * 4 + 1] = c[1], palette[to * 4 + 2] = c[2];
            palette[to * 4 + 3] = uint8_t(std::lround(std::clamp(c[3] * t.alpha, 0.0f, 255.0f) * 128 / 255));
        }
        buffers.push_back({ std::move(palette), clut, 1, 0, four ? 8u : 16u, four ? 2u : 16u });
        block += four ? 1 : 4;
        Add(records, uint64_t(pixelsAt[i]) | uint64_t(wide) << 14 | uint64_t(four ? 0x14 : 0x13) << 20 | uint64_t(Log2(tw)) << 26 | uint64_t(Log2(th)) << 30 |
                         uint64_t(1) << 34 | uint64_t(clut) << 37 | uint64_t(1) << 61);
        if (t.record[0])
        {
            Set<uint64_t>(records, records.size() - 8, (uint64_t(U32(records, records.size() - 8)) | uint64_t(U32(records, records.size() - 4)) << 32) & ~(uint64_t(7) << 34) | t.record[0] & uint64_t(7) << 34);
            for (int k = 1; k < 5; k++) Add(records, t.record[size_t(k)]);
            continue;
        }
        Add(records, uint64_t(0x60)), Add(records, uint64_t(0)), Add(records, uint64_t(0));
        Add(records, t.clamp ? uint64_t(0xA) | uint64_t(t.image.w - 1) << 14 | uint64_t(t.image.h - 1) << 34 : uint64_t(0));
    }
    Bytes b{ 'T', 'e', 'x', '1' };
    b.resize(0x30);
    Set<uint16_t>(b, 0x12, uint16_t(block));
    Set<uint16_t>(b, 0x14, uint16_t(all.size())), Set<uint16_t>(b, 0x16, uint16_t(buffers.size()));
    Set<uint32_t>(b, 0x18, 0x30), Set<uint32_t>(b, 0x1C, uint32_t(0x30 + records.size()));
    b.insert(b.end(), records.begin(), records.end());
    const size_t table = b.size();
    b.resize(table + buffers.size() * 12);
    for (size_t i = 0; i < buffers.size(); i++)
    {
        Align(b, 16);
        const Buffer& f = buffers[i];
        Set<uint32_t>(b, table + i * 12, uint32_t(b.size()));
        Set<uint16_t>(b, table + i * 12 + 4, uint16_t(f.block));
        b[table + i * 12 + 6] = uint8_t(f.width), b[table + i * 12 + 7] = uint8_t(f.format);
        Set<uint16_t>(b, table + i * 12 + 8, uint16_t(f.w)), Set<uint16_t>(b, table + i * 12 + 10, uint16_t(f.h));
        b.insert(b.end(), f.data.begin(), f.data.end());
    }
    Align(b, 64);
    Set<uint32_t>(b, 0x0C, uint32_t(b.size()));
    if (blocksOut)
        *blocksOut = block;
    return b;
}

// ---- shapes
enum class Pass { Lit, Reflect };
struct Part // strips of one material
{
    int texture, material;
    const Mesh* mesh;
    float reflection = 0.5f; // of the Reflect pass: how much of it shows
};

void Unpack(Bytes& b, uint32_t command, uint32_t to, uint32_t n, bool plain) { Add(b, to | (plain ? 0xC000u : 0x8000u) | n << 16 | command << 24); }

// whole: 32 bit floats, as the disc's menu cars have. The packed kind's two passes come out at slightly different depths,
// which a showroom's close cars show as patches with no reflection.
Bytes MakeShape(const std::vector<Part>& parts, Pass pass, float scale, bool whole = false)
{
    struct Packet
    {
        Bytes data;
        uint16_t tag;
    };
    std::vector<Packet> packets;
    uint32_t vertices = 0, triangles = 0;
    constexpr size_t kMost = 60;
    for (const Part& part : parts)
    {
        std::vector<Vertex> v;
        Bytes strips;
        const auto flush = [&] {
            if (v.empty())
                return;
            Bytes d;
            const uint32_t n = uint32_t(v.size());
            Unpack(d, 0x68, 0xC0, 1, true);
            Add<uint32_t>(d, n | 0x8000), Add<uint32_t>(d, 0x303E4000), Add<uint32_t>(d, 0x412);
            Add<uint32_t>(d, 0x05000000);
            Unpack(d, whole ? 0x68 : 0x69, 0, n, whole);
            for (const Vertex& x : v)
                for (float p : x.p)
                    if (whole) Add(d, p);
                    else Add(d, int16_t(std::lround(std::clamp(p / scale, -32767.0f, 32767.0f))));
            Align(d, 4);
            Add<uint32_t>(d, 0x05000000);
            const auto normals = [&](uint32_t to) {
                Unpack(d, whole ? 0x68 : 0x6A, to, n, whole);
                for (const Vertex& x : v)
                    for (float p : x.n)
                        if (whole) Add(d, p);
                        else Add(d, int8_t(std::lround(std::clamp(p * 127, -127.0f, 127.0f))));
                Align(d, 4);
                Add<uint32_t>(d, 0x05000000);
            };
            if (pass == Pass::Lit)
            {
                normals(0x80);
                // near 0, where 16 bits reach (the picture repeats)
                float low[2] = { 1e9f, 1e9f };
                for (const Vertex& x : v)
                    for (int k = 0; k < 2; k++) low[k] = std::min(low[k], x.uv[k]);
                Unpack(d, whole ? 0x64 : 0x65, 0x40, n, whole);
                for (const Vertex& x : v)
                    for (int k = 0; k < 2; k++)
                        if (const float t = x.uv[k] - std::floor(low[k]); whole) Add(d, t);
                        else Add(d, int16_t(std::lround(std::clamp(t * 4096, -32767.0f, 32767.0f))));
                Add<uint32_t>(d, 0x05000000);
            }
            else
            {
                Unpack(d, 0x6E, 0x80, n, true);
                const uint32_t weight = uint32_t(std::lround(std::clamp(part.reflection, 0.0f, 1.0f) * 128)); // 128: all
                for (uint32_t i = 0; i < n; i++) Add<uint32_t>(d, 0x80000000 | weight * 0x010101);
                Add<uint32_t>(d, 0x05000000);
                normals(0x40);
            }
            Add<uint32_t>(d, 0x20000000), Add<uint32_t>(d, 0x3F3F3F3F);
            Unpack(d, 0x72, 0x40, uint32_t(strips.size()) + 1, true);
            d.push_back(uint8_t(strips.size()));
            d.insert(d.end(), strips.begin(), strips.end());
            Align(d, 16); // zeros do nothing
            packets.push_back({ std::move(d), uint16_t(pass == Pass::Lit ? (part.texture + 1) | (part.material + 1) << 9 : 1) });
            v.clear(), strips.clear();
        };
        for (const std::vector<uint32_t>& whole : Strips(*part.mesh))
            for (size_t from = 0; from + 2 < whole.size();)
            {
                if (kMost - v.size() < 3 || strips.size() >= 56)
                    flush();
                size_t n = std::min(whole.size() - from, kMost - v.size());
                if (from + n < whole.size() && n & 1) // the next piece starts with an even triangle
                    n--;
                if (n < 3)
                {
                    flush();
                    continue;
                }
                for (size_t i = 0; i < n; i++) v.push_back(part.mesh->vertices[whole[from + i]]);
                strips.push_back(uint8_t((n - 2) * 3));
                vertices += uint32_t(n), triangles += uint32_t(n - 2);
                from += n - 2;
            }
        flush();
    }
    Bytes b(16);
    Set(b, 4, whole ? 0.0f : scale);
    Set<uint16_t>(b, 8, (pass == Pass::Lit ? 0x4001 : 0x4002) | (whole ? 0 : pass == Pass::Lit ? 0xA0 : 0xC0));
    Set<uint16_t>(b, 10, uint16_t(packets.size()));
    Set<uint16_t>(b, 12, uint16_t(vertices)), Set<uint16_t>(b, 14, uint16_t(triangles));
    b.resize(16 + packets.size() * 8);
    Align(b, 16);
    for (size_t i = 0; i < packets.size(); i++)
    {
        Set<uint32_t>(b, 16 + i * 8, uint32_t(b.size()));
        Set<uint16_t>(b, 20 + i * 8, uint16_t(packets[i].data.size() / 16)), Set<uint16_t>(b, 22 + i * 8, packets[i].tag);
        b.insert(b.end(), packets[i].data.begin(), packets[i].data.end());
    }
    return b;
}

// ---- a model set ("MDLS") taken apart
int Operands(uint8_t op)
{
    switch (op)
    {
    case 2: case 4: case 0x0E: case 0x19: case 0x1F: case 0x29: case 0x2A: case 0x2F: case 0x2B: case 0x50: case 0x59: case 8: return 1;
    case 3: case 5: case 9: case 0x1C: case 0x20: case 0x2C: case 0x44: case 0x45: case 0x46: case 0x48: case 0x49: case 0x4A: case 0x4B: case 0x4C: case 0x51: case 0x5A: return 2;
    case 0x41: case 0x42: return 3;
    case 0x14: case 0x15: case 0x16: case 0x21: case 0x24: case 0x27: case 0x32: case 0x34: case 0x35: case 0x36: return 4;
    case 0x54: case 0x55: return 8;
    case 0x11: case 0x12: case 0x31: return 12;
    case 0x13: case 0x28: case 0x33: case 0x37: case 0x52: case 0x53: return 16;
    case 0x0F: case 0x10: return 64;
    case 0: case 1: case 0x0B: case 0x0C: case 0x0D: case 0x17: case 0x18: case 0x1A: case 0x1B: case 0x1D: case 0x1E: case 0x22: case 0x23: case 0x25: case 0x26:
    case 0x2D: case 0x2E: case 0x30: case 0x43: case 0x47: case 0x4E: case 0x4F: case 0x56: case 0x57: case 0x58: return 0;
    default: return op >= 0x38 && op <= 0x40 ? 0 : -1;
    }
}
struct Step
{
    uint8_t op;
    size_t at, end;
    std::vector<size_t> to; // where a switch or a jump goes
    uint32_t value = 0;     // a shape, a texture set, a callback
};
// a draw program's steps, by place; empty when one is not known
std::map<size_t, Step> ReadProgram(const Bytes& d, size_t start)
{
    std::map<size_t, Step> steps;
    std::vector<size_t> todo{ start };
    while (!todo.empty())
    {
        size_t p = todo.back();
        todo.pop_back();
        while (!steps.count(p))
        {
            if (p >= d.size())
                return {};
            Step s{ d[p], p, p + 1, {} };
            const auto jump = [&](size_t at, bool wide) { return at + (wide ? int16_t(U16(d, at)) : int8_t(d[at])); };
            if (s.op == 6 || s.op == 0x4D || s.op == 7)
            {
                s.value = U16(d, p + 1);
                size_t q = p + 1 + (s.op == 7 ? 16 : 2);
                if (q >= d.size()) return {};
                for (int n = d[q++]; n-- > 0; q += 2) s.to.push_back(jump(q, true));
                s.end = q;
                todo.insert(todo.end(), s.to.begin(), s.to.end());
            }
            else if (s.op == 0x0A)
            {
                if (p + 1 >= d.size()) return {};
                const size_t q = p + 2 + 12 * d[p + 1];
                s.to.push_back(jump(q, true)), s.end = q + 2;
                todo.push_back(s.to[0]);
            }
            else
            {
                const int n = Operands(s.op);
                if (n < 0) return {};
                s.end = p + 1 + size_t(n);
                if (s.end > d.size()) return {};
                s.value = n == 1 ? d[p + 1] : n == 2 ? U16(d, p + 1) : 0;
                if (s.op == 8 || s.op == 9) s.to.push_back(jump(p + 1, s.op == 9));
            }
            const Step& kept = steps[p] = s;
            if (kept.op == 0) break;
            p = kept.op == 8 || kept.op == 9 ? kept.to[0] : kept.end;
        }
    }
    return steps;
}

uint32_t ReadPacked(const Bytes& d, size_t& p)
{
    const auto at = [&](size_t i) { return p + i < d.size() ? uint32_t(d[p + i]) : 0; };
    if (!(at(0) & 0x80)) 
    {
        const uint32_t v = at(0);
        return p++, v;
    }
    if (!(at(0) & 0x40))
    {
        const uint32_t v = (at(0) << 8 | at(1)) & 0x3FFF;
        return p += 2, v;
    }
    const uint32_t v = (at(0) << 24 | at(1) << 16 | at(2) << 8 | at(3)) & 0x3FFFFFFF;
    return p += 4, v;
}
void AddPacked(Bytes& b, uint32_t v)
{
    if (v < 0x80) b.push_back(uint8_t(v));
    else if (v < 0x4000) Add(b, { uint8_t(0x80 | v >> 8), uint8_t(v) });
    else Add(b, { uint8_t(0xC0 | v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v) });
}

struct Set_
{
    Bytes d; // the donor's
    uint32_t models, shapes, materials, sets;
    uint32_t modelsAt, shapesAt, materialsAt, listsAt, relocAt;
    std::vector<uint32_t> pointers; // where its pointers are

    uint32_t Shape(uint32_t i) const { return U32(d, shapesAt + i * 4); }
    uint32_t Textures(uint32_t i) const { return U32(d, U32(d, listsAt) + i * 4); }
    uint32_t Program(uint32_t i) const { return U32(d, modelsAt + i * 0x28 + 0x18); }
};
bool ReadSet(const Bytes& file, size_t at, Set_& s)
{
    if (at + 0x100 > file.size() || memcmp(&file[at], "MDLS", 4)) return false;
    const uint32_t size = U32(file, at + 0x10);
    if (size < 0x100 || at + size > file.size()) return false;
    s.d.assign(file.begin() + at, file.begin() + at + size);
    const Bytes& d = s.d;
    s.models = U16(d, 0x16), s.shapes = U16(d, 0x18), s.materials = U16(d, 0x1A), s.sets = U16(d, 0x1C);
    s.modelsAt = U32(d, 0x38), s.shapesAt = U32(d, 0x3C), s.materialsAt = U32(d, 0x40), s.listsAt = U32(d, 0x44);
    s.relocAt = U32(d, 4);
    if (U16(d, 0x1E) != 1 || s.modelsAt + s.models * 0x28 > size || s.shapesAt + s.shapes * 4 > size || s.materialsAt + s.materials * 0x50 > size || s.listsAt + 4 > size ||
        s.relocAt + 10 > size)
        return false;
    size_t p = s.relocAt + 8;
    while (p < d.size())
    {
        const uint32_t type = ReadPacked(d, p);
        if (!type) break;
        const uint32_t symbol = ReadPacked(d, p);
        int left = int(ReadPacked(d, p));
        uint32_t offset = ReadPacked(d, p);
        if (type != 3 || symbol || left <= 0 || left > 100000) return false;
        s.pointers.push_back(offset), left--;
        while (left > 0 && p < d.size())
        {
            const int run = d[p++], n = run >= 0x80 ? run - 0x7F : run + 1;
            const uint32_t each = run >= 0x80 ? ReadPacked(d, p) : 0;
            for (int i = 0; i < n; i++) s.pointers.push_back(offset += run >= 0x80 ? each : ReadPacked(d, p));
            left -= n;
        }
    }
    return true;
}
size_t TexturesSize(const Bytes& d, uint32_t at) { return at && at + 16 <= d.size() && !memcmp(&d[at], "Tex1", 4) ? U32(d, at + 0x0C) : 0; }
size_t ShapeSize(const Bytes& d, uint32_t at)
{
    size_t end = at + 16;
    for (uint32_t i = 0; i < U16(d, at + 10); i++)
        end = std::max<size_t>(end, at + U32(d, at + 16 + i * 8) + size_t(U16(d, at + 20 + i * 8)) * 16);
    return std::min(end, d.size()) - at;
}

// The GS's memory as a set's uploads (of 32 bits a pixel, over many textures at once) leave it, and a texture of 4 or 8
// bits read back out of it
struct Memory
{
    Bytes bytes = Bytes(4u << 20);
    static uint32_t Block(uint32_t x, uint32_t y) // the number in a page of block x, y (8 x 4 of them)
    {
        return (x & 1) | (y & 1) << 1 | (x & 2) << 1 | (y & 2) << 2 | (x & 4) << 2;
    }
    static uint32_t Block4(uint32_t x, uint32_t y) { return Block(y, x); } // 4 bits a pixel: 4 x 8 of them
    static size_t At32(uint32_t base, uint32_t width, uint32_t x, uint32_t y)
    {
        const uint32_t page = y / 32 * width + x / 64, block = Block(x / 8 % 8, y / 8 % 4);
        return ((size_t(base) + page * 32 + block) * 256 + (y % 8 / 2 * 16 + (x % 8 / 2) * 4 + x % 2 + y % 2 * 2) * 4) & 0x3FFFFF;
    }
    uint8_t At8(uint32_t base, uint32_t width, uint32_t x, uint32_t y) const
    {
        const uint32_t page = y / 64 * (width / 2) + x / 128, block = Block(x / 16 % 8, y / 16 % 4), column = y % 16 / 4, row = y % 4;
        const uint32_t k = x ^ ((row / 2 ^ column) & 1 ? 4 : 0);
        const uint32_t at = (k & 1) * 4 + (k & 2) * 8 + (k & 4) * 8 + x % 16 / 8 * 2 + (row & 1) * 8 + row / 2;
        return bytes[((size_t(base) + page * 32 + block) * 256 + column * 64 + at) & 0x3FFFFF];
    }
    uint8_t At4(uint32_t base, uint32_t width, uint32_t x, uint32_t y) const
    {
        const uint32_t page = y / 128 * (width / 2) + x / 128, block = Block4(x / 32 % 4, y / 16 % 8), column = y % 16 / 4, row = y % 4;
        const uint32_t k = x ^ ((row / 2 ^ column) & 1 ? 4 : 0);
        const uint32_t at = (k & 1) * 8 + (k & 2) * 16 + (k & 4) * 16 + x % 32 / 8 * 2 + (row & 1) * 16 + row / 2;
        return bytes[((size_t(base) + page * 32 + block) * 256 + column * 64 + at / 2) & 0x3FFFFF] >> (at & 1) * 4 & 15;
    }
};

// a texture set of the disc with only the pictures in used: the others keep their numbers, over a small white one
Bytes TrimTextures(const Bytes& d, uint32_t at, const std::set<uint32_t>& used)
{
    const size_t size = TexturesSize(d, at);
    const Bytes b(d.begin() + at, d.begin() + at + size);
    const uint32_t count = U16(b, 0x14), buffers = U16(b, 0x16), records = U32(b, 0x18), table = U32(b, 0x1C);
    if (!count || records + count * 40 > size || table + buffers * 12 > size)
        return b;
    Memory memory;
    for (uint32_t i = 0; i < buffers; i++)
    {
        const uint32_t from = U32(b, table + i * 12), base = U16(b, table + i * 12 + 4), width = b[table + i * 12 + 6], w = U16(b, table + i * 12 + 8), h = U16(b, table + i * 12 + 10);
        if (b[table + i * 12 + 7] != 0 || from + size_t(w) * h * 4 > size)
            return b;
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) memcpy(&memory.bytes[Memory::At32(base, width, x, y)], &b[from + (size_t(y) * w + x) * 4], 4);
    }
    std::vector<Texture> all;
    int white = -1;
    for (uint32_t i = 0; i < count; i++)
    {
        Texture t;
        for (uint32_t k = 0; k < 5; k++) t.record[k] = U32(b, records + i * 40 + k * 8) | uint64_t(U32(b, records + i * 40 + k * 8 + 4)) << 32;
        const uint64_t tex0 = t.record[0];
        const uint32_t base = tex0 & 0x3FFF, width = tex0 >> 14 & 63, format = tex0 >> 20 & 63, clut = tex0 >> 37 & 0x3FFF;
        if (!used.count(i))
        {
            t.image = { 16, 16, Bytes(256), { { 255, 255, 255, 255 } } };
            if (white >= 0) t.same = white;
            else white = int(i);
            all.push_back(std::move(t));
            continue;
        }
        if ((format != 0x13 && format != 0x14) || (tex0 >> 51 & 31)) // (colours of 32 bits)
            return b;
        const uint32_t colours = format == 0x13 ? 256 : 16;
        t.image.w = 1u << (tex0 >> 26 & 15), t.image.h = 1u << (tex0 >> 30 & 15);
        for (uint32_t c = 0; c < colours; c++)
        {
            // 16 of them are a part of 256, at 16 times CSA
            const uint32_t i256 = c + (colours == 16 ? uint32_t(tex0 >> 56 & 31) % 16 * 16 : 0), k = (i256 & ~0x18u) | (i256 & 8) << 1 | (i256 & 16) >> 1;
            const uint8_t* p = &memory.bytes[Memory::At32(clut, 1, k % 16, k / 16)];
            t.image.palette.push_back({ p[0], p[1], p[2], uint8_t(std::min(255, (p[3] * 255 + 64) / 128)) });
        }
        for (uint32_t y = 0; y < t.image.h; y++)
            for (uint32_t x = 0; x < t.image.w; x++) t.image.pixels.push_back(colours == 16 ? memory.At4(base, width, x, y) : memory.At8(base, width, x, y));
        all.push_back(std::move(t));
    }
    Bytes out = MakeTextures(all);
    return out.size() < size ? out : b;
}

// a new set out of the donor's and what is added: programs as they are (their jumps are relative), their shapes and
// texture sets at the numbers they had
struct Build
{
    const Set_& from;
    std::vector<Bytes> shapes;        // added after the donor's
    std::vector<Bytes> sets;          // the same
    std::vector<std::array<float, 17>> materials; // the same; [16] the shininess
    std::map<uint32_t, Bytes> programs; // by model: in place of the donor's
    std::map<uint32_t, std::array<float, 6>> boxes; // by model: lowest, highest

    std::vector<uint32_t> materialAt; // out: where the added materials are
    Bytes Write()
    {
        const Bytes& d = from.d;
        const uint32_t headEnd = std::min({ from.modelsAt, from.shapesAt, from.materialsAt, from.listsAt });
        Bytes b(d.begin(), d.begin() + headEnd);
        std::vector<uint32_t> pointers;
        const auto point = [&](uint32_t at, uint32_t to) { Set<uint32_t>(b, at, to), pointers.push_back(at); };
        for (uint32_t p : from.pointers)
            if (p < headEnd && U32(d, p) < headEnd) pointers.push_back(p); // the head's own (0: the file itself)
        Align(b, 16);
        const uint32_t materialsAt = uint32_t(b.size());
        b.insert(b.end(), d.begin() + from.materialsAt, d.begin() + from.materialsAt + from.materials * 0x50);
        for (const auto& m : materials)
        {
            materialAt.push_back(uint32_t(b.size()));
            for (float f : m) Add(b, f);
            b.resize(b.size() + 0x50 - 17 * 4);
        }
        // the donor's programs that stay, and what they use
        std::set<uint32_t> usedShapes, usedSets;
        std::map<uint32_t, std::set<uint32_t>> usedTextures; // by set
        std::vector<Bytes> program(from.models);
        for (uint32_t i = 0; i < from.models; i++)
        {
            const bool mine = programs.count(i) != 0;
            const Bytes& code = mine ? programs[i] : d;
            const size_t start = mine ? 0 : from.Program(i);
            const auto steps = ReadProgram(code, start);
            size_t end = start;
            uint32_t current = 0;
            for (const auto& [at, s] : steps)
            {
                end = std::max(end, s.end);
                if (s.op == 4 || s.op == 5) usedShapes.insert(s.value);
                if (s.op == 0x2B || s.op == 0x2C) usedSets.insert(current = s.value);
                if ((s.op == 4 || s.op == 5) && s.value < from.shapes) // (a piece's set may come before it: the first one's too)
                    for (uint32_t k = 0, shape = from.Shape(s.value); k < U16(d, shape + 10); k++)
                        if (const uint32_t t = U16(d, shape + 22 + k * 8) & 0x1FF) usedTextures[current].insert(t - 1), usedTextures[0].insert(t - 1);
            }
            if (steps.empty()) return {};
            program[i].assign(code.begin() + start, code.begin() + end);
        }
        const uint32_t shapesAt = uint32_t(b.size()), shapeCount = from.shapes + uint32_t(shapes.size());
        b.resize(b.size() + shapeCount * 4);
        Align(b, 16);
        const uint32_t modelsAt = uint32_t(b.size());
        b.insert(b.end(), d.begin() + from.modelsAt, d.begin() + from.modelsAt + from.models * 0x28);
        for (uint32_t i = 0; i < from.models; i++)
        {
            Align(b, 16);
            const uint32_t record = modelsAt + i * 0x28, boxAt = U32(d, from.modelsAt + i * 0x28 + 4), to = uint32_t(b.size());
            for (uint32_t k = 0; k < 24; k++)
            {
                float f = F32(d, boxAt + k * 4);
                if (const auto box = boxes.find(i); box != boxes.end())
                {
                    float low = f, high = f;
                    for (uint32_t c = k % 3; c < 24; c += 3) low = std::min(low, F32(d, boxAt + c * 4)), high = std::max(high, F32(d, boxAt + c * 4));
                    f = f - low < high - f ? box->second[k % 3] : box->second[3 + k % 3];
                }
                Add(b, f);
            }
            if (const auto box = boxes.find(i); box != boxes.end())
            {
                float size = 0;
                for (uint32_t k = 0; k < 3; k++)
                {
                    const float half = (box->second[3 + k] - box->second[k]) / 2;
                    Set(b, record + 12 + k * 4, box->second[k] + half);
                    size += half * half;
                }
                Set(b, record + 8, std::sqrt(size));
            }
            point(record + 4, to);
            point(record + 0x18, uint32_t(b.size()));
            b.insert(b.end(), program[i].begin(), program[i].end());
        }
        Align(b, 16);
        uint32_t spare = 0;
        for (uint32_t i = 0; i < from.shapes; i++)
        {
            if (!usedShapes.count(i)) continue;
            Align(b, 16);
            point(shapesAt + i * 4, uint32_t(b.size()));
            if (!spare) spare = uint32_t(b.size());
            const uint32_t at = from.Shape(i);
            b.insert(b.end(), d.begin() + at, d.begin() + at + ShapeSize(d, at));
        }
        for (size_t i = 0; i < shapes.size(); i++)
        {
            Align(b, 16);
            if (!spare) spare = uint32_t(b.size());
            point(shapesAt + uint32_t(from.shapes + i) * 4, uint32_t(b.size()));
            b.insert(b.end(), shapes[i].begin(), shapes[i].end());
        }
        for (uint32_t i = 0; i < from.shapes; i++)
            if (!usedShapes.count(i)) point(shapesAt + i * 4, spare);
        Align(b, 64);
        const uint32_t listsAt = uint32_t(b.size()), setCount = from.sets + uint32_t(sets.size());
        b.resize(b.size() + 16 + setCount * 4);
        point(listsAt, listsAt + 16);
        for (uint32_t i = 0; i < setCount; i++)
        {
            Align(b, 64);
            point(listsAt + 16 + i * 4, uint32_t(b.size()));
            if (i < from.sets && (!usedSets.count(i) || !TexturesSize(d, from.Textures(i)))) // (races go through all of them: none may be missing)
            {
                Texture none;
                none.image = { 16, 16, Bytes(256), { { 255, 255, 255, 255 } } };
                const Bytes small = MakeTextures({ none });
                b.insert(b.end(), small.begin(), small.end());
            }
            else if (i < from.sets)
            {
                const Bytes less = TrimTextures(d, from.Textures(i), usedTextures[i]);
                b.insert(b.end(), less.begin(), less.end());
            }
            else b.insert(b.end(), sets[i - from.sets].begin(), sets[i - from.sets].end());
        }
        Align(b, 64);
        // what else the head points to, at the file's end: a body's names, a rim's tags
        uint32_t last = from.relocAt;
        const auto more = [&](uint32_t p) { return p < headEnd && U32(d, p) >= headEnd && p != 0x38 && p != 0x3C && p != 0x40 && p != 0x44; };
        for (uint32_t p : from.pointers)
            if (more(p)) last = std::min(last, U32(d, p));
        if (last < from.relocAt)
        {
            const uint32_t to = uint32_t(b.size());
            b.insert(b.end(), d.begin() + last, d.begin() + from.relocAt);
            for (uint32_t p : from.pointers)
                if (more(p)) point(p, to + U32(d, p) - last);
                else if (p >= last && p < from.relocAt)
                {
                    const uint32_t v = U32(d, p);
                    if (v >= last) Set<uint32_t>(b, to + p - last, to + v - last);
                    else if (v >= headEnd) return {}; // (into what isn't kept: no file of the disc does)
                    pointers.push_back(to + p - last);
                }
        }
        point(0x38, modelsAt), point(0x3C, shapesAt), point(0x40, materialsAt), point(0x44, listsAt);
        Set<uint16_t>(b, 0x18, uint16_t(shapeCount)), Set<uint16_t>(b, 0x1A, uint16_t(from.materials + materials.size())), Set<uint16_t>(b, 0x1C, uint16_t(setCount));
        std::sort(pointers.begin(), pointers.end());
        pointers.erase(std::unique(pointers.begin(), pointers.end()), pointers.end());
        Align(b, 16);
        const uint32_t reloc = uint32_t(b.size());
        Bytes r(8);
        AddPacked(r, 3), AddPacked(r, 0), AddPacked(r, uint32_t(pointers.size())), AddPacked(r, pointers[0]);
        for (size_t i = 1; i < pointers.size();)
        {
            const uint32_t each = pointers[i] - pointers[i - 1];
            size_t n = 1;
            while (i + n < pointers.size() && n < 0x80 && pointers[i + n] - pointers[i + n - 1] == each) n++;
            r.push_back(uint8_t(n == 1 ? 0 : 0x7F + n));
            AddPacked(r, each);
            i += n;
        }
        r.push_back(0);
        Set<uint32_t>(r, 0, uint32_t(r.size())), Set<uint32_t>(r, 4, U32(d, from.relocAt + 4));
        r.resize(r.size() + 8);
        b.insert(b.end(), r.begin(), r.end());
        Set<uint32_t>(b, 4, reloc), Set<uint32_t>(b, 8, uint32_t(r.size())), Set<uint32_t>(b, 0x0C, 0), Set<uint32_t>(b, 0x10, uint32_t(b.size()));
        return b;
    }
};

// ---- what the materials are, by their names
struct Kind
{
    bool paint = false, glass = false, reflects = false, brake = false, tail = false, head = false;
    float reflection = 0.5f;
};
Kind KindOf(const Material& m)
{
    const auto has = [&](std::initializer_list<const char*> words) {
        return std::any_of(words.begin(), words.end(), [&](const char* w) { return m.name.find(w) != std::string::npos; });
    };
    Kind k;
    k.paint = has({ "paint", "body" }) && m.alpha == Material::Opaque;
    k.glass = has({ "glass", "window", "wndw" }) || m.alpha == Material::Blend;
    k.brake = has({ "brake" }), k.tail = !k.brake && has({ "tail" });
    k.head = !k.brake && !k.tail && !k.glass && has({ "head", "lamp", "light" });
    k.reflects = k.paint || k.glass || has({ "chrome", "metal" });
    if (!k.paint && !k.glass) k.reflection = 0.3f; // as most of the disc's cars have it, by GT4 Revisited's count
    return k;
}

// textures chosen and made small enough for a set
struct Palette
{
    std::vector<Texture> textures;
    std::vector<int> of; // by material
};
// shiny: the opaque materials with a Reflect pass over them, by material. Such a pixel's alpha is 0x7F: the pass only
// draws where it is under 0x80 and leaves 0x80, so that layers of a body on the same spot reflect once.
Palette MakePalette(const Model& model, uint32_t blocks, uint32_t side, const std::vector<char>& shiny = {})
{
    Palette out;
    std::vector<size_t> triangles(model.images.size());
    std::vector<char> used(model.materials.size());
    for (const Mesh& m : model.meshes)
    {
        used[size_t(m.material)] = 1;
        if (const int i = model.materials[size_t(m.material)].image; i >= 0) triangles[size_t(i)] += m.indices.size();
    }
    struct Size { uint32_t w, h; };
    const auto power = [&](uint32_t v) { return std::clamp(1u << Log2(v), 64u, side); };
    std::vector<Size> size;
    for (const Image& i : model.images) size.push_back({ power(i.w), power(i.h) });
    const auto room = [&](const Size& s) { return std::max(16u, s.w * s.h / 256) + 4; };
    const uint32_t extra = 8 * uint32_t(model.materials.size()) / 2 + 8; // palettes of their own
    for (;;)
    {
        uint32_t sum = extra;
        int worst = -1;
        double score = 1e30;
        for (size_t i = 0; i < size.size(); i++)
        {
            if (!triangles[i]) continue;
            sum += room(size[i]);
            if (const double s = double(triangles[i]) / room(size[i]); (size[i].w > 64 || size[i].h > 64) && s < score) score = s, worst = int(i);
        }
        if (sum <= blocks || worst < 0) break;
        Size& s = size[size_t(worst)];
        (s.w >= s.h ? s.w : s.h) /= 2;
    }
    Paletted white{ 16, 16, Bytes(256), { { 255, 255, 255, 255 } } };
    out.textures.push_back({ white });
    out.of.assign(model.materials.size(), 0);
    std::map<int, int> first; // by picture
    std::map<std::pair<int, int>, int> made;
    for (size_t i = 0; i < model.materials.size(); i++)
    {
        if (!used[i]) continue;
        const Material& m = model.materials[i];
        // opaque ones take no alpha from the picture: where it has any, a copy of the colours without
        const bool shines = i < shiny.size() && shiny[i];
        const int alpha = m.alpha == Material::Opaque ? (shines ? -2 : -1) : m.alpha == Material::Mask ? (shines ? 253 : 255) : int(std::lround(m.color[3] * 255));
        if (m.image < 0 && alpha == -1) continue;
        const auto [it, fresh] = made.emplace(std::make_pair(m.image, alpha), int(out.textures.size()));
        out.of[i] = it->second;
        if (!fresh) continue;
        Texture t;
        if (m.image < 0)
            t.image = white, t.same = 0;
        else if (const auto f = first.find(m.image); f != first.end())
            t.image = out.textures[size_t(f->second)].image, t.same = f->second;
        else
        {
            const Size s = size[size_t(m.image)];
            t.image = Quantise(Resize(model.images[size_t(m.image)], s.w, s.h), 256);
            if (t.image.palette.size() <= 16) t.image.palette.resize(17); // all of them 8 bits, for the sum above
            first[m.image] = it->second;
        }
        if (alpha < 0)
            for (auto& c : t.image.palette) c[3] = alpha == -2 ? 253 : 255; // 0x7F or 0x80 of the GS
        else
            t.alpha = alpha / 255.0f;
        out.textures.push_back(std::move(t));
    }
    return out;
}

void Draw(Bytes& b, uint32_t shape)
{
    if (shape < 256) Add(b, { 4, uint8_t(shape) });
    else Add(b, { 5, uint8_t(shape), uint8_t(shape >> 8) });
}
}

Bytes MakePicture(const Image& image, uint32_t w, uint32_t h, uint32_t colours)
{
    // whole, as big as fits, in the middle
    const double fit = std::min(double(w) / image.w, double(h) / image.h);
    const uint32_t iw = std::clamp(uint32_t(std::lround(image.w * fit)), 1u, w), ih = std::clamp(uint32_t(std::lround(image.h * fit)), 1u, h);
    const Image small = Resize(image, iw, ih);
    Image whole{ w, h, Bytes(size_t(w) * h * 4) };
    for (uint32_t y = 0; y < ih; y++)
        memcpy(&whole.rgba[(size_t(y + (h - ih) / 2) * w + (w - iw) / 2) * 4], &small.rgba[size_t(y) * iw * 4], size_t(iw) * 4);
    Texture t;
    t.image = Quantise(whole, colours), t.clamp = true;
    if (colours > 16 && t.image.palette.size() <= 16) t.image.palette.resize(17);
    return MakeTextures({ t });
}

Bytes MakeCar(const Bytes& donor, const Model& source, const BodyOptions& options, Bytes& paints, std::string& error)
{
    const auto fail = [&](const char* why) { error = why; return Bytes{}; };
    Set_ set;
    const uint32_t bodyAt = U32(donor, 0x18);
    if (donor.size() < 0x40 || memcmp(donor.data(), "CAR4", 4) || !ReadSet(donor, bodyAt, set) || !set.models)
        return fail("the donor's model file isn't as expected");
    const auto steps = ReadProgram(set.d, set.Program(0));
    if (steps.empty())
        return fail("the donor's model has something this converter doesn't know");

    // the donor's wheel mounts with the brakes: the pieces that switch on callbacks 11 to 14, per level of detail
    std::vector<std::vector<Bytes>> mounts; // by level, each wheel's piece
    for (const auto& [at, s] : steps)
        if (s.op == 6 && s.value == 11)
        {
            std::vector<Bytes> level;
            auto step = steps.find(at);
            for (uint32_t wheel = 11; wheel <= 14; wheel++)
            {
                while (step != steps.end() && !(step->second.op == 6 && step->second.value == wheel)) ++step;
                if (step == steps.end() || step == steps.begin() || std::prev(step)->second.op != 0x0C) return fail("the donor's wheels aren't where they should be");
                const size_t from = std::prev(step)->first;
                int depth = 0;
                for (step = std::prev(step); step != steps.end(); ++step)
                {
                    if (step->second.op == 0x0C) depth++;
                    if (step->second.op == 0x0D && --depth == 0) break;
                }
                if (step == steps.end()) return fail("the donor's wheels aren't where they should be");
                level.emplace_back(set.d.begin() + from, set.d.begin() + step->second.end);
            }
            mounts.push_back(std::move(level));
        }
    if (mounts.empty())
        return fail("the donor's wheels aren't where they should be");
    const bool far = std::any_of(steps.begin(), steps.end(), [](const auto& s) { return (s.second.op == 0x59 || s.second.op == 0x5A) && s.second.value == 46; });

    // the model in the game's frame: its front at -z, up from the road by the ride height
    Model model = source;
    float low[3] = { 1e9f, 1e9f, 1e9f }, high[3] = { -1e9f, -1e9f, -1e9f }, reach = 0;
    for (Mesh& m : model.meshes)
        for (Vertex& v : m.vertices)
        {
            v.p[0] = -v.p[0], v.p[2] = -v.p[2], v.p[1] -= options.lift;
            v.n[0] = -v.n[0], v.n[2] = -v.n[2];
            for (int k = 0; k < 3; k++) low[k] = std::min(low[k], v.p[k]), high[k] = std::max(high[k], v.p[k]), reach = std::max(reach, std::fabs(v.p[k]));
        }
    if (!(reach > 0.1f && reach < 50))
        return fail("the model's size isn't a car's: it should be in metres");
    const float scale = reach / 32700;

    Build build{ set };
    const uint32_t textures = set.sets;
    std::vector<Kind> kinds;
    std::vector<std::function<std::array<float, 17>(const BodyOptions::Paint*)>> looks; // each material's, in a paint
    // materials: each one's colour, then the lit lamps'
    std::vector<int> plain, lit(model.materials.size(), -1);
    for (const Material& m : model.materials)
    {
        Kind k = KindOf(m);
        const MaterialSettings* own = nullptr; // the longest name in the material's
        std::string name = m.name;
        for (char& c : name) c = char(tolower((unsigned char)c));
        for (const MaterialSettings& s : options.materials)
            if (name.find(s.name) != std::string::npos && (!own || s.name.size() > own->name.size())) own = &s;
        if (own && own->reflection) k.reflects = *own->reflection > 0.01f, k.reflection = *own->reflection;
        kinds.push_back(k);
        const auto look = [k, own, c = std::array<float, 3>{ m.color[0], m.color[1], m.color[2] }](const BodyOptions::Paint* paint) mutable {
            std::array<float, 17> a{};
            if (k.paint && paint)
                for (size_t i = 0; i < 3; i++) c[i] = paint->rgb[i] / 255.0f;
            // the disc's cars have their colours in the texture, which the highlight goes through as well: here it takes
            // the colour too. Only paint has one; the disc's metallic paints take half the direct light and have more of it.
            const bool metallic = k.paint && paint && paint->metallic;
            const float dark = k.brake || k.tail ? 0.6f : 1;
            for (size_t i = 0; i < 3; i++)
            {
                a[i] = c[i] * dark * (own && own->ambient ? (*own->ambient)[i] : 1);
                a[4 + i] = c[i] * dark * (own && own->diffuse ? (*own->diffuse)[i] : metallic ? 0.5f : 1);
                a[8 + i] = c[i] * (own && own->specular ? (*own->specular)[i] : metallic ? 1.5f : k.paint ? 1.0f : 0.0f);
                if (own && own->emission) a[12 + i] = (*own->emission)[i];
            }
            a[3] = a[7] = 1;
            a[16] = own && own->shininess ? *own->shininess : metallic ? 16.0f : k.paint ? 8.0f : 0.0f;
            return a;
        };
        looks.push_back(look);
        plain.push_back(int(set.materials + build.materials.size()));
        build.materials.push_back(looks.back()(options.paints.empty() ? nullptr : &options.paints[0]));
    }
    for (size_t i = 0; i < model.materials.size(); i++)
        if (kinds[i].brake || kinds[i].tail || kinds[i].head)
        {
            std::array<float, 17> a = build.materials[size_t(plain[i]) - set.materials];
            for (int k = 0; k < 3; k++) a[12 + k] = 1;
            lit[i] = int(set.materials + build.materials.size());
            build.materials.push_back(a);
        }

    std::vector<char> shiny;
    for (const Kind& k : kinds) shiny.push_back(k.reflects && !k.glass);
    const Palette palette = MakePalette(model, options.menu ? 900 : 600, options.menu ? 512 : 256, shiny);
    build.sets.push_back(MakeTextures(palette.textures));

    // three levels, the mod's own where it has them
    size_t all = 0;
    for (const Mesh& m : model.meshes) all += m.level == 0 ? m.indices.size() / 3 : 0;
    Bytes out, pat;
    for (double shrink = 1; shrink > 0.05; shrink *= 0.75)
    {
        Build tryThis = build;
        const int levels = options.menu ? 1 : 3;
        // the PS2's memory: what the disc's cars have about twice over; else all of a sane model (a shape counts
        // its vertices in 16 bits), and more of it further off
        const size_t targets[3] = { options.roomy ? 40000u : options.menu ? 24000u : 12000u, options.roomy ? 9000u : 3000u, options.roomy ? 2000u : 700u };
        std::vector<Bytes> bodies;
        for (int level = 0; level < levels; level++)
        {
            std::vector<Mesh> meshes;
            const int own = std::min(level, model.levels - 1);
            size_t have = 0;
            for (const Mesh& m : model.meshes)
                if (m.level == own) have += m.indices.size() / 3, meshes.push_back(m);
            const double want = double(targets[level]) * shrink;
            if (have > want)
                for (Mesh& m : meshes)
                    Simplify(m, std::max<size_t>(2, size_t(double(m.indices.size() / 3) * want / double(have))));
            enum { Solid, Glass, Shine, GlassShine, Tail, Brake, Head, Count };
            std::vector<Part> parts[Count], off[Count];
            for (const Mesh& m : meshes)
            {
                if (m.indices.empty()) continue;
                const size_t i = size_t(m.material);
                const Kind& k = kinds[i];
                const Part p{ palette.of[i], plain[i], &m, k.reflection }, on{ palette.of[i], lit[i], &m };
                if (k.brake) off[Brake].push_back(p), parts[Brake].push_back(on);
                else if (k.tail) off[Tail].push_back(p), parts[Tail].push_back(on);
                else if (k.head) off[Head].push_back(p), parts[Head].push_back(on);
                else (k.glass ? parts[Glass] : parts[Solid]).push_back(p);
                if (k.reflects && level < 2) (k.glass ? parts[GlassShine] : parts[Shine]).push_back(p);
            }
            const auto shape = [&](const std::vector<Part>& p, Pass pass) {
                tryThis.shapes.push_back(MakeShape(p, pass, scale, options.menu));
                return set.shapes + uint32_t(tryThis.shapes.size()) - 1;
            };
            Bytes b;
            if (!options.menu && level == 2 && far) Add(b, { 0x59, 46 });
            if (size_t(level) < mounts.size())
                for (const Bytes& w : mounts[size_t(level)]) b.insert(b.end(), w.begin(), w.end());
            const auto texturesOn = [&] { Add(b, { 0x2C, uint8_t(textures), uint8_t(textures >> 8) }); };
            const auto opaque = [&] { Add(b, { 0x1A, 0x1C, 6, 0, 0x20, 0x44, 0, 0x26, 0x24, 0, 0, 0, 0, 0x23 }), texturesOn(); };
            const auto shine = [&] { Add(b, { 0x1B, 0x20, 0x58, 0, 0x25, 0x24, 0, 0, 0, 0, 0x21, 0, 0, 0, 0, 0x50, 0 }); };
            opaque();
            if (!parts[Solid].empty()) Draw(b, shape(parts[Solid], Pass::Lit));
            // lamps: switched on callback 0 (2: the brakes are on) and 7 (the car's lights are on)
            const auto lamp = [&](uint8_t callback, uint8_t ways, int offUntil, const std::vector<Part>& dark, const std::vector<Part>& bright) {
                if (dark.empty()) return;
                const uint32_t a = shape(dark, Pass::Lit), c = shape(bright, Pass::Lit);
                Bytes first, second;
                Draw(first, a), Draw(second, c);
                // SW callback, ways, places; JMP past both; the dark shape; JMP; the bright one
                Add(b, { 6, callback, 0, ways });
                const size_t table = b.size();
                b.resize(table + ways * 2u);
                const auto jump = [&](size_t at, size_t to) { Set<int16_t>(b, at, int16_t(int(to) - int(at))); };
                const size_t atDark = b.size() + 0;
                b.insert(b.end(), first.begin(), first.end());
                b.push_back(9);
                const size_t over = b.size();
                b.resize(over + 2);
                const size_t atBright = b.size();
                b.insert(b.end(), second.begin(), second.end());
                jump(over, b.size());
                for (int i = 0; i < ways; i++) jump(table + size_t(i) * 2, i < offUntil ? atDark : atBright);
            };
            lamp(0, 2, 1, off[Brake], parts[Brake]);
            lamp(7, 2, 1, off[Tail], parts[Tail]);
            lamp(7, 2, 1, off[Head], parts[Head]);
            if (!parts[Shine].empty())
            {
                shine();
                Add(b, { 0x1D, 0x1F, 2 }); // only where the alpha is under 0x80
                Draw(b, shape(parts[Shine], Pass::Reflect));
                Add(b, { 0x1E, 0x1F, 5 }), opaque();
            }
            if (!parts[Glass].empty())
            {
                Add(b, { 0x1B, 0x1C, 6, 0x20, 0x20, 0x44, 0, 0x25, 0x24, 0, 0, 0, 0xFF, 0x23 }), texturesOn();
                Draw(b, shape(parts[Glass], Pass::Lit));
                if (!parts[GlassShine].empty()) shine(), Draw(b, shape(parts[GlassShine], Pass::Reflect));
            }
            Add(b, { 0x1A, 0x1C, 6, 0x20, 0x20, 0x44, 0, 0x26, 0x24, 0, 0, 0, 0, 0x23 });
            bodies.push_back(std::move(b));
        }
        Bytes program{ 0x22 };
        if (levels == 1)
            program.insert(program.end(), bodies[0].begin(), bodies[0].end());
        else
        {
            program.push_back(7);
            for (float f : { 0.0f, 0.5f, 0.06f, 3.0f }) Add(program, f);
            program.push_back(uint8_t(levels));
            const size_t table = program.size();
            program.resize(table + size_t(levels) * 2);
            std::vector<size_t> ends;
            for (int i = 0; i < levels; i++)
            {
                Set<int16_t>(program, table + size_t(i) * 2, int16_t(int(program.size()) - int(table + size_t(i) * 2)));
                program.insert(program.end(), bodies[size_t(i)].begin(), bodies[size_t(i)].end());
                if (i + 1 < levels) program.push_back(9), ends.push_back(program.size()), program.resize(program.size() + 2);
            }
            for (size_t at : ends) Set<int16_t>(program, at, int16_t(int(program.size()) - int(at)));
        }
        program.push_back(0x23), program.push_back(0);
        tryThis.programs[0] = program;
        tryThis.boxes[0] = { low[0], low[1], low[2], high[0], high[1], high[2] };
        Bytes body = tryThis.Write();
        if (body.empty())
            return fail("the donor's model has something this converter doesn't know");
        Align(body, 64);

        // the paints: each paint's colour into the paint materials
        pat.assign({ 'P', 'a', 't', '0' });
        pat.resize(0x20);
        std::vector<uint32_t> targets_;
        std::vector<size_t> which;
        for (size_t i = 0; i < model.materials.size(); i++)
            if (kinds[i].paint) which.push_back(i), targets_.push_back(tryThis.materialAt[size_t(plain[i]) - set.materials]);
        const size_t count = std::max<size_t>(1, options.paints.size());
        const size_t each = options.paints.empty() ? 0 : targets_.size();
        Set<uint16_t>(pat, 0x10, uint16_t(count)), Set<uint16_t>(pat, 0x12, uint16_t(each));
        pat.resize(0x20 + count * each * 4);
        for (size_t p = 0; p < count; p++)
            for (size_t t = 0; t < each; t++)
            {
                Set<uint32_t>(pat, 0x20 + (p * each + t) * 4, uint32_t(pat.size()));
                Add<uint32_t>(pat, targets_[t]), Add<uint32_t>(pat, 68);
                for (float f : looks[which[t]](&options.paints[p])) Add(pat, f);
            }
        Align(pat, 64);

        // the car file: the donor's with the body, and in a menu file the paints, changed
        out.assign(donor.begin(), donor.begin() + bodyAt);
        std::vector<std::pair<uint32_t, uint32_t>> parts; // { where in the donor, which field }
        for (uint32_t field = 0x1C; field < 0x40; field += 4)
            if (const uint32_t at = U32(donor, field); at > bodyAt && at < donor.size()) parts.push_back({ at, field });
        std::sort(parts.begin(), parts.end());
        out.insert(out.end(), body.begin(), body.end());
        for (size_t i = 0; i < parts.size(); i++)
        {
            Align(out, 64);
            const uint32_t from = parts[i].first, to = i + 1 < parts.size() ? parts[i + 1].first : uint32_t(donor.size());
            if (i && from == parts[i - 1].first) // two fields, one part
            {
                Set<uint32_t>(out, parts[i].second, U32(out, parts[i - 1].second));
                continue;
            }
            Set<uint32_t>(out, parts[i].second, uint32_t(out.size()));
            if (parts[i].second == 0x1C) out.insert(out.end(), pat.begin(), pat.end());
            else out.insert(out.end(), donor.begin() + from, donor.begin() + to);
        }
        Align(out, 64);
        Set<uint32_t>(out, 8, uint32_t(out.size()));
        if (out.size() <= options.most)
            break;
        out.clear();
    }
    if (out.empty())
        return fail("the model is too big, even with fewer triangles");

    // the glows of the lamps: the car file's lists of 0x70 byte places (a frame, then where)
    if (const uint32_t info = U32(out, 0x10); info && info + 0x40 < bodyAt)
        for (uint32_t list = 0; list < 3; list++)
        {
            const uint32_t n = U32(out, info + 0x18 + list * 8), at = info + U32(out, info + 0x1C + list * 8);
            std::map<bool, size_t> next;
            for (uint32_t i = 0; i < n && n < 32 && at + (i + 1) * 0x70 <= bodyAt; i++)
            {
                const uint32_t place = at + i * 0x70 + 0x30;
                const bool front = F32(out, place + 8) < 0;
                const std::vector<Lamp>& lamps = front ? options.head : options.brake.empty() ? options.tail : options.brake;
                if (lamps.empty()) continue;
                const Lamp& lamp = lamps[next[front]++ % lamps.size()];
                Set(out, place, -lamp.at[0]), Set(out, place + 4, lamp.at[1] - options.lift), Set(out, place + 8, -lamp.at[2]);
            }
        }
    paints = pat;
    return out;
}

namespace
{
Bytes MakeWheelOf(const Bytes& donor, const Model& source, double shrink, bool& menu, std::string& error)
{
    const auto fail = [&](const char* why) { error = why; return Bytes{}; };
    Set_ set;
    if (!ReadSet(donor, 0, set) || !set.models || ReadProgram(set.d, set.Program(0)).empty())
        return fail("the disc's wheel file isn't as expected");
    menu = set.shapes < 4;
    // the donor's box: how wide a rim of this game is, and its own frame
    const uint32_t box = U32(set.d, set.modelsAt + 4);
    float low[3] = { 1e9f, 1e9f, 1e9f }, high[3] = { -1e9f, -1e9f, -1e9f };
    for (uint32_t k = 0; k < 24; k++) low[k % 3] = std::min(low[k % 3], F32(set.d, box + k * 4)), high[k % 3] = std::max(high[k % 3], F32(set.d, box + k * 4));
    // the mods' rims are 1 unit in radius as the disc's, but look along +X from the plane x = 0; the disc's look along
    // -X, so they are mirrored (which the game does again for the car's other side)
    Model model = source;
    float own = 0, reach = 0;
    for (Mesh& m : model.meshes)
    {
        for (Vertex& v : m.vertices)
        {
            own = std::max(own, std::hypot(v.p[1], v.p[2]));
            v.p[0] = low[0] - v.p[0], v.n[0] = -v.n[0];
            for (float p : v.p) reach = std::max(reach, std::fabs(p));
        }
        for (size_t i = 0; i + 2 < m.indices.size(); i += 3) std::swap(m.indices[i + 1], m.indices[i + 2]);
    }
    if (own <= 0)
        return fail("the rim has no size");
    const float scale = reach / 32700;
    const Palette palette = MakePalette(model, 120, menu ? 256 : 128);
    Build build{ set };
    build.sets.push_back(MakeTextures(palette.textures));
    for (const Material& m : model.materials)
        build.materials.push_back({ m.color[0], m.color[1], m.color[2], 1, m.color[0], m.color[1], m.color[2], 1, 0, 0, 0, 0, 0, 0, 0, 0, 0 });
    // the four models are the car's four wheels: one program for all of them
    const int levels = menu ? 1 : 3;
    std::vector<Bytes> draws;
    for (int level = 0; level < levels; level++)
    {
        std::vector<Mesh> meshes;
        size_t have = 0;
        const int own = std::min(level, model.levels - 1);
        for (const Mesh& m : model.meshes)
            if (m.level == own) have += m.indices.size() / 3, meshes.push_back(m);
        const size_t want = size_t((menu ? 4000 : level == 0 ? 900 : level == 1 ? 240 : 60) * shrink);
        std::vector<Part> parts, metal;
        for (Mesh& m : meshes)
        {
            if (have > want) Simplify(m, std::max<size_t>(2, m.indices.size() / 3 * want / have));
            if (m.indices.empty()) continue;
            const Part p{ palette.of[size_t(m.material)], int(set.materials) + m.material, &m, KindOf(model.materials[size_t(m.material)]).reflection };
            parts.push_back(p);
            if (KindOf(model.materials[size_t(m.material)]).reflects) metal.push_back(p);
        }
        if (parts.empty())
            return fail("the rim has no triangles");
        Bytes b{ 0x1C, 6, 0, 0x2C, uint8_t(set.sets), uint8_t(set.sets >> 8) };
        build.shapes.push_back(MakeShape(parts, Pass::Lit, scale));
        Draw(b, set.shapes + uint32_t(build.shapes.size()) - 1);
        if (!metal.empty() && level < 2)
        {
            build.shapes.push_back(MakeShape(metal, Pass::Reflect, scale));
            Add(b, { 0x1B, 0x20, 0x58, 0, 0x25, 0x21, 0, 0, 0, 0, 0x50, 0 });
            Draw(b, set.shapes + uint32_t(build.shapes.size()) - 1);
            Add(b, { 0x1A, 0x20, 0x44, 0, 0x26, 0x23 });
        }
        Add(b, { 0x1C, 6, 0x20 });
        draws.push_back(std::move(b));
    }
    const auto jump = [](Bytes& b, size_t at, size_t to) { Set<int16_t>(b, at, int16_t(int(to) - int(at))); };
    Bytes program{ 0x22 };
    if (menu)
        program.insert(program.end(), draws[0].begin(), draws[0].end());
    else
    {
        // which distance, as the disc's: each level behind a switch of the game's (callbacks 3, 5 and 7)
        const size_t start = set.Program(0) + 1;
        if (set.d[start] != 7 || set.d[start + 17] != 3)
            return fail("the disc's wheel file isn't as expected");
        program.insert(program.end(), set.d.begin() + start, set.d.begin() + start + 18);
        const size_t table = program.size();
        program.resize(table + 6);
        std::vector<size_t> ends;
        for (int i = 0; i < 3; i++)
        {
            jump(program, table + size_t(i) * 2, program.size());
            Add(program, { 6, uint8_t(3 + i * 2), 0, 1, 5, 0, 9, 0, 0 });
            ends.push_back(program.size() - 2);
            program.insert(program.end(), draws[size_t(i)].begin(), draws[size_t(i)].end());
            if (i < 2) Add(program, { 9, 0, 0 }), ends.push_back(program.size() - 2);
        }
        for (size_t at : ends) jump(program, at, program.size());
    }
    program.push_back(0x23), program.push_back(0);
    for (uint32_t i = 0; i < set.models; i++) build.programs[i] = program;
    Bytes out = build.Write();
    return out.empty() ? fail("the disc's wheel file isn't as expected") : out;
}
}
void NameWheel(Bytes& wheel, const std::string& name)
{
    // the tags at +0x68: { count of words | number << 8, the words }; 0x800001 is the name
    const uint32_t tags = U32(wheel, 0x68);
    for (size_t at = tags; tags && at + 4 <= wheel.size() && U32(wheel, at) >> 8; at += wheel[at] == 0xFF ? 8 : wheel[at] * 4u + 4)
        if (U32(wheel, at) >> 8 == 0x800001 && wheel[at] >= 3 && at + 16 <= wheel.size())
        {
            memset(&wheel[at + 4], 0, 12);
            memcpy(&wheel[at + 4], name.data(), std::min<size_t>(name.size(), 8));
        }
}

Bytes WithWheel(const Bytes& car, const Bytes& wheel)
{
    const uint32_t from = U32(car, 0x20);
    if (car.size() < 0x40 || memcmp(car.data(), "CAR4", 4) || from + 4 > car.size() || memcmp(&car[from], "MDLS", 4) || wheel.size() < 4 || memcmp(wheel.data(), "MDLS", 4))
        return {};
    uint32_t to = uint32_t(car.size()); // the next part
    for (uint32_t field = 0x18; field < 0x40; field += 4)
        if (const uint32_t at = U32(car, field); at > from && at < to) to = at;
    Bytes out(car.begin(), car.begin() + from);
    out.insert(out.end(), wheel.begin(), wheel.end());
    Align(out, 64);
    const uint32_t moved = uint32_t(out.size()) - to;
    out.insert(out.end(), car.begin() + to, car.end());
    for (uint32_t field = 0x18; field < 0x40; field += 4)
        if (const uint32_t at = U32(car, field); at > from && at < car.size()) Set<uint32_t>(out, field, at + moved);
    // no table of the old rim's colours: the game would paint its places in the new one, over the triangles there
    Set<uint32_t>(out, 0x24, 0);
    Set<uint32_t>(out, 8, uint32_t(out.size()));
    return out;
}

Bytes MakeWheel(const Bytes& donor, const Model& source, std::string& error)
{
    // no bigger than the disc's biggest
    for (double shrink = 1; shrink > 0.1; shrink *= 0.8)
    {
        bool menu = false;
        Bytes out = MakeWheelOf(donor, source, shrink, menu, error);
        if (out.empty() || out.size() <= (menu ? 175602u : 63342u))
            return out;
    }
    return error = "the rim is too big, even with fewer triangles", Bytes{};
}
}
