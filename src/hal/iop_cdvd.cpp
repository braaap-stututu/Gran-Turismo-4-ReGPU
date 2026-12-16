// The CD/DVD file server (cdvdfsv on the IOP), natively: libcdvd's RPC servers answered from the
// disc image. Requests are carried out at once (the EE side's later sync calls find them done).
//
// Servers (libcdvd): 0x80000592 init, 0x80000593 S-commands (clock, media mode, ...),
// 0x80000595 N-commands (read), 0x80000596 file search, 0x80000597 disk ready.
#include "hal/game_abi.h"
#include <thread>
#include <memory>
#include <atomic>
#include <windows.h>

#include <cstdio>
#include <algorithm>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "disc/iso9660.h"
#include "hal/disc_volume.h"
#include "hal/iop.h"
#include "hal/spu2.h"
#include "host/log.h"

namespace
{
IsoImage g_iso;
bool g_open = false;
std::mutex g_mutex;

// A guest pointer as a host pointer.
uint8_t* Ee(uint32_t address) { return reinterpret_cast<uint8_t*>(uintptr_t(hal::EeAddress(address))); }

void Dump(const char* what, const void* p, uint32_t n)
{
    char line[256];
    int k = snprintf(line, sizeof line, "%s:", what);
    const uint8_t* b = static_cast<const uint8_t*>(p);
    for (uint32_t i = 0; i < n && i < 48 && k < int(sizeof line) - 4; i++)
        k += snprintf(line + k, sizeof line - k, " %02X", b[i]);
    Log("cdvd:   %s", line);
}

void SetResult(void* recv, uint32_t rsize, uint32_t value)
{
    if (recv && rsize >= 4)
    {
        memset(recv, 0, rsize);
        memcpy(recv, &value, 4);
    }
}

int Init(uint32_t fno, void* send, uint32_t ssize, void* recv, uint32_t rsize)
{
    Log("cdvd: init function %u", fno);
    SetResult(recv, rsize, 1);
    return 0;
}

int SCommand(uint32_t fno, void* send, uint32_t ssize, void* recv, uint32_t rsize)
{
    switch (fno)
    {
    case 0x01: // ReadClock: { result, second, minute, hour, pad, day, month, year } in BCD
    {
        SYSTEMTIME t;
        GetLocalTime(&t);
        auto bcd = [](int v) { return uint8_t(((v / 10) << 4) | (v % 10)); };
        if (recv && rsize >= 12)
        {
            memset(recv, 0, rsize);
            uint8_t* r = static_cast<uint8_t*>(recv);
            r[0] = 1;
            r[4] = 0; // stat
            r[5] = bcd(t.wSecond);
            r[6] = bcd(t.wMinute);
            r[7] = bcd(t.wHour);
            r[9] = bcd(t.wDay);
            r[10] = bcd(t.wMonth);
            r[11] = bcd(t.wYear % 100);
        }
        return 0;
    }
    default:
    {
        static uint32_t seen[64];
        if (fno < 64 && !seen[fno]++)
        {
            Log("cdvd: S-command %02X (send %u, recv %u): answering success", fno, ssize, rsize);
            if (send && ssize)
                Dump("send", send, ssize);
        }
        SetResult(recv, rsize, 1);
        return 0;
    }
    }
}

int NCommand(uint32_t fno, void* send, uint32_t ssize, void* recv, uint32_t rsize)
{
    const uint32_t* s = static_cast<const uint32_t*>(send);
    switch (fno)
    {
    case 0x01: // sceCdRead { lsn, sectors, buf, mode }
    {
        std::lock_guard lock(g_mutex);
        const uint32_t lsn = s[0], sectors = s[1], buf = s[2];
        const bool ok = g_open && g_iso.Read(uint64_t(lsn) * 2048, Ee(buf), size_t(sectors) * 2048);
        static int logged = 0;
        if (logged++ < 40)
            Log("cdvd: read lsn %u, %u sectors -> %08X%s", lsn, sectors, buf, ok ? "" : " (failed)");
        SetResult(recv, rsize, ok ? 1 : 0);
        return 0;
    }
    default:
    {
        static uint32_t seen[64];
        if (fno < 64 && !seen[fno]++)
        {
            Log("cdvd: N-command %02X (send %u, recv %u): answering success", fno, ssize, rsize);
            if (send && ssize)
                Dump("send", send, ssize);
        }
        SetResult(recv, rsize, 1);
        return 0;
    }
    }
}

// sceCdSearchFile: the request holds a sceCdlFILE { lsn, size, name[16], date[8] } to fill, the
// path, and the EE address of the caller's sceCdlFILE.
int SearchFile(uint32_t fno, void* send, uint32_t ssize, void* recv, uint32_t rsize)
{
    uint8_t* s = static_cast<uint8_t*>(send);
    const char* path = reinterpret_cast<const char*>(s + 0x24);
    std::string name(path, strnlen(path, 256));
    std::string clean;
    for (char c : name)
        clean += c == '\\' ? '/' : c;
    while (!clean.empty() && clean[0] == '/')
        clean.erase(0, 1);
    if (const size_t semi = clean.find(';'); semi != std::string::npos)
        clean.resize(semi);
    uint32_t eeFile = 0;
    if (ssize >= 0x24 + 256 + 4)
        memcpy(&eeFile, s + 0x24 + 256, 4);
    std::lock_guard lock(g_mutex);
    auto e = g_open ? g_iso.Find(clean) : std::nullopt;
    Log("cdvd: search \"%s\"%s", name.c_str(), e ? "" : " (not found)");
    if (e)
    {
        uint8_t file[0x24] = {};
        const uint32_t lsn = uint32_t(e->offset / 2048);
        memcpy(file, &lsn, 4);
        memcpy(file + 4, &e->size, 4);
        strncpy(reinterpret_cast<char*>(file + 8), e->name.c_str(), 16);
        memcpy(s, file, sizeof file);
        if (eeFile)
            memcpy(Ee(eeFile), file, sizeof file);
    }
    SetResult(recv, rsize, e ? 1 : 0);
    return 0;
}

int DiskReady(uint32_t fno, void* send, uint32_t ssize, void* recv, uint32_t rsize)
{
    SetResult(recv, rsize, 2); // SCECdComplete: ready
    return 0;
}
}

