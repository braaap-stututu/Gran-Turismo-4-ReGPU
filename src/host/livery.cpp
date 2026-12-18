// Liveries: decals projected onto the cars' bodies (see livery.h).
#include "host/livery.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "log.h"

using Microsoft::WRL::ComPtr;

namespace livery
{
namespace
{
std::vector<uint8_t> g_blob;  // the table and the atlas (kBytes) once there are decals
uint32_t g_version = 0;
bool g_on = false;
FILETIME g_stamp{};           // livery.txt's time when last read
ULONGLONG g_checked = 0;      // when it was last looked at (it is read again when it changes)

std::wstring Folder()
{
    wchar_t p[MAX_PATH];
    std::wstring exe(p, GetModuleFileNameW(nullptr, p, MAX_PATH));
    return exe.substr(0, exe.find_last_of(L"\\/") + 1) + L"livery\\";
}

// A picture as RGBA, at most `maxSide` on its longer side
bool LoadPicture(const std::wstring& path, uint32_t maxSide, std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h)
{
    static ComPtr<IWICImagingFactory> factory;
    if (!factory)
    {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))))
            return false;
    }
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> conv;
    UINT fw = 0, fh = 0;
    if (FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) || FAILED(dec->GetFrame(0, &frame)) ||
        FAILED(frame->GetSize(&fw, &fh)) || !fw || !fh || FAILED(factory->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return false;
    IWICBitmapSource* src = conv.Get();
    ComPtr<IWICBitmapScaler> scaler;
    if (std::max(fw, fh) > maxSide)
    {
        const double k = double(maxSide) / std::max(fw, fh);
        const UINT w2 = std::max(1u, UINT(fw * k)), h2 = std::max(1u, UINT(fh * k));
        if (FAILED(factory->CreateBitmapScaler(&scaler)) || FAILED(scaler->Initialize(src, w2, h2, WICBitmapInterpolationModeFant)))
            return false;
        src = scaler.Get(), fw = w2, fh = h2;
    }
    rgba.resize(size_t(fw) * fh * 4);
    if (FAILED(src->CopyPixels(nullptr, fw * 4, UINT(rgba.size()), rgba.data())))
        return false;
    w = fw, h = fh;
    return true;
}

struct Decal
{
    std::wstring picture;
    int axis = 0;     // 0 x (the sides), 1 y (the top), 2 z (the ends)
    float sign = 1;   // which side of it
    float u0 = -1, u1 = 1, v0 = -1, v1 = 1;
    bool mirror = false;
    float opacity = 1;
};

void Load()
{
    g_on = false;
    const std::wstring dir = Folder();
    FILE* file = _wfopen((dir + L"livery.txt").c_str(), L"rb");
    if (!file)
        return;
    std::vector<Decal> decals;
    char line[1024];
    int number = 0;
    while (fgets(line, sizeof line, file))
    {
        number++;
        if (char* hash = strchr(line, '#'))
            *hash = 0;
        char pic[512] = {}, side[32] = {}, w1[32] = {}, w2[32] = {};
        Decal d;
        const int n = sscanf(line, " %511s %31s %f %f %f %f %31s %31s", pic, side, &d.u0, &d.u1, &d.v0, &d.v1, w1, w2);
        if (n <= 0)
            continue;
        if (n < 6)
        {
            Log("livery: line %d: picture, side and four numbers wanted", number);
            continue;
        }
        const std::string s = side;
        if (s == "left") d.axis = 0, d.sign = -1;
        else if (s == "right") d.axis = 0, d.sign = 1;
        else if (s == "top") d.axis = 1, d.sign = 1;
        else if (s == "front") d.axis = 2, d.sign = 1;
        else if (s == "back") d.axis = 2, d.sign = -1;
        else
        {
            Log("livery: line %d: side '%s' is none of left, right, top, front, back", number, side);
            continue;
        }
        for (const char* word : { w1, w2 })
            if (!strcmp(word, "mirror"))
                d.mirror = true;
            else if (*word)
                d.opacity = std::clamp(float(atof(word)), 0.0f, 1.0f);
        const std::string p = pic;
        d.picture = dir + std::wstring(p.begin(), p.end());
        if (decals.size() < kMaxDecals)
            decals.push_back(d);
    }
    fclose(file);
    // the atlas: shelves of pictures, each at most 1024 on its longer side, 2 pixels apart
    g_blob.assign(kBytes, 0);
    float* table = reinterpret_cast<float*>(g_blob.data());
    uint32_t* rgba = reinterpret_cast<uint32_t*>(g_blob.data() + kHeaderBytes);
    uint32_t x = 0, y = 0, shelf = 0, count = 0;
    for (const Decal& d : decals)
    {
        std::vector<uint8_t> px;
        uint32_t w = 0, h = 0;
        if (!LoadPicture(d.picture, 1024, px, w, h))
        {
            Log("livery: %ls could not be read", d.picture.c_str());
            continue;
        }
        if (x + w > kAtlas)
            x = 0, y += shelf + 2, shelf = 0;
        if (y + h > kAtlas)
        {
            Log("livery: no room left in the atlas for %ls", d.picture.c_str());
            break;
        }
        for (uint32_t r = 0; r < h; r++)
            memcpy(rgba + size_t(y + r) * kAtlas + x, px.data() + size_t(r) * w * 4, size_t(w) * 4);
        float* e = table + 4 + count * 16; // 4 float4 a decal, after the count's float4
        e[0] = float(d.axis), e[1] = d.sign, e[2] = d.mirror ? 1.0f : 0.0f, e[3] = d.opacity;
        e[4] = std::min(d.u0, d.u1), e[5] = std::max(d.u0, d.u1), e[6] = std::min(d.v0, d.v1), e[7] = std::max(d.v0, d.v1);
        e[8] = float(x), e[9] = float(y), e[10] = float(w), e[11] = float(h);
        count++;
        x += w + 2, shelf = std::max(shelf, h);
    }
    reinterpret_cast<uint32_t*>(table)[0] = count;
    g_on = count > 0;
    g_version++;
    Log("livery: %u decals from livery.txt", count);
}
} // namespace

const uint8_t* Blob(uint32_t& version)
{
    static const bool off = getenv("GT4_LIVERY") && atoi(getenv("GT4_LIVERY")) == 0;
    if (off)
        return nullptr;
    const ULONGLONG now = GetTickCount64();
    if (now - g_checked >= 1000)
    {
        g_checked = now;
        WIN32_FILE_ATTRIBUTE_DATA a{};
        const bool there = GetFileAttributesExW((Folder() + L"livery.txt").c_str(), GetFileExInfoStandard, &a) != 0;
        const FILETIME stamp = there ? a.ftLastWriteTime : FILETIME{};
        if (CompareFileTime(&stamp, &g_stamp) != 0 || (g_version == 0 && there))
        {
            g_stamp = stamp;
            if (there)
                Load();
            else
                g_on = false, g_version++;
        }
    }
    version = g_version;
    return g_on ? g_blob.data() : nullptr;
}

bool On()
{
    uint32_t v;
    return Blob(v) != nullptr;
}
} // namespace livery
