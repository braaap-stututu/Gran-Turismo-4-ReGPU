// The memory card service (mcman/mcserv on the IOP, libmc on the EE), natively, on server
// 0x80000400. Port 0 slot 0 is a formatted 8 MB PS2 card kept as a host folder
// (GT4_MEMCARD, else <exe dir>/memcard/<memory_card in gt4.ini>, default port0); port 1 is empty. Packet layouts are libmc's
// (src/game libstream unit_0057A128): a 0x30-byte block for fd calls and a 0x414-byte one,
// {port, slot, a2, a3, pointer, path[1024]}, for path calls. Every call answers one int.
#include <windows.h>

#include <cstdint>
#include <cstring>
#include <cerrno>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "hal/cheats.h"
#include "hal/iop.h"
#include "hal/memory.h"
#include "host/log.h"
#include "host/settings.h"

namespace fs = std::filesystem;

namespace
{
std::mutex g_mutex;
std::set<uint32_t> g_seen;

// mcserv results
constexpr int32_t kNoEntry = -4, kExists = -4, kNotEmpty = -6, kBadFd = -5, kNoSpace = -2;

struct File
{
    fs::path path;
    bool write = false;
    uint32_t pos = 0;
};
std::map<int32_t, File> g_files;
std::string g_cwd = "/";

fs::path Root()
{
    static fs::path root = [] {
        wchar_t buf[MAX_PATH] = {};
        if (GetEnvironmentVariableW(L"GT4_MEMCARD", buf, MAX_PATH))
            return fs::path(buf);
        GetModuleFileNameW(nullptr, buf, MAX_PATH);
        // the card picked on the launcher's Saves page: a plain folder name in memcard
        std::string name = GetSettings().memoryCard;
        if (name.empty() || name == "." || name == ".." || name.find_first_of("/\\:*?\"<>|") != std::string::npos)
            name = "port0";
        const int n = MultiByteToWideChar(CP_UTF8, 0, name.c_str(), int(name.size()), nullptr, 0);
        std::wstring wide(size_t(n), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, name.c_str(), int(name.size()), wide.data(), n);
        Log("memory card: memcard\\%s", name.c_str());
        return fs::path(buf).parent_path() / "memcard" / wide;
    }();
    std::error_code ec;
    fs::create_directories(root, ec);
    return root;
}

// The card's free 1 KB clusters as a formatted 8 MB card counts them (8000 when empty): each file
// takes its size in whole clusters, each directory a cluster per two entries ("." and ".." too);
// the root's first cluster is part of the empty card. (The game shows this as "KB free".)
int32_t FreeClusters()
{
    std::error_code ec;
    int64_t used = 0;
    const auto dirClusters = [](int64_t entries) { return (entries + 2 + 1) / 2; };
    int64_t rootEntries = 0;
    for (const auto& e : fs::directory_iterator(Root(), ec))
    {
        if (e.path().filename() == hal::kCheatsFile)
            continue;
        rootEntries++;
        if (e.is_directory(ec))
        {
            int64_t n = 0;
            for (const auto& f : fs::directory_iterator(e.path(), ec))
                n++, used += f.is_regular_file(ec) ? (int64_t(f.file_size(ec)) + 1023) / 1024 : 0;
            used += dirClusters(n);
        }
        else
            used += (int64_t(e.file_size(ec)) + 1023) / 1024;
    }
    used += dirClusters(rootEntries) - 1;
    return int32_t(std::max<int64_t>(0, 8000 - used));
}

// a card path (absolute, or relative to the current directory) as a normalised card path
std::string CardPath(const char* name)
{
    std::string p = name[0] == '/' ? name : (g_cwd == "/" ? "/" : g_cwd + "/") + name;
    std::vector<std::string> parts;
    size_t i = 0;
    while (i <= p.size())
    {
        const size_t j = std::min(p.find('/', i), p.size());
        const std::string s = p.substr(i, j - i);
        if (s == "..") { if (!parts.empty()) parts.pop_back(); }
        else if (!s.empty() && s != ".") parts.push_back(s);
        i = j + 1;
    }
    std::string out;
    for (const auto& s : parts)
        out += "/" + s;
    return out.empty() ? "/" : out;
}

fs::path HostPath(const std::string& card)
{
    return card == "/" ? Root() : Root() / fs::path(card.substr(1));
}

bool Match(const char* pat, const char* s)
{
    if (!*pat)
        return !*s;
    if (*pat == '*')
        return Match(pat + 1, s) || (*s && Match(pat, s + 1));
    return *s && (*pat == '?' || *pat == *s) && Match(pat + 1, s + 1);
}

// sceMcStDateTime: resv, sec, min, hour, day, month, year (u16), in the PC's local time: the game shows it
// as it is (its time zone setting adds nothing: see PdiClock)
void PutTime(uint8_t* d, fs::file_time_type t)
{
    // (MSVC's file_clock counts FILETIME's 100 ns ticks from 1601. clock_cast goes through
    // utc_clock, whose leap-second table comes from the time zone database: ICU, which Wine lacks,
    // so it threw there)
    static_assert(std::is_same_v<fs::file_time_type::duration, std::chrono::duration<long long, std::ratio<1, 10000000>>>);
    std::time_t tt = std::time_t(t.time_since_epoch().count() / 10000000 - 11644473600ll);
    std::tm tm{};
    localtime_s(&tm, &tt);
    d[0] = 0;
    d[1] = uint8_t(tm.tm_sec);
    d[2] = uint8_t(tm.tm_min);
    d[3] = uint8_t(tm.tm_hour);
    d[4] = uint8_t(tm.tm_mday);
    d[5] = uint8_t(tm.tm_mon + 1);
    const uint16_t y = uint16_t(tm.tm_year + 1900);
    memcpy(d + 6, &y, 2);
}

// sceMcTblGetDir (64 bytes): created, modified, size, attributes, reserved, reserved, PDA app, name[32]
void PutEntry(uint8_t* e, const std::string& name, const fs::path& host, bool dir)
{
    memset(e, 0, 64);
    std::error_code ec;
    const auto t = fs::last_write_time(host, ec);
    if (!ec)
    {
        PutTime(e, t);
        PutTime(e + 8, t);
    }
    const uint32_t size = dir ? 0 : uint32_t(fs::file_size(host, ec));
    memcpy(e + 16, &size, 4);
    const uint16_t attr = dir ? 0x8427 : 0x8497; // exists, closed, (dir|file), rwx
    memcpy(e + 20, &attr, 2);
    strncpy_s(reinterpret_cast<char*>(e + 32), 32, name.c_str(), _TRUNCATE);
}

struct PathCall
{
    int32_t port, slot, a2, a3;
    uint32_t ptr;
    char text[1024];
};

// Win32 file I/O: the game's PS2 stdio (fwrite, fclose, ...) shares the CRT's symbol names in
// this executable, so CRT streams are not dependable here (see host/png.cpp)
uint32_t FileIo(const fs::path& path, bool write, uint32_t pos, void* data, uint32_t size)
{
    const HANDLE h = CreateFileW(path.c_str(), write ? GENERIC_WRITE : GENERIC_READ, FILE_SHARE_READ, nullptr,
                                 write ? OPEN_ALWAYS : OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    SetFilePointer(h, LONG(pos), nullptr, FILE_BEGIN);
    DWORD done = 0;
    if (write)
        WriteFile(h, data, size, &done, nullptr);
    else
        ReadFile(h, data, size, &done, nullptr);
    CloseHandle(h);
    return done;
}

int32_t Mkdir(const PathCall& c);

int32_t Open(const PathCall& c)
{
    const std::string card = CardPath(c.text);
    const fs::path host = HostPath(card);
    const uint32_t mode = uint32_t(c.a2);
    if (mode & 0x40) // sceMcMkdir is Open with mode 0x40
        return Mkdir(c);
    std::error_code ec;
    const bool exists = fs::exists(host, ec);
    if (fs::is_directory(host, ec))
        return kNoEntry;
    if (!exists)
    {
        if (!(mode & 0x200) || !fs::is_directory(host.parent_path(), ec))
            return kNoEntry;
        FileIo(host, true, 0, nullptr, 0);
    }
    if (mode & 0x400) // truncate
    {
        const HANDLE h = CreateFileW(host.c_str(), GENERIC_WRITE, 0, nullptr, TRUNCATE_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE)
            CloseHandle(h);
    }
    int32_t fd = 0;
    while (g_files.count(fd))
        fd++;
    g_files[fd] = { host, (mode & 2) != 0, 0 };
    return fd;
}

int32_t Read(const uint8_t* s)
{
    int32_t fd;
    uint32_t size, buffer, scratch;
    memcpy(&fd, s, 4);
    memcpy(&size, s + 0xC, 4);
    memcpy(&buffer, s + 0x18, 4);
    memcpy(&scratch, s + 0x1C, 4);
    // mcserv DMAs the aligned middle to the buffer and the unaligned head/tail into the scratch
    // block ({head count, tail count, head dst, tail dst, 64 + 64 bytes}) for the EE end
    // callback; natively it all goes straight to the buffer and both counts stay 0
    if (scratch)
        memset(hal::Ptr(scratch), 0, 16);
    auto it = g_files.find(fd);
    if (it == g_files.end())
        return kBadFd;
    const uint32_t got = FileIo(it->second.path, false, it->second.pos, hal::Ptr(buffer), size);
    it->second.pos += got;
    return int32_t(got);
}

// Write {fd, ?, ?, rest size, ?, head size, rest pointer, ?, head bytes[16]}
int32_t Write(const uint8_t* s)
{
    int32_t fd;
    uint32_t rest, head, ptr;
    memcpy(&fd, s, 4);
    memcpy(&rest, s + 0xC, 4);
    memcpy(&head, s + 0x14, 4);
    memcpy(&ptr, s + 0x18, 4);
    Log("mc: write fd %d head %u rest %u ptr %08X", fd, head, rest, ptr);
    auto it = g_files.find(fd);
    if (it == g_files.end() || !it->second.write)
        return kBadFd;
    uint8_t headBytes[16];
    memcpy(headBytes, s + 0x20, 16);
    uint32_t done = FileIo(it->second.path, true, it->second.pos, headBytes, std::min<uint32_t>(head, 16));
    if (rest)
        done += FileIo(it->second.path, true, it->second.pos + head, hal::Ptr(ptr), rest);
    if (done != head + rest)
    {
        Log("mc: write: %u of %u bytes (error %lu)", done, head + rest, GetLastError());
        return kNoSpace;
    }
    it->second.pos += head + rest;
    return int32_t(head + rest);
}

// Seek {fd, port, slot, size, offset, origin, ...}: sceMcSeek (PS2 0x0058DB00) fills fd, +0x10 and +0x14
int32_t Seek(const uint8_t* s)
{
    int32_t fd, off, whence;
    memcpy(&fd, s, 4);
    memcpy(&off, s + 0x10, 4);
    memcpy(&whence, s + 0x14, 4);
    auto it = g_files.find(fd);
    if (it == g_files.end())
        return kBadFd;
    std::error_code ec;
    const int64_t size = int64_t(fs::file_size(it->second.path, ec));
    const int64_t base = whence == 0 ? 0 : whence == 1 ? it->second.pos : size;
    it->second.pos = uint32_t(std::max<int64_t>(0, base + off));
    return int32_t(it->second.pos);
}

int32_t GetDir(const PathCall& c)
{
    // {port, slot, continue, max entries, table, pattern}: lists the pattern's directory; a
    // pattern that names one entry (no wildcard) gives that entry
    const std::string card = CardPath(c.text);
    const size_t slash = card.rfind('/');
    const std::string dir = slash == 0 ? "/" : card.substr(0, slash), pat = card.substr(slash + 1);
    const fs::path hdir = HostPath(dir);
    std::error_code ec;
    if (!fs::is_directory(hdir, ec))
        return kNoEntry;
    std::vector<std::pair<std::string, fs::path>> found;
    if (dir != "/" && Match(pat.c_str(), "."))
        found.push_back({ ".", hdir });
    if (dir != "/" && Match(pat.c_str(), ".."))
        found.push_back({ "..", hdir });
    for (const auto& e : fs::directory_iterator(hdir, ec))
    {
        const std::string name = e.path().filename().string();
        if (dir == "/" && name == hal::kCheatsFile)
            continue;
        if (Match(pat.c_str(), name.c_str()))
            found.push_back({ name, e.path() });
    }
    // a nonzero continue flag carries on from where the last listing stopped, and gives 0
    // once it is done; the Replay Theater pages through with max 16 until then
    static int32_t next = 0;
    const int32_t first = c.a2 ? std::min<int32_t>(next, int32_t(found.size())) : 0;
    const int32_t n = std::min<int32_t>(int32_t(found.size()) - first, std::max(c.a3, 0));
    uint8_t* table = c.ptr ? hal::Ptr(c.ptr) : nullptr;
    for (int32_t i = 0; table && i < n; i++)
        PutEntry(table + i * 64, found[first + i].first, found[first + i].second,
            fs::is_directory(found[first + i].second, ec));
    next = first + n;
    return n;
}

int32_t Delete(const PathCall& c)
{
    const fs::path host = HostPath(CardPath(c.text));
    std::error_code ec;
    if (!fs::exists(host, ec))
        return kNoEntry;
    if (fs::is_directory(host, ec) && !fs::is_empty(host, ec))
        return kNotEmpty;
    fs::remove(host, ec);
    return ec ? kNoEntry : 0;
}

int32_t Mkdir(const PathCall& c)
{
    const fs::path host = HostPath(CardPath(c.text));
    std::error_code ec;
    if (fs::exists(host, ec))
        return kExists;
    if (!fs::is_directory(host.parent_path(), ec))
        return kNoEntry;
    fs::create_directory(host, ec);
    return ec ? kNoEntry : 0;
}

// ChDir {port, slot, ?, ?, current dir out (1024), path}
int32_t ChDir(const PathCall& c)
{
    if (c.ptr)
        strncpy_s(reinterpret_cast<char*>(hal::Ptr(c.ptr)), 1024, g_cwd.c_str(), _TRUNCATE);
    const std::string card = CardPath(c.text);
    std::error_code ec;
    if (!fs::is_directory(HostPath(card), ec))
        return kNoEntry;
    g_cwd = card;
    return 0;
}

int32_t PathOp(uint32_t fno, const void* send, uint32_t ssize)
{
    PathCall c{};
    memcpy(&c, send, std::min<uint32_t>(ssize, sizeof c));
    c.text[1023] = 0;
    if (c.port != 0)
        return -10; // no card
    int32_t r = 0;
    switch (fno)
    {
    case 2: r = Open(c); break;
    case 11: r = Mkdir(c); break;
    case 12: r = ChDir(c); break;
    case 13: r = GetDir(c); break;
    case 14: r = fs::exists(HostPath(CardPath(c.text))) ? 0 : kNoEntry; break; // SetFileInfo: no attributes kept
    case 15: r = Delete(c); break;
    default: Log("mc: path function %u '%s' not handled", fno, c.text); break;
    }
    Log("mc: %u '%s' (%d, %d) -> %d", fno, c.text, c.a2, c.a3, r);
    return r;
}

int McServ(uint32_t fno, void* send, uint32_t ssize, void* recv, uint32_t rsize)
{
    std::lock_guard lock(g_mutex);
    if (g_seen.insert(fno).second)
        Log("mc: function %u (send %u, recv %u)", fno, ssize, rsize);
    if (recv && rsize)
        memset(recv, 0, rsize);
    const auto* s = static_cast<const uint8_t*>(send);
    int32_t result = 0;
    bool answered = true;
    switch (fno)
    {
    case 1:
    {
        // GetInfo {?, port, slot, want2, want1, want0, ?, scratch}: the results go to the EE
        // scratch block (type at word 0, free clusters at word 1, format at word 36)
        uint32_t req[12] = {};
        memcpy(req, send, std::min<uint32_t>(ssize, 48));
        const uint32_t port = req[1], scratch = req[7];
        if (scratch)
        {
            uint32_t* out = reinterpret_cast<uint32_t*>(hal::Ptr(scratch));
            out[0] = port == 0 ? 2 : 0;    // type: 2 = PS2 card
            out[1] = port == 0 ? FreeClusters() : 0; // free clusters
            out[36] = port == 0 ? 1 : 0;   // formatted
        }
        // -1 the first time (a new formatted card was inserted), then 0 (same card); -10 for
        // an empty slot
        static bool seen = false;
        result = port != 0 ? -10 : (seen ? 0 : -1);
        if (port == 0)
            seen = true;
        break;
    }
    case 2: case 11: case 12: case 13: case 14: case 15:
        result = PathOp(fno, send, ssize);
        break;
    case 3:
    {
        int32_t fd;
        memcpy(&fd, s, 4);
        result = g_files.erase(fd) ? 0 : kBadFd;
        break;
    }
    case 4: result = Seek(s); break;
    case 5: result = Read(s); break;
    case 6: result = Write(s); break;
    case 10: result = 0; break; // Flush: host writes are already through
    case 16: case 17: result = 0; break; // Format / Unformat: the folder is always formatted
    case 21: result = 1; break; // GetSlotMax: one slot per port (no multitap)
    case 254:
        if (recv && rsize >= 12)
        {
            uint32_t* r = static_cast<uint32_t*>(recv);
            r[1] = 0x20A; // mcserv 522
            r[2] = 0x20E; // mcman 526
        }
        answered = false;
        break;
    default:
        Log("mc: function %u not handled", fno);
        break;
    }
    if (fno >= 3 && fno <= 6)
        Log("mc: %u fd %d -> %d", fno, *reinterpret_cast<const int32_t*>(s), result);
    if (answered && recv && rsize >= 4)
        memcpy(recv, &result, 4);
    return 0;
}
}

namespace hal
{
void McInit()
{
    RegisterRpcServer(0x80000400, McServ);
}
}

std::filesystem::path hal::CardRoot() { return Root(); }
