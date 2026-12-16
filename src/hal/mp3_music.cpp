// Your own songs in the World Map Jukebox. The mp3 files in the "mp3" folder (GT4_MP3_DIR for test runs) are read
// once, at start, sorted by file name. When the game loads its song table the Library gains one entry per file
// (src/game/override/engine/unit_00457510/func_0045FDF8.cpp): the title, artist and genre come from the file's tags
// (ID3v2, else ID3v1, else the file name, "Artist - Title"), as plain ASCII as the game's font has no more.
// Each entry's file is "mp3:<file name>": the game keys its playlists by a hash of that name, so a song keeps its
// place in a saved playlist while its file keeps its name.
//
// To play one, the game is given a stand-in to open, bgm/us/demo_j01.ads, a track no song table names
// (func_0045FFF8.cpp), and the song is armed here; the stream server (src/hal/iop_bgm.cpp) plays the armed song
// in place of the stand-in's next play (a play nobody armed stays the track itself), decoded by Windows Media Foundation as it goes.
#include "hal/game_abi.h"
#include "hal/low_memory.h"
#include <map>
#include "hal/mp3_music.h"

#include <algorithm>
#include <cstdlib>
#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>

#include "host/log.h"

namespace
{
struct Song
{
    std::filesystem::path file;
    std::string name, title, artist, genre; // name: "mp3:<file name>"
};
std::vector<Song> g_songs;
std::atomic<int> g_armed{ -1 };

// Text for the game's font: ASCII, accents dropped.
void Put(std::string& out, uint32_t c)
{
    static const char* const kLatin1 = // 0xC0 .. 0xFF
        "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
    if (c == '\t' || c == '\n' || c == '\r')
        c = ' ';
    if (c >= 0x20 && c < 0x7F)
        out += char(c);
    else if (c == 0xDF)
        out += "ss";
    else if (c >= 0xC0 && c <= 0xFF)
        out += kLatin1[c - 0xC0];
    else if (c == 0x2018 || c == 0x2019)
        out += '\'';
    else if (c == 0x201C || c == 0x201D)
        out += '"';
    else if (c == 0x2013 || c == 0x2014)
        out += '-';
    else if (c >= 0x80)
        out += '?';
}

std::string Trim(std::string s)
{
    while (!s.empty() && s.back() == ' ')
        s.pop_back();
    size_t i = 0;
    while (i < s.size() && s[i] == ' ')
        i++;
    return s.substr(i);
}

std::string FromUtf8(const uint8_t* p, size_t n)
{
    std::string out;
    for (size_t i = 0; i < n && p[i];)
    {
        uint32_t c = p[i++];
        int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        if (more)
            c &= 0x3F >> more;
        while (more-- && i < n)
            c = c << 6 | (p[i++] & 0x3F);
        Put(out, c);
    }
    return Trim(out);
}

std::string FromLatin1(const uint8_t* p, size_t n)
{
    std::string out;
    for (size_t i = 0; i < n && p[i]; i++)
        Put(out, p[i]);
    return Trim(out);
}

std::string FromUtf16(const uint8_t* p, size_t n, bool big)
{
    std::string out;
    for (size_t i = 0; i + 1 < n; i += 2)
    {
        uint32_t c = big ? p[i] << 8 | p[i + 1] : p[i + 1] << 8 | p[i];
        if (c == 0)
            break;
        if (c >= 0xD800 && c < 0xDC00 && i + 3 < n)
            c = 0x10000; // a surrogate pair: one character the font hasn't
        if (c == 0xFEFF || (c >= 0xDC00 && c < 0xE000))
            continue;
        Put(out, c);
    }
    return Trim(out);
}

// An ID3 text frame: encoding byte, then the text.
std::string Text(const uint8_t* p, size_t n)
{
    if (n < 1)
        return {};
    const uint8_t enc = p[0];
    p++, n--;
    if (enc == 1)
    {
        const bool big = n >= 2 && p[0] == 0xFE && p[1] == 0xFF;
        return n >= 2 && (p[0] == 0xFF || p[0] == 0xFE) ? FromUtf16(p + 2, n - 2, big) : FromUtf16(p, n, false);
    }
    if (enc == 2)
        return FromUtf16(p, n, true);
    if (enc == 3)
        return FromUtf8(p, n);
    return FromLatin1(p, n);
}

std::vector<uint8_t> ReadBytes(const std::filesystem::path& file, uint64_t at, uint32_t bytes, uint64_t* size = nullptr)
{
    std::vector<uint8_t> d;
    HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return d;
    LARGE_INTEGER s{}, pos{};
    GetFileSizeEx(h, &s);
    if (size)
        *size = uint64_t(s.QuadPart);
    pos.QuadPart = LONGLONG(at);
    if (at < uint64_t(s.QuadPart) && SetFilePointerEx(h, pos, nullptr, FILE_BEGIN))
    {
        d.resize(size_t(std::min<uint64_t>(bytes, uint64_t(s.QuadPart) - at)));
        DWORD got = 0;
        if (!ReadFile(h, d.data(), DWORD(d.size()), &got, nullptr))
            got = 0;
        d.resize(got);
    }
    CloseHandle(h);
    return d;
}

// A genre written "(17)" or "(17)Rock": the words when there are any, else the number's name for the usual few.
std::string Genre(std::string g)
{
    static const char* const kNames[] = { "Blues", "Classic Rock", "Country", "Dance", "Disco", "Funk", "Grunge",
        "Hip-Hop", "Jazz", "Metal", "New Age", "Oldies", "Other", "Pop", "R&B", "Rap", "Reggae", "Rock", "Techno",
        "Industrial", "Alternative", "Ska", "Death Metal", "Pranks", "Soundtrack", "Euro-Techno", "Ambient",
        "Trip-Hop", "Vocal", "Jazz+Funk", "Fusion", "Trance", "Classical", "Instrumental", "Acid", "House", "Game" };
    if (g.size() > 2 && g[0] == '(')
    {
        const size_t close = g.find(')');
        if (close != std::string::npos)
        {
            const std::string rest = Trim(g.substr(close + 1));
            if (!rest.empty())
                return rest;
            const int n = atoi(g.c_str() + 1);
            return n >= 0 && n < int(std::size(kNames)) ? kNames[n] : "";
        }
    }
    if (!g.empty() && g.find_first_not_of("0123456789") == std::string::npos)
    {
        const int n = atoi(g.c_str());
        return n >= 0 && n < int(std::size(kNames)) ? kNames[n] : "";
    }
    return g;
}

void Tags(Song& s)
{
    uint64_t size = 0;
    std::vector<uint8_t> h = ReadBytes(s.file, 0, 10, &size);
    if (h.size() == 10 && !memcmp(h.data(), "ID3", 3) && h[3] >= 2 && h[3] <= 4)
    {
        const uint32_t tagBytes = (h[6] & 0x7F) << 21 | (h[7] & 0x7F) << 14 | (h[8] & 0x7F) << 7 | (h[9] & 0x7F);
        const std::vector<uint8_t> t = ReadBytes(s.file, 10, std::min<uint32_t>(tagBytes, 4u << 20));
        const int v = h[3];
        size_t i = 0;
        if ((h[5] & 0x40) && v == 3 && t.size() >= 4) // extended header
            i = 4 + (t[0] << 24 | t[1] << 16 | t[2] << 8 | t[3]);
        else if ((h[5] & 0x40) && v == 4 && t.size() >= 4)
            i = (t[0] & 0x7F) << 21 | (t[1] & 0x7F) << 14 | (t[2] & 0x7F) << 7 | (t[3] & 0x7F);
        const size_t head = v == 2 ? 6 : 10;
        while (i + head <= t.size() && t[i])
        {
            std::string id(reinterpret_cast<const char*>(&t[i]), v == 2 ? 3 : 4);
            size_t n = v == 2 ? (t[i + 3] << 16 | t[i + 4] << 8 | t[i + 5])
                : v == 4 ? ((t[i + 4] & 0x7F) << 21 | (t[i + 5] & 0x7F) << 14 | (t[i + 6] & 0x7F) << 7 | (t[i + 7] & 0x7F))
                         : (size_t(t[i + 4]) << 24 | t[i + 5] << 16 | t[i + 6] << 8 | t[i + 7]);
            i += head;
            if (n > t.size() - i)
                break;
            const uint8_t* p = &t[i];
            if ((id == "TIT2" || id == "TT2") && s.title.empty())
                s.title = Text(p, n);
            else if ((id == "TPE1" || id == "TP1") && s.artist.empty())
                s.artist = Text(p, n);
            else if ((id == "TCON" || id == "TCO") && s.genre.empty())
                s.genre = Genre(Text(p, n));
            i += n;
        }
    }
    if ((s.title.empty() || s.artist.empty()) && size >= 128)
    {
        const std::vector<uint8_t> t = ReadBytes(s.file, size - 128, 128);
        if (t.size() == 128 && !memcmp(t.data(), "TAG", 3))
        {
            if (s.title.empty())
                s.title = FromLatin1(&t[3], 30);
            if (s.artist.empty())
                s.artist = FromLatin1(&t[33], 30);
            if (s.genre.empty() && t[127] != 0xFF)
                s.genre = Genre(std::to_string(t[127]));
        }
    }
    if (s.title.empty())
    {
        std::string stem;
        for (const wchar_t c : s.file.stem().wstring())
            Put(stem, uint32_t(c));
        const size_t dash = stem.find(" - ");
        if (dash != std::string::npos && s.artist.empty())
            s.artist = Trim(stem.substr(0, dash)), s.title = Trim(stem.substr(dash + 3));
        else
            s.title = Trim(stem);
    }
    if (s.artist.empty())
        s.artist = "Unknown artist";
    if (s.genre.empty())
        s.genre = "mp3";
}

// Media Foundation, per decoding thread.
struct MfUse
{
    bool ok = false;
    MfUse()
    {
        static thread_local bool started = false; // host code: one COM/MF start per thread
        if (!started)
        {
            const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            started = (SUCCEEDED(co) || co == RPC_E_CHANGED_MODE) && SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE));
        }
        ok = started;
    }
};

