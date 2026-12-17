// New cars, makers and rims (mod_cars.h). The rows of GT4's tables are worked out by GT4 Revisited's own code
// (gt4r/), so a car is the same car in both; this file does the rest: rims, models, pictures, and the menus' lists.
#include "hal/mod_cars.h"

#ifndef GT4_SPECII

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <thread>

#include "hal/gt4r/compat.h"
#include "hal/gt4r/mod_cars.h"
#include "hal/gt4r/mod_makers.h"
#include "hal/game_abi.h"
#include "hal/low_memory.h"
#include "hal/memory.h"
#include "hal/mod_car4.h"
#include "hal/mod_mesh.h"
#include "hal/mod_script.h"
#include "host/log.h"

namespace
{
using namespace mods;
using gt3r::IniDocument;
using gt4r::db::model_code;

std::string Utf8(const std::filesystem::path& p)
{
    const std::u8string s = p.generic_u8string();
    return std::string(s.begin(), s.end());
}
std::string Text(const std::string& path)
{
    const auto b = gt3r::read_host_file(path);
    return b ? std::string(b->begin(), b->end()) : std::string();
}

// ---- the program's lists of makers, tuners and countries: { number, name } to an empty name
struct Entry
{
    uint32_t number, name;
};
bool Named(const Entry& e) { return e.number < 0x100 && e.name >= 0x00100000 && e.name < 0x02000000 && *hal::Ptr(e.name); }
constexpr uint32_t kMakers = 0x006A7310, kTuners = 0x006A7658, kCountries = 0x006A79C0;

std::map<int, std::string> Names(uint32_t table)
{
    std::map<int, std::string> out;
    const Entry* e = reinterpret_cast<const Entry*>(hal::Ptr(table));
    for (int i = 0; i < 0x100 && Named(e[i]); i++)
        out.emplace(int(e[i].number), reinterpret_cast<const char*>(hal::Ptr(e[i].name)));
    return out;
}

// the mods' makers, for the game's lists and texts (below)
std::vector<gt4r::db::ModMakerDef> g_makers;
std::vector<Entry> g_lists[2]; // makers, tuners

// What the game is given has to be where its 4-byte pointers reach (docs/X64.md): in the 64-bit build a copy that stays.
const void* ForGame(const void* p, size_t n)
{
#if GT4_X64
    void* low = hal::LowAlloc(n);
    return low ? memcpy(low, p, n) : nullptr;
#else
    (void)n;
    return p;
#endif
}
const char* ForGame(const std::string& s)
{
#if GT4_X64
    static std::map<std::string, const char*> given; // the makers' few names, each copied once
    static std::mutex lock;
    const std::lock_guard guard(lock);
    const auto [at, fresh] = given.try_emplace(s);
    if (fresh) at->second = static_cast<const char*>(ForGame(s.c_str(), s.size() + 1));
    return at->second;
#else
    return s.c_str();
#endif
}
const void* g_given[2]; // the lists, as the game sees them

void LongerLists()
{
    for (int l = 0; l < 2; l++)
    {
        const Entry* e = reinterpret_cast<const Entry*>(hal::Ptr(l ? kTuners : kMakers));
        std::vector<Entry>& list = g_lists[l];
        list.clear();
        for (int i = 0; i < 0x100 && Named(e[i]); i++) list.push_back(e[i]);
        for (const auto& m : g_makers) list.push_back({ uint32_t(l ? m.tuner : m.maker), uint32_t(uintptr_t(ForGame(m.key))) });
        list.push_back({ 0, uint32_t(uintptr_t("")) });
        list.push_back({ 0, 0 });
        g_given[l] = ForGame(list.data(), list.size() * sizeof(Entry));
    }
}

// ---- pictures
Image Picture(const std::string& path)
{
    if (path.empty()) return {};
    const auto b = gt3r::read_host_file(path);
    Image i = b ? ReadImage(b->data(), b->size()) : Image{};
    if (i.empty()) Log("mods: the picture %s cannot be read (PNG or JPEG)", path.c_str());
    return i;
}
// a name written out, for what has no picture
Image Words(const std::string& text, int w, int h)
{
    std::wstring wide(size_t(MultiByteToWideChar(CP_UTF8, 0, text.c_str(), int(text.size()), nullptr, 0)), 0);
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), int(text.size()), wide.data(), int(wide.size()));
    BITMAPINFO info = {};
    info.bmiHeader = { sizeof info.bmiHeader, w, -h, 1, 32, BI_RGB };
    void* bits = nullptr;
    const HDC dc = CreateCompatibleDC(nullptr);
    const HBITMAP map = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!map) return DeleteDC(dc), Image{};
    const HGDIOBJ was = SelectObject(dc, map);
    SetBkMode(dc, TRANSPARENT), SetTextColor(dc, RGB(255, 255, 255));
    for (int size = h * 7 / 10; size > 4; size--)
    {
        const HFONT font = CreateFontW(-size, 0, 0, 0, FW_BOLD, TRUE, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
        const HGDIOBJ old = SelectObject(dc, font);
        SIZE s = {};
        GetTextExtentPoint32W(dc, wide.c_str(), int(wide.size()), &s);
        const bool fits = s.cx + size / 4 <= w && s.cy <= h;
        if (fits) TextOutW(dc, (w - s.cx) / 2, (h - s.cy) / 2, wide.c_str(), int(wide.size()));
        SelectObject(dc, old), DeleteObject(font);
        if (fits) break;
    }
    GdiFlush();
    Image out{ uint32_t(w), uint32_t(h), Bytes(size_t(w) * h * 4, 255) };
    for (size_t i = 0; i < size_t(w) * h; i++) out.rgba[i * 4 + 3] = static_cast<const uint8_t*>(bits)[i * 4];
    SelectObject(dc, was), DeleteObject(map), DeleteDC(dc);
    return out;
}

