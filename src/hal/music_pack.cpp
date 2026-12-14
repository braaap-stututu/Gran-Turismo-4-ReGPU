// Extra songs for the menu pages. The game loads one .sqt (songs) and one .ins (instruments) per
// page and steps to the page's next song each time the page opens. A second pair in the "music"
// folder shares the openings. Several extra songs take turns with the game's: the game's song, the
// extra one, the game's next song ... A single extra song (Home) or the game's is picked at random.
// The page loader (src/game/override/engine/unit_00457510/GTSOUNDINSTRUMENTJAM__structor_0.cpp)
// asks here; the two banks are never in sound RAM together, so each can be as big as the page allows.
#include "hal/music_pack.h"

#include <cstdint>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "hal/spu2.h"
#include "host/log.h"

namespace
{
constexpr uint32_t kMaxSqt = 0x30000;   // the game's song buffer (func_00461150)
constexpr uint32_t kMaxHeader = 0x2800; // and its buffer for the bank's tables
constexpr uint32_t kMaxSamples = 0x118000; // from 0xAC000 in sound RAM, clear of the reverb work areas

struct Pack
{
    std::string page;
    std::vector<uint8_t> sqt, ins;
    bool next = false; // the page's next opening plays the extra song
    bool last = false; // what the last opening played, and how many times running
    int run = 0;
};
std::vector<Pack> g_packs;

uint32_t U32(const std::vector<uint8_t>& d, size_t off)
{
    uint32_t v;
    memcpy(&v, d.data() + off, 4);
    return v;
}

std::vector<uint8_t> ReadAll(const std::filesystem::path& p)
{
    std::vector<uint8_t> d;
    const HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return d;
    LARGE_INTEGER n{};
    if (GetFileSizeEx(h, &n) && n.QuadPart > 0 && n.QuadPart < 0x400000)
    {
        d.resize(size_t(n.QuadPart));
        DWORD got = 0;
        if (!ReadFile(h, d.data(), DWORD(d.size()), &got, nullptr) || got != d.size())
            d.clear();
    }
    CloseHandle(h);
    return d;
}

const char* Problem(const Pack& p)
{
    if (p.ins.size() < 0x40 || memcmp(p.ins.data(), "INST", 4))
        return "its .ins is missing or not an instrument bank";
    const uint32_t head = U32(p.ins, 8), samples = U32(p.ins, 0x10);
    if (head < 0x40 || head > kMaxHeader || U32(p.ins, 0x14) != head || samples > kMaxSamples || uint64_t(head) + samples > p.ins.size())
        return "its .ins is too big or cut short";
    if (p.sqt.size() < 16 || memcmp(p.sqt.data(), "Ssqt", 4))
        return "its .sqt is not a song file";
    if (p.sqt.size() > kMaxSqt)
        return "its .sqt is too big";
    const uint32_t last = U32(p.sqt, 4);
    if (last > 255 || 12 + 4 * size_t(last) > p.sqt.size())
        return "its .sqt is cut short";
    for (uint32_t i = 0; i <= last; i++)
        if (const uint32_t at = U32(p.sqt, 8 + 4 * i); at > p.sqt.size() - 8 || memcmp(p.sqt.data() + at, "Sssq", 4))
            return "its .sqt is damaged";
    return nullptr;
}

Pack* Find(const char* page)
{
    for (Pack& p : g_packs)
        if (p.page == page)
            return &p;
    return nullptr;
}
}

void hal::MusicPackStart(const std::filesystem::path& dir)
{
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(dir, ec))
    {
        if (e.path().extension() != L".sqt")
            continue;
        Pack p;
        for (const wchar_t c : e.path().stem().wstring())
            p.page += c < 128 ? char(c) : '?';
        p.sqt = ReadAll(e.path());
        p.ins = ReadAll(std::filesystem::path(e.path()).replace_extension(L".ins"));
        if (const char* why = Problem(p))
            Log("music: %s skipped: %s", p.page.c_str(), why);
        else
            Log("music: %u extra song(s) for the %s page", U32(p.sqt, 4) + 1, p.page.c_str()), g_packs.push_back(std::move(p));
    }
}

// The page is opening: 1 when the extra songs take this opening, with the song file copied to sqt.
extern "C" int gt4_music_extra(const char* page, void* sqt)
{
    Pack* p = Find(page);
    if (!p)
    {
        Log("music: %s page", page);
        return 0;
    }
    bool extra = p->next;
    p->next = !extra;
    if (U32(p->sqt, 4) == 0)
    {
        // a coin toss, but never the same song more than three times running
        static std::minstd_rand rng{ uint32_t(GetTickCount64()) };
        extra = p->run >= 3 ? !p->last : (rng() >> 8 & 1) != 0;
        p->run = extra == p->last ? p->run + 1 : 1;
        p->last = extra;
    }
    Log("music: %s page: %s", page, extra ? "extra song" : "the game's song");
    if (extra)
        memcpy(sqt, p->sqt.data(), p->sqt.size());
    return extra;
}

// The size of the extra bank's tables; with dst, copies them there and the samples to sound RAM.
extern "C" int gt4_music_extra_bank(const char* page, void* dst, unsigned spuAddr)
{
    Pack* p = Find(page);
    if (!p)
        return 0;
    const uint32_t head = U32(p->ins, 8);
    if (dst)
    {
        memcpy(dst, p->ins.data(), head);
        hal::spu2::WriteRam(spuAddr, p->ins.data() + head, U32(p->ins, 0x10));
    }
    return int(head);
}