// ---- fileio (server 0x80000001): open/read/lseek/close on cdrom0: paths, from the disc image.
// Request layouts are those of the SDK's old fileio RPC; anything else is logged once.
namespace
{
struct OpenFile
{
    uint64_t base = 0;
    uint32_t size = 0, pos = 0;
};
OpenFile g_files[32];
bool g_used[32];

std::string DiscPath(const char* p)
{
    std::string s(p, strnlen(p, 256));
    if (const size_t c = s.find(':'); c != std::string::npos)
        s.erase(0, c + 1);
    for (char& ch : s)
        if (ch == '\\')
            ch = '/';
    while (!s.empty() && s[0] == '/')
        s.erase(0, 1);
    if (const size_t semi = s.find(';'); semi != std::string::npos)
        s.resize(semi);
    return s;
}

int FileIo(uint32_t fno, void* send, uint32_t ssize, void* recv, uint32_t rsize)
{
    uint32_t* s = static_cast<uint32_t*>(send);
    std::lock_guard lock(g_mutex);
    int result = -1;
    switch (fno)
    {
    case 0: // open { mode, name[] }
    {
        const std::string path = DiscPath(reinterpret_cast<const char*>(s + 1));
        auto e = g_open ? g_iso.Find(path) : std::nullopt;
        if (e)
            for (int fd = 0; fd < 32; fd++)
                if (!g_used[fd])
                {
                    g_used[fd] = true;
                    g_files[fd] = { e->offset, e->size, 0 };
                    result = fd + 1;
                    break;
                }
        Log("fileio: open \"%s\" -> %d", path.c_str(), result);
        break;
    }
    case 1: // close { fd }
        if (s[0] >= 1 && s[0] <= 32)
            g_used[s[0] - 1] = false, result = 0;
        break;
    case 2: // read { fd, buf, size }
    {
        const uint32_t fd = s[0] - 1;
        if (fd < 32 && g_used[fd])
        {
            OpenFile& f = g_files[fd];
            const uint32_t n = std::min(s[2], f.size - std::min(f.pos, f.size));
            if (g_iso.Read(f.base + f.pos, Ee(s[1]), n))
                f.pos += n, result = int(n);
        }
        break;
    }
    case 4: // lseek { fd, offset, whence }
    {
        const uint32_t fd = s[0] - 1;
        if (fd < 32 && g_used[fd])
        {
            OpenFile& f = g_files[fd];
            const int64_t base = s[2] == 0 ? 0 : s[2] == 1 ? f.pos : f.size;
            f.pos = uint32_t(base + int32_t(s[1]));
            result = int(f.pos);
        }
        break;
    }
    default:
    {
        static uint32_t seen[256];
        if (fno < 256 && !seen[fno]++)
        {
            Log("fileio: function %02X (send %u, recv %u): answering 0", fno, ssize, rsize);
            if (send && ssize)
                Dump("send", send, ssize);
        }
        result = 0;
    }
    }
    SetResult(recv, rsize, uint32_t(result));
    return 0;
}
}

