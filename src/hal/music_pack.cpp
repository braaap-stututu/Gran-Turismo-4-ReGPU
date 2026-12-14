// Extra songs for the menu pages. The game loads one .sqt (songs) and one .ins (instruments) per
// page and steps to the page's next song each time the page opens. A second pair in the "music"
// folder shares the openings. Several extra songs take turns with the game's: the game's song, the
// extra one, the game's next song ... A single extra song (Home) or the game's is picked at random.
// The page loader (src/game/override/engine/unit_00457510/GTSOUNDINSTRUMENTJAM__structor_0.cpp)
// asks here; the two banks are never in sound RAM together, so each can be as big as the page allows.
//
// MIDI files in the "midi" folder play too, on every other opening of the World Map and no other page.
// They are made into the game's own form, on its own instruments (src/hal/midi_song.cpp), by a thread, one ahead: the folder is
// looked at again for each, so files can come and go while the game runs.
#include "hal/game_abi.h"
#include "hal/music_pack.h"

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "hal/disc_volume.h"
#include "hal/iop.h"
#include "hal/midi_song.h"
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

const char* Problem(const std::vector<uint8_t>& sqt, const std::vector<uint8_t>& ins)
{
    if (ins.size() < 0x40 || memcmp(ins.data(), "INST", 4))
        return "its .ins is missing or not an instrument bank";
    const uint32_t head = U32(ins, 8), samples = U32(ins, 0x10);
    if (head < 0x40 || head > kMaxHeader || U32(ins, 0x14) != head || samples > kMaxSamples || uint64_t(head) + samples > ins.size())
        return "its .ins is too big or cut short";
    if (sqt.size() < 16 || memcmp(sqt.data(), "Ssqt", 4))
        return "its .sqt is not a song file";
    if (sqt.size() > kMaxSqt)
        return "its .sqt is too big";
    const uint32_t last = U32(sqt, 4);
    if (last > 255 || 12 + 4 * size_t(last) > sqt.size())
        return "its .sqt is cut short";
    for (uint32_t i = 0; i <= last; i++)
        if (const uint32_t at = U32(sqt, 8 + 4 * i); at > sqt.size() - 8 || memcmp(sqt.data() + at, "Sssq", 4))
            return "its .sqt is damaged";
    return nullptr;
}

// ---- MIDI files

constexpr const char* kMidiPage = "map"; // the World Map

std::mutex g_midiLock; // the four below
std::condition_variable g_midiTaken;
bool g_midiAsked = false; // the page opened since the thread last looked at the folder
bool g_midiReady = false; // the next song, and the file it is from
std::string g_midiName;
hal::GameSong g_midiNext;
hal::GameSong g_midiPlaying;

std::string Utf8(const std::filesystem::path& p)
{
    const std::u8string s = p.filename().u8string();
    return std::string(s.begin(), s.end());
}

// The game's own instruments, read again for each song: they are 10 MB. False when they are not on the disc.
bool Instruments(hal::GameBanks& banks)
{
    for (size_t i = 0; i < banks.size(); i++)
        if ((banks[i] = hal::DiscVolumeFile(hal::GameBankPath(i))).empty())
            return false;
    return true;
}

std::vector<std::filesystem::path> MidiFiles(const std::filesystem::path& dir)
{
    std::vector<std::filesystem::path> files;
    std::error_code ec;
    for (std::filesystem::directory_iterator i(dir, ec), end; !ec && i != end; i.increment(ec))
    {
        std::wstring ext = i->path().extension().wstring();
        for (wchar_t& c : ext)
            c = c >= L'A' && c <= L'Z' ? wchar_t(c + 32) : c;
        if (ext == L".mid" || ext == L".midi" || ext == L".rmi")
            files.push_back(i->path());
    }
    return files;
}

