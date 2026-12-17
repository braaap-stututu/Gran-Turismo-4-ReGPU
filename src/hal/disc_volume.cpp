// GT4.VOL: a RoFS volume (the Gran Turismo Modding Hub's "PS2 GT4 Volume"; the launcher's DiscSound.cs
// reads it too). Its table of contents is at page 0x2159, 0x800 bytes a page:
//   +0x00 ~"RoFS"; +0x0C pages before the files; +0x12 contents pages;
//   +0x40 where each contents page starts, XOR (i + 1) * 0x14AC327A
// A contents page is raw deflate, then every byte XOR 0x55. Those with a 0 first hold
//   { parent folder, big endian; name, with zeros to a multiple of 4 }, then 0 { folder } or 1 { page, time, size }
//   or 2 { page, time, size, unpacked size }: a packed file, "C5 EE F7 FF", minus its unpacked size, raw deflate
#include "hal/disc_volume.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <filesystem>
#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <string>

#include <zlib.h>

#include "hal/game_abi.h"
#include "hal/iop.h"
#include "hal/mod_cars.h"
#include "host/log.h"

namespace
{
constexpr uint32_t kMagic = 0xACB990AD, kKey = 0x14AC327A, kPage = 0x800, kContents = 0x2159;

struct Volume
{
    uint64_t at = 0, files = 0; // the volume's start, and its first file page, in the image
    std::vector<std::vector<uint8_t>> pages; // contents pages, unpacked
    std::vector<std::pair<uint32_t, uint32_t>> slots; // each one's packed bytes in the volume: from, to
};

uint32_t U32(const uint8_t* p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

std::vector<uint8_t> Inflate(const std::vector<uint8_t>& packed)
{
    std::vector<uint8_t> out;
    z_stream z{};
    if (inflateInit2(&z, -15) != Z_OK)
        return out;
    z.next_in = const_cast<Bytef*>(packed.data());
    z.avail_in = uInt(packed.size());
    uint8_t part[4096];
    int rc;
    do
    {
        z.next_out = part, z.avail_out = sizeof part;
        rc = inflate(&z, Z_NO_FLUSH);
        out.insert(out.end(), part, part + (sizeof part - z.avail_out));
    } while (rc == Z_OK && out.size() < 1 << 20);
    inflateEnd(&z);
    if (rc != Z_STREAM_END && rc != Z_BUF_ERROR) // the pages stop without deflate's end mark
        out.clear();
    return out;
}

std::optional<Volume> Open()
{
    uint64_t vol = 0, size = 0;
    uint8_t head[0x40];
    if (!hal::DiscLocate("GT4.VOL", kContents * (kPage / 2048), 0, vol, size) || !hal::DiscRead(vol, head, sizeof head) || U32(head) != kMagic)
        return std::nullopt;
    Volume v;
    v.at = vol;
    v.files = vol + uint64_t(U32(head + 0x0C)) * kPage;
    const uint32_t count = U32(head + 0x10) >> 16;
    std::vector<uint8_t> table((count + 1) * 4);
    if (!hal::DiscRead(vol + 0x40, table.data(), uint32_t(table.size())))
        return std::nullopt;
    const auto start = [&](uint32_t i) { return U32(&table[i * 4]) ^ (i + 1) * kKey; };
    for (uint32_t i = 0; i < count; i++)
    {
        const uint32_t from = start(i), to = start(i + 1);
        if (to <= from || to - from > 0x10000)
            return std::nullopt;
        std::vector<uint8_t> packed(to - from);
        if (!hal::DiscRead(vol + from, packed.data(), uint32_t(packed.size())))
            return std::nullopt;
        std::vector<uint8_t> page = Inflate(packed);
        for (uint8_t& b : page)
            b ^= 0x55;
        if (page.size() > 16 && !page[0] && !page[1])
            v.pages.push_back(std::move(page)), v.slots.emplace_back(from, to);
    }
    return v;
}
}

namespace
{
std::mutex g_volumeLock; // the volume below
std::optional<Volume> g_volume;

Volume* TheVolume() // under g_volumeLock
{
    if (!g_volume)
        g_volume = Open();
    return g_volume ? &*g_volume : nullptr;
}

// A file's entry { 1 or 2, page, time, size... } in its contents page (*page = which), or null.
uint8_t* FindNode(Volume& volume, const char* path, size_t* page = nullptr)
{
    uint32_t parent = 1; // the root folder
    for (const char* name = path; *name;)
    {
        const char* end = strchr(name, '/');
        const size_t length = end ? size_t(end - name) : strlen(name);
        std::string key{ char(parent >> 24), char(parent >> 16), char(parent >> 8), char(parent) };
        key.append(name, length).resize((4 + length + 3) & ~size_t(3));
        uint8_t* node = nullptr;
        for (size_t i = 0; i < volume.pages.size() && !node; i++)
        {
            std::vector<uint8_t>& p = volume.pages[i];
            const auto same = [](uint8_t a, char b) { return a == uint8_t(b); };
            for (auto at = std::search(p.begin(), p.end(), key.begin(), key.end(), same); at != p.end() && !node;
                 at = std::search(at + 1, p.end(), key.begin(), key.end(), same))
            {
                const size_t off = size_t(at - p.begin()) + key.size();
                if ((at - p.begin()) % 4 == 0 && off + (end ? 5 : 13) <= p.size() && (end || p[off] != 2 || off + 17 <= p.size())) // entries start 4-aligned
                {
                    node = &p[off];
                    if (page)
                        *page = i;
                }
            }
        }
        if (!node || (end ? node[0] != 0 : node[0] != 1 && node[0] != 2))
            return nullptr;
        if (!end)
            return node;
        parent = U32(node + 1);
        name = end + 1;
    }
    return nullptr;
}
}

namespace
{
std::string Lower(std::string s)
{
    for (char& c : s)
        c = char(tolower((unsigned char)c));
    return s;
}

// Every file's path. A contents page ends with its entries' places, the first one last: { key at, key length,
// node at, node length }, u16 each; their count * 2 is at +2. The key is the parent folder, big endian, and the name.
std::vector<std::string> AllPaths(const Volume& volume)
{
    std::map<uint32_t, std::pair<uint32_t, std::string>> folders;
    std::vector<std::pair<uint32_t, std::string>> files;
    for (const std::vector<uint8_t>& p : volume.pages)
    {
        const auto u16 = [&](size_t at) { return size_t(p[at] | p[at + 1] << 8); };
        const size_t count = u16(2) / 2;
        for (size_t i = 0; i < count && (i + 1) * 8 <= p.size(); i++)
        {
            const size_t at = p.size() - (i + 1) * 8, key = u16(at), length = u16(at + 2), node = u16(at + 4);
            if (length <= 4 || key + length > p.size() || node + 5 > p.size())
                continue;
            const uint32_t parent = uint32_t(p[key]) << 24 | p[key + 1] << 16 | p[key + 2] << 8 | p[key + 3];
            std::string name(p.begin() + key + 4, p.begin() + key + length);
            if (p[node] == 0)
                folders[U32(&p[node + 1])] = { parent, std::move(name) };
            else if (p[node] == 1 || p[node] == 2)
                files.emplace_back(parent, std::move(name));
        }
    }
    std::vector<std::string> out;
    for (auto& [parent, name] : files)
    {
        std::string path = name;
        uint32_t id = parent;
        for (int depth = 0; id != 1 && depth < 16; depth++)
        {
            const auto f = folders.find(id);
            if (f == folders.end())
                break;
            path = f->second.second + "/" + path, id = f->second.first;
        }
        if (id == 1)
            out.push_back(std::move(path));
    }
    std::sort(out.begin(), out.end());
    return out;
}
}

std::vector<std::string> hal::DiscVolumeList()
{
    std::lock_guard guard(g_volumeLock);
    const Volume* volume = TheVolume();
    return volume ? AllPaths(*volume) : std::vector<std::string>{};
}

int hal::DiscVolumeCopyOut(const std::string& wanted, const std::filesystem::path& outDir)
{
    std::string want = Lower(wanted);
    std::replace(want.begin(), want.end(), '\\', '/');
    while (!want.empty() && want.back() == '/')
        want.pop_back();
    int made = 0;
    for (const std::string& path : DiscVolumeList())
    {
        const std::string lower = Lower(path);
        if (lower != want && !(lower.size() > want.size() && lower.compare(0, want.size(), want) == 0 && lower[want.size()] == '/'))
            continue;
        uint64_t at = 0;
        uint32_t size = 0;
        bool packed = false;
        {
            std::lock_guard guard(g_volumeLock);
            const uint8_t* node = FindNode(*g_volume, path.c_str());
            if (!node)
                return -1;
            at = g_volume->files + uint64_t(U32(node + 1)) * kPage, size = U32(node + 9), packed = node[0] == 2;
        }
        const std::filesystem::path file = outDir / std::filesystem::path(path);
        std::error_code ec;
        std::filesystem::create_directories(file.parent_path(), ec);
        const HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE)
        {
            Log("disc: %s cannot be written (error %lu)", path.c_str(), GetLastError());
            return -1;
        }
        bool good = true;
        DWORD put = 0;
        if (packed) // "C5 EE F7 FF", minus the unpacked size, raw deflate
        {
            std::vector<uint8_t> in(size);
            good = size >= 8 && DiscRead(at, in.data(), size);
            std::vector<uint8_t> out(good ? 0u - U32(&in[4]) : 0);
            z_stream z{};
            if (good && !out.empty())
            {
                good = inflateInit2(&z, -15) == Z_OK;
                z.next_in = in.data() + 8, z.avail_in = uInt(in.size() - 8);
                z.next_out = out.data(), z.avail_out = uInt(out.size());
                good = good && inflate(&z, Z_FINISH) == Z_STREAM_END && z.avail_out == 0;
                inflateEnd(&z);
            }
            good = good && WriteFile(h, out.data(), DWORD(out.size()), &put, nullptr) && put == out.size();
        }
        else
        {
            std::vector<uint8_t> part(std::min<uint32_t>(size, 4u << 20));
            for (uint32_t done = 0; good && done < size;)
            {
                const uint32_t n = std::min<uint32_t>(size - done, uint32_t(part.size()));
                good = DiscRead(at + done, part.data(), n) && WriteFile(h, part.data(), n, &put, nullptr) && put == n;
                done += n;
            }
        }
        CloseHandle(h);
        if (!good)
        {
            Log("disc: %s could not be copied out", path.c_str());
            return -1;
        }
        made++;
    }
    return made;
}

