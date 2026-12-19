// Liveries: decals projected onto the cars' bodies, and their editor (see livery.h).
#include "hal/game_abi.h"
#include "host/livery.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <utility>
#include <mutex>
#include <string>
#include <vector>

#include "hal/chase_camera.h" // (ChasePageRow)
#include "log.h"

using Microsoft::WRL::ComPtr;

namespace livery
{
namespace
{
const char* const kSides[5] = { "left", "right", "top", "front", "back" };

struct Decal
{
    std::string picture;
    int side = 1;
    float u = 0, v = 0, size = 0.4f, angle = 0, opacity = 1;
    bool mirror = true;
    bool glass = false, lights = false; // on the windows, on lights and trim too
    bool badges = false;                // on badges too
    float gloss = 1;                    // 1 as glossy as the paint, 0 matte
    float metal = 0;                    // 0 solid, 1 heavy flake
};
struct Livery
{
    std::wstring file;    // its path
    std::string name;
    float dims[3] = {};   // the body's box (GT4's units); 0: any car
    bool mine = true;     // on the player's car alone (with a size)
    bool said = false;    // (its file says whose: without that, or a size, it goes on every car)
    bool painted = false; // the editor's paint (its pictures beside the file)
    float paintGloss = 1; // the paint's gloss (as a decal's)
    bool metallic = false; // some of the paint is (its metal faces)
    bool paintBadges = false; // the paint goes over the badges too
    int paintSlot = -1;   // where its paint is in the blob (kPaintSlots of them)
    std::vector<Decal> decals;
    bool Sized() const { return dims[0] > 0 && dims[1] > 0 && dims[2] > 0; }
};
struct Picture
{
    std::vector<uint8_t> rgba;
    uint32_t w = 0, h = 0;
    uint32_t x = 0, y = 0; // in the atlas
    bool placed = false;
};

std::mutex g_m;
std::vector<Livery> g_liveries;
std::map<std::string, Picture> g_pictures; // by file name, loaded
std::map<std::wstring, FILETIME> g_stamps;  // the livery files as last read or written
std::vector<uint8_t> g_blob;
uint32_t g_tableVersion = 0, g_atlasVersion = 0;
bool g_any = false;
ULONGLONG g_checked = 0;
std::string g_playerCar;
std::string g_ridingCar; // (the menus' player's car)

// the editor
bool g_open = false;
int g_row = 2, g_decal = 0, g_editing = -1; // the row picked, the decal, the livery (g_liveries' index)
float g_target[3] = {};
bool g_targetSeen = false;
bool g_clickWanted = false;
float g_clickU = 0, g_clickV = 0;
uint16_t g_lastHeld = 0;
ULONGLONG g_repeatAt = 0;
unsigned g_lastMouse = 0;
bool g_dirty = false;
ULONGLONG g_changedAt = 0;
uint32_t g_rowsVersion = 1;
// painting (the editor's brush, spray can and eraser)
struct Colour { const char* name; uint8_t r, g, b; };
const Colour kColours[] = { { "White", 245, 245, 245 }, { "Black", 12, 12, 12 }, { "Red", 210, 20, 20 }, { "Orange", 245, 120, 10 },
                            { "Yellow", 250, 210, 20 }, { "Lime", 140, 220, 30 }, { "Green", 20, 140, 50 }, { "Cyan", 20, 200, 220 },
                            { "Blue", 20, 70, 220 }, { "Navy", 15, 25, 90 }, { "Purple", 120, 40, 180 }, { "Pink", 240, 110, 170 },
                            { "Silver", 190, 192, 196 }, { "Grey", 100, 100, 104 }, { "Gold", 200, 160, 60 }, { "Brown", 110, 65, 30 } };
const char* const kTools[4] = { "Decals", "Brush", "Spray can", "Eraser" };
const char* const kSurfaces[3] = { "Paint", "Lights and trim", "Glass" };
int g_tool = 0, g_colour = 0, g_paintOn = 0; // (g_paintOn: the kind of surface painted on)
float g_brush = 0.06f, g_flow = 0.7f; // the brush's radius in metres, how much a pass puts on
float g_metal = 0.0f;                 // how metallic the paint being put on is (0 solid, 1 heavy flake)
bool g_mirrorPaint = false;           // a stroke on one side made on the other too
bool g_strokeOn = false;              // the mouse button held since the last point
int g_strokeFace = 0;
float g_strokeU = 0, g_strokeV = 0;
uint64_t g_paintDirty = 0;            // bit slot * 15 + kind * 5 + face: to the GPU
uint32_t g_rng = 12345;

struct Livery;
std::wstring PaintFile(const Livery& l, int kind, int face);
std::wstring MetalFile(const Livery& l, int kind, int face);
uint8_t* PaintFace(int slot, int kind, int face);
uint8_t* MetalFace(int slot, int kind, int face);

std::wstring Folder()
{
    wchar_t p[MAX_PATH];
    std::wstring exe(p, GetModuleFileNameW(nullptr, p, MAX_PATH));
    return exe.substr(0, exe.find_last_of(L"\\/") + 1) + L"livery\\";
}
std::wstring Wide(const std::string& s)
{
    std::wstring w(size_t(MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), int(w.size()));
    if (!w.empty())
        w.pop_back();
    return w;
}
std::string Narrow(const std::wstring& w)
{
    std::string s(size_t(WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), int(s.size()), nullptr, nullptr);
    if (!s.empty())
        s.pop_back();
    return s;
}

bool LoadPicture(const std::wstring& path, uint32_t maxSide, Picture& out)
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
    out.rgba.resize(size_t(fw) * fh * 4);
    if (FAILED(src->CopyPixels(nullptr, fw * 4, UINT(out.rgba.size()), out.rgba.data())))
        return false;
    out.w = fw, out.h = fh;
    return true;
}

// The pictures in the folder, by name
std::vector<std::string> PictureFiles()
{
    std::vector<std::string> names;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((Folder() + L"*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE)
        return names;
    do
    {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            continue;
        std::wstring n = fd.cFileName, ext = n.substr(n.find_last_of(L'.') + 1);
        for (wchar_t& c : ext)
            c = wchar_t(towlower(c));
        if (ext == L"png" || ext == L"jpg" || ext == L"jpeg" || ext == L"bmp")
            names.push_back(Narrow(n));
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(names.begin(), names.end());
    return names;
}

// The table (and the atlas when its pictures changed) from g_liveries
void Build()
{
    if (g_blob.size() != kBytes)
        g_blob.assign(kBytes, 0);
    // the atlas: every picture a decal uses, on shelves, at most 1024 on its longer side, 2 pixels apart
    bool newPictures = false;
    for (const Livery& l : g_liveries)
        for (const Decal& d : l.decals)
            if (!g_pictures.count(d.picture))
            {
                Picture& p = g_pictures[d.picture];
                if (!LoadPicture(Folder() + Wide(d.picture), 1024, p))
                    Log("livery: %s could not be read", d.picture.c_str());
                newPictures = true;
            }
    if (newPictures)
    {
        uint32_t* rgba = reinterpret_cast<uint32_t*>(g_blob.data() + kHeaderBytes);
        memset(rgba, 0, size_t(kAtlas) * kAtlas * 4);
        uint32_t x = 0, y = 0, shelf = 0;
        for (auto& [name, p] : g_pictures)
        {
            p.placed = false;
            if (!p.w)
                continue;
            if (x + p.w > kAtlas)
                x = 0, y += shelf + 2, shelf = 0;
            if (y + p.h > kAtlas)
            {
                Log("livery: no room left in the atlas for %s", name.c_str());
                continue;
            }
            for (uint32_t r = 0; r < p.h; r++)
                memcpy(rgba + size_t(y + r) * kAtlas + x, p.rgba.data() + size_t(r) * p.w * 4, size_t(p.w) * 4);
            p.x = x, p.y = y, p.placed = true;
            x += p.w + 2, shelf = std::max(shelf, p.h);
        }
        g_atlasVersion++;
    }
    // the table: 80 bytes a decal after the count's 16
    memset(g_blob.data(), 0, kHeaderBytes);
    float* table = reinterpret_cast<float*>(g_blob.data());
    uint32_t count = 0;
    // a painted livery's paint first (the decals go over it): kind 5, its slot
    for (size_t li = 0; li < g_liveries.size() && count < kMaxDecals; li++)
        if (g_liveries[li].paintSlot >= 0)
        {
            float* e = table + 4 + count * (kDecalBytes / 4);
            e[0] = 5.0f, e[3] = 1.0f, e[4] = g_liveries[li].paintGloss, e[5] = g_liveries[li].paintBadges ? 1.0f : 0.0f, e[6] = g_liveries[li].metallic ? 1.0f : 0.0f, e[8] = float(g_liveries[li].paintSlot),
            e[14] = float(li);
            count++;
        }
    for (size_t li = 0; li < g_liveries.size(); li++)
        for (size_t di = 0; di < g_liveries[li].decals.size() && count < kMaxDecals; di++)
        {
            const Decal& d = g_liveries[li].decals[di];
            const auto it = g_pictures.find(d.picture);
            if (it == g_pictures.end() || !it->second.placed)
                continue;
            const Picture& p = it->second;
            float* e = table + 4 + count * (kDecalBytes / 4);
            const int axis = d.side < 2 ? 0 : d.side == 2 ? 1 : 2;
            const float sign = d.side == 0 || d.side == 4 ? -1.0f : 1.0f;
            e[0] = float(axis), e[1] = sign, e[2] = d.mirror && axis == 0 ? 1.0f : 0.0f, e[3] = d.opacity;
            e[4] = d.u, e[5] = d.v, e[6] = d.size * float(p.w) / float(p.h) * 0.5f, e[7] = d.size * 0.5f;
            e[8] = float(p.x), e[9] = float(p.y), e[10] = float(p.w), e[11] = float(p.h);
            const float a = d.angle * 3.14159265f / 180.0f;
            e[12] = std::cos(a), e[13] = std::sin(a), e[14] = float(li);
            e[15] = g_open && g_tool == 0 && int(li) == g_editing && int(di) == g_decal ? 1.0f : 0.0f; // (outlined while edited)
            e[16] = float((d.glass ? 1 : 0) | (d.lights ? 2 : 0) | (d.badges ? 4 : 0)), e[17] = d.gloss, e[18] = d.metal;
            count++;
        }
    reinterpret_cast<uint32_t*>(table)[0] = count;
    static const bool classes = getenv("GT4_LIVERY_CLASSES") && atoi(getenv("GT4_LIVERY_CLASSES")) != 0;
    reinterpret_cast<uint32_t*>(table)[1] = classes ? 1u : 0u; // (the shader tints each kind of shape: tests)
    g_any = count > 0;
    g_tableVersion++;
}

FILETIME Stamp(const std::wstring& path)
{
    WIN32_FILE_ATTRIBUTE_DATA a{};
    return GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a) ? a.ftLastWriteTime : FILETIME{};
}

// Every livery file in the folder
void LoadAll()
{
    g_liveries.clear();
    g_stamps.clear();
    std::vector<float> metals; // by g_liveries
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((Folder() + L"*.txt").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE)
    {
        do
        {
            Livery l;
            float metal = 0; // (the paint line's: for its faces without a metal picture)
            l.file = Folder() + fd.cFileName;
            FILE* f = _wfopen(l.file.c_str(), L"rb");
            if (!f)
                continue;
            g_stamps[l.file] = Stamp(l.file);
            char line[1024];
            int number = 0;
            while (fgets(line, sizeof line, f))
            {
                number++;
                if (char* hash = strchr(line, '#'))
                    *hash = 0;
                char word[32] = {};
                int at = 0;
                if (sscanf(line, " %31s%n", word, &at) != 1)
                    continue;
                const std::string w = word;
                if (w == "car")
                {
                    std::string rest = line + at;
                    rest.erase(0, rest.find_first_not_of(" \t"));
                    rest.erase(rest.find_last_not_of(" \t\r\n") + 1);
                    l.name = rest;
                }
                else if (w == "body")
                {
                    sscanf(line + at, "%f %f %f", &l.dims[0], &l.dims[1], &l.dims[2]);
                    if (l.dims[2] > 100.0f) // (a first version's file: GT4's units)
                        for (float& d : l.dims)
                            d /= kUnitsPerMetre;
                }
                else if (w == "paint")
                {
                    l.painted = true;
                    float g = 1;
                    if (sscanf(line + at, "%f", &g) == 1)
                        l.paintGloss = std::clamp(g, 0.0f, 1.0f);
                    l.paintBadges = strstr(line + at, "badges") != nullptr;
                    if (const char* m = strstr(line + at, "metallic="))
                        metal = std::clamp(float(atof(m + 9)), 0.0f, 1.0f);
                }
                else if (w == "for")
                {
                    char who[16] = {};
                    sscanf(line + at, "%15s", who);
                    l.mine = strcmp(who, "all") != 0, l.said = true;
                }
                else if (w == "decal")
                {
                    char pic[512] = {}, side[32] = {}, extra[6][32] = {};
                    Decal d;
                    d.mirror = false;
                    const int n = sscanf(line + at, " %511s %31s %f %f %f %f %f %31s %31s %31s %31s %31s %31s", pic, side, &d.u, &d.v, &d.size, &d.angle, &d.opacity,
                                         extra[0], extra[1], extra[2], extra[3], extra[4], extra[5]);
                    int s = -1;
                    for (int k = 0; k < 5; k++)
                        if (!strcmp(side, kSides[k]))
                            s = k;
                    if (n < 5 || s < 0)
                    {
                        Log("livery: %ls line %d: decal picture side u v size [angle opacity mirror] wanted", fd.cFileName, number);
                        continue;
                    }
                    d.side = s, d.picture = pic;
                    for (const char* word : extra)
                        if (!strcmp(word, "mirror"))
                            d.mirror = true;
                        else if (!strcmp(word, "glass"))
                            d.glass = true;
                        else if (!strcmp(word, "lights"))
                            d.lights = true;
                        else if (!strcmp(word, "badges"))
                            d.badges = true;
                        else if (!strncmp(word, "gloss=", 6))
                            d.gloss = std::clamp(float(atof(word + 6)), 0.0f, 1.0f);
                        else if (!strncmp(word, "metallic=", 9))
                            d.metal = std::clamp(float(atof(word + 9)), 0.0f, 1.0f);
                    d.u = std::clamp(d.u, -1.5f, 1.5f), d.v = std::clamp(d.v, -1.5f, 1.5f), d.size = std::clamp(d.size, 0.02f, 10.0f);
                    d.opacity = n >= 7 ? std::clamp(d.opacity, 0.0f, 1.0f) : 1.0f;
                    if (n < 6)
                        d.angle = 0;
                    l.decals.push_back(d);
                }
            }
            fclose(f);
            if (l.name.empty())
                l.name = Narrow(std::wstring(fd.cFileName).substr(0, wcslen(fd.cFileName) - 4));
            g_liveries.push_back(std::move(l)), metals.push_back(metal);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    // the painted liveries' paint, into the blob's slots
    if (g_blob.size() != kBytes)
        g_blob.assign(kBytes, 0);
    memset(g_blob.data() + kPaintOffset, 0, kBytes - kPaintOffset);
    int slots = 0;
    for (Livery& l : g_liveries)
    {
        if (!l.painted || slots >= int(kPaintSlots))
            continue;
        l.paintSlot = slots++;
        for (int kind = 0; kind < 3; kind++)
            for (int face = 0; face < 5; face++)
            {
                Picture p;
                if (LoadPicture(PaintFile(l, kind, face), kPaintSide, p) && p.w == kPaintSide && p.h == kPaintSide)
                    memcpy(PaintFace(l.paintSlot, kind, face), p.rgba.data(), kPaintFaceBytes);
                else
                    continue;
                uint8_t* m = MetalFace(l.paintSlot, kind, face);
                const float all = metals[size_t(&l - g_liveries.data())];
                if (GetFileAttributesW(MetalFile(l, kind, face).c_str()) != INVALID_FILE_ATTRIBUTES && LoadPicture(MetalFile(l, kind, face), kPaintSide, p) && p.w == kPaintSide &&
                    p.h == kPaintSide)
                    for (uint32_t i = 0; i < kMetalFaceBytes; i++)
                        m[i] = p.rgba[size_t(i) * 4];
                else
                    memset(m, int(std::lround(all * 255.0f)), kMetalFaceBytes);
                for (uint32_t i = 0; i < kMetalFaceBytes && !l.metallic; i++)
                    l.metallic = m[i] != 0;
            }
    }
    g_paintDirty = (uint64_t(1) << (kPaintSlots * kPaintFaces)) - 1;
    size_t decals = 0;
    for (const Livery& l : g_liveries)
        decals += l.decals.size();
    Log("livery: %zu liveries, %zu decals", g_liveries.size(), decals);
    g_editing = -1;
    Build();
}

// a paint face's picture: beside the livery's file, its name, the kind of surface's (none for the paint) and the side's
std::wstring PaintFile(const Livery& l, int kind, int face)
{
    const std::wstring base = l.file.size() > 4 ? l.file.substr(0, l.file.size() - 4) : l.file;
    return base + (kind == 1 ? L"_lights" : kind == 2 ? L"_glass" : L"") + L"_" + Wide(kSides[face]) + L".png";
}
uint8_t* PaintFace(int slot, int kind, int face)
{
    return g_blob.data() + kPaintOffset + (size_t(slot) * kPaintFaces + size_t(kind) * 5 + size_t(face)) * kPaintFaceBytes;
}

uint8_t* MetalFace(int slot, int kind, int face)
{
    return g_blob.data() + kMetalOffset + (size_t(slot) * kPaintFaces + size_t(kind) * 5 + size_t(face)) * kMetalFaceBytes;
}
std::wstring MetalFile(const Livery& l, int kind, int face)
{
    const std::wstring p = PaintFile(l, kind, face);
    return p.substr(0, p.size() - 4) + L"_metal.png";
}

bool SavePng(const std::wstring& path, const uint8_t* rgba, uint32_t w, uint32_t h)
{
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> frame;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) || FAILED(factory->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) || FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) ||
        FAILED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)) || FAILED(enc->CreateNewFrame(&frame, nullptr)) || FAILED(frame->Initialize(nullptr)) ||
        FAILED(frame->SetSize(w, h)))
        return false;
    // (PNG's encoder takes BGRA)
    std::vector<uint8_t> bgra(rgba, rgba + size_t(w) * h * 4);
    for (size_t i = 0; i < bgra.size(); i += 4)
        std::swap(bgra[i], bgra[i + 2]);
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(frame->SetPixelFormat(&fmt)) || fmt != GUID_WICPixelFormat32bppBGRA || FAILED(frame->WritePixels(h, w * 4, w * h * 4, bgra.data())) ||
        FAILED(frame->Commit()) || FAILED(enc->Commit()))
    {
        Log("livery: %ls could not be written", path.c_str());
        return false;
    }
    return true;
}