class MfStream final : public hal::Mp3Stream
{
public:
    IMFSourceReader* reader = nullptr;
    uint32_t rate = 44100, channels = 2;
    uint64_t frames = 0;
    std::vector<int16_t> left; // decoded and not yet read
    size_t leftAt = 0;
    bool end = false;

    ~MfStream() override
    {
        if (reader)
            reader->Release();
    }
    uint32_t Rate() const override { return rate; }
    uint64_t Frames() const override { return frames; }

    bool Rewind() override
    {
        PROPVARIANT p;
        PropVariantInit(&p);
        p.vt = VT_I8;
        p.hVal.QuadPart = 0;
        const bool ok = SUCCEEDED(reader->SetCurrentPosition(GUID_NULL, p));
        left.clear(), leftAt = 0, end = !ok;
        return ok;
    }

    uint32_t Read(int16_t* out, uint32_t want) override
    {
        uint32_t got = 0;
        while (got < want)
        {
            if (leftAt < left.size())
            {
                const size_t n = std::min<size_t>(want - got, (left.size() - leftAt) / channels);
                for (size_t i = 0; i < n; i++)
                {
                    const int16_t* f = &left[leftAt + i * channels];
                    out[(got + i) * 2] = f[0];
                    out[(got + i) * 2 + 1] = channels > 1 ? f[1] : f[0];
                }
                leftAt += n * channels, got += uint32_t(n);
                continue;
            }
            if (end)
                break;
            left.clear(), leftAt = 0;
            DWORD flags = 0;
            IMFSample* sample = nullptr;
            if (FAILED(reader->ReadSample(MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, nullptr, &flags, nullptr, &sample)) ||
                (flags & (MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_ERROR)))
                end = true;
            if (!sample)
                continue;
            IMFMediaBuffer* buffer = nullptr;
            if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buffer)))
            {
                BYTE* p = nullptr;
                DWORD bytes = 0;
                if (SUCCEEDED(buffer->Lock(&p, nullptr, &bytes)))
                {
                    left.assign(reinterpret_cast<const int16_t*>(p), reinterpret_cast<const int16_t*>(p) + bytes / 2);
                    buffer->Unlock();
                }
                buffer->Release();
            }
            sample->Release();
        }
        return got;
    }
};
}

