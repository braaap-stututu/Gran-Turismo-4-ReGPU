#pragma once
// What the files of GT4 Revisited in this folder (mod_cars.*, mod_makers.*; see LICENSE) need around them, over this
// port's own reading of the disc. They turn a mod's text files into rows of GT4's tables, so a mod made for either
// gives the same car in both.

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gt3r
{
using u8 = uint8_t;
using s8 = int8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using s32 = int32_t;
using u64 = uint64_t;
using Bytes = std::vector<u8>;
using ByteSpan = std::span<const u8>;

inline std::string to_lower(std::string_view s)
{
    std::string o(s);
    for (char& c : o) c = char(std::tolower(static_cast<unsigned char>(c)));
    return o;
}
inline std::string_view trim(std::string_view s)
{
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return s;
}

// [section] and key = value lines; a line that starts with ; or # is a comment
class IniDocument
{
public:
    struct Section
    {
        std::string name;
        std::vector<std::pair<std::string, std::string>> entries;
    };
    static IniDocument parse(std::string_view text)
    {
        IniDocument d;
        if (text.substr(0, 3) == "\xEF\xBB\xBF") text.remove_prefix(3);
        while (!text.empty())
        {
            const size_t end = text.find('\n');
            const std::string_view line = trim(text.substr(0, end));
            text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
            if (line.empty() || line[0] == ';' || line[0] == '#') continue;
            if (line[0] == '[')
            {
                d.sections_.push_back({ std::string(trim(line.substr(1, line.find(']') - 1))), {} });
                continue;
            }
            const size_t eq = line.find('=');
            if (eq == std::string_view::npos) continue;
            if (d.sections_.empty()) d.sections_.push_back({});
            d.sections_.back().entries.emplace_back(std::string(trim(line.substr(0, eq))), std::string(trim(line.substr(eq + 1))));
        }
        return d;
    }
    const std::vector<Section>& sections() const { return sections_; }

private:
    std::vector<Section> sections_;
};

std::optional<Bytes> read_host_file(const std::string& path); // UTF-8

inline bool valid_wheel_label(const std::string& l)
{
    return !l.empty() && l.size() <= 32 && std::all_of(l.begin(), l.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'; });
}

// [material.<name>]: how the materials whose names contain it are lit and reflect
struct GlbMaterialSettings
{
    std::string name;
    std::optional<std::array<float, 3>> ambient, diffuse, specular, emission;
    std::optional<float> shininess, reflection;
    std::optional<std::array<float, 3>> reflection_c0, reflection_c1;
};
int parse_glb_material_key(GlbMaterialSettings& s, const std::string& key, const std::string& value, std::string* error);

namespace race
{
// [lamps]: the points where the body's lamps glow, in the glTF's frame (src: the mod guide's "Lamps")
struct LampSpec
{
    std::array<float, 3> pos{};
    std::optional<std::array<float, 3>> faces, across, test, color;
    std::optional<std::array<float, 2>> scale;
    std::optional<int> power;
    std::optional<bool> fade;
};
struct ModLamps
{
    std::array<std::optional<std::vector<LampSpec>>, 3> lists; // head, tail, brake; unset: not written
    std::array<std::optional<std::array<float, 2>>, 3> scale;
};
int parse_lamps_key(ModLamps& out, std::string_view key, std::string_view value, std::string* error);
}

namespace data
{
// a maker's name to compare: case, spaces, dashes, dots, underscores and apostrophes aside
inline std::string maker_match_key(std::string_view s)
{
    std::string o;
    for (char c : s)
        if (!std::strchr(" -._'`", c)) o.push_back(char(std::tolower(static_cast<unsigned char>(c))));
    return o;
}
struct MakerIds
{
    int maker = 0, tuner = 0, country = 0;
};
// the maker that most of them have, and the country most of its have
inline std::optional<MakerIds> usual_ids(const std::vector<MakerIds>& of)
{
    const auto most = [&](auto&& key, auto&& when) {
        std::map<int, int> n;
        for (const MakerIds& m : of)
            if (when(m)) ++n[key(m)];
        int best = -1, count = 0;
        for (const auto& [k, c] : n)
            if (c > count) best = k, count = c;
        return best;
    };
    if (of.empty()) return std::nullopt;
    MakerIds r = of[0];
    r.maker = most([](const MakerIds& m) { return m.maker; }, [](const MakerIds&) { return true; });
    r.country = most([](const MakerIds& m) { return m.country; }, [&](const MakerIds& m) { return m.maker == r.maker; });
    return r;
}
inline std::string not_a_maker_warning(const std::string& name)
{
    return "[car] maker '" + name + "' is no maker of the game's or of a mod's makers folder: the donor's is kept";
}
}
}

namespace gt4r::db
{
using gt3r::ByteSpan;
using gt3r::Bytes;
using gt3r::s32;
using gt3r::s8;
using gt3r::u16;
using gt3r::u32;
using gt3r::u64;
using gt3r::u8;

inline u32 rd32(ByteSpan b, size_t o)
{
    u32 v = 0;
    if (o + 4 <= b.size()) std::memcpy(&v, b.data() + o, 4);
    return v;
}

// The car's parts' tables by number (the game's list at D_006234B0)
enum class PartTable : u32
{
    Brake = 1, Suspension = 3, Chassis = 6, RacingModify = 7, Drivetrain = 10, Gear = 11, Engine = 12, FrontTire = 25, RearTire = 26, TireSize = 31, TireCompound = 32, Count = 34
};
inline const char* part_table_name(u32 t)
{
    static const char* const k[] = { "GENERIC_CAR", "BRAKE", "BRAKECONTROLLER", "SUSPENSION", "ASCC", "TCSC", "CHASSIS", "RACINGMODIFY", "LIGHTWEIGHT", "STEER", "DRIVETRAIN", "GEAR",
        "ENGINE", "NATUNE", "TURBINEKIT", "PORTPOLISH", "ENGINEBALANCE", "DISPLACEMENT", "COMPUTER", "INTERCOOLER", "MUFFLER", "CLUTCH", "FLYWHEEL", "PROPELLERSHAFT", "LSD",
        "FRONTTIRE", "REARTIRE", "NOS", "SUPERCHARGER", "WHEEL", "WING", "TIRESIZE", "TIRECOMPOUND", "TIREFORCEVOL" };
    return t < std::size(k) ? k[t] : "";
}

struct TireSize
{
    int width_mm = 0, aspect = 0;
    float rim_inches = 0;
    float radius_m() const { return rim_inches * 0.0127f + width_mm * aspect * 0.00001f; }
    static std::optional<TireSize> read(ByteSpan b)
    {
        if (b.size() < 4) return std::nullopt;
        return TireSize{ b[3] * 5, b[0] * 5, b[2] * 0.1f };
    }
};
struct Engine
{
    int points = 0, output_pct = 0, rev_limit = 0, shift_limit = 0; // the limits in 100 rpm
    std::array<int, 24> rpm{}, torque{};                             // 100 rpm, 0.01 kgf m
    struct Peak
    {
        float ps = 0, kgfm = 0;
    };
    Peak peak() const
    {
        Peak p;
        const float k = (output_pct ? output_pct : 100) * 0.01f;
        for (int i = 0; i < points; i++)
        {
            const float t = torque[size_t(i)] * 0.01f * k;
            p.kgfm = std::max(p.kgfm, t), p.ps = std::max(p.ps, t * rpm[size_t(i)] * 100.0f / 716.2f);
        }
        return p;
    }
    static std::optional<Engine> read(ByteSpan b)
    {
        if (b.size() < 0x70) return std::nullopt;
        Engine e;
        e.points = std::min<int>(b[0x54], 24), e.output_pct = b[0x6F], e.rev_limit = b[0x51], e.shift_limit = b[0x50];
        for (size_t i = 0; i < 24; i++) e.rpm[i] = b[0x55 + i], e.torque[i] = b[0x1E + 2 * i] | b[0x1F + 2 * i] << 8;
        return e;
    }
};

// A table's rows, by id (several to an id in VARIATION: a row a paint, in their order)
class Table
{
public:
    u16 flags = 0, kind = 0;
    u32 width = 0;
    std::vector<u32> keys;
    std::vector<Bytes> bytes;

    size_t size() const { return keys.size(); }
    size_t row_size() const { return width; }
    const std::vector<u32>& ids() const { return keys; }
    ByteSpan row_at(size_t i) const { return i < bytes.size() ? ByteSpan(bytes[i]) : ByteSpan(); }
    size_t rows(u32 id, size_t& first) const
    {
        const auto [a, b] = std::equal_range(keys.begin(), keys.end(), id);
        first = size_t(a - keys.begin());
        return size_t(b - a);
    }
    ByteSpan row(u32 id) const
    {
        size_t first = 0;
        return rows(id, first) ? row_at(first) : ByteSpan();
    }
    void add_rows(std::vector<std::pair<u32, Bytes>> add)
    {
        for (auto& [id, b] : add)
        {
            const auto at = std::upper_bound(keys.begin(), keys.end(), id) - keys.begin();
            keys.insert(keys.begin() + at, id);
            bytes.insert(bytes.begin() + at, std::move(b));
        }
    }
};
struct Labels
{
    Bytes head; // the file's first 16 bytes
    std::vector<std::pair<std::string, u32>> entries;
    std::optional<u32> id(std::string_view label) const
    {
        for (const auto& [l, i] : entries)
            if (l == label) return i;
        return std::nullopt;
    }
    const std::string* label(u32 id) const
    {
        for (const auto& e : entries)
            if (e.second == id) return &e.first;
        return nullptr;
    }
};
struct Strings
{
    Bytes head;
    std::vector<std::string> strings;
};

class ModMakers;

// The disc's tables, read as they are asked for
class SpecDb
{
public:
    using Reader = std::function<Bytes(const std::string&)>; // a file of GT4.VOL, unpacked; empty: not there
    SpecDb(Reader read, std::vector<std::string> tables, std::map<int, std::string> tuners) : read_(std::move(read)), names_(std::move(tables)), tuners_(std::move(tuners)) {}
    static constexpr const char* kFolder = "specdb/GT4_US2560/";

    bool prologue() const { return false; }
    const Table* table(const std::string& name);
    const Labels* labels(const std::string& name);
    const Strings* strings(const std::string& pool);
    std::optional<Bytes> car_file(u64 code) { return file("CARS", code); }
    std::optional<Bytes> race_file(u32 row) { return file("RACES", u64(35) << 32 | row); }
    static std::string file_name(const char* folder, u64 code);
    const std::vector<std::string>& table_names() const { return names_; }
    const std::map<int, std::string>& tuners() const { return tuners_; }
    const ModMakers& mod_makers() const { return *makers_; }
    void use(const ModMakers* makers) { makers_ = makers; }

    static Bytes write(const Table& t);
    static Bytes write(Labels l);
    static Bytes write(const Strings& s);

private:
    std::optional<Bytes> file(const char* folder, u64 code)
    {
        Bytes b = read_(file_name(folder, code));
        return b.empty() ? std::nullopt : std::optional<Bytes>(std::move(b));
    }
    Reader read_;
    std::vector<std::string> names_;
    std::map<int, std::string> tuners_;
    const ModMakers* makers_ = nullptr;
    std::map<std::string, std::optional<Table>> tables_;
    std::map<std::string, std::optional<Labels>> labels_;
    std::map<std::string, std::optional<Strings>> strings_;
};
}
