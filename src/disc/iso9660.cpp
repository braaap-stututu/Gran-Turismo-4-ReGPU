#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "iso9660.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>

#include "host/log.h"

namespace
{
constexpr uint32_t kSector = 2048;

uint32_t Le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

bool SameName(const std::string& a, const std::string& b)
{
    return a.size() == b.size() &&
           std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return std::toupper((unsigned char)x) == std::toupper((unsigned char)y); });
}
}

IsoImage::IsoImage() = default;
IsoImage::~IsoImage()
{
    chd_.reset();
    if (file_)
        CloseHandle(file_);
    if (behind_)
        CloseHandle(behind_);
}

static bool ReadAt(void* file, uint64_t offset, void* out, size_t size)
{
    // (an offset of its own with every read: no shared file position, so any thread may read)
    uint8_t* to = static_cast<uint8_t*>(out);
    while (file && size)
    {
        OVERLAPPED at = {};
        at.Offset = DWORD(offset), at.OffsetHigh = DWORD(offset >> 32);
        DWORD got = 0;
        if (!ReadFile(file, to, DWORD(std::min<size_t>(size, 64u << 20)), &got, &at) || !got)
            return false;
        to += got, offset += got, size -= got;
    }
    return file != nullptr;
}
bool IsoImage::ReadRaw(void* file, uint64_t offset, void* out, size_t size)
{
    return chd_ ? ReadChd(offset, out, size) : ReadAt(file, offset, out, size);
}
bool IsoImage::ReadOverlaid(void* file, uint64_t offset, void* out, size_t size)
{
    const size_t inside = offset >= size_ ? 0 : size_t(std::min<uint64_t>(size, size_ - offset));
    if (inside && !ReadRaw(file, offset, out, inside))
        return false;
    memset(static_cast<uint8_t*>(out) + inside, 0, size - inside);
    overlay_(offset, out, size);
    return true;
}
// GT4_DISC_TRACE=file (test runs): the offset and size of every read (two 64-bit numbers each), from which a
// cut-down image can be made for a test PC without room for the whole disc
static void TraceRead(uint64_t offset, size_t size)
{
    static const HANDLE to = [] {
        const char* path = getenv("GT4_DISC_TRACE");
        return path ? CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, 0, nullptr) : INVALID_HANDLE_VALUE;
    }();
    const uint64_t what[2] = { offset, size };
    DWORD put = 0;
    if (to != INVALID_HANDLE_VALUE)
        WriteFile(to, what, sizeof what, &put, nullptr);
}
bool IsoImage::Read(uint64_t offset, void* out, size_t size)
{
    TraceRead(offset, size);
    if (overlay_)
        return ReadOverlaid(file_, offset, out, size);
    // GT4_DISC_LOG=ms (test runs): reads that take that long, which hold the game's threads up
    static const double ms = getenv("GT4_DISC_LOG") ? atof(getenv("GT4_DISC_LOG")) : 0.0;
    if (ms <= 0.0)
        return ReadRaw(file_, offset, out, size);
    LARGE_INTEGER f, a, b;
    QueryPerformanceFrequency(&f), QueryPerformanceCounter(&a);
    const bool ok = ReadRaw(file_, offset, out, size);
    QueryPerformanceCounter(&b);
    if (const double took = double(b.QuadPart - a.QuadPart) * 1000.0 / double(f.QuadPart); took >= ms)
        Log("disc: %zu KB at sector %llu took %.1f ms", size / 1024, (unsigned long long)(offset / 2048), took);
    return ok;
}
bool IsoImage::ReadBehind(uint64_t offset, void* out, size_t size)
{
    void* file = behind_ ? behind_ : file_;
    TraceRead(offset, size);
    return overlay_ ? ReadOverlaid(file, offset, out, size) : ReadRaw(file, offset, out, size);
}

bool IsoImage::Open(const std::filesystem::path& path)
{
    const auto open = [&](DWORD flags) {
        const HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, flags, nullptr);
        return h == INVALID_HANDLE_VALUE ? nullptr : h;
    };
    file_ = open(FILE_ATTRIBUTE_NORMAL);
    if (!file_)
    {
        Log("iso: cannot open %s", path.string().c_str());
        return false;
    }
    char magic[8] = {};
    if (ReadAt(file_, 0, magic, sizeof magic) && !memcmp(magic, "MComprHD", 8)) // a .chd
    {
        void* file = file_;
        file_ = nullptr; // the reader has it now, and closes it even when it cannot open the image
        if (!OpenChd(file))
        {
            Log("iso: %s is a CHD image the port cannot read", path.string().c_str());
            return false;
        }
    }
    else
    {
        behind_ = open(FILE_FLAG_SEQUENTIAL_SCAN);
        LARGE_INTEGER length{};
        GetFileSizeEx(static_cast<HANDLE>(file_), &length);
        size_ = uint64_t(length.QuadPart);
    }
    uint8_t pvd[kSector];
    if (!Read(16ull * kSector, pvd, kSector) || pvd[0] != 1 || memcmp(pvd + 1, "CD001", 5) != 0)
    {
        Log("iso: %s has no ISO 9660 primary volume descriptor", path.string().c_str());
        return false;
    }
    volumeId_.assign(reinterpret_cast<const char*>(pvd + 40), 32);
    volumeId_.erase(volumeId_.find_last_not_of(' ') + 1);
    const uint8_t* rootRec = pvd + 156;
    root_.offset = uint64_t(Le32(rootRec + 2)) * kSector;
    root_.size = Le32(rootRec + 10);
    root_.directory = true;
    return true;
}

std::vector<IsoImage::Entry> IsoImage::List(const Entry& dir)
{
    std::vector<Entry> out;
    std::vector<uint8_t> data(dir.size);
    if (!Read(dir.offset, data.data(), data.size()))
        return out;
    for (size_t pos = 0; pos < data.size();)
    {
        const uint8_t len = data[pos];
        if (len == 0)
        {
            pos = (pos / kSector + 1) * kSector; // records never cross a sector; padding to the next
            continue;
        }
        if (pos + len > data.size() || len < 34)
            break;
        const uint8_t* r = &data[pos];
        const uint8_t nameLen = r[32];
        std::string name(reinterpret_cast<const char*>(r + 33), nameLen);
        if (!(nameLen == 1 && (name[0] == 0 || name[0] == 1))) // skip "." and ".."
        {
            if (auto semi = name.find(';'); semi != std::string::npos)
                name.resize(semi);
            if (!name.empty() && name.back() == '.')
                name.pop_back();
            out.push_back({ name, uint64_t(Le32(r + 2)) * kSector, Le32(r + 10), (r[25] & 2) != 0 });
        }
        pos += len;
    }
    return out;
}

std::optional<IsoImage::Entry> IsoImage::Find(const std::string& path)
{
    Entry cur = root_;
    size_t start = 0;
    while (start <= path.size())
    {
        size_t end = path.find_first_of("/\\", start);
        if (end == std::string::npos)
            end = path.size();
        const std::string part = path.substr(start, end - start);
        start = end + 1;
        if (part.empty())
            continue;
        if (!cur.directory)
            return std::nullopt;
        bool found = false;
        for (const Entry& e : List(cur))
            if (SameName(e.name, part))
            {
                cur = e;
                found = true;
                break;
            }
        if (!found)
            return std::nullopt;
    }
    return cur;
}

std::vector<uint8_t> IsoImage::ReadFile(const Entry& file)
{
    std::vector<uint8_t> data(file.size);
    if (!Read(file.offset, data.data(), data.size()))
        data.clear();
    return data;
}