void hal::Mp3Start(const std::filesystem::path& dir)
{
    std::error_code ec;
    std::vector<std::filesystem::path> files;
    for (std::filesystem::directory_iterator i(dir, ec), end; !ec && i != end; i.increment(ec))
    {
        std::wstring ext = i->path().extension().wstring();
        for (wchar_t& c : ext)
            c = c >= L'A' && c <= L'Z' ? wchar_t(c + 32) : c;
        if (ext == L".mp3" && i->is_regular_file(ec))
            files.push_back(i->path());
    }
    std::sort(files.begin(), files.end());
    constexpr size_t kMost = 63; // a Jukebox list holds 128 songs, 65 of them the game's
    if (files.size() > kMost)
    {
        Log("mp3: %zu files in %s, the Library takes the first %zu", files.size(), dir.u8string().c_str(), kMost);
        files.resize(kMost);
    }
    for (const auto& f : files)
    {
        Song s;
        s.file = f;
        const std::u8string u = f.filename().u8string();
        s.name = "mp3:" + std::string(u.begin(), u.end());
        Tags(s);
        Log("mp3: %s: \"%s\" / %s (%s)", s.name.c_str() + 4, s.title.c_str(), s.artist.c_str(), s.genre.c_str());
        g_songs.push_back(std::move(s));
    }
    if (!files.empty())
        Log("mp3: %zu song(s) for the Jukebox", files.size());
}

