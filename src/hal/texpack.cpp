// Texture packs: the folder's index and PCSX2's texture names (texpack.h)
#include "hal/texpack.h"

#include <atomic>
#include <charconv>
#include <cstdlib>
#include <optional>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#define XXH_INLINE_ALL
#include "../../third_party/xxhash/xxhash.h"

#include "host/log.h"

namespace
{
// A name: <texels>[-<palette>][-r<w>x<h>]-<format>, the hashes XXH3 64-bit; format: TEX0's PSM | TW << 6 | TH << 10
struct Name
{
    uint64_t texels = 0, palette = 0;
    uint32_t region = 0, format = 0; // region: w << 16 | h, 0 for an axis left whole
    bool operator==(const Name&) const = default;
};
struct NameHash { size_t operator()(const Name& n) const { return size_t(n.texels ^ (n.texels >> 32) ^ n.palette * 31 ^ n.region * 0x9E3779B1u ^ n.format); } };

std::unordered_map<Name, int, NameHash> g_index; // (read once g_on is set, never changed after)
std::vector<std::filesystem::path> g_files;
std::atomic<bool> g_on{ false };

std::unordered_map<uint64_t, int> g_found; // Key -> PackFind's answer (the GS back thread's alone)

std::optional<uint64_t> Number(std::string_view s, int radix)
{
    uint64_t v = 0;
    const auto [end, err] = std::from_chars(s.data(), s.data() + s.size(), v, radix);
    if (err != std::errc{} || s.empty() || end != s.data() + s.size())
        return std::nullopt;
    return v;
}

// a file's name without its extension
std::optional<Name> Parse(std::string_view s)
{
    Name n;
    const size_t last = s.rfind('-');
    if (last == s.npos || s.size() - last != 9) // (mipmap levels, "-mip1": made here)
        return std::nullopt;
    const auto format = Number(s.substr(last + 1), 16);
    if (!format)
        return std::nullopt;
    n.format = uint32_t(*format) & ~0x4000u; // (old packs: TCC in bit 14)
    s = s.substr(0, last);
    if (const size_t at = s.find("-r"); at != s.npos)
    {
        const std::string_view r = s.substr(at + 2);
        s = s.substr(0, at);
        uint64_t w, h;
        if (const size_t x = r.find('x'); x != r.npos)
        {
            const auto a = Number(r.substr(0, x), 10), b = Number(r.substr(x + 1), 10);
            if (!a || !b)
                return std::nullopt;
            w = *a, h = *b;
        }
        else // old packs: x0, x1, y0, y1, 16 bits each
        {
            const auto p = Number(r, 16);
            if (!p)
                return std::nullopt;
            w = ((*p >> 16) & 0xFFFF) - (*p & 0xFFFF), h = (*p >> 48) - ((*p >> 32) & 0xFFFF);
        }
        if (w > 1024 || h > 1024)
            return std::nullopt;
        n.region = uint32_t(w) << 16 | uint32_t(h);
    }
    const size_t dash = s.find('-');
    const auto texels = Number(s.substr(0, dash), 16);
    if (!texels)
        return std::nullopt;
    n.texels = *texels;
    if (dash != s.npos)
    {
        const auto palette = Number(s.substr(dash + 1), 16);
        if (!palette)
            return std::nullopt;
        n.palette = *palette;
    }
    return n;
}

void Scan(const std::filesystem::path& dir)
{
    std::error_code ec;
    size_t twice = 0;
    auto it = std::filesystem::recursive_directory_iterator(dir, std::filesystem::directory_options::skip_permission_denied, ec);
    for (const auto end = std::filesystem::recursive_directory_iterator(); !ec && it != end; it.increment(ec))
    {
        std::error_code e2;
        if (it->is_directory(e2))
        {
            if (_wcsicmp(it->path().filename().c_str(), L"dumps") == 0) // (PCSX2's copies of the originals)
                it.disable_recursion_pending();
            continue;
        }
        const std::wstring ext = it->path().extension().wstring(), stem = it->path().stem().wstring();
        if (_wcsicmp(ext.c_str(), L".png") && _wcsicmp(ext.c_str(), L".dds") && _wcsicmp(ext.c_str(), L".jpg"))
            continue;
        std::string s;
        for (const wchar_t c : stem)
            s += c < 128 ? char(c) : '?';
        const auto n = Parse(s);
        if (!n)
            continue;
        if (g_index.emplace(*n, int(g_files.size())).second)
            g_files.push_back(it->path());
        else
            twice++;
    }
    if (g_files.empty() && !getenv("GT4_PACK_NAMES"))
        return;
    Log("texture packs: %zu pictures%s", g_files.size(), twice ? (" (" + std::to_string(twice) + " more for the same textures left out)").c_str() : "");
    g_on.store(true, std::memory_order_release);
}

bool Indexed4(uint32_t psm) { return psm == 0x14 || psm == 0x24 || psm == 0x2C; }

// The part of the texture CLAMP leaves (REGION_CLAMP), as PCSX2 cuts it
struct Part { uint32_t x, y, w, h, tw, th; bool u, v; };
Part PartOf(uint64_t tex0, uint64_t clamp)
{
    Part p{};
    p.tw = 1u << std::min<uint32_t>(10, uint32_t(tex0 >> 26) & 0xF), p.th = 1u << std::min<uint32_t>(10, uint32_t(tex0 >> 30) & 0xF);
    const uint32_t wms = uint32_t(clamp) & 3, wmt = uint32_t(clamp >> 2) & 3;
    const uint32_t u0 = uint32_t(clamp >> 4) & 0x3FF, u1 = uint32_t(clamp >> 14) & 0x3FF, v0 = uint32_t(clamp >> 24) & 0x3FF, v1 = uint32_t(clamp >> 34) & 0x3FF;
    p.u = wms == 2 && u0 <= u1 && u1 < p.tw && (u0 > 0 || u1 + 1 < p.tw);
    p.v = wmt == 2 && v0 <= v1 && v1 < p.th && (v0 > 0 || v1 + 1 < p.th);
    p.x = p.u ? u0 : 0, p.w = p.u ? u1 - u0 + 1 : p.tw;
    p.y = p.v ? v0 : 0, p.h = p.v ? v1 - v0 + 1 : p.th;
    return p;
}

// a texture (its decoded pixels) and the part of it drawn
uint64_t Key(uint64_t texHash, const Part& p)
{
    uint64_t k = texHash;
    if (p.u)
        k = (k ^ (uint64_t(p.x) << 12 | p.w)) * 0x9E3779B97F4A7C15ull, k ^= k >> 29;
    if (p.v)
        k = (k ^ (uint64_t(p.y) << 36 | uint64_t(p.h) << 24)) * 0xC2B2AE3D27D4EB4Full, k ^= k >> 31;
    return k;
}

std::optional<Name> NameOf(const uint8_t* mem, const hal::GsClut& clut, uint64_t tex0, const Part& p)
{
    using namespace hal::gsmem;
    const uint32_t tbp = uint32_t(tex0 & 0x3FFF), tbw = uint32_t(tex0 >> 14) & 0x3F, psm = uint32_t(tex0 >> 20) & 0x3F;
    uint32_t bw, bh, bytes;
    switch (psm)
    {
    case 0x00: case 0x01: bw = 8, bh = 8, bytes = 4; break;
    case 0x1B: case 0x24: case 0x2C: bw = 8, bh = 8, bytes = 1; break;
    case 0x02: case 0x0A: bw = 16, bh = 8, bytes = 2; break;
    case 0x13: bw = 16, bh = 16, bytes = 1; break;
    case 0x14: bw = 32, bh = 16, bytes = 1; break;
    default: return std::nullopt;
    }
    const bool indexed = hal::PsmIndexed(psm);
    Name n;
    n.format = psm | (uint32_t(tex0 >> 26) & 0xF) << 6 | (uint32_t(tex0 >> 30) & 0xF) << 10;
    n.region = (p.u ? p.w : 0) << 16 | (p.v ? p.h : 0);
    XXH3_state_t st;
    XXH3_64bits_reset(&st);
    if (p.u || p.tw < bw || p.th < bh || psm == 0x1B || psm == 0x24 || psm == 0x2C)
    {
        std::vector<uint8_t> row(size_t(p.w) * bytes);
        for (uint32_t y = 0; y < p.h; y++)
        {
            for (uint32_t x = 0; x < p.w; x++)
            {
                const uint32_t v = ReadPixel(mem, psm, tbp, tbw, p.x + x, p.y + y);
                memcpy(&row[size_t(x) * bytes], &v, bytes);
            }
            XXH3_64bits_update(&st, row.data(), row.size());
        }
    }
    else // the blocks under it, a row at a time
        for (uint32_t y = p.y / bh * bh; y < p.y + p.h; y += bh)
            for (uint32_t x = 0; x < p.tw; x += bw)
            {
                uint32_t a;
                switch (psm)
                {
                case 0x00: case 0x01: a = Addr32(tbp, tbw, x, y); break;
                case 0x02: case 0x0A: a = Addr16(tbp, tbw, x, y, psm == 0x0A); break;
                case 0x13: a = Addr8(tbp, tbw, x, y); break;
                default: a = Nib4(tbp, tbw, x, y) >> 1; break;
                }
                XXH3_64bits_update(&st, mem + (a & kMemMask & ~255u), 256);
            }
    n.texels = XXH3_64bits_digest(&st);
    if (indexed)
    {
        uint32_t pal[256];
        const uint32_t count = hal::ClutEntries(clut, tex0, pal);
        if ((tex0 >> 51) & 0xF)
        {
            uint16_t p16[256];
            for (uint32_t i = 0; i < count; i++)
                p16[i] = uint16_t(pal[i]);
            n.palette = XXH3_64bits(p16, count * 2);
        }
        else
            n.palette = XXH3_64bits(pal, count * 4);
    }
    return n;
}

std::string Text(const Name& n, bool indexed)
{
    char b[96];
    int k = snprintf(b, sizeof b, "%llx", (unsigned long long)n.texels);
    if (indexed)
        k += snprintf(b + k, sizeof b - k, "-%llx", (unsigned long long)n.palette);
    if (n.region)
        k += snprintf(b + k, sizeof b - k, "-r%ux%u", n.region >> 16, n.region & 0xFFFF);
    snprintf(b + k, sizeof b - k, "-%08x", n.format);
    return b;
}
}