bool hal::DiscVolumeWhere(const char* path, uint64_t& at, uint32_t& bytes)
{
    std::lock_guard guard(g_volumeLock);
    Volume* volume = TheVolume();
    const uint8_t* node = volume ? FindNode(*volume, path) : nullptr;
    if (!node)
        return false;
    at = volume->files + uint64_t(U32(node + 1)) * kPage, bytes = U32(node + 9);
    return true;
}

std::vector<uint8_t> hal::DiscVolumeFile(const char* path)
{
    uint64_t at = 0;
    uint32_t size = 0;
    if (!DiscVolumeWhere(path, at, size))
        return {};
    std::vector<uint8_t> d(size <= 16u << 20 ? size : 0);
    if (d.empty() || !hal::DiscRead(at, d.data(), size))
        return {};
    return d;
}

// ---- mods: files of your own in place of the volume's (the mods folder, as the volume's own paths, each mod in a
// folder of its own or not: mods/My mod/projects/slide/slide.adc). Each one's bytes go past the end of the disc image, where nothing reads but
// this, and its entry in the contents is changed to point there with its own size; the contents pages that
// changed are packed again into the room the old ones had. The game then finds and reads the files itself.
namespace
{
struct Patch
{
    uint64_t at;
    std::vector<uint8_t> bytes; // these, or
    HANDLE file = nullptr; // the file's own, read when asked for (big files stay on disk)
    uint64_t size = 0;
};
std::vector<Patch> g_patches; // set before the game reads, then only read
std::filesystem::path g_modsDir;

void Overlay(uint64_t offset, void* out, size_t size)
{
    for (const Patch& p : g_patches)
    {
        const uint64_t from = std::max(offset, p.at), to = std::min(offset + size, p.at + p.size);
        if (from >= to)
            continue;
        uint8_t* dst = static_cast<uint8_t*>(out) + (from - offset);
        if (!p.file)
        {
            memcpy(dst, p.bytes.data() + (from - p.at), size_t(to - from));
            continue;
        }
        OVERLAPPED at = {}; // an offset of its own with every read: any thread may read
        at.Offset = DWORD(from - p.at), at.OffsetHigh = DWORD((from - p.at) >> 32);
        DWORD got = 0;
        if (!ReadFile(p.file, dst, DWORD(to - from), &got, &at) || got != to - from)
            Log("mods: reading a mod file failed (%lu of %llu bytes)", got, (unsigned long long)(to - from));
    }
}

std::vector<uint8_t> Deflate(const std::vector<uint8_t>& plain)
{
    std::vector<uint8_t> out(compressBound(uLong(plain.size())) + 64);
    z_stream z{};
    if (deflateInit2(&z, Z_BEST_COMPRESSION, Z_DEFLATED, -15, 9, Z_DEFAULT_STRATEGY) != Z_OK)
        return {};
    z.next_in = const_cast<Bytef*>(plain.data()), z.avail_in = uInt(plain.size());
    z.next_out = out.data(), z.avail_out = uInt(out.size());
    const int rc = deflate(&z, Z_FINISH);
    out.resize(z.total_out);
    deflateEnd(&z);
    return rc == Z_STREAM_END ? out : std::vector<uint8_t>{};
}
}

