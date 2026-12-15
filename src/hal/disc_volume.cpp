// GT4.VOL: a RoFS volume (the Gran Turismo Modding Hub's "PS2 GT4 Volume"; the launcher's DiscSound.cs
// reads it too). Its table of contents is at page 0x2159, 0x800 bytes a page:
//   +0x00 ~"RoFS"; +0x0C pages before the files; +0x12 contents pages;
//   +0x40 where each contents page starts, XOR (i + 1) * 0x14AC327A
// A contents page is raw deflate, then every byte XOR 0x55. Those with a 0 first hold
//   { parent folder, big endian; name, with zeros to a multiple of 4 }, then 0 { folder } or 1 { page, time, size }
#include "hal/disc_volume.h"

#include <algorithm>
#include <cstring>
#include <mutex>
#include <optional>
#include <string>

#include <zlib.h>

#include "hal/iop.h"

namespace
{
constexpr uint32_t kMagic = 0xACB990AD, kKey = 0x14AC327A, kPage = 0x800, kContents = 0x2159;

struct Volume
{
    uint64_t files = 0;
    std::vector<std::vector<uint8_t>> pages;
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
            v.pages.push_back(std::move(page));
    }
    return v;
}
}

bool hal::DiscVolumeWhere(const char* path, uint64_t& at, uint32_t& bytes)
{
    static std::mutex lock;
    static std::optional<Volume> volume;
    std::lock_guard guard(lock);
    if (!volume && !(volume = Open()))
        return false;

    uint32_t parent = 1; // the root folder
    for (const char* name = path; *name;)
    {
        const char* end = strchr(name, '/');
        const size_t length = end ? size_t(end - name) : strlen(name);
        std::string key{ char(parent >> 24), char(parent >> 16), char(parent >> 8), char(parent) };
        key.append(name, length).resize((4 + length + 3) & ~size_t(3));
        const uint8_t* node = nullptr;
        for (const std::vector<uint8_t>& page : volume->pages)
        {
            const auto at = std::search(page.begin(), page.end(), key.begin(), key.end(), [](uint8_t a, char b) { return a == uint8_t(b); });
            const size_t off = size_t(at - page.begin()) + key.size();
            if (at != page.end() && off + 13 <= page.size())
            {
                node = &page[off];
                break;
            }
        }
        if (!node || node[0] != (end ? 0 : 1))
            return false;
        if (!end)
        {
            at = volume->files + uint64_t(U32(node + 1)) * kPage, bytes = U32(node + 9);
            return true;
        }
        parent = U32(node + 1);
        name = end + 1;
    }
    return false;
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