namespace hal
{
void PackStart(const std::filesystem::path& dir)
{
    std::error_code ec;
    if (std::filesystem::is_directory(dir, ec))
        std::thread(Scan, dir).detach();
    else if (getenv("GT4_PACK_NAMES"))
        g_on = true;
}
bool PackOn() { return g_on.load(std::memory_order_acquire); }
int PackCount() { return PackOn() ? int(g_files.size()) : 0; }
std::filesystem::path PackFile(int picture) { return g_files[size_t(picture)]; }

int PackFind(const uint8_t* mem, const GsClut& clut, uint64_t tex0, uint64_t clamp, uint64_t texHash)
{
    if ((clamp & 3) == 3 || (clamp & 12) == 12) // REGION_REPEAT: a small tile out of the texture, not handled
        return -1;
    const Part p = PartOf(tex0, clamp);
    const uint64_t key = Key(texHash, p);
    if (const auto it = g_found.find(key); it != g_found.end())
        return it->second;
    const auto n = NameOf(mem, clut, tex0, p);
    int picture = -1;
    if (n)
        if (const auto it = g_index.find(*n); it != g_index.end())
            picture = it->second * 4 + (p.u ? 1 : 0) + (p.v ? 2 : 0);
    // GT4_PACK_NAMES=1: every texture drawn, by PCSX2's name for it (to check them against its dumps)
    static const bool names = getenv("GT4_PACK_NAMES") != nullptr;
    if (names && n)
        Log("texname: %s%s", Text(*n, PsmIndexed(uint32_t(tex0 >> 20) & 0x3F)).c_str(), picture >= 0 ? " replaced" : "");
    if (g_found.size() > 200000)
        g_found.clear();
    g_found[key] = picture;
    return picture;
}
}