void Save(Livery& l)
{
    CreateDirectoryW(Folder().c_str(), nullptr);
    if (l.file.empty())
    {
        std::string base;
        for (const char c : l.name)
            base += isalnum(uint8_t(c)) ? c : '_';
        if (base.empty())
            base = "car";
        std::wstring file = Folder() + Wide(base) + L".txt";
        for (int k = 2; GetFileAttributesW(file.c_str()) != INVALID_FILE_ATTRIBUTES; k++)
            file = Folder() + Wide(base) + L"_" + std::to_wstring(k) + L".txt";
        l.file = file;
    }
    FILE* f = _wfopen(l.file.c_str(), L"wb");
    if (!f)
    {
        Log("livery: %ls could not be written", l.file.c_str());
        return;
    }
    fprintf(f, "# GT4 livery (src/host/livery.h). decal picture side u v size angle opacity [mirror]\n");
    fprintf(f, "car %s\n", l.name.c_str());
    if (l.Sized())
        fprintf(f, "body %.3f %.3f %.3f\nfor %s\n", l.dims[0], l.dims[1], l.dims[2], l.mine ? "mine" : "all");
    for (const Decal& d : l.decals)
    {
        fprintf(f, "decal %s %s %.3f %.3f %.3f %.1f %.2f%s%s%s%s", d.picture.c_str(), kSides[d.side], d.u, d.v, d.size, d.angle, d.opacity, d.mirror ? " mirror" : "",
                d.glass ? " glass" : "", d.lights ? " lights" : "", d.badges ? " badges" : "");
        if (d.gloss != 1.0f)
            fprintf(f, " gloss=%.2f", d.gloss);
        if (d.metal > 0.0f)
            fprintf(f, " metallic=%.2f", d.metal);
        fprintf(f, "\n");
    }
    if (l.painted && l.paintSlot >= 0)
    {
        fprintf(f, "paint %.2f%s\n", l.paintGloss, l.paintBadges ? " badges" : "");
        for (int kind = 0; kind < 3; kind++)
            for (int face = 0; face < 5; face++)
            {
                const uint8_t* px = PaintFace(l.paintSlot, kind, face);
                bool any = false;
                for (uint32_t i = 3; i < kPaintFaceBytes && !any; i += 4)
                    any = px[i] != 0;
                if (any || kind == 0) // (the lights' and glass's only when painted)
                    SavePng(PaintFile(l, kind, face), px, kPaintSide, kPaintSide);
                else
                    DeleteFileW(PaintFile(l, kind, face).c_str());
                // (how metallic, where any of it is)
                const uint8_t* m = MetalFace(l.paintSlot, kind, face);
                bool metal = false;
                for (uint32_t i = 0; i < kMetalFaceBytes && !metal; i++)
                    metal = m[i] != 0 && px[size_t(i) * 4 + 3] != 0;
                if (metal)
                {
                    std::vector<uint8_t> grey(kPaintFaceBytes, 255);
                    for (uint32_t i = 0; i < kMetalFaceBytes; i++)
                        grey[size_t(i) * 4] = grey[size_t(i) * 4 + 1] = grey[size_t(i) * 4 + 2] = m[i];
                    SavePng(MetalFile(l, kind, face), grey.data(), kPaintSide, kPaintSide);
                }
                else
                    DeleteFileW(MetalFile(l, kind, face).c_str());
            }
    }
    fclose(f);
    g_stamps[l.file] = Stamp(l.file);
}