namespace hal
{
void CdvdInit(const wchar_t* disc)
{
    g_open = g_iso.Open(disc);
    RegisterRpcServer(0x80000001, FileIo);
    RegisterRpcServer(0x80000592, Init);
    RegisterRpcServer(0x80000593, SCommand);
    RegisterRpcServer(0x80000595, NCommand);
    RegisterRpcServer(0x80000596, SearchFile);
    RegisterRpcServer(0x80000597, DiskReady);
    Log("cdvd: native server up on the disc image%s", g_open ? "" : " (image did not open)");
    if (g_open)
        DiscModsStart();
}
}

// Direct sector reads for the game's own ISO 9660 reader (0x00548640), which reaches the
// drive through its stream server on the PS2.
extern "C" int GT4_GAME_ABI gt4_cd_read_sectors(void* buf, uint32_t lsn, uint32_t bytes)
{
    std::lock_guard lock(g_mutex);
    return g_open && g_iso.Read(uint64_t(lsn) * 2048, buf, bytes) ? 1 : 0;
}

// For the BGM stream server (src/hal/iop_bgm.cpp), which reads its own streams off the disc.
bool hal::DiscLocate(const char* rawPath, uint32_t sector, uint32_t bytes, uint64_t& base, uint64_t& size)
{
    const std::string path = DiscPath(rawPath);
    std::lock_guard lock(g_mutex);
    if (!g_open)
        return false;
    base = 0, size = uint64_t(1) << 40;
    if (!path.empty())
    {
        auto e = g_iso.Find(path);
        if (!e)
            return false;
        base = e->offset, size = e->size;
    }
    const uint64_t off = uint64_t(sector) * 2048;
    if (off >= size)
        return false;
    base += off, size -= off;
    if (bytes != 0 && bytes != 0xFFFFFFFFu)
        size = std::min<uint64_t>(size, bytes);
    return true;
}
bool hal::DiscRead(uint64_t offset, void* dst, uint32_t bytes)
{
    std::lock_guard lock(g_mutex);
    return g_open && g_iso.Read(offset, dst, bytes);
}
uint64_t hal::DiscSize() { return g_iso.Size(); }
void hal::DiscSetOverlay(void (*overlay)(uint64_t, void*, size_t)) { g_iso.SetOverlay(overlay); }

// ---- the PDI disc stream server (pdicdvd.irx, server 'PCDV' 0x50434456), the game's own
// reader of GT4.VOL and the ISO 9660 tree (client at 0x0086CB80, tools: build/m2c). Requests
// are 64 bytes; replies 64 bytes, word 0 = 0 on success.
//   1 init; 2 { volume descriptor lsn, path table info }; 3 read { lsn, bytes, EE buffer, flags };
//   4 status -> { 1, disc type }
// 'Pcdv' 0x50636476 is its event channel to the EE: nothing to send natively.
namespace
{
// Dual-layer image: layer 0's volume space size, minus 16, is where layer 1 begins when the
// image carries a second ISO 9660 descriptor there; 0 on a single-layer disc.
uint32_t Layer1Start()
{
    static uint32_t start = ~0u;
    std::lock_guard lock(g_mutex);
    if (start != ~0u || !g_open)
        return start == ~0u ? 0 : start;
    start = 0;
    uint8_t pvd[2048];
    if (g_iso.Read(16 * 2048, pvd, sizeof pvd))
    {
        uint32_t space;
        memcpy(&space, pvd + 80, 4);
        uint8_t d[2048];
        if (space > 16 && g_iso.Read(uint64_t(space) * 2048, d, sizeof d) && !memcmp(d + 1, "CD001", 5))
            start = space - 16;
    }
    Log("pdi: layer 1 starts at lsn %u", start);
    return start;
}
int Pdi(uint32_t fno, void* send, uint32_t ssize, void* recv, uint32_t rsize)
{
    const uint32_t* s = static_cast<const uint32_t*>(send);
    uint32_t reply[2] = { 0, 0 };
    switch (fno)
    {
    case 1:
        Log("pdi: init");
        break;
    case 2:
        Log("pdi: volume at lsn %u (%08X)", s[0], s[1]);
        break;
    case 3:
    {
        std::lock_guard lock(g_mutex);
        const bool ok = g_open && g_iso.Read(uint64_t(s[0]) * 2048, Ee(s[2]), s[1]);
        static int logged = 0;
        if (logged++ < 40 || !ok)
            Log("pdi: read lsn %u, %u bytes -> %08X%s", s[0], s[1], s[2], ok ? "" : " (failed)");
        reply[0] = ok ? 0 : 1;
        break;
    }
    case 4: // { valid, layer 1 start }: the second layer's volume descriptor sits 16 past it
        reply[0] = 1;
        reply[1] = Layer1Start();
        break;
    default:
    {
        static uint32_t seen[64];
        if (fno < 64 && !seen[fno]++)
        {
            Log("pdi: function %u (send %u, recv %u): answering 0", fno, ssize, rsize);
            if (send && ssize)
                Dump("send", send, ssize);
        }
    }
    }
    if (recv && rsize)
    {
        memset(recv, 0, rsize);
        memcpy(recv, reply, std::min<uint32_t>(rsize, sizeof reply));
    }
    return 0;
}
// The game's one call hands over the address of a block this module keeps up to date in its memory:
//   +0 u32 the clock, seconds since 1 January 2000, in the console's local time; +8, +0xC disc error counts (0 here).
// Every date the game stamps starts from it, and some of its random seeds.
std::atomic<uint32_t> g_pdiBlock{ 0 };

int PdiEvents(uint32_t, void* send, uint32_t ssize, void* recv, uint32_t rsize)
{
    if (send && ssize >= 4)
    {
        g_pdiBlock = *static_cast<const uint32_t*>(send);
        hal::PdiClock();
    }
    if (recv && rsize)
        memset(recv, 0, rsize);
    return 0;
}
}