// ---- rims (wheels/*.ini)
struct Rim
{
    std::string label, brand, race, menu, picture, code;
    bool forSale = true;
    float depth = 1, dish = 0, lip = 1;
};
bool OfDisc(const std::string& file) { return file.rfind("disc:", 0) == 0; }

std::optional<Rim> ReadRim(const std::string& file)
{
    Rim r;
    const size_t slash = file.rfind('/'), up = file.rfind('/', slash - 1);
    const std::string root = file.substr(0, up + 1);
    r.label = gt3r::to_lower(file.substr(slash + 1, file.size() - slash - 5));
    std::string all;
    const auto no = [](const std::string& v) { const std::string l = gt3r::to_lower(v); return l == "no" || l == "false" || l == "0" || l == "off"; };
    const IniDocument ini = IniDocument::parse(Text(file));
    for (const auto& s : ini.sections())
        for (const auto& [key, raw] : s.entries)
        {
            const std::string v(gt3r::trim(raw.substr(0, raw.find(" ;"))));
            const auto path = [&] { return v.empty() || OfDisc(v) ? v : root + v; };
            const auto number = [&](float least, float most) { return std::clamp(strtof(v.c_str(), nullptr), least, most); };
            if (s.name == "shape")
            {
                if (key == "depth") r.depth = number(0.25f, 4);
                if (key == "dish") r.dish = number(-0.5f, 0.5f);
                if (key == "lip") r.lip = number(0.25f, 4);
            }
            if (s.name != "wheel") continue;
            if (key == "label") r.label = v;
            if (key == "brand") r.brand = v;
            if (key == "model") all = path();
            if (key == "menu") r.menu = path();
            if (key == "race") r.race = path();
            if (key == "picture") r.picture = path();
            if (key == "for_sale") r.forSale = !no(v);
        }
    if (r.menu.empty()) r.menu = !all.empty() ? all : r.race;
    if (r.race.empty()) r.race = !all.empty() ? all : r.menu;
    if (!gt3r::valid_wheel_label(r.label) || r.menu.empty())
    {
        Log("mods: rim %s: %s", file.c_str(), r.menu.empty() ? "[wheel] model is needed" : "its label is 1 to 32 of a-z, 0-9 and _");
        return std::nullopt;
    }
    if ((r.depth != 1 || r.dish != 0 || r.lip != 1) && OfDisc(r.menu)) Log("mods: rim %s: the disc's own rims can't be reshaped here: it keeps its shape", r.label.c_str());
    r.code = model_code(r.label);
    return r;
}

void Reshape(Model& m, const Rim& r)
{
    if (r.depth == 1 && r.dish == 0 && r.lip == 1) return;
    float own = 0;
    for (const Mesh& mesh : m.meshes)
        for (const Vertex& v : mesh.vertices) own = std::max(own, std::hypot(v.p[1], v.p[2]));
    if (own <= 0) return;
    const float inner = 1 - std::min(0.15f * r.lip, 0.9f); // where the lip starts; it was at 0.85
    for (Mesh& mesh : m.meshes)
        for (Vertex& v : mesh.vertices)
        {
            const float from = std::hypot(v.p[1], v.p[2]) / own, to = from <= 0.85f ? from * inner / 0.85f : 1 - (1 - from) * (1 - inner) / 0.15f;
            if (from > 0) v.p[1] *= to / from, v.p[2] *= to / from;
            const float t = std::clamp(to, 0.0f, 1.0f);
            v.p[0] = v.p[0] * r.depth - r.dish * own * (1 - t * t * (3 - 2 * t));
        }
}

// ---- models, made side by side, and kept for the next start
uint64_t Hash(const Bytes& b, uint64_t h)
{
    for (uint8_t c : b) h = (h ^ c) * 1099511628211ull;
    return (h ^ b.size()) * 1099511628211ull;
}
Bytes Plain(const std::string& s) { return Bytes(s.begin(), s.end()); }
uint64_t Hashed(std::initializer_list<const Bytes*> parts)
{
    uint64_t h = Hash(Plain("made models 12"), 14695981039346656037ull); // another number when the conversion changes
    for (const Bytes* p : parts) h = Hash(*p, h);
    return h;
}

struct Made // a car's or a rim's files
{
    Bytes lod, menu, pat;
    std::string error;
};
// (Windows' own calls: a C++ stream ends in the game's fclose, which leaves the file empty)
bool WriteAll(const std::filesystem::path& file, std::initializer_list<std::pair<const void*, uint32_t>> parts)
{
    HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool good = true;
    for (const auto& [data, size] : parts)
    {
        DWORD put = 0;
        good = good && WriteFile(h, data, size, &put, nullptr) && put == size;
    }
    CloseHandle(h);
    return good;
}
Made Kept(const std::filesystem::path& cache, uint64_t key, const std::function<Made()>& make)
{
    char name[24];
    snprintf(name, sizeof name, "%016llx.bin", (unsigned long long)key);
    const std::filesystem::path file = cache / name;
    Made m;
    if (const auto b = cache.empty() ? std::nullopt : gt3r::read_host_file(Utf8(file)); b && b->size() > 12)
    {
        uint32_t n[3];
        memcpy(n, b->data(), 12);
        if (uint64_t(n[0]) + n[1] + n[2] + 12 == b->size())
        {
            const auto p = b->begin() + 12;
            m.lod.assign(p, p + n[0]), m.menu.assign(p + n[0], p + n[0] + n[1]), m.pat.assign(p + n[0] + n[1], b->end());
            return m;
        }
    }
    m = make();
    if (!m.error.empty() || cache.empty()) return m;
    std::error_code ec;
    std::filesystem::create_directories(cache, ec);
    const uint32_t n[3] = { uint32_t(m.lod.size()), uint32_t(m.menu.size()), uint32_t(m.pat.size()) };
    const bool good = WriteAll(file, { { n, 12 }, { m.lod.data(), n[0] }, { m.menu.data(), n[1] }, { m.pat.data(), n[2] } }); // (one cut short doesn't have the size its start says)
    if (!good) Log("mods: a made model could not be kept for the next start");
    return m;
}

