// A texture pack's pictures (texpack_load.h)
#include "host/texpack_load.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <bit>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace
{
bool ReadAll(const std::filesystem::path& file, std::vector<uint8_t>& out)
{
    const HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    LARGE_INTEGER n{};
    bool ok = GetFileSizeEx(h, &n) && n.QuadPart > 0 && n.QuadPart < (256ll << 20);
    if (ok)
    {
        DWORD got = 0;
        out.resize(size_t(n.QuadPart));
        ok = ReadFile(h, out.data(), DWORD(out.size()), &got, nullptr) && got == out.size();
    }
    CloseHandle(h);
    return ok;
}

// The smaller levels of an RGBA8 picture, each texel the average of four
void MakeLevels(PackImage& im)
{
    for (;;)
    {
        const PackLevel a = im.levels.back();
        if (a.w == 1 && a.h == 1)
            return;
        PackLevel b;
        b.w = std::max(1u, a.w / 2), b.h = std::max(1u, a.h / 2), b.pitch = b.w * 4, b.rows = b.h;
        b.at = im.bytes.size();
        im.bytes.resize(b.at + size_t(b.pitch) * b.rows);
        const uint8_t* const s = im.bytes.data() + a.at;
        uint8_t* d = im.bytes.data() + b.at;
        for (uint32_t y = 0; y < b.h; y++)
        {
            const uint8_t* const r0 = s + size_t(std::min(y * 2, a.h - 1)) * a.pitch;
            const uint8_t* const r1 = s + size_t(std::min(y * 2 + 1, a.h - 1)) * a.pitch;
            for (uint32_t x = 0; x < b.w; x++, d += 4)
            {
                const uint32_t x0 = std::min(x * 2, a.w - 1) * 4, x1 = std::min(x * 2 + 1, a.w - 1) * 4;
                for (uint32_t c = 0; c < 4; c++)
                    d[c] = uint8_t((r0[x0 + c] + r0[x1 + c] + r1[x0 + c] + r1[x1 + c] + 2) >> 2);
            }
        }
        im.levels.push_back(b);
    }
}

bool LoadWic(const std::vector<uint8_t>& file, uint32_t maxSide, PackImage& out, const char*& why)
{
    static thread_local ComPtr<IWICImagingFactory> factory; // (the loading threads only)
    if (!factory)
    {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))))
        {
            why = "no picture decoder";
            return false;
        }
    }
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> conv;
    UINT w = 0, h = 0;
    if (FAILED(factory->CreateStream(&stream)) || FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(file.data()), DWORD(file.size()))) ||
        FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &dec)) || FAILED(dec->GetFrame(0, &frame)) ||
        FAILED(frame->GetSize(&w, &h)) || !w || !h || w > 16384 || h > 16384 || FAILED(factory->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
    {
        why = "damaged, or not a picture";
        return false;
    }
    IWICBitmapSource* src = conv.Get();
    ComPtr<IWICBitmapScaler> scaler;
    if (std::max(w, h) > maxSide)
    {
        uint32_t k = 1;
        while (std::max(w, h) / k > maxSide)
            k *= 2;
        const UINT w2 = std::max(1u, w / k), h2 = std::max(1u, h / k);
        if (SUCCEEDED(factory->CreateBitmapScaler(&scaler)) && SUCCEEDED(scaler->Initialize(src, w2, h2, WICBitmapInterpolationModeFant)))
            src = scaler.Get(), w = w2, h = h2;
    }
    PackLevel l;
    l.w = w, l.h = h, l.pitch = w * 4, l.rows = h;
    out.format = DXGI_FORMAT_R8G8B8A8_UNORM;
    out.bytes.reserve(size_t(w) * h * 4 * 4 / 3 + 64);
    out.bytes.resize(size_t(l.pitch) * h);
    if (FAILED(src->CopyPixels(nullptr, l.pitch, UINT(out.bytes.size()), out.bytes.data())))
    {
        why = "damaged";
        return false;
    }
    out.levels = { l };
    MakeLevels(out);
    return true;
}

