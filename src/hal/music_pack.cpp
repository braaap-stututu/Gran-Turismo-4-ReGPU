// Extra songs for the menu pages. The game loads one .sqt (songs) and one .ins (instruments) per
// page and steps to the page's next song each time the page opens. A second pair in the "music"
// folder shares the openings. Several extra songs take turns with the game's: the game's song, the
// extra one, the game's next song ... A single extra song (Home) or the game's is picked at random.
// The page loader (src/game/override/engine/unit_00457510/GTSOUNDINSTRUMENTJAM__structor_0.cpp)
// asks here; the two banks are never in sound RAM together, so each can be as big as the page allows.
//
// MIDI files in the "midi" folder play too, on every other opening. One lying loose there can play on
// any page, one in a folder named after a page (midi/home) only on that. They are made into the game's
// own form (src/hal/midi_song.cpp) by a thread, one ahead for each folder: the folder is looked at
// again for each, so files can come and go while the game runs.
#include "hal/music_pack.h"

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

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

// ---- MIDI files

struct Folder
{
    std::filesystem::path path;
    std::vector<std::filesystem::path> left; // still to play, in this order, before any plays again
    std::filesystem::path last;
    bool ready = false; // song is the next one
    std::string name;
    hal::GameSong song;
};
std::mutex g_midiLock; // ready, name and song of each folder
std::condition_variable g_midiTaken;
std::map<std::string, Folder> g_midi; // by page, "" for the loose files; set up before the thread starts
std::map<std::string, bool> g_midiLast; // page -> its last opening had one
hal::GameSong g_midiPlaying;

constexpr const char* kPages[] = { "", "home", "map", "arcade", "hall", "license", "mission", "powerspeed", "race", "gtauto", "replaytheater" };

std::string Utf8(const std::filesystem::path& p)
{
    const std::u8string s = p.filename().u8string();
    return std::string(s.begin(), s.end());
}

// The General MIDI instruments: gm.dls in the midi folder, or Windows' own
std::vector<uint8_t> Instruments(const std::filesystem::path& dir)
{
    std::vector<uint8_t> d = ReadAll(dir / "gm.dls");
    wchar_t windows[MAX_PATH] = L"";
    GetWindowsDirectoryW(windows, MAX_PATH);
    for (const wchar_t* sub : { L"System32", L"Sysnative" })
        if (d.empty())
            d = ReadAll(std::filesystem::path(windows) / sub / L"drivers" / L"gm.dls");
    return d;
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
    std::minstd_rand rng{ uint32_t(GetTickCount64()) };
    std::set<std::filesystem::path> bad;
    for (;;)
    {
        for (auto& [page, f] : g_midi)
        {
            {
                std::lock_guard lock(g_midiLock);
                if (f.ready)
                    continue;
            }
            std::vector<std::filesystem::path> files = MidiFiles(f.path);
            std::erase_if(files, [&](const auto& p) { return bad.contains(p); });
            std::erase_if(f.left, [&](const auto& p) { return std::find(files.begin(), files.end(), p) == files.end(); });
            while (!files.empty())
            {
                if (f.left.empty())
                {
                    f.left = files;
                    std::shuffle(f.left.begin(), f.left.end(), rng);
                    if (f.left.size() > 1 && f.left.back() == f.last)
                        std::swap(f.left.front(), f.left.back());
                }
                const std::filesystem::path file = f.left.back();
                f.left.pop_back();
                Pack made;
                hal::GameSong song;
                std::string note;
                const std::vector<uint8_t> instruments = Instruments(dir);
                if (instruments.empty())
                {
                    Log("music: no MIDI songs: Windows' gm.dls is missing (one in the midi folder does as well)");
                    return;
                }
                bool ok = hal::MakeMidiSong(ReadAll(file), instruments, kMaxSqt, song, note);
                if (ok)
                {
                    made.sqt = std::move(song.sqt), made.ins = std::move(song.ins);
                    if (const char* why = Problem(made))
                        ok = false, note = why;
                }
                if (!ok)
                {
                    Log("music: %s skipped: %s", Utf8(file).c_str(), note.c_str());
                    bad.insert(file);
                    std::erase(files, file);
                    continue;
                }
                Log("music: %s is ready%s%s", Utf8(file).c_str(), note.empty() ? "" : ": ", note.c_str());
                f.last = file;
                std::lock_guard lock(g_midiLock);
                f.name = Utf8(file);
                f.song = { std::move(made.sqt), std::move(made.ins) };
                f.ready = true;
                break;
            }
        }
        std::unique_lock lock(g_midiLock);
        g_midiTaken.wait(lock);
    }
}

// The page's opening goes to a MIDI file when the last one didn't: puts it in g_midiPlaying
bool TakeMidi(const char* page)
{
    if (g_midi.empty())
        return false;
    bool& last = g_midiLast[page];
    if (last)
    {
        last = false;
        return false;
    }
    std::lock_guard lock(g_midiLock);
    static bool loose = false; // the page's own files and the loose ones take turns
    Folder* own = g_midi.contains(page) ? &g_midi[page] : nullptr;
    Folder* any = &g_midi[""];
    Folder* f = own && own->ready && (!any->ready || !(loose = !loose)) ? own : any;
    g_midiTaken.notify_one(); // even with nothing ready: there may be files by now
    if (!f->ready)
        return false;
    Log("music: %s page: %s", page, f->name.c_str());
    g_midiPlaying = std::move(f->song);
    f->ready = false;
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
        if (const char* why = Problem(p))
            Log("music: %s skipped: %s", p.page.c_str(), why);
        else
            Log("music: %u extra song(s) for the %s page", U32(p.sqt, 4) + 1, p.page.c_str()), g_packs.push_back(std::move(p));
    }
#ifndef GT4_SPECII // its pages don't ask here
    const char* e = getenv("GT4_MIDI_DIR");
    const std::filesystem::path midi = e && *e ? std::filesystem::path(e) : dir.parent_path() / "midi";
    for (const char* page : kPages)
        g_midi[page].path = *page ? midi / page : midi;
    std::thread(MidiThread, midi).detach();
#endif
}

// The page is opening: 1 when the extra songs take this opening, 2 when a MIDI file does, with the
// song file copied to sqt.
extern "C" int gt4_music_extra(const char* page, void* sqt)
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
extern "C" int gt4_music_extra_bank(const char* page, void* dst, unsigned spuAddr)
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