// whether any livery file was changed, added or removed since it was read
bool FilesChanged()
{
    std::map<std::wstring, FILETIME> now;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((Folder() + L"*.txt").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE)
    {
        do
            now[Folder() + fd.cFileName] = fd.ftLastWriteTime;
        while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (now.size() != g_stamps.size())
        return true;
    for (const auto& [file, t] : now)
    {
        const auto it = g_stamps.find(file);
        if (it == g_stamps.end() || CompareFileTime(&it->second, &t) != 0)
            return true;
    }
    return false;
}

// The menu page (events.cpp's notes): whether it shows the player's own cars (not a dealer's, a prize's or the
// Arcade's choice)
std::string g_page;
bool OwnCarsShown()
{
    static const char* const kOthers[] = { "NationRoot", "DealerRoot", "BuyCarRoot", "UsedCarRoot", "PrizeRoot", "CarRoot", "MakerRoot",
                                           "MissionRoot", "LicenseRoot", "LicenseDetailRoot" };
    for (const char* o : kOthers)
        if (g_page == o)
            return false;
    return true;
}

bool Off()
{
    static const bool off = getenv("GT4_LIVERY") && atoi(getenv("GT4_LIVERY")) == 0;
    return off;
}

// how far apart two bodies' sizes are: the largest share of the three
float SizeOff(const float a[3], const float b[3])
{
    float err = 0;
    for (int c = 0; c < 3; c++)
        err = std::max(err, std::fabs(a[c] - b[c]) / std::max(b[c], 0.1f));
    return err;
}

// who: 1 the player's car in a race, 0 another car in a race, 2 no race (a menu's car)
int MatchLocked(const float dims[3], bool sizedOnly, int who = 2)
{
    // in a race, the player's car: its own livery by its name (a body's size changes a little with its level of detail)
    if (who == 1 && !g_playerCar.empty())
        for (size_t i = 0; i < g_liveries.size(); i++)
            if (g_liveries[i].mine && g_liveries[i].name == g_playerCar)
                return int(i);
    // on the screens of the player's own cars, the riding car (its name from the garage): its livery on a body of about
    // its size (the menus' models are drawn otherwise than a race's, and another of the player's cars may be shown)
    const bool own = who == 2 && OwnCarsShown();
    if (own && !g_ridingCar.empty())
        for (size_t i = 0; i < g_liveries.size(); i++)
            if (g_liveries[i].mine && g_liveries[i].name == g_ridingCar && (!g_liveries[i].Sized() || SizeOff(g_liveries[i].dims, dims) < 0.15f))
                return int(i);
    int best = -1, any = -1;
    float bestErr = 0.08f;
    for (size_t i = 0; i < g_liveries.size(); i++)
    {
        const Livery& l = g_liveries[i];
        if (!l.Sized())
        {
            if (any < 0 && !(l.mine && l.said && !(who == 1 || (own && g_ridingCar.empty()))))
                any = int(i);
            continue;
        }
        // (a livery for the player's car alone, by size: a race's player's car whose name has none, or a menu's car
        // where the riding car is not known)
        if (l.mine && !(who == 1 || (own && g_ridingCar.empty())))
            continue;
        const float err = SizeOff(l.dims, dims);
        if (err < bestErr)
            bestErr = err, best = int(i);
    }
    return best >= 0 || sizedOnly ? best : any;
}

void Changed()
{
    g_dirty = true, g_changedAt = GetTickCount64(), g_rowsVersion++;
    Build();
}

// half a paint face's size in metres (its u, v), from the livery's body (a middling car's without one)
void FaceHalf(const Livery& l, int face, float& hu, float& hv)
{
    const float d[3] = { l.Sized() ? l.dims[0] : 1.8f, l.Sized() ? l.dims[1] : 1.3f, l.Sized() ? l.dims[2] : 4.3f };
    hu = (face < 2 ? d[2] : d[0]) * 0.5f, hv = (face == 2 ? d[2] : d[1]) * 0.5f;
}

// the livery's paint slot, one taken (and cleared) if it has none: -1 when all are in use
int PaintSlot(Livery& l)
{
    if (l.paintSlot >= 0)
        return l.paintSlot;
    bool used[kPaintSlots] = {};
    for (const Livery& o : g_liveries)
        if (o.paintSlot >= 0)
            used[o.paintSlot] = true;
    for (int s = 0; s < int(kPaintSlots); s++)
        if (!used[s])
        {
            l.paintSlot = s;
            memset(PaintFace(s, 0, 0), 0, size_t(kPaintFaces) * kPaintFaceBytes);
            memset(MetalFace(s, 0, 0), 0, size_t(kPaintFaces) * kMetalFaceBytes);
            g_paintDirty |= ((uint64_t(1) << kPaintFaces) - 1) << (s * kPaintFaces);
            Build();
            return s;
        }
    Log("livery: paint on at most %u cars", kPaintSlots);
    return -1;
}

float Random() // 0..1
{
    g_rng = g_rng * 1664525u + 1013904223u;
    return float(g_rng >> 8) / 16777216.0f;
}

// One dab of the brush, spray can or eraser at u, v (-1..1) of a face
void Stamp(Livery& l, int face, float u, float v)
{
    const int s = PaintSlot(l);
    if (s < 0 || g_blob.size() != kBytes)
        return;
    float hu, hv;
    FaceHalf(l, face, hu, hv);
    const float n = float(kPaintSide);
    const float cx = (u * 0.5f + 0.5f) * n, cy = (0.5f - v * 0.5f) * n;
    const float rx = std::max(g_brush / (2.0f * hu) * n, 0.75f), ry = std::max(g_brush / (2.0f * hv) * n, 0.75f);
    uint8_t* px = PaintFace(s, g_paintOn, face);
    uint8_t* metal = MetalFace(s, g_paintOn, face);
    const Colour& col = kColours[g_colour];
    const auto put = [&](int x, int y, float a) {
        if (x < 0 || y < 0 || x >= int(kPaintSide) || y >= int(kPaintSide) || a <= 0.0f)
            return;
        uint8_t* p = px + (size_t(y) * kPaintSide + size_t(x)) * 4;
        if (g_tool == 3)
        {
            p[3] = uint8_t(std::lround(float(p[3]) * (1.0f - a)));
            return;
        }
        const float da = float(p[3]) / 255.0f, oa = a + da * (1.0f - a);
        const uint8_t c[3] = { col.r, col.g, col.b };
        for (int k = 0; k < 3; k++)
            p[k] = uint8_t(std::clamp((float(c[k]) * a + float(p[k]) * da * (1.0f - a)) / std::max(oa, 1e-6f) + 0.5f, 0.0f, 255.0f));
        p[3] = uint8_t(std::lround(oa * 255.0f));
        uint8_t& m = metal[size_t(y) * kPaintSide + size_t(x)];
        m = uint8_t(std::clamp((g_metal * 255.0f * a + float(m) * da * (1.0f - a)) / std::max(oa, 1e-6f) + 0.5f, 0.0f, 255.0f));
    };
    if (g_tool == 2) // the spray can: a mist of dots, thickest in the middle
    {
        const int dots = int(std::clamp(rx * ry * 0.8f, 6.0f, 4000.0f));
        for (int k = 0; k < dots; k++)
        {
            const float r = 0.45f * std::sqrt(-2.0f * std::log(std::max(Random(), 1e-6f))), a = 6.2831853f * Random();
            put(int(std::floor(cx + r * std::cos(a) * rx)), int(std::floor(cy + r * std::sin(a) * ry)), g_flow * 0.45f);
        }
    }
    else // the brush and the eraser: a round dab with a soft edge
        for (int y = int(std::floor(cy - ry - 1)); y <= int(std::ceil(cy + ry + 1)); y++)
            for (int x = int(std::floor(cx - rx - 1)); x <= int(std::ceil(cx + rx + 1)); x++)
            {
                const float dx = (float(x) + 0.5f - cx) / rx, dy = (float(y) + 0.5f - cy) / ry;
                const float d = std::sqrt(dx * dx + dy * dy);
                put(x, y, g_flow * std::clamp((1.0f - d) / 0.25f, 0.0f, 1.0f) * (g_tool == 3 ? 0.6f : 0.4f));
            }
    g_paintDirty |= uint64_t(1) << (s * kPaintFaces + g_paintOn * 5 + face);
    if (!l.painted)
        l.painted = true, g_rowsVersion++;
    if (g_metal > 0.0f && g_tool != 3 && !l.metallic)
        l.metallic = true, Build();
    g_dirty = true, g_changedAt = GetTickCount64();
}

// The stroke on to u, v of a face: dabs every third of the brush's radius from the last point
void StrokeTo(Livery& l, int face, float u, float v)
{
    const auto dab = [&](float su, float sv) {
        Stamp(l, face, su, sv);
        if (g_mirrorPaint && face < 2)
            Stamp(l, 1 - face, su, sv);
    };
    if (g_strokeOn && g_strokeFace == face)
    {
        float hu, hv;
        FaceHalf(l, face, hu, hv);
        const float metres = std::hypot((u - g_strokeU) * hu, (v - g_strokeV) * hv);
        const int steps = std::clamp(int(std::ceil(metres / std::max(g_brush * 0.33f, 0.003f))), 1, 400);
        for (int k = 1; k <= steps; k++)
            dab(g_strokeU + (u - g_strokeU) * float(k) / float(steps), g_strokeV + (v - g_strokeV) * float(k) / float(steps));
    }
    else
        dab(u, v);
    g_strokeOn = true, g_strokeFace = face, g_strokeU = u, g_strokeV = v;
}
} // namespace

