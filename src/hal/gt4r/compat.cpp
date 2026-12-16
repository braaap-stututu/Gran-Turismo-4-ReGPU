#include "hal/gt4r/compat.h"

#include <filesystem>

namespace gt3r
{
std::optional<Bytes> read_host_file(const std::string& path)
{
    std::ifstream f(std::filesystem::path(std::u8string(path.begin(), path.end())), std::ios::binary);
    if (!f) return std::nullopt;
    return Bytes(std::istreambuf_iterator<char>(f), {});
}

namespace
{
// numbers with spaces or commas between; none when something else is there
std::optional<std::vector<float>> Numbers(const std::string& s)
{
    std::vector<float> n;
    for (const char* p = s.c_str(); *p;)
    {
        if (*p == ' ' || *p == '\t' || *p == ',') { ++p; continue; }
        char* end = nullptr;
        const float f = std::strtof(p, &end);
        if (end == p || !std::isfinite(f)) return std::nullopt;
        n.push_back(f), p = end;
    }
    return n;
}
}

int parse_glb_material_key(GlbMaterialSettings& s, const std::string& key, const std::string& value, std::string* error)
{
    const auto bad = [&](const char* want) { return *error = key + ": want " + want + ", got '" + value + "'", -1; };
    const std::optional<std::vector<float>> n = Numbers(value);
    const auto rgb = [&](std::optional<std::array<float, 3>>& o, bool below) {
        if (!n || (n->size() != 1 && n->size() != 3)) return bad("a number or three (red green blue)");
        for (float f : *n)
            if (!below && f < 0) return bad("numbers of 0 or more");
        o = n->size() == 1 ? std::array<float, 3>{ (*n)[0], (*n)[0], (*n)[0] } : std::array<float, 3>{ (*n)[0], (*n)[1], (*n)[2] };
        return 1;
    };
    const auto one = [&](std::optional<float>& o, float most) {
        if (!n || n->size() != 1 || (*n)[0] < 0 || (*n)[0] > most) return bad("one number, not below 0");
        return o = (*n)[0], 1;
    };
    if (key == "ambient") return rgb(s.ambient, false);
    if (key == "diffuse") return rgb(s.diffuse, false);
    if (key == "specular") return rgb(s.specular, false);
    if (key == "emission") return rgb(s.emission, false);
    if (key == "shininess") return one(s.shininess, 1e6f);
    if (key == "reflection") return one(s.reflection, 1);
    if (key == "reflection_c0") return rgb(s.reflection_c0, true);
    if (key == "reflection_c1") return rgb(s.reflection_c1, true);
    return 0;
}

int race::parse_lamps_key(ModLamps& out, std::string_view key, std::string_view value, std::string* error)
{
    static const char* const kLists[] = { "head", "tail", "brake" };
    for (size_t l = 0; l < 3; l++)
    {
        const auto bad = [&](const std::string& why) { return *error = "[lamps] " + std::string(key) + ": " + why, -1; };
        if (key == std::string(kLists[l]) + "_scale")
        {
            const auto n = Numbers(std::string(value));
            if (!n || n->empty() || n->size() > 2) return bad("one or two numbers");
            out.scale[l] = { n->front(), n->back() };
            return 1;
        }
        if (key != kLists[l]) continue;
        std::vector<LampSpec> lamps;
        while (!trim(value).empty())
        {
            const size_t comma = value.find(',');
            const std::string one(trim(value.substr(0, comma)));
            value.remove_prefix(comma == std::string_view::npos ? value.size() : comma + 1);
            if (one.empty()) continue;
            // numbers for the point, then a word and its numbers, over and over
            std::vector<std::pair<std::string, std::vector<float>>> fields{ { "", {} } };
            for (const char* p = one.c_str(); *p;)
            {
                if (*p == ' ' || *p == '\t') { ++p; continue; }
                if (std::isalpha(static_cast<unsigned char>(*p)))
                {
                    fields.push_back({});
                    while (std::isalpha(static_cast<unsigned char>(*p)) || *p == '_') fields.back().first.push_back(char(std::tolower(static_cast<unsigned char>(*p++))));
                    continue;
                }
                char* end = nullptr;
                const float f = std::strtof(p, &end);
                if (end == p || !std::isfinite(f)) return bad("not a number in '" + one + "'");
                fields.back().second.push_back(f), p = end;
            }
            if (fields[0].second.size() != 3) return bad("a lamp starts with its point, x y z: '" + one + "'");
            LampSpec s;
            float radius = 0;
            int parts = 0;
            for (const auto& [name, n] : fields)
            {
                const auto three = [&]() -> std::optional<std::array<float, 3>> { return n.size() == 3 ? std::optional(std::array<float, 3>{ n[0], n[1], n[2] }) : std::nullopt; };
                if (name.empty()) s.pos = *three();
                else if (n.empty()) return bad(name + " has no number");
                else if (name == "faces") s.faces = three();
                else if (name == "across") s.across = three();
                else if (name == "test") s.test = three();
                else if (name == "color" || name == "colour") s.color = three();
                else if (name == "scale") s.scale = { n.front(), n.back() };
                else if (name == "power") s.power = int(n[0]);
                else if (name == "fade") s.fade = n[0] != 0;
                else if (name == "ring") radius = n[0], parts = n.size() > 1 ? std::clamp(int(n[1]), 3, 32) : 12;
                else if (name != "flash" && name != "spoiler" && name != "glow") return bad("'" + name + "' is no field of a lamp");
            }
            if (!s.scale && out.scale[l]) s.scale = out.scale[l];
            if (!parts) { lamps.push_back(s); continue; }
            if (!s.faces) return bad("a ring needs faces");
            // round the point, square to where it shines
            const std::array<float, 3> f = *s.faces;
            const auto cross = [](const std::array<float, 3>& a, const std::array<float, 3>& b) { return std::array<float, 3>{ a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] }; };
            const auto unit = [](std::array<float, 3> v) { const float d = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); for (float& x : v) x /= d > 0 ? d : 1; return v; };
            const std::array<float, 3> a = unit(cross(std::fabs(f[1]) > 0.9f ? std::array<float, 3>{ 1, 0, 0 } : std::array<float, 3>{ 0, 1, 0 }, f)), b = unit(cross(f, a));
            for (int i = 0; i < parts; i++)
            {
                LampSpec r = s;
                const float t = 6.2831853f * i / parts, u = std::cos(t), v = std::sin(t);
                std::array<float, 3> along;
                for (size_t k = 0; k < 3; k++)
                {
                    const float off = (a[k] * u + b[k] * v) * radius;
                    r.pos[k] += off, along[k] = b[k] * u - a[k] * v;
                    if (r.test) (*r.test)[k] += off;
                }
                r.across = along;
                lamps.push_back(r);
            }
        }
        if (lamps.size() > 32) return bad("at most 32 lamps");
        out.lists[l] = std::move(lamps);
        return 1;
    }
    return 0;
}
}