// ---- the PDI stream server (pdistr.irx, 'STRP' 0x53545250): the game's file streams (client at
// 0x0086F800, request { a, b, c, ..., path at +0x14 } in 64 bytes):
//   3 open { byte offset into path, or the sector for "" (the raw disc), length limit, flags, path } -> handle
//   6 open by name { 0, -1, flags, path } -> handle;  2 close { handle }
//   4 read { handle, EE buffer, bytes } into EE memory;  5 { handle, SPU2 RAM address, bytes }: the next bytes
//   into sound RAM (pdistr calls pdispu2 export 35: the sound banks' ADPCM samples, func_0044D540)
// Others are logged once and answered 0.
namespace
{
struct Stream
{
    bool used = false;
    uint64_t base = 0, size = 0, pos = 0;
};
Stream g_streams[64];

int StrOpen(const uint32_t* s, const char* rawPath)
{
    const std::string path = DiscPath(rawPath);
    uint64_t base = 0, size = uint64_t(1) << 40; // the raw disc: reads past the end fail
    if (!path.empty())
    {
        auto e = g_open ? g_iso.Find(path) : std::nullopt;
        if (!e)
        {
            Log("strp: open \"%s\" (not found)", path.c_str());
            return 0;
        }
        base = e->offset, size = e->size;
    }
    // a path open starts at a byte offset into the file, a raw-disc open at a sector
    const uint64_t off = path.empty() ? uint64_t(s[0]) * 2048 : s[0];
    base += off;
    size = off < size ? size - off : 0;
    if (s[1] != 0xFFFFFFFFu && s[1] != 0x7FFFFFFFu)
        size = std::min<uint64_t>(size, s[1]);
    for (int h = 1; h < 64; h++)
        if (!g_streams[h].used)
        {
            g_streams[h] = { true, base, size, 0 };
            static int logged;
            if (logged++ < 40)
                Log("strp: open \"%s\" +%u -> %d", path.c_str(), s[0], h);
            return h;
        }
    return 0;
}

int Strp(uint32_t fno, void* send, uint32_t ssize, void* recv, uint32_t rsize)
{
    const uint32_t* s = static_cast<const uint32_t*>(send);
    int result = 0;
    std::lock_guard lock(g_mutex);
    switch (fno)
    {
    case 3:
    case 6:
        result = StrOpen(s, reinterpret_cast<const char*>(s) + 0x14);
        break;
    case 2:
        if (s[0] < 64)
            g_streams[s[0]].used = false;
        break;
    case 4:
        if (s[0] < 64 && g_streams[s[0]].used)
        {
            Stream& f = g_streams[s[0]];
            const uint64_t n = std::min<uint64_t>(s[2], f.size - std::min(f.pos, f.size));
            const uint32_t dst = uint32_t(uintptr_t(Ee(s[1])));
            if (dst < 0x600000 || dst + s[2] < dst)  // the unmapped low megabytes
            {
                Log("strp: read %u bytes to bad guest address %08X (stream %u, pos %llu)", s[2], s[1], s[0], (unsigned long long)f.pos);
                break;
            }
            if (n && g_iso.Read(f.base + f.pos, Ee(s[1]), size_t(n)))
                f.pos += n, result = int(n);
            if (n < s[2])
                memset(static_cast<uint8_t*>(Ee(s[1])) + n, 0, s[2] - n);
        }
        break;
    case 5:
        if (s[0] < 64 && g_streams[s[0]].used)
        {
            Stream& f = g_streams[s[0]];
            const uint64_t n = std::min<uint64_t>(s[2], f.size - std::min(f.pos, f.size));
            std::vector<uint8_t> buf(static_cast<size_t>(n), 0);
            if (n && g_iso.Read(f.base + f.pos, buf.data(), size_t(n)))
            {
                hal::spu2::WriteRam(s[1], buf.data(), uint32_t(n));
                f.pos += n, result = int(n);
            }
            static int logged;
            if (logged++ < 40)
                Log("strp: %u bytes of stream %u to sound RAM %06X", uint32_t(n), s[0], s[1]);
        }
        break;
    default:
    {
        static uint32_t seen[64];
        if (fno < 64 && !seen[fno]++)
        {
            Log("strp: function %u (send %u, recv %u): answering 0", fno, ssize, rsize);
            if (send && ssize)
                Dump("send", send, std::min<uint32_t>(ssize, 64));
        }
    }
    }
    if (recv && rsize)
    {
        memset(recv, 0, rsize);
        memcpy(recv, &result, std::min<uint32_t>(rsize, 4));
    }
    return 0;
}

// 'MPG1': the IOP side of libstream's movie player. Command 1 opens a movie by disc sector
// {flags, sector, sectorCount, name}; command 2 {buffer, size} fills the buffer with 0x1400-byte
// chunks, each holding one video PES packet's body as a record {len, skip, pesLen, 0} + data,
// which the EE's feeder (func_0054F420) turns back into a PES packet. The module demultiplexes the
// MPEG program stream; the soundtrack is played here (MovieAudio below), never sent to the EE.
//
// A menu's clip (open flag 0x10) is 20-36 MB and plays from its start while the rest is still read, on a thread
// of its own: read whole at the open, each course picked on the Arcade page held every game thread up, sound
// too, for 60-85 ms from the disc and 10 from Windows' cache.
struct MovieFile
{
    std::unique_ptr<uint8_t[]> bytes; // (not cleared: the loader writes it all)
    size_t size = 0;
    std::atomic<size_t> ready{ 0 };  // read so far
    std::atomic<bool> dropped{ false }, failed{ false };
};
struct MovieData // the open movie's file; asking past what is read so far waits for it
{
    std::shared_ptr<MovieFile> file;
    const uint8_t* data() const { return file ? file->bytes.get() : nullptr; }
    size_t size() const { return file ? file->size : 0; }
    bool Have(size_t end) const
    {
        if (!file)
            return false;
        end = std::min(end, file->size);
        while (file->ready.load(std::memory_order_acquire) < end)
        {
            if (file->failed)
                return false;
            SwitchToThread(); // (the first piece, a millisecond or two from the disc: Sleep may take 15)
        }
        return true;
    }
};
struct Movie
{
    MovieData data;
    size_t pos = 0;
    const uint8_t* rest = nullptr; // the unsent payload of a PES too big for one sector
    uint32_t restLen = 0;
    bool mpeg2 = false;
    bool loop = false; // open flag 0x10: the stream restarts at its end (the title screen's clips)
} g_movie;

// The length of a video PES body's header (MPEG-1 or MPEG-2 syntax).
uint32_t PesHeaderLen(const uint8_t* b, uint32_t n, bool& mpeg2)
{
    mpeg2 = n >= 3 && (b[0] & 0xC0) == 0x80;
    if (mpeg2)
        return 3 + b[2];
    uint32_t i = 0;
    while (i < n && b[i] == 0xFF)
        i++;
    if (i < n && (b[i] & 0xC0) == 0x40)
        i += 2;
    if (i < n && (b[i] & 0xF0) == 0x20)
        return i + 5;
    if (i < n && (b[i] & 0xF0) == 0x30)
        return i + 10;
    return i + 1; // 0x0F
}

// The next video PES body in the program stream, or false at its end.
bool NextVideo(const uint8_t*& body, uint32_t& len)
{
    auto& d = g_movie.data;
    while (g_movie.pos + 6 <= d.size() && d.Have(g_movie.pos + 14))
    {
        const uint8_t* p = d.data() + g_movie.pos;
        if (p[0] != 0 || p[1] != 0 || p[2] != 1)
        {
            g_movie.pos++;
            continue;
        }
        const uint8_t id = p[3];
        if (id == 0xB9)
            return false;
        if (id == 0xBA)
        {
            if ((p[4] & 0xC0) == 0x40) // MPEG-2 pack header: 14 bytes + stuffing
                g_movie.pos += 14 + (g_movie.pos + 13 < d.size() ? (p[13] & 7) : 0);
            else
                g_movie.pos += 12;
            continue;
        }
        if (id < 0xBB)
        {
            g_movie.pos += 4;
            continue;
        }
        const uint32_t n = uint32_t(p[4]) << 8 | p[5];
        g_movie.pos += 6 + n;
        if (id == 0xE0 && g_movie.pos <= d.size() && d.Have(g_movie.pos))
        {
            body = p + 6;
            len = n;
            return true;
        }
    }
    return false;
}

// The movie's soundtrack (Sony PSS): private stream 1 packets whose payload is FF A1, a big-endian
// track number, then that track's bytes. Each track is "SShd" {size 0x18, type, rate, channels,
// interleave, loop start, loop end} + "SSbd" {size} + ADPCM (type 0x10) in interleave-sized blocks
// per channel. GT4's movies carry two 48 kHz stereo tracks, front and rear (four-channel sound for
// Pro Logic II); stereo output mixes them as (2 front + rear) / 3, which keeps the peaks unclipped.
// Playback starts with the first chunk the EE asks for and holds while it stops asking (a skipped
// movie), so a later open or the end silences it.
struct MovieAudio
{
    std::mutex mutex;
    std::vector<int16_t> pcm; // interleaved stereo, 48 kHz
    size_t pos = 0;           // frames played
    bool started = false, loop = false;
    uint64_t lastFeed = 0; // GetTickCount64 of the EE's latest chunk request
} g_movieAudio;

// No chunk request for this long: the EE stopped the movie. It asks in bursts about 0.9 s apart.
constexpr uint64_t kMovieStallMs = 1500;

// The tracks' bytes, by track number, from the program stream's private stream 1 packets.
std::vector<std::vector<uint8_t>> MovieTracks(const MovieFile& f)
{
    std::vector<std::vector<uint8_t>> tracks;
    const struct { const uint8_t* p; size_t n; const uint8_t* data() const { return p; } size_t size() const { return n; } } d{ f.bytes.get(), f.size };
    size_t pos = 0;
    while (pos + 6 <= d.size())
    {
        const uint8_t* p = d.data() + pos;
        if (p[0] != 0 || p[1] != 0 || p[2] != 1)
        {
            pos++;
            continue;
        }
        const uint8_t id = p[3];
        if (id == 0xB9)
            break;
        if (id == 0xBA)
        {
            pos += (p[4] & 0xC0) == 0x40 ? 14 + (pos + 13 < d.size() ? (p[13] & 7) : 0) : 12;
            continue;
        }
        if (id < 0xBB)
        {
            pos += 4;
            continue;
        }
        const uint32_t n = uint32_t(p[4]) << 8 | p[5];
        if (id == 0xBD && pos + 6 + n <= d.size())
        {
            bool mpeg2;
            const uint32_t h = PesHeaderLen(p + 6, n, mpeg2);
            const uint8_t* pay = p + 6 + h;
            if (h + 4 <= n && pay[0] == 0xFF && pay[1] == 0xA1)
            {
                const uint32_t t = uint32_t(pay[2]) << 8 | pay[3];
                if (t >= 1 && t <= 8)
                {
                    if (tracks.size() < t)
                        tracks.resize(t);
                    tracks[t - 1].insert(tracks[t - 1].end(), pay + 4, p + 6 + n);
                }
            }
        }
        pos += 6 + n;
    }
    return tracks;
}

// One track as interleaved stereo 16-bit frames, or nothing when it isn't 48 kHz stereo ADPCM.
std::vector<int16_t> DecodeMovieTrack(const std::vector<uint8_t>& t)
{
    std::vector<int16_t> out;
    auto u32 = [&](size_t o) { uint32_t v; memcpy(&v, t.data() + o, 4); return v; };
    if (t.size() < 40 || memcmp(t.data(), "SShd", 4) || memcmp(t.data() + 32, "SSbd", 4))
        return out;
    const uint32_t type = u32(8), rate = u32(12), channels = u32(16), il = u32(20);
    const size_t bytes = std::min<size_t>(u32(36), t.size() - 40);
    if (type != 0x10 || rate != 48000 || channels != 2 || !il || il % 16)
    {
        Log("mpg: soundtrack type %X, %u Hz, %u channels, interleave %X not played", type, rate, channels, il);
        return out;
    }
    const uint8_t* d = t.data() + 40;
    const size_t blocks = bytes / (il * 2);
    out.resize(blocks * (il / 16) * 28 * 2);
    int32_t h[2][2] = {};
    int16_t s[28];
    size_t f = 0;
    for (size_t b = 0; b < blocks; b++, f += (il / 16) * 28)
        for (uint32_t c = 0; c < 2; c++)
            for (uint32_t k = 0; k < il / 16; k++)
            {
                hal::spu2::DecodeAdpcmBlock(d + (b * 2 + c) * il + k * 16, h[c][0], h[c][1], s);
                for (uint32_t i = 0; i < 28; i++)
                    out[(f + k * 28 + i) * 2 + c] = s[i];
            }
    return out;
}

// the open movie's soundtrack (file null: none yet)
void MovieAudioOpen(const MovieFile* file, bool loop)
{
    const auto tracks = file ? MovieTracks(*file) : std::vector<std::vector<uint8_t>>();
    std::vector<int16_t> pcm = tracks.empty() ? std::vector<int16_t>() : DecodeMovieTrack(tracks[0]);
    if (tracks.size() >= 2 && !pcm.empty())
    {
        const std::vector<int16_t> rear = DecodeMovieTrack(tracks[1]);
        const size_t n = std::min(pcm.size(), rear.size());
        for (size_t i = 0; i < n; i++)
            pcm[i] = int16_t(std::clamp((2 * int32_t(pcm[i]) + rear[i]) / 3, -0x8000, 0x7FFF));
    }
    if (!tracks.empty())
        Log("mpg: soundtrack %u track(s), %.1f s", unsigned(tracks.size()), pcm.size() / 2 / 48000.0);
    std::lock_guard lock(g_movieAudio.mutex);
    if (file && file->dropped)
        return; // (another movie was opened while this one's was decoded)
    g_movieAudio.pcm = std::move(pcm);
    g_movieAudio.pos = 0;
    g_movieAudio.started = false;
    g_movieAudio.loop = loop;
}

void MovieAudioFeed()
{
    std::lock_guard lock(g_movieAudio.mutex);
    g_movieAudio.started = true;
    g_movieAudio.lastFeed = GetTickCount64();
}

void MovieAudioPull(int16_t* out, uint32_t frames)
{
    memset(out, 0, size_t(frames) * 4);
    auto& m = g_movieAudio;
    std::lock_guard lock(m.mutex);
    const size_t total = m.pcm.size() / 2;
    if (!m.started || !total || GetTickCount64() - m.lastFeed > kMovieStallMs)
        return;
    for (uint32_t f = 0; f < frames; f++)
    {
        if (m.pos >= total)
        {
            if (!m.loop)
                return;
            m.pos = 0;
        }
        out[f * 2] = m.pcm[m.pos * 2];
        out[f * 2 + 1] = m.pcm[m.pos * 2 + 1];
        m.pos++;
    }
}

void MovieLoad(const std::shared_ptr<MovieFile>& f, uint64_t at, bool loop)
{
    for (size_t pos = 0; pos < f->size && !f->dropped;)
    {
        const size_t n = std::min<size_t>(f->size - pos, 512u << 10);
        if (!g_iso.ReadBehind(at + pos, f->bytes.get() + pos, n))
        {
            Log("mpg: reading the movie failed %zu bytes in", pos);
            f->failed = true;
            return;
        }
        f->ready.store(pos += n, std::memory_order_release);
    }
    if (!f->dropped)
        MovieAudioOpen(f.get(), loop);
}

int Mpg1(uint32_t fno, void* send, uint32_t ssize, void* recv, uint32_t rsize)
{
    const uint32_t* s = static_cast<const uint32_t*>(send);
    if (recv && rsize)
        memset(recv, 0, rsize);
    std::lock_guard lock(g_mutex);
    if (fno == 1)
    {
        const uint64_t bytes = uint64_t(s[2]) * 2048;
        if (g_movie.data.file)
            g_movie.data.file->dropped = true; // (its loader stops after the piece it is reading)
        auto f = std::make_shared<MovieFile>();
        g_movie.data.file = f;
        g_movie.pos = 0;
        g_movie.restLen = 0;
        g_movie.loop = (s[0] & 0x10) != 0;
        if (g_open && bytes)
        {
            f->bytes.reset(new uint8_t[size_t(bytes)]);
            f->size = size_t(bytes);
        }
        MovieAudioOpen(nullptr, g_movie.loop);
        const uint64_t at = uint64_t(s[1]) * 2048;
        if (g_movie.loop && f->size)
            std::thread([f, at] { MovieLoad(f, at, true); }).detach();
        else if (f->size) // (one with a soundtrack: that starts with the first chunk, so it is read and decoded first)
        {
            if (const char* cut = getenv("GT4_MOVIE_CUT")) // test runs: end a one-shot movie after N MB
                f->size = std::min(f->size, size_t(atoi(cut)) << 20);
            MovieLoad(f, at, false);
        }
        const bool ok = f->size && f->ready >= 4; // (a clip still on its way is not waited for)
        const uint8_t* b = f->bytes.get();
        Log("mpg: open flags %X sector %u (%u sectors)%s, starts %02X %02X %02X %02X", s[0], s[1], s[2], ok ? "" : g_movie.loop && f->size ? ", loading" : " FAILED",
            ok ? b[0] : 0, ok ? b[1] : 0, ok ? b[2] : 0, ok ? b[3] : 0);
        return 0;
    }
    if (fno == 2)
    {
        MovieAudioFeed();
        uint8_t* buf = Ee(s[0]);
        for (uint32_t off = 0; off + 0x1400 <= s[1]; off += 0x1400)
        {
            uint8_t* chunk = buf + off;
            memset(chunk, 0, 0x1400);
            // one PES packet per sector; a bigger one goes out as several, each continuation with a
            // minimal header (no time stamps)
            constexpr uint32_t kMax = 0x13E0;
            uint8_t tmp[0x1400];
            uint32_t len = 0;
            if (g_movie.restLen)
            {
                const uint32_t hdr = g_movie.mpeg2 ? 3 : 1;
                if (g_movie.mpeg2)
                    tmp[0] = 0x80, tmp[1] = 0, tmp[2] = 0;
                else
                    tmp[0] = 0x0F;
                const uint32_t n = std::min(g_movie.restLen, kMax - hdr);
                memcpy(tmp + hdr, g_movie.rest, n);
                g_movie.rest += n;
                g_movie.restLen -= n;
                len = hdr + n;
            }
            else
            {
                const uint8_t* body;
                uint32_t n;
                bool got = NextVideo(body, n);
                if (!got && g_movie.loop && g_movie.pos)
                {
                    g_movie.pos = 0;
                    got = NextVideo(body, n);
                }
                if (!got || n == 0)
                    continue; // all zeros: the feeder writes an end code
                if (n > kMax)
                {
                    const uint32_t hdr = PesHeaderLen(body, n, g_movie.mpeg2);
                    g_movie.rest = body + kMax;
                    g_movie.restLen = n - kMax;
                    (void)hdr;
                    n = kMax;
                }
                memcpy(tmp, body, n);
                len = n;
            }
            const uint32_t rec[4] = { len, 0, len, 0 };
            memcpy(chunk, rec, 16);
            memcpy(chunk + 16, tmp, len);
        }
        return 0;
    }
    static int seen;
    if (seen++ < 20)
        Log("mpg: function %u (send %u, recv %u)", fno, ssize, rsize);
    return 0;
}
}
namespace hal
{
// The PC's local time. A PS2's own clock runs on Japanese time and the game adds the zone from the console's
// settings; GetOsdConfigParam in kernel.cpp gives it the one that adds nothing.
// GT4_CLOCK=n holds it at n, for runs to compare (the game seeds some of its random numbers from it).
void PdiClock()
{
    const uint32_t block = g_pdiBlock;
    if (!block)
        return;
    static const char* const fixed = getenv("GT4_CLOCK");
    uint32_t now;
    if (fixed)
        now = uint32_t(strtoul(fixed, nullptr, 10));
    else
    {
        SYSTEMTIME local;
        FILETIME ft;
        GetLocalTime(&local);
        SystemTimeToFileTime(&local, &ft);
        const uint64_t seconds = (uint64_t(ft.dwHighDateTime) << 32 | ft.dwLowDateTime) / 10000000; // from 1601
        now = uint32_t(seconds - 12591158400ull);
    }
    memcpy(Ee(block), &now, 4);
}

void PdiInit()
{
    RegisterRpcServer(0x4D504731, Mpg1);
    hal::spu2::SetMovieAudio(MovieAudioPull);
    RegisterRpcServer(0x046D046D, LgDevRpc); // src/hal/iop_lgdev.cpp, the steering wheel
    RegisterRpcServer(0x50434456, Pdi);
    RegisterRpcServer(0x50636476, PdiEvents);
    RegisterRpcServer(0x53545250, Strp);
}
}