const uint8_t* Blob(uint32_t& tableVersion, uint32_t& atlasVersion)
{
    if (Off())
        return nullptr;
    std::lock_guard lock(g_m);
    const ULONGLONG now = GetTickCount64();
    if (g_tableVersion == 0)
        g_checked = now, LoadAll();
    else if (now - g_checked >= 1000)
    {
        g_checked = now;
        if (g_dirty && now - g_changedAt > 500 && g_editing >= 0 && g_editing < int(g_liveries.size()))
            Save(g_liveries[size_t(g_editing)]), g_dirty = false;
        else if (!g_dirty && FilesChanged())
        {
            const std::string keep = g_editing >= 0 && g_editing < int(g_liveries.size()) ? Narrow(g_liveries[size_t(g_editing)].file) : "";
            LoadAll();
            for (size_t i = 0; i < g_liveries.size(); i++)
                if (Narrow(g_liveries[i].file) == keep)
                    g_editing = int(i);
            g_rowsVersion++;
        }
    }
    tableVersion = g_tableVersion, atlasVersion = g_atlasVersion;
    return g_any || g_open ? g_blob.data() : nullptr;
}

bool HeadlightTint(int livery, float rgb[3])
{
    std::lock_guard lock(g_m);
    if (livery < 0 || livery >= int(g_liveries.size()) || g_liveries[size_t(livery)].paintSlot < 0 || g_blob.size() != kBytes)
        return false;
    // (kept until the paint changes: the face is a quarter of a million pixels)
    static uint64_t seenDirty = ~0ull;
    static int seenLivery = -1;
    static float tint[3];
    static bool have = false;
    static uint32_t seenVersion = 0;
    if (seenLivery != livery || seenVersion != g_tableVersion || seenDirty != g_paintDirty)
    {
        seenLivery = livery, seenVersion = g_tableVersion, seenDirty = g_paintDirty;
        const uint8_t* px = PaintFace(g_liveries[size_t(livery)].paintSlot, 1, 3); // (lights and trim, the front)
        double sum[3] = {}, alpha = 0, painted = 0;
        for (uint32_t i = 0; i < kPaintFaceBytes; i += 4)
            if (const float a = float(px[i + 3]) / 255.0f; a > 0.02f)
            {
                for (int c = 0; c < 3; c++)
                    sum[c] += px[i + c] * a;
                alpha += a, painted++;
            }
        have = alpha > 4.0;
        if (have)
        {
            const double hi = std::max({ sum[0], sum[1], sum[2], 1e-6 }), cover = std::min(1.0, alpha / painted);
            for (int c = 0; c < 3; c++)
                tint[c] = float(1.0 - cover + cover * sum[c] / hi);
        }
    }
    if (have)
        memcpy(rgb, tint, sizeof tint);
    return have;
}