int hal::Mp3Take() { return g_armed.exchange(-1); }

const char* hal::Mp3StandIn() { return "bgm/us/demo_j01.ads"; }

std::unique_ptr<hal::Mp3Stream> hal::Mp3Stream::Open(int song)
{
    if (song < 0 || size_t(song) >= g_songs.size())
        return nullptr;
    MfUse mf;
    if (!mf.ok)
    {
        LOG_ONCE("mp3: Media Foundation could not start");
        return nullptr;
    }
    auto s = std::make_unique<MfStream>();
    if (FAILED(MFCreateSourceReaderFromURL(g_songs[size_t(song)].file.c_str(), nullptr, &s->reader)))
    {
        Log("mp3: %s could not be opened", g_songs[size_t(song)].name.c_str() + 4);
        return nullptr;
    }
    s->reader->SetStreamSelection(DWORD(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    s->reader->SetStreamSelection(DWORD(MF_SOURCE_READER_FIRST_AUDIO_STREAM), TRUE);
    IMFMediaType* type = nullptr;
    bool ok = SUCCEEDED(MFCreateMediaType(&type));
    if (ok)
    {
        type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        type->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
        type->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        ok = SUCCEEDED(s->reader->SetCurrentMediaType(DWORD(MF_SOURCE_READER_FIRST_AUDIO_STREAM), nullptr, type));
        type->Release();
    }
    IMFMediaType* now = nullptr;
    if (ok && SUCCEEDED(s->reader->GetCurrentMediaType(DWORD(MF_SOURCE_READER_FIRST_AUDIO_STREAM), &now)))
    {
        UINT32 v = 0;
        if (SUCCEEDED(now->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &v)) && v >= 8000 && v <= 192000)
            s->rate = v;
        if (SUCCEEDED(now->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &v)) && v >= 1 && v <= 8)
            s->channels = v;
        UINT32 bits = 0;
        ok = SUCCEEDED(now->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &bits)) && bits == 16;
        now->Release();
    }
    if (!ok)
    {
        Log("mp3: %s: no 16-bit sound from the decoder", g_songs[size_t(song)].name.c_str() + 4);
        return nullptr;
    }
    PROPVARIANT d;
    PropVariantInit(&d);
    if (SUCCEEDED(s->reader->GetPresentationAttribute(DWORD(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &d)))
    {
        s->frames = d.uhVal.QuadPart * s->rate / 10000000;
        PropVariantClear(&d);
    }
    return s;
}

// The game's side (func_0045FDF8.cpp, func_0045FFF8.cpp).
extern "C" int GT4_GAME_ABI gt4_mp3_count(void) { return int(g_songs.size()); }

// a text where the game can point at it: the 64-bit build's own strings can lie above its 2 GB (low_memory.h)
static const char* Low(const std::string& s)
{
#if GT4_X64
    static std::map<std::string, const char*> kept;
    const char*& p = kept[s];
    if (!p)
        if (void* m = hal::LowAlloc(s.size() + 1))
            p = static_cast<const char*>(memcpy(m, s.c_str(), s.size() + 1));
    return p ? p : "";
#else
    return s.c_str();
#endif
}

// field: 0 id, 1 file ("mp3:<file name>"), 2 title, 3 artist, 4 genre
extern "C" const char* GT4_GAME_ABI gt4_mp3_text(int song, int field)
{
    if (song < 0 || size_t(song) >= g_songs.size())
        return "";
    const Song& s = g_songs[size_t(song)];
    switch (field)
    {
    case 0:
    case 1:
        return Low(s.name);
    case 2:
        return Low(s.title);
    case 3:
        return Low(s.artist);
    default:
        return Low(s.genre);
    }
}

// The game is about to open the stand-in for this file: the stream server plays the song instead. 0 if unknown.
extern "C" int GT4_GAME_ABI gt4_mp3_arm(const char* file)
{
    for (size_t i = 0; i < g_songs.size(); i++)
        if (g_songs[i].name == file)
        {
            g_armed = int(i);
            Log("mp3: playing %s", file + 4);
            return 1;
        }
    return 0;
}