void MidiThread(std::filesystem::path dir)
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    uint64_t at, size;
    while (!hal::DiscLocate("GT4.VOL", 0, 0, at, size)) // the game may still be starting
        Sleep(250);
    std::minstd_rand rng{ uint32_t(GetTickCount64()) };
    std::set<std::filesystem::path> bad;
    std::vector<std::filesystem::path> left; // still to play, the last first, before any plays again
    std::filesystem::path last;
    for (;;)
    {
        std::vector<std::filesystem::path> files = MidiFiles(dir);
        std::erase_if(files, [&](const auto& p) { return bad.contains(p); });
        std::erase_if(left, [&](const auto& p) { return std::find(files.begin(), files.end(), p) == files.end(); });
        while (!files.empty())
        {
            if (left.empty())
            {
                left = files;
                std::shuffle(left.begin(), left.end(), rng);
                if (left.size() > 1 && left.back() == last)
                    std::swap(left.front(), left.back());
            }
            const std::filesystem::path file = left.back();
            left.pop_back();
            hal::GameBanks instruments;
            if (!Instruments(instruments))
            {
                Log("music: no MIDI songs: the game's instruments could not be read from the disc");
                return;
            }
            hal::GameSong song;
            std::string note;
            bool ok = hal::MakeMidiSong(ReadAll(file), instruments, kMaxSqt, song, note);
            if (ok)
                if (const char* why = Problem(song.sqt, song.ins))
                    ok = false, note = why;
            if (!ok)
            {
                Log("music: %s skipped: %s", Utf8(file).c_str(), note.c_str());
                bad.insert(file);
                std::erase(files, file);
                continue;
            }
            Log("music: %s is ready%s%s", Utf8(file).c_str(), note.empty() ? "" : ": ", note.c_str());
            last = file;
            std::lock_guard lock(g_midiLock);
            g_midiName = Utf8(file);
            g_midiNext = std::move(song);
            g_midiReady = true;
            break;
        }
        std::unique_lock lock(g_midiLock);
        g_midiTaken.wait(lock, [] { return g_midiAsked && !g_midiReady; });
        g_midiAsked = false;
    }
}

// The page's opening goes to a MIDI file when the last one didn't: puts it in g_midiPlaying
bool TakeMidi(const char* page)
{
    static bool last = false;
    if (strcmp(page, kMidiPage))
        return false;
    if (last)
        return last = false;
    std::lock_guard lock(g_midiLock);
    g_midiAsked = true; // even with nothing ready: there may be files by now
    g_midiTaken.notify_one();
    if (!g_midiReady)
        return false;
    Log("music: %s page: %s", page, g_midiName.c_str());
    g_midiPlaying = std::move(g_midiNext);
    g_midiReady = false;
    return last = true;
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
        if (const char* why = Problem(p.sqt, p.ins))
            Log("music: %s skipped: %s", p.page.c_str(), why);
        else
            Log("music: %u extra song(s) for the %s page", U32(p.sqt, 4) + 1, p.page.c_str()), g_packs.push_back(std::move(p));
    }
#ifndef GT4_SPECII // its pages don't ask here
    const char* e = getenv("GT4_MIDI_DIR");
    const std::filesystem::path midi = e && *e ? std::filesystem::path(e) : dir.parent_path() / "midi";
    std::thread(MidiThread, midi).detach();
#endif
}

// The page is opening: 1 when the extra songs take this opening, 2 when a MIDI file does, with the
// song file copied to sqt.
extern "C" int GT4_GAME_ABI gt4_music_extra(const char* page, void* sqt)
{
    g_midiPlaying = {};
    if (TakeMidi(page))
    {
        memcpy(sqt, g_midiPlaying.sqt.data(), g_midiPlaying.sqt.size());
        return 2;
    }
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

// The size of the bank's tables for the song gt4_music_extra gave; with dst, copies them there and the samples to sound RAM.
extern "C" int GT4_GAME_ABI gt4_music_extra_bank(const char* page, void* dst, unsigned spuAddr)
{
    const Pack* p = Find(page);
    if (!p && g_midiPlaying.ins.empty())
        return 0;
    const std::vector<uint8_t>& ins = g_midiPlaying.ins.empty() ? p->ins : g_midiPlaying.ins;
    const uint32_t head = U32(ins, 8);
    if (dst)
    {
        memcpy(dst, ins.data(), head);
        hal::spu2::WriteRam(spuAddr, ins.data() + head, U32(ins, 0x10));
    }
    return int(head);
}