uint64_t TakePaintDirty()
{
    std::lock_guard lock(g_m);
    return std::exchange(g_paintDirty, uint64_t(0));
}

unsigned EditorPickClasses()
{
    std::lock_guard lock(g_m);
    // (bit LiveryClass: 0 paint, 1 lights and trim, 2 glass, 4 badges)
    const Livery* l = g_editing >= 0 && g_editing < int(g_liveries.size()) ? &g_liveries[size_t(g_editing)] : nullptr;
    if (g_tool != 0)
        return (1u << g_paintOn) | (g_paintOn == 0 && l && l->paintBadges ? 16u : 0u);
    const Decal* d = l && !l->decals.empty() ? &l->decals[size_t(std::clamp(g_decal, 0, int(l->decals.size()) - 1))] : nullptr;
    return 1u | 2u | 16u | (d && d->glass ? 4u : 0u);
}

void Copy(uint8_t* dst, size_t from, size_t bytes)
{
    std::lock_guard lock(g_m);
    if (g_blob.size() >= from + bytes)
        memcpy(dst, g_blob.data() + from, bytes);
}

bool On()
{
    uint32_t a, b;
    return Blob(a, b) != nullptr;
}

int Match(const float dims[3], int who)
{
    std::lock_guard lock(g_m);
    return MatchLocked(dims, false, who);
}