namespace gt4r::db
{
namespace
{
void Put32(Bytes& b, u32 v) { b.insert(b.end(), reinterpret_cast<const u8*>(&v), reinterpret_cast<const u8*>(&v) + 4); }

// one packed row (func_00449440: Huffman codes, lowest bit first; func_00449600: a copy, or a change of a shared row)
bool UnpackRow(const u8* p, const u8* end, const u8* shortCodes, const std::map<u64, u8>& longCodes, const u8* shared, const u8* sharedEnd, u32 size, Bytes& row)
{
    if (p >= end) return false;
    const u32 n = *p++;
    Bytes b;
    for (u32 bit = 0; b.size() < n;)
    {
        u64 v = 0;
        for (u32 i = 0; i < 5 && p + bit / 8 + i < end; i++) v |= u64(p[bit / 8 + i]) << (8 * i);
        v = v >> (bit % 8) & 0xFFFFFFFF;
        u8 value = shortCodes[2 * (v & 255)], length = shortCodes[2 * (v & 255) + 1];
        for (u32 l = 9; !length && l < 33; l++)
            if (const auto at = longCodes.find(u64(l) << 32 | (v & ((u64(1) << l) - 1))); at != longCodes.end()) value = at->second, length = u8(l);
        if (!length || p + bit / 8 >= end) return false;
        b.push_back(value);
        bit += length;
    }
    if (b.empty()) return false;
    const u32 kind = b[0] >> 6, from = (b[0] & 63) * size;
    if (kind == 1)
    {
        if (b.size() < 1 + size) return false;
        row.assign(b.begin() + 1, b.begin() + 1 + size);
        return true;
    }
    if (kind == 3 || shared + from + size > sharedEnd) return false;
    row.assign(shared + from, shared + from + size);
    if (kind == 2)
    {
        size_t next = 1 + (size + 7) / 8;
        for (u32 i = 0; i < size; i++)
            if (b[1 + i / 8] >> (i % 8) & 1)
            {
                if (next >= b.size()) return false;
                row[i] = b[next++];
            }
    }
    return true;
}

// .dbt: "GTDB", u16 flags (bit 0: packed), u16, count, row size, { key, offset } sorted by key, the rows
bool Read(const Bytes& d, Table& t)
{
    const size_t n = d.size();
    if (n < 16 || std::memcmp(d.data(), "GTDB", 4)) return false;
    const u32 flags = u32(d[4] | d[5] << 8), count = rd32(d, 8);
    t.flags = u16(flags & ~1u), t.kind = u16(d[6] | d[7] << 8), t.width = rd32(d, 12);
    const size_t after = 16 + size_t(count) * 8;
    if (!t.width || after > n) return false;
    size_t rows = after, sharedAt = 0;
    std::map<u64, u8> longCodes;
    if (flags & 1)
    {
        if (after + 0x208 > n) return false;
        const size_t longCount = rd32(d, after + 4);
        sharedAt = after + rd32(d, after);
        if (sharedAt + 8 > n || after + 0x208 + longCount * 8 > sharedAt) return false;
        for (size_t i = 0; i < longCount; i++)
        {
            const size_t e = after + 0x208 + i * 8;
            longCodes[u64(d[e]) << 32 | rd32(d, e + 4)] = d[e + 1];
        }
        rows = sharedAt + rd32(d, sharedAt);
        if (rows > n) return false;
    }
    for (u32 i = 0; i < count; i++)
    {
        const size_t at = rows + rd32(d, 20 + i * 8);
        Bytes row;
        if (flags & 1 ? at >= n || !UnpackRow(d.data() + at, d.data() + n, d.data() + after + 8, longCodes, d.data() + sharedAt + 8, d.data() + rows, t.width, row) : at + t.width > n) return false;
        if (!(flags & 1)) row.assign(d.begin() + at, d.begin() + at + t.width);
        t.keys.push_back(rd32(d, 16 + i * 8)), t.bytes.push_back(std::move(row));
    }
    return std::is_sorted(t.keys.begin(), t.keys.end());
}

// .idi: "GTID", count, 0, the table's number, { offset, key } sorted by name (the shorter first), { u16 length, text, 0 }
bool Read(const Bytes& d, Labels& l)
{
    if (d.size() < 16 || std::memcmp(d.data(), "GTID", 4)) return false;
    l.head.assign(d.begin(), d.begin() + 16);
    const u32 count = rd32(d, 4);
    const size_t text = 16 + size_t(count) * 8;
    if (text > d.size()) return false;
    for (u32 i = 0; i < count; i++)
    {
        const size_t at = text + rd32(d, 16 + i * 8), length = at + 2 <= d.size() ? d[at] | d[at + 1] << 8 : 0;
        if (!length || at + 2 + length > d.size()) return false;
        l.entries.emplace_back(std::string(reinterpret_cast<const char*>(&d[at + 2]), length - 1), rd32(d, 20 + i * 8));
    }
    return true;
}

// .sdb: "GTST", count, 1, 0, offsets, { u16 length, text, 0 }
bool Read(const Bytes& d, Strings& s)
{
    if (d.size() < 16 || std::memcmp(d.data(), "GTST", 4)) return false;
    s.head.assign(d.begin(), d.begin() + 16);
    const u32 count = rd32(d, 4);
    const size_t text = 16 + size_t(count) * 4;
    if (text > d.size()) return false;
    for (u32 i = 0; i < count; i++)
    {
        const size_t at = text + rd32(d, 16 + i * 4), length = at + 2 <= d.size() ? d[at] | d[at + 1] << 8 : 0;
        if (!length || at + 2 + length > d.size()) return false;
        s.strings.emplace_back(reinterpret_cast<const char*>(&d[at + 2]), length - 1);
    }
    return true;
}

void AddText(Bytes& text, const std::string& s)
{
    const size_t length = s.size() + 1;
    text.push_back(u8(length)), text.push_back(u8(length >> 8));
    text.insert(text.end(), s.begin(), s.end());
    text.push_back(0);
    if (text.size() & 1) text.push_back(0); // the game reads the lengths as u16
}

template <class T> const T* Kept(std::map<std::string, std::optional<T>>& kept, const std::string& name, const char* ending, const SpecDb::Reader& read)
{
    const auto [it, fresh] = kept.try_emplace(name);
    if (fresh)
        if (T t; Read(read(SpecDb::kFolder + name + ending), t)) it->second = std::move(t);
    return it->second ? &*it->second : nullptr;
}
}

const Table* SpecDb::table(const std::string& name) { return Kept(tables_, name, ".dbt", read_); }
const Labels* SpecDb::labels(const std::string& name) { return Kept(labels_, name, ".idi", read_); }
const Strings* SpecDb::strings(const std::string& pool) { return Kept(strings_, pool, ".sdb", read_); }

std::string SpecDb::file_name(const char* folder, u64 code)
{
    std::string s;
    for (int i = 60; i >= 0; i -= 4) s.push_back("0123456789ABCDEF"[code >> i & 15]);
    return kFolder + std::string(folder) + "/" + s;
}

Bytes SpecDb::write(const Table& t)
{
    Bytes b{ 'G', 'T', 'D', 'B', u8(t.flags), u8(t.flags >> 8), u8(t.kind), u8(t.kind >> 8) };
    Put32(b, u32(t.size())), Put32(b, t.width);
    for (size_t i = 0; i < t.size(); i++) Put32(b, t.keys[i]), Put32(b, u32(i * t.width));
    for (const Bytes& r : t.bytes) b.insert(b.end(), r.begin(), r.end());
    return b;
}
Bytes SpecDb::write(Labels l)
{
    std::sort(l.entries.begin(), l.entries.end(), [](const auto& a, const auto& b) { return a.first.size() != b.first.size() ? a.first.size() < b.first.size() : a.first < b.first; });
    Bytes b = l.head, text;
    const u32 count = u32(l.entries.size());
    std::memcpy(&b[4], &count, 4);
    for (const auto& [name, id] : l.entries) Put32(b, u32(text.size())), Put32(b, id), AddText(text, name);
    b.insert(b.end(), text.begin(), text.end());
    return b;
}
Bytes SpecDb::write(const Strings& s)
{
    Bytes b = s.head, text;
    const u32 count = u32(s.strings.size());
    std::memcpy(&b[4], &count, 4);
    for (const std::string& x : s.strings) Put32(b, u32(text.size())), AddText(text, x);
    b.insert(b.end(), text.begin(), text.end());
    return b;
}
}