Made MakeRim(const Rim& r, const Bytes& discRace, const Bytes& discMenu, const Bytes& race, const Bytes& menu)
{
    Made m;
    const auto one = [&](const Bytes& file, const Bytes& disc) {
        if (file.size() > 4 && !memcmp(file.data(), "MDLS", 4)) return file; // GT4's own kind
        Model model;
        if (!ReadGlb(file, model, m.error)) return Bytes{};
        Reshape(model, r);
        return MakeWheel(disc, model, m.error);
    };
    m.lod = one(race, discRace);
    if (m.error.empty()) m.menu = one(menu, discMenu);
    if (m.error.empty() && (m.lod.empty() || m.menu.empty())) m.error = "its model is not there";
    NameWheel(m.lod, r.code), NameWheel(m.menu, r.code);
    return m;
}

std::vector<Lamp> Lamps(const gt3r::race::ModLamps& l, size_t list)
{
    std::vector<Lamp> out;
    if (l.lists[list])
        for (const auto& s : *l.lists[list]) out.push_back({ { s.pos[0], s.pos[1], s.pos[2] }, s.scale ? (*s.scale)[0] : 1 });
    return out;
}

// a car's model files from its donor's
Made MakeBody(const gt4r::db::ModCarDef& d, Made donor, const Bytes& rimRace, const Bytes& rimMenu, const std::filesystem::path& cache)
{
    if (donor.lod.empty() || donor.menu.empty()) return donor.error = "its donor's files are not read", donor;
    if (!rimRace.empty())
    {
        Bytes a = WithWheel(donor.lod, rimRace), b = WithWheel(donor.menu, rimMenu);
        if (!a.empty() && !b.empty()) donor.lod = std::move(a), donor.menu = std::move(b);
    }
    if (!d.own_body()) return donor;
    const std::string raceFile = d.model_path(false, 0), menuFile = d.model_path(true, 0);
    const auto race = gt3r::read_host_file(raceFile), menu = gt3r::read_host_file(menuFile);
    if (!race || !menu) return donor.error = "cannot read " + (race ? menuFile : raceFile), donor;
    const bool roomy = hal::GuestRamSize() > 0x2000000; // (memory.cpp)
    const Bytes ini = Plain(Text(d.file) + (roomy ? "roomy" : ""));
    return Kept(cache, Hashed({ &donor.lod, &donor.menu, &*race, &*menu, &ini }), [&] {
        Made m;
        BodyOptions o;
        o.roomy = roomy, o.most = roomy ? 0x200000 : 0x96000;
        o.lift = (d.ride_height_mm.value_or(0) + d.model_lower_mm) * 0.001f;
        for (const auto& [name, rgb] : d.paints)
        {
            const std::string n = gt3r::to_lower(name);
            o.paints.push_back({ rgb, n.find("metallic") != n.npos || n.find("silver") != n.npos || n.find("pearl") != n.npos || n.find("mica") != n.npos });
        }
        for (const auto& s : d.materials) o.materials.push_back({ gt3r::to_lower(s.name), s.ambient, s.diffuse, s.specular, s.emission, s.shininess, s.reflection });
        o.head = Lamps(d.lamps, 0), o.tail = Lamps(d.lamps, 1), o.brake = Lamps(d.lamps, 2);
        Model model;
        if (!ReadGlb(*race, model, m.error)) return m;
        m.lod = MakeCar(donor.lod, model, o, m.pat, m.error);
        if (!m.error.empty()) return m;
        if (menuFile != raceFile)
        {
            model = {};
            if (!ReadGlb(*menu, model, m.error)) return m;
        }
        Bytes inside;
        o.menu = true, o.most = roomy ? 0x280000 : 0xB4000;
        m.menu = MakeCar(donor.menu, model, o, inside, m.error);
        return m;
    });
}