bool LoadDds(std::vector<uint8_t>&& file, uint32_t maxSide, PackImage& out, const char*& why)
{
    const auto word = [&](size_t i) { uint32_t v = 0; if (i * 4 + 4 <= file.size()) memcpy(&v, file.data() + i * 4, 4); return v; };
    why = "a DDS this does not read (BC1, BC2, BC3, BC7 and 32-bit colour are)";
    if (file.size() < 128 || word(1) != 124)
        return false;
    uint32_t h = word(3), w = word(4), mips = std::max(1u, word(7));
    const uint32_t flags = word(20), four = word(21), bits = word(22), red = word(23);
    size_t at = 128;
    uint32_t block = 0; // bytes a 4x4 block; 0: 32-bit texels
    bool swap = false;
    const auto cc = [](char a, char b, char c, char d) { return uint32_t(uint8_t(a)) | uint32_t(uint8_t(b)) << 8 | uint32_t(uint8_t(c)) << 16 | uint32_t(uint8_t(d)) << 24; };
    if (flags & 4)
    {
        if (four == cc('D', 'X', 'T', '1')) out.format = DXGI_FORMAT_BC1_UNORM, block = 8;
        else if (four == cc('D', 'X', 'T', '2') || four == cc('D', 'X', 'T', '3')) out.format = DXGI_FORMAT_BC2_UNORM, block = 16;
        else if (four == cc('D', 'X', 'T', '4') || four == cc('D', 'X', 'T', '5')) out.format = DXGI_FORMAT_BC3_UNORM, block = 16;
        else if (four == cc('D', 'X', '1', '0'))
        {
            at = 148;
            switch (word(32))
            {
            case DXGI_FORMAT_BC1_UNORM: case DXGI_FORMAT_BC1_UNORM_SRGB: out.format = DXGI_FORMAT_BC1_UNORM, block = 8; break;
            case DXGI_FORMAT_BC2_UNORM: case DXGI_FORMAT_BC2_UNORM_SRGB: out.format = DXGI_FORMAT_BC2_UNORM, block = 16; break;
            case DXGI_FORMAT_BC3_UNORM: case DXGI_FORMAT_BC3_UNORM_SRGB: out.format = DXGI_FORMAT_BC3_UNORM, block = 16; break;
            case DXGI_FORMAT_BC7_UNORM: case DXGI_FORMAT_BC7_UNORM_SRGB: out.format = DXGI_FORMAT_BC7_UNORM, block = 16; break;
            case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: break;
            case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: swap = true; break;
            default: return false;
            }
        }
        else
            return false;
    }
    else if ((flags & 0x40) && bits == 32)
        swap = red == 0x00FF0000;
    else
        return false;
    if (!w || !h || w > 16384 || h > 16384 || (block && ((w | h) & 3))) // (D3D12: a compressed texture's sides are multiples of 4)
        return false;
    for (uint32_t i = 0; i < mips && i < 15; i++)
    {
        PackLevel l;
        l.w = std::max(1u, w >> i), l.h = std::max(1u, h >> i);
        l.pitch = block ? (l.w + 3) / 4 * block : l.w * 4, l.rows = block ? (l.h + 3) / 4 : l.h;
        l.at = at;
        const size_t size = size_t(l.pitch) * l.rows;
        if (at + size > file.size())
            break;
        at += size;
        // (a smaller level whose sides stay multiples of 4 can be the first)
        const bool tooLarge = std::max(l.w, l.h) > maxSide && i + 1 < mips && !(block && (((l.w >> 1) | (l.h >> 1)) & 3));
        if (!(tooLarge && out.levels.empty()))
            out.levels.push_back(l);
        if (l.w == 1 && l.h == 1)
            break;
    }
    if (out.levels.empty())
    {
        why = "damaged";
        return false;
    }
    out.bytes = std::move(file);
    if (swap)
        for (const PackLevel& l : out.levels)
            for (size_t k = l.at; k < l.at + size_t(l.pitch) * l.rows; k += 4)
                std::swap(out.bytes[k], out.bytes[k + 2]);
    if (!block && out.levels.size() == 1 && !(out.levels[0].w == 1 && out.levels[0].h == 1))
    {
        out.bytes.resize(out.levels[0].at + size_t(out.levels[0].pitch) * out.levels[0].rows);
        MakeLevels(out);
    }
    return true;
}
}

bool LoadPackImage(const std::filesystem::path& file, uint32_t maxSide, PackImage& out, const char*& why)
{
    out = {};
    why = "could not be read";
    std::vector<uint8_t> data;
    if (!ReadAll(file, data))
        return false;
    if (data.size() > 4 && memcmp(data.data(), "DDS ", 4) == 0)
        return LoadDds(std::move(data), maxSide, out, why);
    return LoadWic(data, maxSide, out, why);
}