void hal::DiscModsFolder(const std::filesystem::path& dir) { g_modsDir = dir; }

namespace
{
// Files the game asks for that are made here, or are a mod's and not on the disc at all: where each one is, in the
// volume's pages. The game's own lookup asks here first (gt4_mod_file), so the disc's contents need no room for them.
struct Place
{
    uint32_t page, size;
};
std::map<std::string, Place> g_added; // by path in lower case; set before the game reads, then only read
uint32_t g_nextPage = 0;              // the first page past the image, and past what was put there

void AddFile(const Volume& volume, const std::string& path, Patch p)
{
    p.at = volume.files + uint64_t(g_nextPage) * kPage;
    g_added[Lower(path)] = { g_nextPage, uint32_t(p.size) };
    g_nextPage += uint32_t((p.size + kPage - 1) / kPage) + 1;
    g_patches.push_back(std::move(p));
}

std::vector<uint8_t> Unpacked(std::vector<uint8_t> d)
{
    static const uint8_t kPacked[4] = { 0xC5, 0xEE, 0xF7, 0xFF }; // then minus the unpacked size, raw deflate
    if (d.size() < 8 || memcmp(d.data(), kPacked, 4) || 0u - U32(&d[4]) > 64u << 20)
        return d;
    std::vector<uint8_t> out(0u - U32(&d[4]));
    z_stream z{};
    if (inflateInit2(&z, -15) != Z_OK)
        return {};
    z.next_in = d.data() + 8, z.avail_in = uInt(d.size() - 8);
    z.next_out = out.data(), z.avail_out = uInt(out.size());
    const int rc = inflate(&z, Z_FINISH);
    const bool good = z.avail_out == 0 && (rc == Z_STREAM_END || rc == Z_OK || rc == Z_BUF_ERROR);
    inflateEnd(&z);
    return good ? out : std::vector<uint8_t>{};
}

void PlaceFiles();
}