// ---- the menus' packs of pictures (.gpb, "gpb2"): { name, data, size, 0 } sorted by name, the names, the data
void AddToPack(Bytes& pack, std::map<std::string, Bytes> add)
{
    const auto u32 = [&](size_t at) { uint32_t v = 0; if (at + 4 <= pack.size()) memcpy(&v, &pack[at], 4); return v; };
    if (pack.size() < 16 || memcmp(pack.data(), "gpb2", 4)) return;
    const uint32_t n = u32(12);
    std::vector<std::pair<std::string, Bytes>> all;
    for (uint32_t i = 0; i < n; i++)
    {
        const size_t name = u32(16 + i * 16), at = u32(20 + i * 16), size = u32(24 + i * 16);
        if (name >= pack.size() || at + size > pack.size()) return;
        const char* text = reinterpret_cast<const char*>(&pack[name]);
        std::string s(text, strnlen(text, pack.size() - name));
        Bytes b(pack.begin() + at, pack.begin() + at + size);
        if (const auto it = add.find(s); it != add.end()) b = it->second, add.erase(it);
        all.emplace_back(std::move(s), std::move(b));
    }
    for (auto& a : add) all.push_back(a);
    std::sort(all.begin(), all.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    Bytes out(pack.begin(), pack.begin() + 16);
    const auto set = [&](size_t at, uint32_t v) { memcpy(&out[at], &v, 4); };
    out.resize(16 + all.size() * 16);
    set(12, uint32_t(all.size()));
    for (size_t i = 0; i < all.size(); i++)
    {
        set(16 + i * 16, uint32_t(out.size()));
        out.insert(out.end(), all[i].first.begin(), all[i].first.end());
        out.push_back(0);
    }
    for (size_t i = 0; i < all.size(); i++)
    {
        out.resize((out.size() + 15) & ~size_t(15));
        set(20 + i * 16, uint32_t(out.size())), set(24 + i * 16, uint32_t(all[i].second.size()));
        out.insert(out.end(), all[i].second.begin(), all[i].second.end());
    }
    out.resize((out.size() + 15) & ~size_t(15));
    pack = std::move(out);
}

int g_room[2] = { 0x96000, 0xB4000 }; // gt4_car_room

// ---- one start's work
struct TextFile
{
    int priority;
    std::string mod, path, kind;
};

class Builder
{
public:
    Builder(const Reader& r, const std::filesystem::path& c, const std::filesystem::path& k) : read(r), cache(c), known(k) {}
    std::map<std::string, Bytes> out;

    void Run(const std::vector<TextFile>& files)
    {
        std::string list;
        for (const TextFile& f : files) list += f.mod + "\t" + f.path + "\n";
        static const char* const kMore[] = { "COURSE", "RACE", "DEFAULT_PARTS", "DEFAULT_PARAM", "ENEMY_CARS", "ARCADEINFO_NORMAL", "ARCADEINFO_TUNED", "ALLOW_ENTRY", "TUNER_LIST" };
        for (uint32_t t = 0; t < 34; t++) tables.push_back(gt4r::db::part_table_name(t));
        for (const char* t : kMore) tables.push_back(t);
        for (const char* l : { "american", "big5", "british", "french", "german", "italian", "japanese", "korean", "spanish" })
            for (const char* t : { "CAR_NAME_", "CAR_VARIATION_", "COURSE_NAME_", "VARIATION" }) tables.push_back(std::string(t) + l);

        SpecDb db(read, tables, tuners);
        newMakers = gt4r::db::ModMakers::read(list, makers, tuners, countries);
        for (const auto& s : newMakers.statuses())
        {
            if (!s.error.empty()) Log("mods: maker %s: %s", s.key.c_str(), s.error.c_str());
            for (const std::string& w : s.warnings) Log("mods: maker %s: %s", s.key.c_str(), w.c_str());
        }
        db.use(&newMakers);
        cars = gt4r::db::ModCars::build(db, list, makers);
        if (const std::string more = StandIns("cars", [&](const std::string& label) { return cars.def(label) != nullptr; }); !more.empty())
            cars = gt4r::db::ModCars::build(db, list + more, makers);
        for (const auto& s : cars.statuses())
        {
            if (standIns.count("cars/" + s.label) && s.file.rfind(Utf8(known), 0) == 0)
            {
                Log(s.loaded() ? "mods: car %s: its mod isn't there (or can't be used): a stand-in keeps the saves that have it working" : "mods: car %s: its mod isn't there, and no stand-in can be made: %s", s.label.c_str(), s.error.c_str());
                continue;
            }
            if (!s.loaded()) Log("mods: car %s is left out: %s (%s)", s.label.c_str(), s.error.c_str(), s.file.c_str());
            for (const std::string& w : s.warnings) Log("mods: car %s: %s", s.label.c_str(), w.c_str());
        }
        labels = cars.labels();
        const gt4r::db::Labels* wheelLabels = db.labels("WHEEL");
        for (const TextFile& f : files)
            if (f.kind == "wheels")
                if (auto r = ReadRim(f.path))
                {
                    if (wheelLabels && wheelLabels->id(r->label)) Log("mods: rim %s is left out: the disc has a wheel of that label", r->label.c_str());
                    else rims[r->label] = *r;
                }
        std::istringstream more(StandIns("wheels", [&](const std::string& label) { return rims.count(label) != 0; }));
        for (std::string line; std::getline(more, line);)
            if (auto r = ReadRim(line.substr(line.find('\t') + 1)))
            {
                rims[r->label] = *r;
                Log("mods: rim %s: its mod isn't there: a stand-in keeps the saves that have it working", r->label.c_str());
            }
        Models(wheelLabels);
        Tables(db);
        CarPictures();
        CarLists(db);
        std::map<std::string, Bytes> buttons, tiles;
        for (const auto& m : newMakers.makers()) Maker(db, m, buttons);
        for (const auto& [label, r] : rims) RimShop(r, tiles);
        for (const auto& [path, s] : scripts)
            if (s->good && s->changed) out[path] = s->Write();
        for (const char* path : { "projects/gtmode/US/NationRoot.gpb", "projects/arcade/US/MakerRoot.gpb", "projects/arcade/US/CarRoot.gpb" }) Pack(path, buttons);
        Pack("projects/gtmode/US/WheelShopRoot.gpb", tiles);

        g_makers = newMakers.makers();
        if (!g_makers.empty()) LongerLists();
        Remember();
        for (const std::string& label : labels)
            if (!standIns.count("cars/" + label)) Log("mods: new car: %s (%s)", cars.def(label)->name.c_str(), label.c_str());
        for (const auto& m : g_makers) Log("mods: new maker: %s", m.name.c_str());
        for (const auto& [label, r] : rims)
            if (!standIns.count("wheels/" + label)) Log("mods: new rim: %s%s", label.c_str(), r.forSale ? "" : " (not for sale)");
        std::vector<std::string> rimLabels;
        for (const auto& [label, r] : rims) rimLabels.push_back(label);
        const auto made = [&](const char* kind, const std::vector<std::string>& all) { return size_t(std::count_if(all.begin(), all.end(), [&](const std::string& l) { return !standIns.count(kind + l); })); };
        Log("mods: %zu new car(s), %zu new maker(s), %zu new rim(s)", made("cars/", labels), g_makers.size(), made("wheels/", rimLabels));
    }

    const std::map<int, std::string> makers = Names(kMakers), tuners = Names(kTuners), countries = Names(kCountries);

private:
    using SpecDb = gt4r::db::SpecDb;
    const Reader& read;
    const std::filesystem::path& cache;
    const std::filesystem::path& known; // what the mods here before had: the game can't load a save with a car or rim it doesn't know
    std::set<std::string> standIns;     // "cars/<label>", "wheels/<label>": of those, the ones whose mod isn't there now
    std::vector<std::string> tables, labels;
    gt4r::db::ModMakers newMakers;
    gt4r::db::ModCars cars;
    std::map<std::string, Rim> rims; // by label
    std::map<std::string, std::pair<Bytes, std::unique_ptr<Script>>> opened;
    std::map<std::string, Script*> scripts;

    // the files of the cars or rims known from before that no mod here has, as lines of a list
    std::string StandIns(const char* kind, const std::function<bool(const std::string&)>& here)
    {
        std::string list;
        std::error_code ec;
        for (auto it = std::filesystem::directory_iterator(known / kind, ec); !ec && it != std::filesystem::directory_iterator(); it.increment(ec))
        {
            const std::string label = Utf8(it->path().stem());
            if (it->path().extension() != ".ini" || here(label)) continue;
            standIns.insert(std::string(kind) + "/" + label);
            list += "\t" + Utf8(known) + "/" + kind + "/" + label + ".ini\n";
        }
        return list;
    }
    // each car and rim of the mods kept, for the day its mod is gone: the same identity, name and figures, a disc car's looks
    void Remember()
    {
        const auto keep = [&](const char* kind, const std::string& label, const std::string& text) {
            const std::filesystem::path file = known / kind / (label + ".ini");
            if (Text(Utf8(file)) == text) return;
            std::error_code ec;
            std::filesystem::create_directories(file.parent_path(), ec);
            if (!WriteAll(file, { { text.data(), uint32_t(text.size()) } })) Log("mods: what saves need of %s could not be kept", label.c_str());
        };
        for (const auto& s : cars.statuses())
        {
            if (!s.loaded() || standIns.count("cars/" + s.label)) continue;
            std::string text = "; kept by the game: saves with this car load without its mod\n[car]\nlabel = " + s.label + "\n";
            bool in = true;
            std::istringstream lines(Text(s.file));
            for (std::string line; std::getline(lines, line);)
            {
                const std::string t(gt3r::trim(line));
                if (!t.empty() && t[0] == '[')
                {
                    const std::string section = gt3r::to_lower(t.substr(1, t.find(']') - 1));
                    in = section == "car" || section == "body" || section == "powertrain" || section == "drivetrain" || section == "tires" || section.rfind("raw.", 0) == 0;
                }
                if (in && !t.empty() && t[0] != ';' && t[0] != '#' && (unsigned char)t[0] != 0xEF) text += t + "\n";
            }
            keep("cars", s.label, text + "[dealer]\nfor_sale = no\n");
        }
        for (const auto& [label, r] : rims)
            if (!standIns.count("wheels/" + label)) keep("wheels", label, "; kept by the game: saves with this rim load without its mod\n[wheel]\nlabel = " + label + "\nmodel = disc:ruf_0003\nfor_sale = no\n");
    }

    Script& Open(const std::string& path)
    {
        if (const auto it = scripts.find(path); it != scripts.end()) return *it->second;
        auto& o = opened[path];
        o.first = read(path);
        o.second = std::make_unique<Script>(o.first);
        if (!o.second->good) Log("mods: %s isn't as expected: the menus' lists in it stay the disc's", path.c_str());
        return *(scripts[path] = o.second.get());
    }
    void AddPicture(const std::string& path, const Image& image, uint32_t w, uint32_t h, uint32_t colours)
    {
        if (!image.empty()) out[path] = MakePicture(image, w, h, colours);
    }
    void Pack(const char* path, const std::map<std::string, Bytes>& add)
    {
        if (add.empty()) return;
        if (Bytes b = read(path); !b.empty()) AddToPack(b, add), out[path] = std::move(b);
    }

    void Models(const gt4r::db::Labels* wheelLabels)
    {
        const Bytes wheelRace = read("wheel/lod/ruf_0003"), wheelMenu = read("wheel/menu/ruf_0003"); // what a rim's file starts from
        const auto file = [&](const std::string& from, const char* folder) {
            if (OfDisc(from)) return read(std::string(folder) + from.substr(5));
            auto b = gt3r::read_host_file(from);
            return b ? std::move(*b) : Bytes{};
        };
        std::map<std::string, Made> madeRims;
        std::vector<std::pair<std::string, std::future<Made>>> jobs;
        for (const auto& [label, r] : rims)
            jobs.emplace_back(label, std::async(std::launch::async, [&, r = r] {
                const Bytes race = file(r.race, "wheel/lod/"), menu = file(r.menu, "wheel/menu/");
                const Bytes shape = Plain(r.code + " " + std::to_string(r.depth) + " " + std::to_string(r.dish) + " " + std::to_string(r.lip));
                return Kept(cache, Hashed({ &wheelRace, &wheelMenu, &race, &menu, &shape }), [&] { return MakeRim(r, wheelRace, wheelMenu, race, menu); });
            }));
        for (auto& [label, job] : jobs)
        {
            Made m = job.get();
            if (!m.error.empty())
            {
                Log("mods: rim %s is left out: %s", label.c_str(), m.error.c_str());
                rims.erase(label);
                continue;
            }
            out["wheel/lod/" + rims[label].code] = m.lod, out["wheel/menu/" + rims[label].code] = m.menu;
            madeRims[label] = std::move(m);
        }
        jobs.clear();

        const auto finish = [&](size_t keep) {
            while (jobs.size() > keep)
            {
                const std::string label = jobs.front().first, code = model_code(label), disc = cars.disc_model(label);
                Made m = jobs.front().second.get();
                jobs.erase(jobs.begin());
                if (!m.error.empty()) // its donor's body then, under the name its rows have
                {
                    Log("mods: car %s: its own model can't be used: %s. It has %s's body", label.c_str(), m.error.c_str(), disc.c_str());
                    m.lod = read("car/lod/" + disc), m.menu = read("car/menu/" + disc), m.pat = read("car/lod/" + disc + ".pat");
                }
                out["car/lod/" + code] = std::move(m.lod), out["car/menu/" + code] = std::move(m.menu), out["car/lod/" + code + ".pat"] = std::move(m.pat);
            }
        };
        const size_t atOnce = std::clamp(std::thread::hardware_concurrency(), 2u, 8u);
        for (const std::string& label : labels)
        {
            const gt4r::db::ModCarDef d = *cars.def(label);
            if (!d.own_model()) continue;
            const std::string disc = cars.disc_model(label), code = model_code(label);
            Bytes rimRace, rimMenu; // in place of the donor's
            if (!d.wheel.empty())
            {
                if (const auto it = madeRims.find(d.wheel); it != madeRims.end()) rimRace = it->second.lod, rimMenu = it->second.menu;
                else if (wheelLabels && wheelLabels->id(d.wheel)) rimRace = read("wheel/lod/" + d.wheel), rimMenu = read("wheel/menu/" + d.wheel);
                if (rimRace.empty() || rimMenu.empty()) Log("mods: car %s: there is no rim \"%s\" (is its mod installed?): its donor's are kept", label.c_str(), d.wheel.c_str()), rimRace.clear();
                else
                {
                    // the rim a car comes on has its model's name, in its own files and beside them
                    NameWheel(rimRace, code), NameWheel(rimMenu, code);
                    out["wheel/lod/" + code] = rimRace, out["wheel/menu/" + code] = rimMenu;
                }
            }
            finish(atOnce - 1);
            Made donor{ read("car/lod/" + disc), read("car/menu/" + disc), read("car/lod/" + disc + ".pat"), {} };
            jobs.emplace_back(label, std::async(std::launch::async, [this, d, donor = std::move(donor), rimRace, rimMenu] { return MakeBody(d, donor, rimRace, rimMenu, cache); }));
        }
        finish(0);
    }

    static uint32_t RimRow(const std::string& label) { return gt4r::db::mod_row_id(label, "WHEEL", 0); }
    void Tables(SpecDb& db)
    {
        for (const std::string& name : tables)
        {
            const bool variation = name.rfind("VARIATION", 0) == 0, wheels = name == "WHEEL" && !rims.empty();
            const std::string path = SpecDb::kFolder + name;
            if ((cars.rows().count(name) || (variation && !labels.empty()) || wheels) && db.table(name))
            {
                gt4r::db::Table t = *db.table(name);
                cars.extend(name, t);
                if (wheels)
                {
                    std::vector<std::pair<uint32_t, Bytes>> rows;
                    for (const auto& [label, r] : rims) rows.emplace_back(RimRow(label), Bytes(t.width, 0));
                    t.add_rows(std::move(rows));
                }
                out[path + ".dbt"] = SpecDb::write(t);
            }
            if ((cars.label_lists().count(name) || wheels) && db.labels(name))
            {
                gt4r::db::Labels l = *db.labels(name);
                cars.extend(name, l);
                if (wheels)
                    for (const auto& [label, r] : rims) l.entries.emplace_back(r.code, RimRow(label));
                out[path + ".idi"] = SpecDb::write(std::move(l));
            }
        }
        for (const auto& [pool, added] : cars.pools())
            if (const gt4r::db::Strings* s = db.strings(pool); s && !added.empty())
            {
                gt4r::db::Strings all = *s;
                cars.extend(pool, all);
                out[SpecDb::kFolder + pool + ".sdb"] = SpecDb::write(all);
            }
        for (const auto& [code, b] : cars.car_files()) out[SpecDb::file_name("CARS", code)] = b;
        for (const auto& [row, b] : cars.race_files()) out[SpecDb::file_name("RACES", uint64_t(35) << 32 | row)] = b;
    }

    void CarPictures()
    {
        for (const std::string& label : labels)
        {
            const gt4r::db::ModCarDef& d = *cars.def(label);
            const std::string root = d.folder(), donor = d.body.empty() ? d.donor : d.body;
            const auto own = [&](const std::string& p) { return p.empty() ? Image{} : Picture(root + p); };
            const Image big = own(d.picture), thumb = own(d.thumb), logo = own(d.logo);
            const auto add = [&](const std::string& folder, const Image& image, uint32_t w, uint32_t h, uint32_t colours) {
                AddPicture(folder + label + ".img", image, w, h, colours);
                if (image.empty())
                    if (Bytes b = read(folder + donor + ".img"); !b.empty()) out[folder + label + ".img"] = std::move(b);
            };
            add("piece/car_pict/", big, 160, 100, 256);
            add("piece/car_mini/", thumb.empty() ? big : thumb, 56, 30, 16);
            AddPicture("piece/car_logo/" + label + ".img", logo.empty() ? Words(d.name, 640, 80) : logo, 640, 80, 16);
            AddPicture("piece/car_logo2/" + label + ".img", logo.empty() ? Words(d.name, 256, 90) : logo, 256, 90, 16);
        }
    }

    // the cars on the dealers' pages (those for sale) and on Arcade's (all)
    void CarLists(SpecDb& db)
    {
        if (labels.empty() || !db.table("GENERIC_CAR") || !db.labels("GENERIC_CAR")) return;
        Script &dealers = Open("projects/gtmode/US_carlist.adc"), &arcade = Open("projects/arcade/US_carlist.adc");
        const auto has = [](const Script& s, const char* module, const std::string& key) { const auto r = s.Module(module); return r && s.Static(r, key + "_carlist").has_value(); };
        const auto put = [&](Script& s, const char* module, const std::string& key, const std::string& label) { s.Put(module, key + "_carlist", label), s.Count(module, key + "_carnum"); };
        gt4r::db::Table all = *db.table("GENERIC_CAR");
        cars.extend("GENERIC_CAR", all);
        gt4r::db::Labels ids = *db.labels("GENERIC_CAR");
        cars.extend("GENERIC_CAR", ids);
        for (const std::string& label : labels)
        {
            if (standIns.count("cars/" + label)) continue;
            const auto id = ids.id(label);
            const gt4r::db::ByteSpan row = id ? all.row(*id) : gt4r::db::ByteSpan();
            if (row.size() < 0x18) continue;
            std::string brand, maker;
            if (const auto it = tuners.find(row[0x10]); it != tuners.end()) brand = it->second;
            if (const auto it = makers.find(row[0x0F]); it != makers.end()) maker = it->second;
            for (const auto& m : newMakers.makers())
                if (m.tuner == row[0x10]) brand = m.key;
            if (arcade.good)
                if (const std::string key = has(arcade, "CarData", brand) || maker.empty() ? brand : maker; !key.empty()) put(arcade, "CarData", key, label);
            const gt4r::db::ModCarDef& d = *cars.def(label);
            if (!d.for_sale || !dealers.good) continue;
            // the brand's dealer; a tuner's complete cars; else the maker's
            const bool sells = has(dealers, "NewCarData", brand) || has(dealers, "LegendCarData", brand);
            if (!sells && has(dealers, "CompleteCarData", brand))
            {
                put(dealers, "CompleteCarData", brand, label);
                continue;
            }
            const std::string key = sells || maker.empty() ? brand : maker;
            if (key.empty()) continue;
            if (d.list_new) put(dealers, "NewCarData", key, label);
            if (d.list_legendary) put(dealers, "LegendCarData", key, label);
        }
    }

    // a maker on its country's pages, with its pictures
    void Maker(SpecDb& db, const gt4r::db::ModMakerDef& m, std::map<std::string, Bytes>& buttons)
    {
        Script &mode = Open("projects/gtmode/gtmode.adc"), &arcade = Open("projects/arcade/arcade.adc");
        if (mode.good)
        {
            const auto r = mode.Module("NationData");
            std::string nation;
            for (const std::string& s : mode.Statics(r, "2")) // german2 = "DE", beside german_dealers
                if (const auto v = mode.Strings(r, s); v.size() == 1 && v[0] == m.country && mode.Static(r, s.substr(0, s.size() - 1) + "_dealers")) nation = s.substr(0, s.size() - 1);
            if (nation.empty()) Log("mods: maker %s: GT Mode has no country page for %s", m.key.c_str(), m.country.c_str());
            else
            {
                mode.Put("NationData", nation + "_dealers", m.key);
                mode.Same("NationData", m.key, nation + "_hall");
                mode.Nil("DealerData", m.key + "_subtuner");
            }
        }
        if (arcade.good)
        {
            const auto page = arcade.Module("MakerRoot");
            for (const std::string& s : arcade.Statics(page, "_nation_list2"))
            {
                const auto codes = arcade.Strings(page, s), nations = arcade.Strings(page, s.substr(0, s.size() - 1));
                for (size_t i = 0; i < codes.size() && i < nations.size(); i++)
                    if (codes[i] == m.country) arcade.Put("MakerData", nations[i] + "_makers", m.key);
            }
        }
        // what its pages have beside its pictures: those of a maker of the same country
        std::string like = "ruf";
        if (const gt4r::db::Table* t = db.table("GENERIC_CAR"))
            for (size_t i = 0; i < t->size(); i++)
            {
                const auto row = t->row_at(i);
                const auto key = row.size() >= 0x18 && row[0x0E] == uint32_t(m.country_number) ? tuners.find(row[0x10]) : tuners.end();
                if (key == tuners.end() || read("projects/gtmode/US/" + key->second + ".gpb").empty() || read("piece/tuner_screen/" + key->second + ".strb").empty()) continue;
                like = key->second;
                break;
            }
        for (const auto& [folder, ending] : { std::pair{ "projects/gtmode/US/", ".gpb" }, { "projects/arcade/US/", ".gpb" }, { "piece/tuner_screen/", ".strb" }, { "piece/tuneshop_left/", ".img" } })
            if (Bytes b = read(std::string(folder) + like + ending); !b.empty()) out[std::string(folder) + m.key + ending] = std::move(b);
        const std::string root = m.folder();
        Image logo = m.logo.empty() ? Image{} : Picture(root + m.logo), icon = m.icon.empty() ? logo : Picture(root + m.icon);
        if (logo.empty()) logo = Words(m.name, 378, 135);
        if (icon.empty()) icon = Words(m.name, 128, 64);
        AddPicture("piece/tuner_logo/" + m.key + ".img", logo, 378, 135, 256);
        AddPicture("piece/tuneshop_logo/" + m.key + ".img", logo, 378, 135, 256);
        AddPicture("piece/tuner_logo2/" + m.key + ".img", icon, 128, 64, 256);
        buttons["image/piece/tuner_logo2/" + m.key + ".png"] = out["piece/tuner_logo2/" + m.key + ".img"];
    }

    // a rim on its maker's page of GT Auto's rim shop
    void RimShop(const Rim& r, std::map<std::string, Bytes>& tiles)
    {
        const Image image = r.picture.empty() || OfDisc(r.picture) ? Image{} : Picture(r.picture);
        Bytes tile;
        if (image.empty() && OfDisc(r.menu)) tile = read("piece/wheel_mini/" + r.menu.substr(5) + ".img");
        if (tile.empty()) tile = MakePicture(image.empty() ? Words(r.label, 64, 64) : image, 64, 64, 256);
        out["piece/wheel_mini/" + r.code + ".img"] = tile;
        if (!r.forSale) return;
        Script& mode = Open("projects/gtmode/gtmode.adc");
        if (!mode.good) return;
        const std::string want = gt3r::data::maker_match_key(r.brand);
        std::string key, first;
        for (std::string s : mode.Statics(mode.Module("WheelData"), "_carlist"))
        {
            s.resize(s.size() - 8);
            if (s.rfind("used", 0) == 0) continue; // (the used rims, by the week)
            if (first.empty()) first = s;
            if (s.size() >= 2 && !want.empty() && (want.compare(0, s.size(), s) == 0 || s.compare(0, want.size(), want) == 0)) key = s;
        }
        if (key.empty())
        {
            key = first;
            Log("mods: rim %s: the rim shop has no page for \"%s\": it is sold on %s's", r.label.c_str(), r.brand.c_str(), key.c_str());
        }
        if (key.empty()) return;
        tiles["image/piece/wheel_mini/" + r.code + ".png"] = tile;
        mode.Put("WheelData", key + "_carlist", r.code);
    }
};
}