// --- the editor

bool EditorOpen() { return g_open; }

void EditorToggle()
{
    if (Off())
        return;
    std::lock_guard lock(g_m);
    g_open = !g_open;
    if (!g_open && g_dirty && g_editing >= 0 && g_editing < int(g_liveries.size()))
        Save(g_liveries[size_t(g_editing)]), g_dirty = false;
    g_targetSeen = false, g_rowsVersion++;
    Build();
    Log("livery: editor %s", g_open ? "opened" : "closed");
}

void EditorTarget(const float dims[3], bool race)
{
    std::lock_guard lock(g_m);
    memcpy(g_target, dims, sizeof g_target);
    if (g_targetSeen)
        return;
    g_targetSeen = true;
    // the livery of the car in front of the camera, or a new one for it (written with its first decal)
    // (in a race the car's name is the race's, in the menus the riding car's)
    const std::string& car = race ? g_playerCar : g_ridingCar;
    const int found = MatchLocked(dims, true, race ? 1 : 2);
    if (found >= 0)
        g_editing = found;
    else
    {
        Livery l;
        l.name = car.empty() ? "My car" : car;
        memcpy(l.dims, dims, sizeof l.dims);
        g_liveries.push_back(l);
        g_editing = int(g_liveries.size()) - 1;
    }
    g_decal = std::min<int>(g_decal, std::max<int>(0, int(g_liveries[size_t(g_editing)].decals.size()) - 1));
    g_rowsVersion++;
    Build();
}

void EditorPicked(int side, float u, float v)
{
    std::lock_guard lock(g_m);
    if (g_editing < 0 || g_editing >= int(g_liveries.size()))
        return;
    Livery& l = g_liveries[size_t(g_editing)];
    if (g_tool != 0) // (painting: the stroke goes on to where the mouse is)
    {
        StrokeTo(l, side, u, v);
        return;
    }
    if (l.decals.empty())
    {
        const std::vector<std::string> pics = PictureFiles();
        if (pics.empty())
            return;
        Decal d;
        d.picture = pics[0];
        l.decals.push_back(d), g_decal = 0;
    }
    Decal& d = l.decals[size_t(std::clamp(g_decal, 0, int(l.decals.size()) - 1))];
    d.side = side, d.u = u, d.v = v;
    Changed();
}

bool EditorTakeClick(float& u, float& v)
{
    std::lock_guard lock(g_m);
    if (!g_open || !g_clickWanted)
        return false;
    g_clickWanted = false, u = g_clickU, v = g_clickV;
    return true;
}

namespace
{
enum Row { kCar, kMine, kTool, kPaintOn, kColour, kMetal, kAllMetal, kBrush, kFlow, kPaintGloss, kPaintBadges, kMirrorPaint, kClearPaint, kDecal, kPicture, kSide, kU, kV, kSize,
           kAngle, kOpacity, kGloss, kDecalMetal, kMirror, kOnGlass, kOnLights, kOnBadges, kAdd, kRemove, kRows };
// The rows shown: those of the tool in hand
bool Shown(int row)
{
    if (row <= kTool)
        return true;
    if (row >= kDecal)
        return g_tool == 0;
    if (g_tool == 3) // (the eraser: no colour)
        return row == kPaintOn || row == kBrush || row == kFlow || row == kMirrorPaint || row == kClearPaint;
    return g_tool != 0;
}
}