// Is path (as the game asks for it) a file of the mods'? Where it is, from the volume's first file page, and its size.
extern "C" int GT4_GAME_ABI gt4_mod_file(const char* path, unsigned* page, unsigned* size)
{
    if (g_added.empty())
        return 0;
    while (*path == '/') path++;
    const auto it = g_added.find(Lower(path));
    if (it == g_added.end())
        return 0;
    *page = it->second.page, *size = it->second.size;
    return 1;
}

void hal::DiscModsStart()
{
    std::error_code ec;
    if (g_modsDir.empty())
        return;
    if (std::filesystem::is_directory(g_modsDir, ec))
        PlaceFiles();
#ifndef GT4_SPECII
    const std::map<std::string, std::vector<uint8_t>> made =
        mods::BuildCars(g_modsDir, [](const std::string& path) { return Unpacked(DiscVolumeFile(path.c_str())); }, g_modsDir.parent_path() / "mod_cache");
    if (made.empty())
        return;
    std::lock_guard guard(g_volumeLock);
    const Volume* volume = TheVolume();
    if (!volume)
        return;
    for (const auto& [path, bytes] : made)
        AddFile(*volume, path, { 0, bytes, nullptr, bytes.size() });
    DiscSetOverlay(Overlay);
#endif
}

std::vector<std::string> hal::DiscModsCopyOut(const std::filesystem::path& outDir)
{
    std::vector<std::string> made;
    for (const auto& [path, place] : g_added)
    {
        std::vector<uint8_t> b(place.size);
        const std::filesystem::path file = outDir / std::filesystem::path(path);
        std::error_code ec;
        std::filesystem::create_directories(file.parent_path(), ec);
        const HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        DWORD put = 0;
        if (h == INVALID_HANDLE_VALUE)
            continue;
        if (b.empty() || (DiscRead(g_volume->files + uint64_t(place.page) * kPage, b.data(), uint32_t(b.size())) && WriteFile(h, b.data(), DWORD(b.size()), &put, nullptr)))
            made.push_back(path);
        CloseHandle(h);
    }
    return made;
}