ModInfo mods::ReadModInfo(const std::filesystem::path& folder)
{
    ModInfo info;
    const std::string text = Text(Utf8(folder / "mod.ini"));
    info.any = !text.empty();
    const IniDocument ini = IniDocument::parse(text);
    for (const auto& s : ini.sections())
        for (const auto& [key, raw] : s.entries)
        {
            if (s.name != "mod") continue;
            const std::string v(gt3r::trim(raw.substr(0, raw.find(';'))));
            if (key == "priority") info.priority = atoi(v.c_str());
            if (key != "discs" || v.empty()) continue;
            bool named = false, only = false, without = false; // "us, SCUS-97328" or "!eu"
            for (size_t at = 0; at <= v.size();)
            {
                const size_t end = std::min(v.find(',', at), v.size());
                std::string one;
                bool no = false;
                for (char c : v.substr(at, end - at))
                    if (c == '!') no = true;
                    else if (isalnum((unsigned char)c)) one.push_back(char(tolower(c)));
                if (!one.empty() && !no) only = true;
                if (one == "us" || one == "scus97328") (no ? without : named) = true;
                at = end + 1;
            }
            info.ours = !without && (!only || named);
        }
    return info;
}

std::map<std::string, Bytes> mods::BuildCars(const std::filesystem::path& dir, const Reader& read, const std::filesystem::path& cache)
{
    std::vector<TextFile> files;
    std::error_code ec;
    for (auto it = std::filesystem::recursive_directory_iterator(dir, ec); !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec))
    {
        const std::string kind = gt3r::to_lower(Utf8(it->path().parent_path().filename()));
        if (!it->is_regular_file(ec) || gt3r::to_lower(Utf8(it->path().extension())) != ".ini" || (kind != "cars" && kind != "makers" && kind != "wheels")) continue;
        const std::filesystem::path root = it->path().parent_path().parent_path();
        const ModInfo info = ReadModInfo(root);
        const std::string mod = gt3r::to_lower(Utf8(root.lexically_relative(dir)));
        if (info.ours) files.push_back({ info.priority, mod, Utf8(root) + "/" + kind + "/" + Utf8(it->path().filename()), kind });
        else Log("mods: %s is for other discs: left out", Utf8(it->path().lexically_relative(dir)).c_str());
    }
    const std::filesystem::path known = cache.parent_path() / "mods_known";
    if (files.empty() && !std::filesystem::is_directory(known, ec)) return {};
    // the highest priority's last: it wins
    std::stable_sort(files.begin(), files.end(), [](const TextFile& a, const TextFile& b) { return a.priority != b.priority ? a.priority < b.priority : a.mod != b.mod ? a.mod < b.mod : a.path < b.path; });
    const ULONGLONG started = GetTickCount64();
    Builder b(read, cache, known);
    if (b.makers.empty() || b.tuners.empty())
    {
        Log("mods: the game's list of makers is not there: no new cars");
        return {};
    }
    try
    {
        b.Run(files);
    }
    catch (const std::exception& e)
    {
        Log("mods: the new cars are left out: %s", e.what());
        g_makers.clear();
        return {};
    }
    size_t bytes = 0;
    for (const auto& [path, f] : b.out)
    {
        bytes += f.size();
        for (int menu = 0; menu < 2; menu++)
            if (path.rfind(menu ? "car/menu/" : "car/lod/", 0) == 0 && !path.ends_with(".pat")) g_room[menu] = std::max(g_room[menu], int((f.size() + 0xFFF) & ~size_t(0xFFF)));
    }
    Log("mods: %zu files made for them (%zu KB) in %llu ms", b.out.size(), bytes / 1024, GetTickCount64() - started);
    return std::move(b.out);
}

// how big a car's file may be, in a race (0) or the menus (1): the size of the places the game keeps them in
extern "C" int GT4_GAME_ABI gt4_car_room(int menu) { return g_room[menu != 0]; }

// ---- the game's side (src/game/override/race/unit_004271E8, ui/mProject/func_00229D40.cpp)
// the program's list of makers (0) or tuners (1) with the mods' at its end, or null: no more than the disc's
extern "C" const void* GT4_GAME_ABI gt4_mod_makers(int which, int* count)
{
    if (g_makers.empty() || !g_given[which]) return nullptr;
    if (count) *count = int(g_lists[which].size()) - 2;
    return g_given[which];
}
// a mod maker's name and its page's line, or null
extern "C" const char* GT4_GAME_ABI gt4_mod_text(const char* table, const char* key)
{
    const bool doc = !strcmp(table, "TunerDoc");
    if (doc || !strcmp(table, "TunerName"))
        for (const auto& m : g_makers)
            if (m.key == key) return ForGame(doc && !m.description.empty() ? m.description : m.name);
    return nullptr;
}
#endif