void EditorInput(uint16_t held, float mouseU, float mouseV, unsigned mouseButtons, int wheel, bool shift)
{
    std::lock_guard lock(g_m);
    if (!g_open)
        return;
    const uint16_t pressed = held & ~g_lastHeld;
    const ULONGLONG now = GetTickCount64();
    const uint16_t lr = (1u << 5) | (1u << 7), ud = (1u << 4) | (1u << 6);
    bool repeat = false;
    if (held & (lr | ud) & g_lastHeld)
    {
        if (now >= g_repeatAt)
            repeat = true, g_repeatAt = now + 60;
    }
    else
        g_repeatAt = now + 350;
    g_lastHeld = held;
    const uint16_t act = pressed | (repeat ? held & (lr | ud) : 0);
    // the mouse: a click or a drag puts the decal there (the renderer finds where on the car)
    if ((mouseButtons & 1) && mouseU >= 0 && mouseU <= 1 && mouseV >= 0 && mouseV <= 1)
        g_clickWanted = true, g_clickU = mouseU, g_clickV = mouseV;
    if (!(mouseButtons & 1))
        g_strokeOn = false;
    g_lastMouse = mouseButtons;
    if (act & (1u << 4))
        do
            g_row = (g_row + kRows - 1) % kRows, g_rowsVersion++;
        while (!Shown(g_row));
    if (act & (1u << 6))
        do
            g_row = (g_row + 1) % kRows, g_rowsVersion++;
        while (!Shown(g_row));
    if (g_editing < 0 || g_editing >= int(g_liveries.size()))
        return;
    Livery& l = g_liveries[size_t(g_editing)];
    const int step = (act & (1u << 5)) ? 1 : (act & (1u << 7)) ? -1 : 0;
    const bool pick = (pressed & (1u << 14)) != 0;
    Decal* d = l.decals.empty() ? nullptr : &l.decals[size_t(std::clamp(g_decal, 0, int(l.decals.size()) - 1))];
    if (wheel && g_tool != 0)
    {
        g_brush = std::clamp(g_brush * std::pow(1.12f, float(wheel)), 0.005f, 1.0f), g_rowsVersion++;
        return;
    }
    if (d && wheel)
    {
        if (shift)
            d->angle = std::remainder(d->angle + 5.0f * float(wheel), 360.0f);
        else
            d->size = std::clamp(d->size * std::pow(1.08f, float(wheel)), 0.02f, 10.0f);
        Changed();
    }
    if (!step && !pick)
        return;
    switch (g_row)
    {
    case kTool:
        g_tool = (g_tool + (step ? step : 1) + 4) % 4, g_rowsVersion++, Build();
        break;
    case kPaintOn:
        g_paintOn = (g_paintOn + (step ? step : 1) + 3) % 3, g_rowsVersion++;
        break;
    case kMetal:
        g_metal = std::clamp(g_metal + 0.1f * float(step ? step : 1), 0.0f, 1.0f), g_rowsVersion++;
        break;
    case kAllMetal:
        if (pick && l.paintSlot >= 0)
        {
            memset(MetalFace(l.paintSlot, g_paintOn, 0), int(std::lround(g_metal * 255.0f)), size_t(5) * kMetalFaceBytes); // (the kind of surface being painted)
            g_paintDirty |= uint64_t(31) << (l.paintSlot * kPaintFaces + g_paintOn * 5);
            l.metallic |= g_metal > 0.0f, Changed();
        }
        break;
    case kDecalMetal:
        if (d)
            d->metal = std::clamp(d->metal + 0.1f * float(step ? step : 1), 0.0f, 1.0f), Changed();
        break;
    case kPaintGloss:
        l.paintGloss = std::clamp(l.paintGloss + 0.1f * float(step ? step : 1), 0.0f, 1.0f), Changed();
        break;
    case kGloss:
        if (d)
            d->gloss = std::clamp(d->gloss + 0.1f * float(step ? step : 1), 0.0f, 1.0f), Changed();
        break;
    case kOnGlass:
        if (d)
            d->glass = !d->glass, Changed();
        break;
    case kOnLights:
        if (d)
            d->lights = !d->lights, Changed();
        break;
    case kOnBadges:
        if (d)
            d->badges = !d->badges, Changed();
        break;
    case kPaintBadges:
        l.paintBadges = !l.paintBadges, Changed();
        break;
    case kColour:
        g_colour = (g_colour + (step ? step : 1) + int(std::size(kColours))) % int(std::size(kColours)), g_rowsVersion++;
        break;
    case kBrush:
        g_brush = std::clamp(g_brush * (step < 0 ? 1.0f / 1.12f : 1.12f), 0.005f, 1.0f), g_rowsVersion++;
        break;
    case kFlow:
        g_flow = std::clamp(g_flow + 0.05f * float(step ? step : 1), 0.05f, 1.0f), g_rowsVersion++;
        break;
    case kMirrorPaint:
        g_mirrorPaint = !g_mirrorPaint, g_rowsVersion++;
        break;
    case kClearPaint:
        if (pick && l.paintSlot >= 0)
        {
            memset(PaintFace(l.paintSlot, g_paintOn, 0), 0, size_t(5) * kPaintFaceBytes); // (the kind of surface being painted)
            g_paintDirty |= uint64_t(31) << (l.paintSlot * kPaintFaces + g_paintOn * 5);
            Changed();
        }
        break;
    case kDecal:
        if (!l.decals.empty())
            g_decal = (g_decal + step + int(l.decals.size())) % int(l.decals.size()), g_rowsVersion++, Build();
        break;
    case kPicture:
        if (d)
        {
            const std::vector<std::string> pics = PictureFiles();
            if (!pics.empty())
            {
                int at = int(std::find(pics.begin(), pics.end(), d->picture) - pics.begin());
                at = (at + step + int(pics.size())) % int(pics.size());
                d->picture = pics[size_t(at)], Changed();
            }
        }
        break;
    case kSide:
        if (d)
            d->side = (d->side + step + 5) % 5, Changed();
        break;
    case kU:
        if (d)
            d->u = std::clamp(d->u + 0.02f * float(step), -1.5f, 1.5f), Changed();
        break;
    case kV:
        if (d)
            d->v = std::clamp(d->v + 0.02f * float(step), -1.5f, 1.5f), Changed();
        break;
    case kSize:
        if (d)
            d->size = std::clamp(d->size * (step > 0 ? 1.05f : 1.0f / 1.05f), 0.02f, 10.0f), Changed();
        break;
    case kAngle:
        if (d)
            d->angle = std::remainder(d->angle + 5.0f * float(step), 360.0f), Changed();
        break;
    case kOpacity:
        if (d)
            d->opacity = std::clamp(d->opacity + 0.05f * float(step), 0.0f, 1.0f), Changed();
        break;
    case kMirror:
        if (d)
            d->mirror = !d->mirror, Changed();
        break;
    case kMine:
        l.mine = !l.mine, Changed();
        break;
    case kAdd:
        if (pick)
        {
            const std::vector<std::string> pics = PictureFiles();
            if (!pics.empty() && l.decals.size() < kMaxDecals)
            {
                Decal n = d ? *d : Decal{};
                if (!d)
                    n.picture = pics[0];
                n.v = std::clamp(n.v - 0.2f, -1.0f, 1.0f);
                l.decals.push_back(n), g_decal = int(l.decals.size()) - 1, Changed();
            }
        }
        break;
    case kRemove:
        if (pick && d)
        {
            l.decals.erase(l.decals.begin() + std::clamp(g_decal, 0, int(l.decals.size()) - 1));
            g_decal = std::max(0, g_decal - 1), Changed();
        }
        break;
    default:
        break;
    }
}