namespace
{
void PlaceFiles()
{
    std::error_code ec;
    std::vector<std::filesystem::path> files;
    for (auto it = std::filesystem::recursive_directory_iterator(g_modsDir, ec); !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec))
        if (it->is_regular_file(ec))
            files.push_back(it->path());

    std::lock_guard guard(g_volumeLock);
    Volume* volume = TheVolume();
    if (!volume)
    {
        Log("mods: the disc has no GT4.VOL to put mods in");
        return;
    }
    const uint64_t end = hal::DiscSize();
    uint32_t& next = g_nextPage;
    next = uint32_t((std::max(end, volume->files) - volume->files + kPage - 1) / kPage) + 1;
    if (files.empty())
        return;
    std::vector<std::vector<uint8_t>> before = volume->pages;
    std::vector<Patch> data;
    std::vector<std::string> names;
    std::vector<size_t> pageOf;

    // Which of the volume's files each one is for. The folders above its path there (the mod's own, and any its
    // download came with) are passed over. Of two for one file the later mod's stays.
    std::map<std::string, std::string> known; // in lower case: as it is
    for (std::string& path : AllPaths(*volume))
        known.emplace(Lower(path), path);
    struct Wanted
    {
        std::filesystem::path file;
        std::string mod, rel; // the mod's folder (empty: straight in mods), and the path in mods for the log
        int priority = 0;     // its mod.ini's
        bool operator>(const Wanted& o) const { return mod.empty() != o.mod.empty() ? mod.empty() : priority != o.priority ? priority > o.priority : mod > o.mod; }
    };
    std::map<std::string, Wanted> wanted, added; // in place of the volume's, and beside them
    std::map<std::string, mods::ModInfo> infos;
    for (const std::filesystem::path& file : files)
    {
        const std::u8string u8 = file.lexically_relative(g_modsDir).generic_u8string();
        const std::string rel(u8.begin(), u8.end()), lower = Lower(rel);
        auto it = known.find(lower);
        for (size_t at = lower.find('/'); it == known.end() && at != std::string::npos; at = lower.find('/', at + 1))
            it = known.find(lower.substr(at + 1));
        const size_t first = lower.find('/');
        mods::ModInfo info;
        if (first != std::string::npos)
        {
            const auto [at, fresh] = infos.try_emplace(lower.substr(0, first));
            if (fresh)
                at->second = mods::ReadModInfo(g_modsDir / std::filesystem::path(u8.substr(0, first)));
            info = at->second;
        }
        if (!info.ours)
            continue;
        if (it == known.end())
        {
            // a mod's files folder (GT4 Revisited's): what the volume doesn't have is one more file
            if (const size_t in = lower.find("/files/"); in != std::string::npos && in + 7 < lower.size())
            {
                const Wanted w{ file, lower.substr(0, first), rel, info.priority };
                const auto [have, fresh] = added.emplace(lower.substr(in + 7), w);
                if (!fresh && w > have->second)
                    have->second = w;
                continue;
            }
            if (info.any) // its cars, rims, pictures and the rest: mod_cars.cpp
                continue;
            // a mod's own mod.ini and read-me
            const std::u8string e8 = file.extension().generic_u8string();
            const std::string ext = Lower(std::string(e8.begin(), e8.end()));
            if (ext != ".ini" && ext != ".txt" && ext != ".md")
                Log("mods: %s is not a file in GT4.VOL: left out", rel.c_str());
            continue;
        }
        Wanted w{ file, it->first.size() == lower.size() ? std::string() : lower.substr(0, first), rel, info.priority };
        const auto [have, fresh] = wanted.emplace(it->second, w);
        if (fresh)
            continue;
        const bool wins = w > have->second;
        Log("mods: %s is left out: %s is used for the same file", (wins ? have->second.rel : rel).c_str(), (wins ? rel : have->second.rel).c_str());
        if (wins)
            have->second = w;
    }
    for (const auto& [path, w] : added)
    {
        const uintmax_t size = std::filesystem::file_size(w.file, ec);
        const HANDLE h = ec || size >= 0xFFFFFFFFu ? INVALID_HANDLE_VALUE : CreateFileW(w.file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE)
        {
            Log("mods: %s cannot be read, or is 4 GB or more: left out", w.rel.c_str());
            continue;
        }
        AddFile(*volume, path, { 0, {}, h, uint64_t(size) });
        Log("mods: %s, a new file (%llu bytes)", w.rel.c_str(), (unsigned long long)size);
    }
    if (!g_patches.empty())
        hal::DiscSetOverlay(Overlay);
    const size_t before_ = g_patches.size();
    if (wanted.empty())
        return;
    for (const auto& [path, w] : wanted)
    {
        const std::filesystem::path& file = w.file;
        size_t page = 0;
        uint8_t* node = FindNode(*volume, path.c_str(), &page);
        if (!node)
            continue;
        const uintmax_t size = std::filesystem::file_size(file, ec);
        HANDLE h = ec || size >= 0xFFFFFFFFu ? INVALID_HANDLE_VALUE : CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE)
        {
            Log("mods: %s cannot be read, or is 4 GB or more: left out", path.c_str());
            continue;
        }
        static const uint8_t kPacked[4] = { 0xC5, 0xEE, 0xF7, 0xFF };
        uint8_t first[8] = {};
        DWORD got = 0;
        OVERLAPPED zero = {};
        const bool packed = size >= 8 && ReadFile(h, first, 8, &got, &zero) && got == 8 && !memcmp(first, kPacked, 4);
        Patch p{ volume->files + uint64_t(next) * kPage, {}, h, uint64_t(size) };
        if (node[0] == 2) // packed files the game unpacks are small: held here
        {
            p.bytes.resize(size_t(size));
            OVERLAPPED start = {};
            const bool read = size == 0 || (ReadFile(h, p.bytes.data(), DWORD(size), &got, &start) && got == size);
            CloseHandle(h), p.file = nullptr;
            if (!read || size >= (64u << 20))
            {
                Log("mods: %s cannot be read, or is 64 MB or more: left out", path.c_str());
                continue;
            }
        }
        if (node[0] == 2 && !packed) // the game unpacks this one: pack it as the disc does
        {
            const uint32_t minus = 0u - uint32_t(size);
            std::vector<uint8_t> body = Deflate(p.bytes), head(kPacked, kPacked + 4);
            head.insert(head.end(), reinterpret_cast<const uint8_t*>(&minus), reinterpret_cast<const uint8_t*>(&minus) + 4);
            head.insert(head.end(), body.begin(), body.end());
            p.bytes = std::move(head);
        }
        if (!p.file)
            p.size = p.bytes.size();
        const uint32_t was = U32(node + 9), place = next, bytes = uint32_t(p.size);
        memcpy(node + 1, &place, 4);
        memcpy(node + 9, &bytes, 4);
        if (node[0] == 2) // its unpacked size
        {
            const uint32_t plain = packed ? 0u - U32(first + 4) : uint32_t(size);
            memcpy(node + 13, &plain, 4);
        }
        next += uint32_t((p.size + kPage - 1) / kPage) + 1;
        data.push_back(std::move(p));
        names.push_back(path + (w.mod.empty() ? std::string() : " from " + w.rel.substr(0, w.rel.find('/'))) + " (" + std::to_string(size) + " bytes" + (node[0] == 2 ? ", packed " + std::to_string(bytes) : std::string()) +
                        "; the disc's " + std::to_string(was) + ")");
        pageOf.push_back(page);
    }

    // The contents pages, packed again. The disc's are packed as tightly as ours come out, so a changed page has no
    // room of its own to grow into: all of them move up against each other, and share the few bytes each one saves.
    // The game finds a page by the table of their starts; the whole keeps the size it had.
    std::vector<Patch> contents;
    std::vector<bool> fits(volume->pages.size(), true);
    uint8_t head[0x40] = {};
    hal::DiscRead(volume->at, head, sizeof head);
    const uint32_t count = U32(head + 0x10) >> 16;
    std::vector<uint8_t> table((count + 1) * 4);
    hal::DiscRead(volume->at + 0x40, table.data(), uint32_t(table.size()));
    const auto start = [&](uint32_t i) { return U32(&table[i * 4]) ^ (i + 1) * kKey; };
    const uint32_t first = start(0), room = start(count) - first;
    std::vector<uint8_t> disc(room);
    hal::DiscRead(volume->at + first, disc.data(), room);
    const auto pack = [](const std::vector<uint8_t>& page) {
        std::vector<uint8_t> plain = page;
        for (uint8_t& b : plain)
            b ^= 0x55;
        return Deflate(plain);
    };
    std::vector<std::vector<uint8_t>> packed(count);
    std::vector<size_t> slotOf(volume->pages.size());
    size_t total = 0;
    for (uint32_t i = 0, k = 0; i < count; i++)
    {
        packed[i].assign(disc.begin() + (start(i) - first), disc.begin() + (start(i + 1) - first));
        if (k < volume->pages.size() && volume->slots[k].first == start(i))
        {
            std::vector<uint8_t> again = pack(volume->pages[k]);
            if (volume->pages[k] != before[k] || (!again.empty() && again.size() < packed[i].size()))
                packed[i] = std::move(again);
            slotOf[k++] = i;
        }
        total += packed[i].size();
    }
    for (size_t k = volume->pages.size(); total > room && k-- > 0;) // too much changed: the last pages stay the disc's
    {
        if (volume->pages[k] == before[k])
            continue;
        total -= packed[slotOf[k]].size();
        fits[k] = false;
        volume->pages[k] = before[k];
        packed[slotOf[k]] = pack(before[k]);
        total += packed[slotOf[k]].size();
    }
    std::vector<uint8_t> all;
    for (uint32_t i = 0; i < count; i++)
    {
        const uint32_t v = (first + uint32_t(all.size())) ^ (i + 1) * kKey;
        memcpy(&table[i * 4], &v, 4);
        all.insert(all.end(), packed[i].begin(), packed[i].end());
    }
    Log("mods: the contents pages take %zu of %u bytes", all.size(), room);
    all.resize(room, 0);
    contents.push_back({ volume->at + 0x40, std::move(table) });
    contents.push_back({ volume->at + first, std::move(all) });
    for (Patch& p : contents)
        p.size = p.bytes.size();
    for (size_t k = 0; k < data.size(); k++)
    {
        if (!fits[pageOf[k]])
        {
            if (data[k].file)
                CloseHandle(data[k].file);
            Log("mods: %s: too many files are changed for the disc's contents pages: left out", names[k].c_str());
            continue;
        }
        Log("mods: %s", names[k].c_str());
        g_patches.push_back(std::move(data[k]));
    }
    if (g_patches.size() == before_)
        return;
    const size_t placed = g_patches.size() - before_;
    for (Patch& p : contents)
        g_patches.push_back(std::move(p));
    hal::DiscSetOverlay(Overlay);
    Log("mods: %zu file(s) in place of the disc's", placed);
}
}
