// CHD disc images (MAME's compressed hunks of data: chdman createdvd), read through libchdr
// (https://github.com/rtissera/libchdr, BSD-3-Clause; CMakeLists.txt fetches it). A DVD's CHD holds the
// disc's 2048-byte sectors in hunks, each packed on its own (lzma, zlib, zstd, huffman or flac); a read
// unpacks the hunks it touches, and the last few unpacked are kept, as the game reads in runs.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "iso9660.h"

#include <algorithm>
#include <cstring>
#include <mutex>
#include <vector>

#include <libchdr/chd.h>

#include "host/log.h"

namespace
{
// libchdr reads the file through these: a Windows handle, so any path opens
struct FileAt
{
    HANDLE h;
    int64_t pos = 0;
};
uint64_t FileSize(void* p)
{
    LARGE_INTEGER n{};
    return GetFileSizeEx(static_cast<FileAt*>(p)->h, &n) ? uint64_t(n.QuadPart) : ~uint64_t(0);
}
size_t FileRead(void* buffer, size_t size, size_t count, void* p)
{
    FileAt& f = *static_cast<FileAt*>(p);
    uint8_t* to = static_cast<uint8_t*>(buffer);
    size_t left = size * count;
    while (left)
    {
        OVERLAPPED at = {};
        at.Offset = DWORD(f.pos), at.OffsetHigh = DWORD(uint64_t(f.pos) >> 32);
        DWORD got = 0;
        if (!ReadFile(f.h, to, DWORD(std::min<size_t>(left, 64u << 20)), &got, &at) || !got)
            break;
        to += got, f.pos += got, left -= got;
    }
    return size ? (size * count - left) / size : 0;
}
int FileClose(void* p)
{
    FileAt* f = static_cast<FileAt*>(p);
    CloseHandle(f->h);
    delete f;
    return 0;
}
int FileSeek(void* p, int64_t offset, int whence)
{
    FileAt& f = *static_cast<FileAt*>(p);
    f.pos = whence == SEEK_SET ? offset : whence == SEEK_CUR ? f.pos + offset : int64_t(FileSize(p)) + offset;
    return 0;
}
const core_file_callbacks kFile = { FileSize, FileRead, FileClose, FileSeek };

constexpr size_t kKept = 32; // unpacked hunks kept
}

struct IsoImage::Chd
{
    chd_file* file = nullptr;
    uint32_t hunkBytes = 0, hunks = 0;
    std::mutex lock; // libchdr's reads are one at a time; the cache below
    struct Hunk
    {
        uint32_t number = ~0u;
        uint64_t used = 0;
        std::vector<uint8_t> bytes;
    };
    Hunk kept[kKept];
    uint64_t clock = 0;

    const uint8_t* Get(uint32_t number) // under lock
    {
        Hunk* oldest = &kept[0];
        for (Hunk& h : kept)
        {
            if (h.number == number)
            {
                h.used = ++clock;
                return h.bytes.data();
            }
            if (h.used < oldest->used)
                oldest = &h;
        }
        oldest->bytes.resize(hunkBytes);
        oldest->number = ~0u;
        if (const chd_error e = chd_read(file, number, oldest->bytes.data()); e != CHDERR_NONE)
        {
            Log("chd: hunk %u did not read (%s)", number, chd_error_string(e));
            return nullptr;
        }
        oldest->number = number, oldest->used = ++clock;
        return oldest->bytes.data();
    }
};

void IsoImage::ChdClose::operator()(Chd* chd) const
{
    if (chd && chd->file)
        chd_close(chd->file); // closes our file too
    delete chd;
}

bool IsoImage::OpenChd(void* handle)
{
    std::unique_ptr<Chd, ChdClose> chd(new Chd);
    FileAt* at = new FileAt{ static_cast<HANDLE>(handle) };
    // libchdr closes the file whether the open works or not
    if (const chd_error e = chd_open_core_file_callbacks(&kFile, at, CHD_OPEN_READ, nullptr, &chd->file); e != CHDERR_NONE)
    {
        Log("chd: cannot open the image (%s)", chd_error_string(e));
        chd->file = nullptr;
        return false;
    }
    const chd_header* head = chd_get_header(chd->file);
    if (!head || head->hunkbytes == 0 || head->hunkbytes % 2048 != 0)
    {
        Log("chd: not a DVD image (hunks of %u bytes); make it with chdman createdvd", head ? head->hunkbytes : 0);
        return false;
    }
    chd->hunkBytes = head->hunkbytes, chd->hunks = head->totalhunks;
    size_ = head->logicalbytes;
    Log("chd: version %u, %llu bytes in %u hunks of %u bytes", head->version, (unsigned long long)size_, chd->hunks, chd->hunkBytes);
    chd_ = std::move(chd);
    return true;
}

bool IsoImage::ReadChd(uint64_t offset, void* out, size_t size)
{
    if (offset + size > size_)
        return false;
    uint8_t* to = static_cast<uint8_t*>(out);
    std::lock_guard guard(chd_->lock);
    while (size)
    {
        const uint32_t number = uint32_t(offset / chd_->hunkBytes), within = uint32_t(offset % chd_->hunkBytes);
        const size_t n = std::min<size_t>(size, chd_->hunkBytes - within);
        const uint8_t* hunk = chd_->Get(number);
        if (!hunk)
            return false;
        memcpy(to, hunk + within, n);
        to += n, offset += n, size -= n;
    }
    return true;
}