int EditorRows(ChasePageRow* rows, int max, int& selected, uint32_t& version)
{
    std::lock_guard lock(g_m);
    version = g_rowsVersion;
    selected = g_row;
    const Livery* l = g_editing >= 0 && g_editing < int(g_liveries.size()) ? &g_liveries[size_t(g_editing)] : nullptr;
    const Decal* d = l && !l->decals.empty() ? &l->decals[size_t(std::clamp(g_decal, 0, int(l->decals.size()) - 1))] : nullptr;
    int n = 0;
    const auto row = [&](const char* label, const char* value, float fill = -1.0f) -> ChasePageRow& {
        ChasePageRow& r = rows[n++];
        r = ChasePageRow{};
        snprintf(r.label, sizeof r.label, "%s", label);
        snprintf(r.value, sizeof r.value, "%s", value);
        r.fill = fill;
        return r;
    };
    char v[64];
    if (max < kRows)
        return 0;
    row("Car", l ? l->name.c_str() : (g_targetSeen ? "" : "your car is not in sight"));
    ChasePageRow& mine = row("On your car only (or all of this model)", "");
    mine.check = true, mine.checked = l && l->mine;
    row("Tool (hold the mouse button on the car)", kTools[g_tool]);
    row("Paint on", kSurfaces[g_paintOn]);
    row("Colour", kColours[g_colour].name);
    const auto finish = [](float m) { return m <= 0.05f ? "solid" : m <= 0.35f ? "fine metallic" : m <= 0.75f ? "metallic" : "heavy flake"; };
    row("Finish", finish(g_metal), g_metal);
    row("Give all the paint this finish", "", -1.0f).button = true;
    snprintf(v, sizeof v, "%.1f cm", g_brush * 100.0f);
    row("Brush size (wheel)", v, std::clamp(std::log(g_brush / 0.005f) / std::log(200.0f), 0.0f, 1.0f));
    snprintf(v, sizeof v, "%.0f %%", g_flow * 100.0f);
    row("Flow", v, g_flow);
    snprintf(v, sizeof v, "%s", !l ? "" : l->paintGloss >= 0.95f ? "as the paint" : l->paintGloss <= 0.05f ? "matte" : "satin");
    row("Paint gloss", v, l ? l->paintGloss : -1.0f);
    ChasePageRow& pb = row("Paint over badges", "");
    pb.check = true, pb.checked = l && l->paintBadges;
    ChasePageRow& mp = row("Paint both sides at once", "");
    mp.check = true, mp.checked = g_mirrorPaint;
    row("Clear the paint", "", -1.0f).button = true;
    snprintf(v, sizeof v, l && !l->decals.empty() ? "%d of %zu" : "none yet", g_decal + 1, l ? l->decals.size() : size_t(0));
    row("Decal", v);
    row("Picture", d ? d->picture.c_str() : "click the car");
    row("Side", d ? kSides[d->side] : "-");
    snprintf(v, sizeof v, "%.2f", d ? d->u : 0.0f);
    row(d && d->side == 2 ? "Across" : "Along", v, d ? std::clamp((d->u + 1) * 0.5f, 0.0f, 1.0f) : -1.0f);
    snprintf(v, sizeof v, "%.2f", d ? d->v : 0.0f);
    row(d && d->side == 2 ? "Along" : "Up", v, d ? std::clamp((d->v + 1) * 0.5f, 0.0f, 1.0f) : -1.0f);
    snprintf(v, sizeof v, "%.2f m", d ? d->size : 0.0f);
    row("Size (wheel)", v, d ? std::clamp(d->size / 3.0f, 0.0f, 1.0f) : -1.0f);
    snprintf(v, sizeof v, "%.0f deg", d ? d->angle : 0.0f);
    row("Angle (Shift+wheel)", v, d ? (d->angle + 180.0f) / 360.0f : -1.0f);
    snprintf(v, sizeof v, "%.0f %%", d ? d->opacity * 100.0f : 0.0f);
    row("Opacity", v, d ? d->opacity : -1.0f);
    snprintf(v, sizeof v, "%s", !d ? "" : d->gloss >= 0.95f ? "as the paint" : d->gloss <= 0.05f ? "matte" : "satin");
    row("Gloss", v, d ? d->gloss : -1.0f);
    row("Decal finish", d ? finish(d->metal) : "", d ? d->metal : -1.0f);
    ChasePageRow& m = row("Mirror on the other side", "");
    m.check = true, m.checked = d && d->mirror;
    ChasePageRow& og = row("On glass too", "");
    og.check = true, og.checked = d && d->glass;
    ChasePageRow& ol = row("On lights and trim too", "");
    ol.check = true, ol.checked = d && d->lights;
    ChasePageRow& ob = row("On badges too", "");
    ob.check = true, ob.checked = d && d->badges;
    row("Add a decal", "", -1.0f).button = true;
    row("Remove this decal", "", -1.0f).button = true;
    // (the other tools' rows left out)
    int shown = 0;
    for (int k = 0; k < n; k++)
        if (Shown(k))
        {
            if (k == g_row)
                selected = shown;
            rows[shown++] = rows[k];
        }
    return shown;
}

void SetRidingCar(const char* name)
{
    if (!name)
        return;
    std::string n = name;
    for (char& c : n)
        if (c == '`')
            c = '\''; // (GT4 writes an apostrophe as a backquote)
    std::lock_guard lock(g_m);
    if (n != g_ridingCar)
        Log("livery: riding car %s", n.c_str());
    g_ridingCar = n;
}

void SetPlayerCar(const char* name)
{
    if (!name)
        return;
    std::lock_guard lock(g_m);
    g_playerCar = name;
}

std::string PlayerCar()
{
    std::lock_guard lock(g_m);
    return g_playerCar;
}

bool WantsCarName() { return !Off(); }

namespace
{
std::mutex g_placeLock;
std::vector<Places> g_places; // newest first
}
void SetPlaces(const float (*at)[3], int count, int player)
{
    std::lock_guard lock(g_placeLock);
    if (!g_places.empty() && (g_places[0].count != count || g_places[0].player != player))
        g_places.clear(); // (another race)
    Places p;
    p.count = std::clamp(count, 0, kMaxCars), p.player = player;
    memcpy(p.at, at, size_t(p.count) * sizeof p.at[0]);
    if (g_places.size() >= kPlaces)
        g_places.pop_back();
    g_places.insert(g_places.begin(), p);
}
void ForgetPlaces()
{
    std::lock_guard lock(g_placeLock);
    g_places.clear();
}
void RacePlaces(std::vector<Places>& out)
{
    std::lock_guard lock(g_placeLock);
    out = g_places;
}

void NotePage(const char* page)
{
    if (!page)
        return;
    const std::string p = page;
    if (p.find("Dialog") != std::string::npos || p.find("Popup") != std::string::npos || p == "LoadRoot" || p == "MovieRoot")
        return;
    {
        std::lock_guard lock(g_m);
        g_page = p;
    }
    ForgetPlaces(); // (a screen outside the race)
}

} // namespace livery

// --- from the game's code (src/game/runtime/telemetry.c)
extern "C" int GT4_GAME_ABI gt4_livery_wanted(void) { return livery::WantsCarName() ? 1 : 0; }
extern "C" void GT4_GAME_ABI gt4_livery_riding_car(const char* name) { livery::SetRidingCar(name); }
extern "C" void GT4_GAME_ABI gt4_livery_places(const float (*places)[3], int count, int player) { livery::SetPlaces(places, count, player); }
