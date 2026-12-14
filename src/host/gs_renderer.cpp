// GS renderer, first version (docs/ARCHITECTURE.md, "Graphics"; structure after ReGPU's
// renderer.cpp: PSO cache, upload ring per frame, render targets per guest frame buffer).
//
// Each frame's primitives (src/hal/gs.cpp) are drawn on the GPU into a render target per GS
// frame buffer (FRAME.FBP), at render_scale times the GS's own resolution. The buffer the CRT
// shows (DISPFB2.FBP) is then drawn into the window's picture rectangle. Covered so far:
// triangles, strips, fans and sprites; flat and Gouraud colour; PSMCT32/24 textures decoded from
// the GS local memory (modulate/decal); alpha blending (Cs-Cd)*As+Cd; the alpha test with its
// failure modes; a Z buffer per ZBUF.ZBP. Not yet: other blend equations, other texture formats, CLUTs, frame buffer feedback, points.
#include <set>
#include <string>
#include "gs_renderer.h"
#include "hal/kernel.h"

#include <d3d12.h>
#include <emmintrin.h>
#include <d3dcompiler.h>
#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "hal/gs.h"
#include "hal/gs_mem.h"
#include "log.h"
#include "boot_screen.h"
#include "hal/chase_camera.h"
#include "hal/hud_art.h"
#include "hal/texpack.h"
#include "host/texpack_load.h"
#include "hal/ultrawide.h"
#include "hal/triple.h"
#include "host/xr.h"
#include "png.h"
#include "precise_sleep.h"
#include "presenter.h"
#include "settings.h"
#include "ui_font.h"

using Microsoft::WRL::ComPtr;

namespace
{
constexpr UINT kRtvs = 1024, kDsvs = 256; // render target and Z buffer views (two RTVs a target)
constexpr UINT kTargetW = 1024, kTargetH = 1024; // GS pixels covered by a frame buffer target
constexpr UINT kMaxVertices = 1 << 20;
constexpr UINT kFrames = 3;
constexpr UINT kSrvs = 4096; // shader-visible descriptors: targets and cached textures
constexpr UINT kConsts = 40; // the shader's cbuffer C, in 32-bit values
constexpr UINT kUpRtvs = 16;  // UpscaledFor's render target views

struct Vertex
{
    float x, y, z, w; // pixels, w = 1
    float r, g, b, a; // 0..1 (GS 0x80 = 1.0 for modulate, so colours go up to ~2)
    float u, v, q;    // texture coordinates (normalised, divided by q in the shader)
    float textured;
    float fog; // PRIM.FGE: the vertex's F / 255 (255: no fog); -1 without fog
};
static_assert(sizeof(Vertex) == 13 * 4 && offsetof(Vertex, r) == 16 && offsetof(Vertex, u) == 32 && offsetof(Vertex, fog) == 48); // (PrimVertices stores it in 16-byte parts)

const char* kShader = R"(
cbuffer C : register(b0) { float2 scale; float2 pad; float4 mode; float4 m0; float4 m1; float4 m2; float4 m3; float4 m4; float4 m5; float4 m6; float4 m7; };
Texture2D tex : register(t0);
Texture2D pal : register(t1);
Texture2D abi : register(t2); // the alpha bytes (0..255) of the index target, or of a target read as a texture (m6.z 2)
Texture2D abc : register(t3);
Texture2D dstc : register(t4); // TEST.DATE: the target as it was before the draw (its alpha bit 7)
SamplerState samp : register(s0);
SamplerState sampL : register(s1); // linear, clamped: targets read at their own resolution, the picture to the window
SamplerState packRR : register(s2); // a texture pack's pictures (Packed): repeat or clamp along U and V
SamplerState packCC : register(s3);
SamplerState packRC : register(s4);
SamplerState packCR : register(s5);
// m7: x clarity (settings.h: target reads keep every sample, not one per GS pixel), y the run's sprites cover
// whole target pixels (GS pixel i at [i, i+1) * m3.xy: the 8-bit index passes), z FOGCOL (24 bits), w the
// shader's own blend (BlendFloors): 1 + ALPHA's low byte | PSMCT24 << 8 | FIX << 9, 0 for none
static int2 g_sub;      // this sample's place inside its GS pixel (clarity: read the same place of a target)
static float2 g_cut; // a sprite drawn with room round it (VertexRun::room): its first and last U and V, packed
static float2 g_dx, g_dy; // the UVs' derivatives (clarity: a target read's footprint)
// GS local memory addressing (src/hal/gs_mem.h): 32-bit blocks and columns, 8-bit columns
static const uint kB32[32] = { 0, 1, 4, 5, 16, 17, 20, 21, 2, 3, 6, 7, 18, 19, 22, 23, 8, 9, 12, 13, 24, 25, 28, 29, 10, 11, 14, 15, 26, 27, 30, 31 };
static const uint kInvB32[32] = { 0, 1, 8, 9, 2, 3, 10, 11, 16, 17, 24, 25, 18, 19, 26, 27, 4, 5, 12, 13, 6, 7, 14, 15, 20, 21, 28, 29, 22, 23, 30, 31 };
static const uint kC32[64] = { 0, 1, 4, 5, 8, 9, 12, 13, 2, 3, 6, 7, 10, 11, 14, 15, 16, 17, 20, 21, 24, 25, 28, 29, 18, 19, 22, 23, 26, 27, 30, 31, 32, 33, 36, 37, 40, 41, 44, 45, 34, 35, 38, 39, 42, 43, 46, 47, 48, 49, 52, 53, 56, 57, 60, 61, 50, 51, 54, 55, 58, 59, 62, 63 };
static const uint kInvC32[64] = { 0, 1, 8, 9, 2, 3, 10, 11, 4, 5, 12, 13, 6, 7, 14, 15, 16, 17, 24, 25, 18, 19, 26, 27, 20, 21, 28, 29, 22, 23, 30, 31, 32, 33, 40, 41, 34, 35, 42, 43, 36, 37, 44, 45, 38, 39, 46, 47, 48, 49, 56, 57, 50, 51, 58, 59, 52, 53, 60, 61, 54, 55, 62, 63 };
static const uint kC8[256] = { 0, 4, 16, 20, 32, 36, 48, 52, 2, 6, 18, 22, 34, 38, 50, 54, 8, 12, 24, 28, 40, 44, 56, 60, 10, 14, 26, 30, 42, 46, 58, 62, 33, 37, 49, 53, 1, 5, 17, 21, 35, 39, 51, 55, 3, 7, 19, 23, 41, 45, 57, 61, 9, 13, 25, 29, 43, 47, 59, 63, 11, 15, 27, 31, 96, 100, 112, 116, 64, 68, 80, 84, 98, 102, 114, 118, 66, 70, 82, 86, 104, 108, 120, 124, 72, 76, 88, 92, 106, 110, 122, 126, 74, 78, 90, 94, 65, 69, 81, 85, 97, 101, 113, 117, 67, 71, 83, 87, 99, 103, 115, 119, 73, 77, 89, 93, 105, 109, 121, 125, 75, 79, 91, 95, 107, 111, 123, 127, 128, 132, 144, 148, 160, 164, 176, 180, 130, 134, 146, 150, 162, 166, 178, 182, 136, 140, 152, 156, 168, 172, 184, 188, 138, 142, 154, 158, 170, 174, 186, 190, 161, 165, 177, 181, 129, 133, 145, 149, 163, 167, 179, 183, 131, 135, 147, 151, 169, 173, 185, 189, 137, 141, 153, 157, 171, 175, 187, 191, 139, 143, 155, 159, 224, 228, 240, 244, 192, 196, 208, 212, 226, 230, 242, 246, 194, 198, 210, 214, 232, 236, 248, 252, 200, 204, 216, 220, 234, 238, 250, 254, 202, 206, 218, 222, 193, 197, 209, 213, 225, 229, 241, 245, 195, 199, 211, 215, 227, 231, 243, 247, 201, 205, 217, 221, 233, 237, 249, 253, 203, 207, 219, 223, 235, 239, 251, 255 };
// A word of a 32-bit target (relative to its FBP, FBW pages a row) to its GS pixel
uint2 WordPixel(uint w, uint fbw) {
    fbw = max(fbw, 1u);
    uint page = w >> 11, r = w & 2047, b = kInvB32[r >> 6], c = kInvC32[r & 63];
    return uint2((page % fbw) * 64 + (b & 7) * 8 + (c & 7), (page / fbw) * 32 + (b >> 3) * 8 + (c >> 3));
}
// CLAMP for one axis: 0 REPEAT, 1 CLAMP, 2 REGION_CLAMP (min, max), 3 REGION_REPEAT (mask, fix)
uint GsWrap(int t, uint size, uint mode, uint a, uint b) {
    if (mode == 0) return uint(t) & (size - 1);
    if (mode == 1) return uint(clamp(t, 0, int(size) - 1));
    if (mode == 2) return uint(clamp(t, int(a), int(b)));
    return (uint(t) & a) | b;
}
// m0: on, indices from the target (t0) else raw indices (t0), CLUT from the target (t1) else colours (t1), TEX1.L
// m1: TW, TH, TBW, the index target's FBW; m2: TBP and CBP as words into their targets, the CLUT target's FBW,
// PSMT8H (the indices are the alpha bytes of 32-bit words, t2)
// m3: target samples per GS pixel (x, y), CLAMP.WMS | WMT << 2, the field's line offset (dy); m4: CLAMP MINU, MAXU, MINV, MAXV
// a GS pixel of a target: its first sample, or with clarity the sample at this one's own place in it
int3 SubLoad(uint2 p) { return int3(int2(p * uint2(m3.xy)) + (m7.x > 0.5 ? g_sub : int2(0, 0)), 0); }
float4 MemTexel(uint x, uint y) {
    uint idx;
    if (m0.y > 0.5 && m2.w > 0.5) {
        uint tbw = max(uint(m1.z), 1u);
        uint w = uint(m2.x) + ((y >> 5) * tbw + (x >> 6)) * 2048 + kB32[((y >> 3) & 3) * 8 + ((x >> 3) & 7)] * 64 + kC32[(y & 7) * 8 + (x & 7)];
        uint2 p = WordPixel(w, uint(m1.w));
        idx = min(uint(abi.Load(SubLoad(p)).r * 255.0 + 0.5), 255u);
    } else if (m0.y > 0.5) {
        uint tbw = uint(m1.z), ppr = tbw >= 2 ? tbw / 2 : 1;
        uint a = uint(m2.x) * 4 + (((y >> 6) * ppr + (x >> 7)) * 2048 + kB32[((y >> 4) & 3) * 8 + ((x >> 4) & 7)] * 64) * 4 + kC8[(y & 15) * 16 + (x & 15)];
        uint2 p = WordPixel(a >> 2, uint(m1.w));
        float4 c = tex.Load(SubLoad(p));
        uint lane = a & 3;
        float v = lane == 0 ? c.r * 255.0 : lane == 1 ? c.g * 255.0 : lane == 2 ? c.b * 255.0 : abi.Load(SubLoad(p)).r * 255.0;
        idx = min(uint(v + 0.5), 255u);
    } else
        idx = min(uint(tex.Load(int3(x, y, 0)).r * 255.0 + 0.5), 255u);
    if (m0.z > 0.5) { // CSM1: entry i at (j & 15, j >> 4) of a 16x16 32-bit block group, bits 3 and 4 of i swapped
        uint j = (idx & 0xE7) | ((idx & 8) << 1) | ((idx & 16) >> 1), cx = j & 15, cy = j >> 4;
        uint2 p = WordPixel(uint(m2.y) + kB32[((cy >> 3) & 3) * 8 + ((cx >> 3) & 7)] * 64 + kC32[(cy & 7) * 8 + (cx & 7)], uint(m2.z));
        int3 l = SubLoad(p);
        return float4(pal.Load(l).rgb, abc.Load(l).r * (255.0 / 128.0)); // alpha 0x80 = 1.0, up to 0xFF
    }
    float4 e = pal.Load(int3(idx, 0, 0)); // the colours as they are (hal::MemTexture): alpha 0x80 = 1.0 here
    return float4(e.rgb, e.a * (255.0 / 128.0));
}
// One texel of the texture at integer texel coordinates, CLAMP (m3.z, m4) applied
float4 Texel(int2 tc) {
    uint tw = uint(m1.x), th = uint(m1.y);
    uint x = GsWrap(tc.x, tw, uint(m3.z) & 3, uint(m4.x), uint(m4.y)), y = GsWrap(tc.y, th, uint(m3.z) >> 2, uint(m4.z), uint(m4.w));
    return m0.x > 0.5 ? MemTexel(x, y) : tex.Load(int3(x, y, 0));
}
// One GS texel of a render target bound whole: CLAMP within TW x TH, read at the GS pixel's first
// target sample (m3.xy target samples per GS pixel)
// A target texel's alpha from its alpha bytes (abi, m6.z 2) where the target holds 1.0 (0x80 and up):
// the target keeps 1.0 at most, the GS the byte (up to 0xFF, 2.0). A byte under 0x80 there (alpha
// bytes not kept by some path) leaves 1.0.
float4 FbAlpha(float4 t, float ab) {
    if (m6.z > 1.5 && t.a > 254.5 / 255.0) t.a = max(ab * (255.0 / 128.0), 1.0);
    return t;
}
float4 FbTexel(int2 tc) {
    uint x = GsWrap(tc.x, uint(m1.x), uint(m3.z) & 3, uint(m4.x), uint(m4.y)), y = GsWrap(tc.y, uint(m1.y), uint(m3.z) >> 2, uint(m4.z), uint(m4.w));
    const int3 at = int3(x * uint(m3.x), y * uint(m3.y), 0);
    return FbAlpha(tex.Load(at), m6.z > 1.5 ? abi.Load(at).r : 0.0);
}
// A texel of a UI texture drawn s times larger (UpscaledFor; m6.x): tc in its texels, CLAMP applied
// to the GS texel it lies in (clamps hold to the GS texels' outer edges, repeats keep the place within one).
uint WrapHi(int t, uint size, uint mode, uint a, uint b, uint s) {
    if (mode == 1) return uint(clamp(t, 0, int(size * s) - 1));
    if (mode == 2) return uint(clamp(t, int(a * s), int(b * s + s) - 1));
    int g = t >= 0 ? t / int(s) : -((-t + int(s) - 1) / int(s));
    return GsWrap(g, size, mode, a, b) * s + uint(t - g * int(s));
}
// A region clamp's (part of an atlas) edge texels come from the texture as decoded (t1): the upscale filter
// reached past them into art the draw never shows (the grey row under a car maker's logo)
float4 TexelHi(int2 tc, uint s) {
    const uint wms = uint(m3.z) & 3, wmt = uint(m3.z) >> 2;
    uint x = WrapHi(tc.x, uint(m1.x), wms, uint(m4.x), uint(m4.y), s), y = WrapHi(tc.y, uint(m1.y), wmt, uint(m4.z), uint(m4.w), s);
    const uint gx = x / s, gy = y / s;
    if ((wms == 2 && (gx <= uint(m4.x) || gx >= uint(m4.y))) || (wmt == 2 && (gy <= uint(m4.z) || gy >= uint(m4.w))))
        return pal.Load(int3(gx, gy, 0));
    return tex.Load(int3(x, y, 0));
}
)"
R"(// One step of the GS's bilinear filter, on bytes: a + ((b - a) * w >> 4), w in 1/16ths (colours;
// alpha, kept in its own scale, mixes as before)
float4 Lerp16(float4 a, float4 b, float w) {
    const float3 A = floor(a.rgb * 255.0 + 0.5), B = floor(b.rgb * 255.0 + 0.5);
    return float4((A + floor((B - A) * w)) / 255.0, lerp(a.a, b.a, w));
}
// The GS's texture filter (TEX1, m5: MMAG linear, MMIN linear, LCM, K; m0.w: L): LOD from Q
// (LCM 0) or K alone (LCM 1); LOD <= 0 magnifies (MMAG), else minifies (MMIN). Bilinear takes
// the four texels around uv - half a texel, weighted in the 1/16ths UVs carry.
// A texture pack's picture (m6.z -1) in the texture's place, or in that of the part CLAMP cuts out of it
// (m6.x: 1 along U, 2 along V): filtered with its own smaller levels, the GS's point sampling or no. Its alpha
// is the GS's (0x80 = 1.0), here as the decoded textures have it.
float4 Packed(float2 uv) {
    const uint wms = uint(m3.z) & 3, wmt = uint(m3.z) >> 2, cut = uint(m6.x);
    const float2 size = m1.xy;
    float2 at = uv * size, lo = 0, part = size;
    if (wms == 1) at.x = clamp(at.x, 0.0, size.x);
    if (wms == 2) at.x = clamp(at.x, m4.x, min(m4.y + 1.0, size.x));
    if (wmt == 1) at.y = clamp(at.y, 0.0, size.y);
    if (wmt == 2) at.y = clamp(at.y, m4.z, min(m4.w + 1.0, size.y));
    if (cut & 1) lo.x = m4.x, part.x = m4.y + 1.0 - m4.x;
    if (cut & 2) lo.y = m4.z, part.y = m4.w + 1.0 - m4.z;
    at = (at - lo) / part;
    const float2 dx = g_dx * size / part, dy = g_dy * size / part;
    float4 t;
    if (wms == 0) {
        if (wmt == 0) t = tex.SampleGrad(packRR, at, dx, dy); else t = tex.SampleGrad(packRC, at, dx, dy);
    } else {
        if (wmt == 0) t = tex.SampleGrad(packCR, at, dx, dy); else t = tex.SampleGrad(packCC, at, dx, dy);
    }
    t.a = min(t.a * (255.0 / 128.0), 1.0);
    return t;
}
float4 Sampled(float2 uv, float q) {
    if (m6.z < -0.5) return Packed(uv);
    float lod = m5.z > 0.5 ? m5.w : log2(1.0 / max(abs(q), 1e-30)) * exp2(m0.w) + m5.w;
    bool bilinear = lod <= 0.0 ? m5.x > 0.5 : m5.y > 0.5;
    if (m6.z > 0.5) { // a render target bound whole (m6.xy: its GS size, the UVs' unit)
        if (!bilinear) // at the target's own scale: an upscaled copy keeps its detail
            return FbAlpha(tex.Sample(samp, uv), m6.z > 1.5 ? abi.Sample(samp, uv).r : 0.0);
        if (m7.x > 0.5) { // clarity: filtered at the target's own resolution, over the sample's footprint
            float2 dim = m6.xy * m3.xy;
            float2 d = clamp(float2(abs(g_dx.x) + abs(g_dy.x), abs(g_dx.y) + abs(g_dy.y)) * dim, 1.0, 4.0);
            int2 n = int2(ceil(d - 0.01));
            // CLAMP keeps the taps inside TW x TH (1) or MINU..MAXU, MINV..MAXV (2), not the whole
            // target: Motegi's sun glare reads a 64 x 64 corner of a wider target at u 64.5, and the
            // texels past it darkened the screen's right edge
            float2 lo = 0, hi = m6.xy;
            const uint wms = uint(m3.z) & 3, wmt = uint(m3.z) >> 2;
            if (wms == 1) hi.x = min(hi.x, m1.x);
            if (wms == 2) lo.x = m4.x, hi.x = min(hi.x, m4.y + 1.0);
            if (wmt == 1) hi.y = min(hi.y, m1.y);
            if (wmt == 2) lo.y = m4.z, hi.y = min(hi.y, m4.w + 1.0);
            lo = lo * m3.xy + 0.5, hi = max(hi * m3.xy - 0.5, lo);
            float4 acc = 0;
            for (int ty = 0; ty < n.y; ty++)
                for (int tx = 0; tx < n.x; tx++)
                {
                    const float2 at = clamp(uv * dim + ((float2(tx, ty) + 0.5) / float2(n) - 0.5) * d, lo, hi) / dim;
                    acc += FbAlpha(tex.SampleLevel(sampL, at, 0), m6.z > 1.5 ? abi.SampleLevel(sampL, at, 0).r : 0.0);
                }
            return acc / float(n.x * n.y);
        }
        float2 f = uv * m6.xy - 0.5;
        float2 i0 = floor(f + 1.0 / 64.0);
        float2 w = floor((f - i0) * 16.0 + 1.0 / 64.0) / 16.0;
        int2 a = int2(i0);
        return Lerp16(Lerp16(FbTexel(a), FbTexel(a + int2(1, 0)), w.x), Lerp16(FbTexel(a + int2(0, 1)), FbTexel(a + int2(1, 1)), w.x), w.y);
    }
    float2 size = m1.xy;
    if (frac(m6.x) > 0.1 && m0.x < 0.5) { // a race HUD picture redrawn m6.x times larger (hud_art.h): averaged over the pixel, MMAG or no
        const float2 up = float2(floor(m6.x), m6.y), dim = size * up;
        float2 whole; // (a tall picture has no rows past the part drawn)
        tex.GetDimensions(whole.x, whole.y);
        const float2 d = clamp((abs(g_dx) + abs(g_dy)) * dim, 1.0, 12.0);
        const int2 n = int2(ceil(d * 0.5 + 0.5)); // (a bilinear tap takes in two texels)
        float2 lo = m4.xz, hi = m4.yw + 1.0; // (always a region clamp)
        if (frac(m6.x) > 0.6) { // never past the sprite's own part: the next numeral begins there
            const uint2 cut = uint2(g_cut + 0.5);
            lo = max(lo, float2(cut & 2047) * 0.5 - 1.0), hi = min(hi, float2(cut >> 11) * 0.5 - 1.0);
        }
        lo = lo * up + 0.5, hi = hi * up - 0.5;
        const bool live = frac(m6.x) > 0.4 && frac(m6.x) < 0.6; // its colours are in t1: hud_art.h
        float2 lanes = 1;
        if (live)
            pal.GetDimensions(lanes.x, lanes.y);
        float4 acc = 0;
        float3 clear = 0; // (the tyres go into a picture of the game's own first, smoothed on the screen: a clear texel's colour counts)
        for (int ty = 0; ty < n.y; ty++)
            for (int tx = 0; tx < n.x; tx++) {
                float4 c = tex.SampleLevel(sampL, clamp(uv * dim + ((float2(tx, ty) + 0.5) / float2(n) - 0.5) * d, lo, hi) / whole, 0);
                if (live)
                    c.rgb = pal.SampleLevel(sampL, (float2(c.g * 40.0, c.b * (255.0 / 32.0)) + 0.5) / lanes, 0).rgb * c.r;
                acc += float4(c.rgb * c.a, c.a), clear += c.rgb;
            }
        return acc.a > 0.0 ? float4(acc.rgb / acc.a, acc.a / float(n.x * n.y)) : float4(clear / float(n.x * n.y), 0.0);
    }
    if (m6.x > 1.5 && m0.x < 0.5) { // a UI texture drawn m6.x times larger: the same UVs and filter, its finer texels
        const uint s = uint(m6.x);
        float2 hs = size * float(s);
        if (!bilinear)
            return TexelHi(int2(floor(uv * hs + 1.0 / 64.0)), s);
        float2 fh = uv * hs - 0.5, ih = floor(fh), wh = fh - ih;
        int2 b = int2(ih);
        return lerp(lerp(TexelHi(b, s), TexelHi(b + int2(1, 0), s), wh.x), lerp(TexelHi(b + int2(0, 1), s), TexelHi(b + int2(1, 1), s), wh.x), wh.y);
    }
    if (!bilinear)
        return Texel(int2(floor(uv * size + 1.0 / 64.0))); // GS UVs are exact fixed point: a texel edge must not round down
    float2 f = uv * size - 0.5;
    float2 i0 = floor(f + 1.0 / 64.0);
    float2 w = floor((f - i0) * 16.0 + 1.0 / 64.0) / 16.0;
    int2 a = int2(i0);
    return Lerp16(Lerp16(Texel(a), Texel(a + int2(1, 0)), w.x), Lerp16(Texel(a + int2(0, 1)), Texel(a + int2(1, 1)), w.x), w.y);
}
)"
R"(struct V { float4 p : POSITION; float4 c : COLOR; float4 t : TEXCOORD; float f : FOG; };
struct P { float4 p : SV_Position; float4 c : COLOR; float4 t : TEXCOORD; noperspective float f : FOG; };
P vs(V i) { P o; o.p = float4(i.p.x * scale.x - 1.0, 1.0 - i.p.y * scale.y, i.p.z, 1.0); o.c = i.c; o.t = i.t; o.f = i.f; return o; }
struct PO { float4 c : SV_Target0; float a : SV_Target1; };
// SV_Target1: the alpha byte as the GS writes it (Target::ab), beside the target's own alpha (0x80 = 1.0 at most)
PO ps(P i) {
    // TEST.DATE (m6.w: 1 + DATM): only pixels whose alpha bit 7 is DATM are drawn. The target holds
    // alpha 0x80 as 1.0 and nothing above it, so bit 7 is set exactly where it is 1.0.
    if (m6.w > 0.5 && (dstc.Load(int3(i.p.xy, 0)).a > 254.5 / 255.0) != (m6.w > 1.5)) discard;
    float4 c = i.c;
    // the GS steps colours across a primitive in fixed point and keeps the integer part (a float
    // interpolation written to an 8-bit target rounds instead: gouraud skies came out a level brighter)
    c.rgb = floor(c.rgb * 255.0 + 0.01) / 255.0;
    float ga = c.a * 128.0; // alpha in GS units (0x80 = 1.0), for the alpha test
    float af = c.a;
    if (i.t.w > 0.5) {
        float2 uv = i.t.xy / i.t.z;
        // GS addressing samples at the GS pixel's own position: with more than one target row per
        // GS line, a target row's centre is a fraction of a line off it, which a minifying
        // sprite (the colour-LUT tiles read every 4th row) turns into the wrong texel
        float2 duvx = ddx(uv), duvy = ddy(uv);
        g_dx = duvx, g_dy = duvy, g_cut = i.t.zw;
        if (m0.x > 0.5) {
            // both target rows of a GS line take the line's own sample point: its centre, where the
            // geometry (moved by the field offset m3.w) puts it
            float2 p0 = floor(i.p.xy / m3.xy) * m3.xy + 0.5; // the GS line's first target row
            g_sub = int2(i.p.xy - p0);
            float2 g = m7.y > 0.5 ? p0 / m3.xy : float2(p0.x / m3.x - 0.5, p0.y / m3.y - 0.5 - m3.w);
            float2 dh = (floor(g + 0.5 - 1.0 / 64.0) - g) * m3.xy + (p0 - i.p.xy);
            if (m3.x > 1.5 || m7.y > 0.5) uv += duvx * dh.x;
            uv += duvy * dh.y;
        }
        float4 t = Sampled(uv, i.t.z);
        if (mode.w > 0.5) t.a = mode.w - 1.0;
        // GS texture functions (TEX0.TFX), alpha from the texture only with TEX0.TCC (mode.y)
        float3 rgb; float a;
        // colours: vertex 0x80 is 0.5 here, so x2 makes it 1.0; alphas (texture and vertex) are
        // already 0x80 = 1.0
        // the GS's integer arithmetic: (T * C) >> 7 on bytes, so vertex 0x80 leaves a texel as it is
        // (a float T * C * 2 made it 256/255 of itself, rounded to nearest: race pictures were a
        // few levels brighter than PCSX2's once through the colour curve)
        const float3 mod = floor(floor(t.rgb * 255.0 + 0.5) * floor(c.rgb * 255.0 + 0.5) / 128.0) / 255.0;
        const float amod = floor(floor(t.a * 128.0 + 0.5) * floor(c.a * 128.0 + 0.5) / 128.0); // (Ta * Ca) >> 7, GS units
        if (mode.x < 0.5)      { rgb = mod;                     a = amod / 128.0; }    // MODULATE
        else if (mode.x < 1.5) { rgb = t.rgb;                   a = t.a; }             // DECAL
        else if (mode.x < 2.5) { rgb = mod + c.a * (128.0 / 255.0); a = t.a + c.a; } // HIGHLIGHT
        else                   { rgb = mod + c.a * (128.0 / 255.0); a = t.a; } // HIGHLIGHT2
        if (mode.y > 0.5) {
            if (mode.x < 0.5)      ga = amod;
            else if (mode.x < 2.5 && mode.x > 1.5) ga = t.a * 128.0 + c.a * 128.0;
            else                   ga = t.a * 128.0;
        }
        af = mode.y > 0.5 ? a : c.a;
        c = float4(saturate(rgb), mode.y > 0.5 ? saturate(a) : c.a);
    }
    // fog (PRIM.FGE), on the GS's bytes: ((C - FOGCOL) * F >> 8) + FOGCOL, FOGCOL in m7.z
    if (i.f >= 0.0) {
        const uint fc = uint(m7.z);
        const float3 fog = float3(fc & 255u, (fc >> 8) & 255u, (fc >> 16) & 255u);
        const float F = floor(i.f * 255.0 + 0.5);
        c.rgb = (floor((floor(c.rgb * 255.0 + 0.5) - fog) * F / 256.0) + fog) / 255.0;
    }
    // alpha test: pad.x = TEST.ATST, pad.y = TEST.AREF; mode.z = 1 draws the failing pixels instead
    float a8 = floor(min(ga, 255.0) + 0.5);
    bool ok = true;
    if (pad.x < 0.5)      ok = false;
    else if (pad.x < 1.5) ok = true;
    else if (pad.x < 2.5) ok = a8 < pad.y;
    else if (pad.x < 3.5) ok = a8 <= pad.y;
    else if (pad.x < 4.5) ok = a8 == pad.y;
    else if (pad.x < 5.5) ok = a8 >= pad.y;
    else if (pad.x < 6.5) ok = a8 > pad.y;
    else                  ok = a8 != pad.y;
    if (ok == (mode.z > 0.5)) discard;
    PO o;
    o.c = c;
    if (m7.w > 0.5) { // BlendFloors: the GS blend on bytes, the target's colour from its copy (dstc)
        const uint code = uint(m7.w) - 1u, sel = code & 255u;
        const bool cd = (sel & 3u) == 1u || ((sel >> 2) & 3u) == 1u || ((sel >> 6) & 3u) == 1u || (((sel >> 4) & 3u) == 1u && !(code & 256u));
        const float4 dst = cd ? dstc.Load(int3(i.p.xy, 0)) : float4(0, 0, 0, 0); // (BlendFromCs: no copy bound)
        const float3 Cs = floor(o.c.rgb * 255.0 + 0.5), Cd = floor(dst.rgb * 255.0 + 0.5);
        const float As = clamp(floor(af * 128.0 + 0.5), 0.0, 255.0), Ad = (code & 256u) ? 128.0 : floor(dst.a * 128.0 + 0.5);
        const float3 A = (sel & 3u) == 0u ? Cs : (sel & 3u) == 1u ? Cd : float3(0, 0, 0);
        const float3 B = ((sel >> 2) & 3u) == 0u ? Cs : ((sel >> 2) & 3u) == 1u ? Cd : float3(0, 0, 0);
        const float C = ((sel >> 4) & 3u) == 0u ? As : ((sel >> 4) & 3u) == 1u ? Ad : float(code >> 9);
        const float3 D = ((sel >> 6) & 3u) == 0u ? Cs : ((sel >> 6) & 3u) == 1u ? Cd : float3(0, 0, 0);
        o.c.rgb = clamp(floor((A - B) * C / 128.0) + D, 0.0, 255.0) / 255.0;
    }

    if (m7.w < -0.5) { // the blend unit's Cs C + Cd (1 - C), floored as the GS's ((Cs - Cd) C >> 7) + Cd
        // (C: As, or FIX -(m7.w + 2)/128). The blend rounds to nearest; Cs pulled down by just under half a
        // level over C makes that the floor. (A copy of the target would do it exactly, but these runs'
        // triangles overlap: tyre marks, clouds, smoke.)
        const float C = m7.w > -1.5 ? saturate(o.c.a) : min((-m7.w - 2.0) / 128.0, 1.0);
        if (C > 0.0 && C < 1.0)
            o.c.rgb = saturate(o.c.rgb - (127.0 / 256.0) / (255.0 * C));
    }
    o.a = clamp(floor(af * 128.0 + 0.5), 0.0, 255.0) / 255.0;
    return o;
}
struct BV { float4 p : POSITION; float4 c : COLOR; float4 t : TEXCOORD; };
// A grown Z buffer: the old one's depths (t0), pixel for pixel, by a triangle over the viewport
float4 depthvs(uint id : SV_VertexID) : SV_Position { float2 p = float2((id << 1) & 2, id & 2); return float4(p * float2(2, -2) + float2(-1, 1), 0, 1); }
float depthps(float4 p : SV_Position) : SV_Depth { return tex.Load(int3(p.xy, 0)).r; }
// A Z buffer read as a texture of its own Z format, drawn into the Z buffer at FBP (ZCopy): the source
// depth (t0) at the sample the UVs point at (m6.xy the texture target's GS size, m3.xy its samples per
// GS pixel), point sampled as the copies are
float zcopyps(P i) : SV_Depth {
    uint w, h;
    tex.GetDimensions(w, h);
    int2 p = int2(floor(i.t.xy / i.t.z * m6.xy * m3.xy));
    return tex.Load(int3(clamp(p, int2(0, 0), int2(w, h) - 1), 0)).r;
}
// A readback's GS pixels: each one's first texel (m0.xy the scale, m0.zw the rectangle's corner),
// as FinishReadbacks took them from a copy at the render scale
float4 pickps(float4 p : SV_Position) : SV_Target { return tex.Load(int3(uint2(p.xy) * uint2(m0.xy) + uint2(m0.zw), 0)); }
P blitvs(BV i) { P o; o.p = i.p; o.c = i.c; o.t = i.t; return o; }
// The shown rectangle (c: u0, v0, u1, v1) into the window. Point sampling at an uneven ratio drops
// or doubles rows; this blends only across texel edges (sharp bilinear) when it magnifies, and
// averages the samples under each window pixel when it minifies.
float4 blitps(P i) : SV_Target {
    if (i.t.w < 0.5)
        return float4(tex.Sample(samp, i.t.xy).rgb, 1.0);
    float w, h;
    tex.GetDimensions(w, h);
    float2 dim = float2(w, h), p = i.t.xy * dim;
    float2 per = float2(abs(ddx(p.x)), abs(ddy(p.y))); // texels per window pixel
    float2 lo = i.c.xy * dim + 0.5, hi = i.c.zw * dim - 0.5;
    if (per.x <= 1.0 && per.y <= 1.0) {
        float2 k = 1.0 / max(per, 1e-4), c = frac(p) - 0.5, r = 0.5 - 0.5 / k;
        float2 q = floor(p) + (c - clamp(c, -r, r)) * k + 0.5;
        return float4(tex.SampleLevel(sampL, clamp(q, lo, hi) / dim, 0).rgb, 1.0);
    }
    int2 n = int2(clamp(ceil(per - 0.01), 1.0, 4.0));
    float3 acc = 0;
    for (int y = 0; y < n.y; y++)
        for (int x = 0; x < n.x; x++)
            acc += tex.SampleLevel(sampL, clamp(p + ((float2(x, y) + 0.5) / float2(n) - 0.5) * per, lo, hi) / dim, 0).rgb;
    return float4(acc / float(n.x * n.y), 1.0);
}
// UI upscale (UpscaledFor): a decoded texture (t0, m1.xy texels) drawn m0.x times larger, once. Mitchell-Netravali
// over the 4 x 4 texels around (smooth, little ringing), held within the 2 x 2 the GS's bilinear reads. Where a
// texel's 3 x 3 neighbourhood spans a wide range (a glyph's or a shape's edge) the edge is narrowed to about two
// new pixels: one value drives it (alpha where alpha changes most, else luma), and every channel moves by the same
// share of its own range, so colours stay together (channels snapped on their own left specks inside strokes).
// The ranges are interpolated between texels, so outlines follow the art's curves rather than the texel grid;
// gradients (narrow ranges) keep the smooth curve. Straight alpha, as the GS filters. m0.y: tint the result
// (GT4_UI_UPSCALE_TINT, to see what is upscaled).
float4 UpTexel(int2 p) { return tex.Load(int3(clamp(p, int2(0, 0), int2(m1.xy) - 1), 0)); }
float Mitchell(float x) {
    x = abs(x);
    return x < 1.0 ? (7.0 * x * x * x - 12.0 * x * x + 16.0 / 3.0) / 6.0
         : x < 2.0 ? (-7.0 / 3.0 * x * x * x + 12.0 * x * x - 20.0 * x + 32.0 / 3.0) / 6.0 : 0.0;
}
float4 MitchellW(float t) { return float4(Mitchell(t + 1.0), Mitchell(t), Mitchell(1.0 - t), Mitchell(2.0 - t)); }
float Luma(float4 v) { return dot(v.rgb, float3(0.299, 0.587, 0.114)); }
float4 upscaleps(float4 p : SV_Position) : SV_Target {
    const float S = m0.x;
    float2 f = p.xy / S - 0.5;
    int2 i0 = int2(floor(f));
    float2 t = f - float2(i0);
    float4 q[4][4];
    [unroll] for (int y = 0; y < 4; y++)
        [unroll] for (int x = 0; x < 4; x++)
            q[y][x] = UpTexel(i0 + int2(x - 1, y - 1));
    float4 wx = MitchellW(t.x), wy = MitchellW(t.y);
    float4 c = 0;
    [unroll] for (int r = 0; r < 4; r++)
        c += (q[r][0] * wx.x + q[r][1] * wx.y + q[r][2] * wx.z + q[r][3] * wx.w) * wy[r];
    c = clamp(c, min(min(q[1][1], q[1][2]), min(q[2][1], q[2][2])), max(max(q[1][1], q[1][2]), max(q[2][1], q[2][2])));
    float4 mn[2][2], mx[2][2];
    [unroll] for (int cy = 0; cy < 2; cy++)
        [unroll] for (int cx = 0; cx < 2; cx++) {
            float4 a = q[cy][cx], b = q[cy][cx];
            [unroll] for (int dy = 0; dy < 3; dy++)
                [unroll] for (int dx = 0; dx < 3; dx++)
                    a = min(a, q[cy + dy][cx + dx]), b = max(b, q[cy + dy][cx + dx]);
            mn[cy][cx] = a, mx[cy][cx] = b;
        }
    float4 lo = lerp(lerp(mn[0][0], mn[0][1], t.x), lerp(mn[1][0], mn[1][1], t.x), t.y);
    float4 hi = lerp(lerp(mx[0][0], mx[0][1], t.x), lerp(mx[1][0], mx[1][1], t.x), t.y);
    float4 span = hi - lo;
    const float sl = Luma(hi) - Luma(lo);
    const bool byAlpha = span.a >= abs(sl);
    const float ds = byAlpha ? span.a : abs(sl), dc = byAlpha ? c.a - lo.a : Luma(c) - Luma(lo);
    const float u = saturate(dc / max(ds, 1e-4));
    float ts = saturate((u - 0.5) * (S * 0.55) + 0.5);
    ts = ts * ts * (3.0 - 2.0 * ts);
    c = saturate(c + span * ((ts - u) * saturate((ds - 0.12) / 0.25)));
    if (m0.y > 0.5)
        c.rgb = lerp(c.rgb, float3(1.0, 0.0, 1.0), 0.4);
    return c;
}
)";

struct Target
{
    ComPtr<ID3D12Resource> tex;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_RENDER_TARGET;
    UINT rtv = 0, srv = 0;
    uint64_t lastUse = 0; // the last frame that drew, read or showed it (TrimTargets)
    // The alpha bytes as written (0..255; tex holds alpha 0x80 as 1.0, so no more than that), a second
    // render target of every draw (the GS writes alpha unblended). What reads alpha as data uses
    // these: 8-bit views of the target's words (PSMT8, PSMT8H) and CLUTs drawn into it. GT4's
    // camera-cut snapshot keeps the old picture's R, G and B in its buffers' alpha bytes this way.
    ComPtr<ID3D12Resource> ab;
    D3D12_RESOURCE_STATES abState = D3D12_RESOURCE_STATE_RENDER_TARGET;
    UINT abRtv = 0, abSrv = 0;
    // The GS pixels held, from 0,0 (up to kTargetW x kTargetH): a target is as large as what is
    // drawn into it (GrowTarget), the rest of its kTargetW x kTargetH reads as black. At full size
    // a race's 129 targets took 12 GB at render scale 3.
    UINT w = 0, h = 0;
    // the last picture that drew into it, and the triple screen / VR view that picture was (-1: none)
    // (ViewHistory: a view reading another view's picture as its last one)
    uint64_t writeNum = ~0ull;
    int writeView = -1;
};

struct Depth
{
    ComPtr<ID3D12Resource> tex;
    UINT dsv = 0;
    UINT w = 0, h = 0; // GS pixels held, as Target
    uint64_t lastUse = 0; // the last frame that drew or read it (TrimTargets)
};

// GT4_HITCH=ms: a picture that takes longer is logged with what it made (hitch hunting)
// GPU work recorded, counted for GT4_PROF's gpu line
struct GpuCounts { uint64_t draws, barriers, copies, pictures, syncs; bool worked; } g_cnt{};
// a barrier after a draw or copy: where the GPU waits for that work (barriers in a row share one wait)
// (GT4_PROF: barriers and waits per call site, by source line, in the "gpu:" log)
uint32_t g_barrierAt[4096][2];
inline void NoteBarrierAt(int line)
{
    g_barrierAt[line & 4095][0]++, g_barrierAt[line & 4095][1] += g_cnt.worked;
    g_cnt.barriers++, g_cnt.syncs += g_cnt.worked, g_cnt.worked = false;
}
#define NoteBarrier() NoteBarrierAt(__LINE__)
struct HitchCounts { unsigned textures, uploadKb, psos, targets, selfCopies, released; double texMs, releaseMs, createMs, bufMs, copyMs, targetMs; };
HitchCounts g_hitch{};

struct Texture
{
    ComPtr<ID3D12Resource> tex;
    UINT srv = 0;
    uint64_t hash = 0;
    uint64_t lastUse = 0;
    uint32_t bytes = 0; // (counted in g_texBytes)
};
uint64_t g_texBytes = 0; // the GS textures g_r.textures holds

struct Renderer
{
    bool ready = false;
    ID3D12Device* device = nullptr;
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> psoBlit;
    ComPtr<ID3D12PipelineState> psoDepthCopy; // GrowDepth
    ComPtr<ID3D12PipelineState> psoZCopy;     // a Z buffer read as a texture into the Z buffer at FBP
    ComPtr<ID3D12PipelineState> psoPick;      // StartReadbacks: the GS pixels picked out at the render scale
    ComPtr<ID3D12PipelineState> psoUpscale;   // UpscaledFor: a UI texture drawn larger
    ComPtr<ID3D12DescriptorHeap> upRtvHeap;   // (its passes' views: read when the pass is recorded, so a few are reused)
    UINT upRtvNext = 0;
    std::map<uint32_t, ComPtr<ID3D12PipelineState>> pso; // by blend equation, ZTST, Z write, channel mask: made when first used
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
    ComPtr<ID3DBlob> vsCode, psCode;
    ComPtr<ID3D12DescriptorHeap> rtvHeap, srvHeap, dsvHeap;
    UINT dsvStride = 0, nextDsv = 0;
    std::map<uint32_t, Depth> depths;             // by ZBP
    UINT rtvStride = 0, srvStride = 0;
    UINT nextRtv = 0, nextSrv = 1; // srv 0: a 1x1 white texture
    std::vector<UINT> freeSrv;     // slots of retired textures (AllocSrv)
    std::vector<UINT> freeRtv, freeDsv; // slots of targets and Z buffers let go (TrimTargets)
    std::vector<UINT> deadSrv[kFrames]; // slots of grown targets' old views, free once the frame retires
    ComPtr<ID3D12Resource> white;
    ComPtr<ID3D12Resource> abSink; // RT1 of draws that write no alpha (their target's alpha bytes may be read)
    UINT abSinkRtv = 0;
    // targets as they were before a draw that reads them (SelfCopy), one per size: a draw's view is
    // read when the GPU runs it, so a copy's view must not be pointed elsewhere later in the frame
    struct SelfCopyTex { Target t; std::chrono::steady_clock::time_point lastUse{}; };
    std::map<uint64_t, SelfCopyTex> selfCopies; // by width << 32 | height
    ComPtr<ID3D12Resource> vb[kFrames];
    Vertex* vbMapped[kFrames] = {};
    std::vector<ComPtr<ID3D12Resource>> uploads[kFrames]; // texture upload buffers kept until the frame retires
    UINT frame = 0;
    uint64_t number = 0;
    std::map<uint32_t, Target> targets;           // by FBP
    std::unordered_map<uint64_t, Texture> textures; // by TEX0 bits that select the texture
    // local -> host readbacks of targets (hal::GsReadbackRects): copied at a frame's end, handed to
    // the GS back end when that frame's slot comes round again (its GPU work is then done)
    struct Readback
    {
        ComPtr<ID3D12Resource> buf;
        hal::GsReadbackRect r{};
        UINT pitch = 0, s = 1, sy = 1;
        bool pending = false;
        ComPtr<ID3D12Resource> picked; // the GS pixels (StartReadbacks' pick at a render scale above 1)
        UINT pickedRtv = 0;
        std::vector<uint32_t> px; // the GS back end's last buffer for this rectangle, filled again next time
        ComPtr<ID3D12Resource> car; // a car's picture as it was drawn, at the render scale (KeepCar)
    };
    std::vector<Readback> readbacks[kFrames];
    struct CarPicture { ComPtr<ID3D12Resource> tex; UINT srv = 0; uint32_t s = 1, sy = 1, bytes = 0; uint64_t lastUse = 0; };
    std::unordered_map<uint64_t, CarPicture> cars; // by CarKey
    std::vector<uint32_t> drawn; // the FBPs drawn this frame
    struct FlickerCopy { int32_t from = -1, to = -1; uint64_t number = 0; float s = 0, t = 0; } flickerCopy; // the last unblended target copy (deflicker)
    // An in-between picture (InBetween) draws into copies of the targets and Z buffers it uses,
    // each made from the real one when the picture first uses it: the real ones stay as the game's
    // frames left them (a target the next frame reads or draws only part of).
    bool shadow = false;    // the picture being drawn is an in-between one
    uint64_t shadowGen = 0; // its number: a copy made for an earlier one is stale
    struct ShadowTarget { Target t; uint64_t gen = 0; };
    struct ShadowDepth { Depth d; uint64_t gen = 0; };
    std::map<uint32_t, ShadowTarget> shadowTargets; // by FBP
    std::map<uint32_t, ShadowDepth> shadowDepths;   // by ZBP
    // In-between pictures drawn after a frame (InBetween, a double-buffered screen): that frame
    // keeps each target and Z buffer as it was before the frame first drew into it, and the
    // pictures' copies are made from those
    bool snapshot = false;  // the frame being drawn keeps them
    uint64_t snapGen = 0;   // that frame's number: a snapshot made for an earlier one is stale
    // HoldsShown: the frame whose snapshot of the shown buffer is shown instead of the buffer (0: none)
    uint64_t heldGen = 0;
    std::map<uint32_t, ShadowTarget> snapTargets;
    std::map<uint32_t, ShadowDepth> snapDepths;
    // the maps above are erased from only by TrimTargets (which clears these), so their entries are also kept here, by Slot's index
    // (targets: FBP * 32 or a block address on a page; Z buffers: ZBP): a draw looks up several,
    // and the trees cost 13 % of the thread
    Target* targetAt[512] = {};
    Depth* depthAt[512] = {};
    ShadowTarget* shadowTargetAt[512] = {};
    ShadowDepth* shadowDepthAt[512] = {};
    ShadowTarget* snapTargetAt[512] = {};
    ShadowDepth* snapDepthAt[512] = {};
    bool wide = false; // the frame shown is a widened race picture: it fills the window (UltrawideHud)
} g_r;
UINT AllocRtv();
UINT AllocDsv();

// k's place in an array of entries, or 512 for none: a target's key is FBP * 32 or a block address
// (a page's start, k / 32), a Z buffer's its ZBP (k)
// std::isfinite / std::isnan of a float on the raw bits: MSVC calls the CRT's _fdtest for each,
// and the in-between pictures make several a vertex (a sixth of a showroom picture's time)
inline bool Finite(float x)
{
    uint32_t u;
    memcpy(&u, &x, 4);
    return (u & 0x7F800000u) != 0x7F800000u;
}
inline bool IsNan(float x)
{
    uint32_t u;
    memcpy(&u, &x, 4);
    return (u & 0x7FFFFFFFu) > 0x7F800000u;
}
// Conversions MSVC makes CRT calls of on x86 (_ultod3, _ultof3, _dtoui3), done exactly with the
// signed ones: a uint32 to double, and to float through it, and the truncation of a non-negative
// double below 2^32
inline double U32ToDouble(uint32_t x) { return double(int32_t(x ^ 0x80000000u)) + 2147483648.0; }
inline float U32ToFloat(uint32_t x) { return float(U32ToDouble(x)); }
inline uint32_t TruncU32(double x) { return x < 2147483648.0 ? uint32_t(int32_t(x)) : uint32_t(int32_t(x - 2147483648.0)) + 0x80000000u; }
inline uint32_t SlotIndex(uint32_t k, bool page) { return page ? ((k & 31) == 0 && k < 512 * 32 ? k >> 5 : 512) : (k < 512 ? k : 512); }

// m[k] (made when missing) through at, its array of entries
template <class M>
typename M::mapped_type& Slot(M& m, typename M::mapped_type* (&at)[512], uint32_t k, bool page)
{
    const uint32_t i = SlotIndex(k, page);
    if (i < 512 && at[i])
        return *at[i];
    auto& v = m[k];
    if (i < 512)
        at[i] = &v;
    return v;
}

// m's entry for k, or null
template <class M>
typename M::mapped_type* Find(M& m, typename M::mapped_type* (&at)[512], uint32_t k, bool page)
{
    const uint32_t i = SlotIndex(k, page);
    if (i < 512 && at[i])
        return at[i];
    auto it = m.find(k);
    if (it == m.end())
        return nullptr;
    if (i < 512)
        at[i] = &it->second;
    return &it->second;
}

bool Check(HRESULT hr, const char* what)
{
    if (FAILED(hr))
    {
        Log("gs renderer: %s failed (%08lX)", what, hr);
        return false;
    }
    return true;
}

D3D12_CPU_DESCRIPTOR_HANDLE Rtv(UINT i)
{
    auto h = g_r.rtvHeap->GetCPUDescriptorHandleForHeapStart();
    h.ptr += SIZE_T(i) * g_r.rtvStride;
    return h;
}
D3D12_CPU_DESCRIPTOR_HANDLE SrvCpu(UINT i)
{
    auto h = g_r.srvHeap->GetCPUDescriptorHandleForHeapStart();
    h.ptr += SIZE_T(i) * g_r.srvStride;
    return h;
}
D3D12_GPU_DESCRIPTOR_HANDLE SrvGpu(UINT i)
{
    auto h = g_r.srvHeap->GetGPUDescriptorHandleForHeapStart();
    h.ptr += UINT64(i) * g_r.srvStride;
    return h;
}

ComPtr<ID3D12Resource> Buffer(UINT64 size, D3D12_HEAP_TYPE heap)
{
    D3D12_HEAP_PROPERTIES hp{ heap };
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = size;
    rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ComPtr<ID3D12Resource> r;
    g_r.device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&r));
    return r;
}

ComPtr<ID3D12Resource> Texture2D(UINT w, UINT h, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state, const D3D12_CLEAR_VALUE* clear,
                                 DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM)
{
    D3D12_HEAP_PROPERTIES hp{ D3D12_HEAP_TYPE_DEFAULT };
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = w;
    rd.Height = h;
    rd.DepthOrArraySize = rd.MipLevels = 1;
    rd.Format = format;
    rd.SampleDesc.Count = 1;
    rd.Flags = flags;
    ComPtr<ID3D12Resource> r;
    const HRESULT hr = g_r.device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, state, clear, IID_PPV_ARGS(&r));
    if (FAILED(hr))
    {
        char what[64];
        snprintf(what, sizeof what, "making a %ux%u texture", w, h);
        PresenterGpuFailure(what, hr);
    }
    return r;
}

// GS textures as placed resources in heaps made ahead (64 MB each), in blocks of power-of-two size
// classes (4 KB to 4 MB; larger ones are committed). A committed resource of its own was ~55% of
// a texture's cost (an allocation in the driver and the kernel each time), and a race start or a
// replay cut brings 50-100 in at once; one took 50 ms. A block goes back to its class's free list
// when the resource is destroyed (a private-data object the resource releases), which is after
// the frames that read it retired (textures are let go through ReleaseLater or the frame's list).
// Render targets have heaps of their own (ALLOW_ONLY_RT_DS_TEXTURES) in the same scheme, classes up
// to 4 MB (full-screen ones, made at loads, stay committed): a race makes a target for each picture
// the game renders into a texture, and two committed resources each held the frame up.
struct TexHeaps
{
    static constexpr UINT64 kHeap = 64ull << 20;
    static constexpr int kMinShift = 12, kMaxShift = 24;
    D3D12_HEAP_FLAGS heapFlags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES;
    int maxShift = 22; // larger ones are committed
    const char* what = "texture";
    std::mutex m;
    std::vector<ComPtr<ID3D12Heap>> heaps;
    ComPtr<ID3D12Heap> spare;      // the next heap, made ahead on a thread (a 64 MB heap took 35 ms)
    bool making = false;           // spare on its way
    std::unordered_map<uint32_t, D3D12_RESOURCE_ALLOCATION_INFO> info; // by w << 16 | h (asking took 0.5-2 ms)
    UINT64 bump = kHeap; // in heaps.back()
    struct Block { ID3D12Heap* heap; UINT64 off; };
    std::vector<Block> free[kMaxShift - kMinShift + 1];
    bool off = false; // GT4_TEX_PLACED=0, or a heap could not be made
} g_texHeaps, g_rtHeaps;

// returns the block when the resource holding it goes
struct BlockReturn final : IUnknown
{
    std::atomic<ULONG> refs{ 1 };
    TexHeaps& owner;
    TexHeaps::Block block;
    int cls;
    BlockReturn(TexHeaps& o, TexHeaps::Block b, int c) : owner(o), block(b), cls(c) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override
    {
        if (id == __uuidof(IUnknown))
        {
            *out = static_cast<IUnknown*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG n = --refs;
        if (n == 0)
        {
            {
                std::lock_guard lock(owner.m);
                owner.free[cls].push_back(block);
            }
            delete this;
        }
        return n;
    }
};
// {6E2B6C1A-7E44-4D63-9A0C-2B1F3B8D5A11}
constexpr GUID kBlockReturnGuid = { 0x6e2b6c1a, 0x7e44, 0x4d63, { 0x9a, 0x0c, 0x2b, 0x1f, 0x3b, 0x8d, 0x5a, 0x11 } };

ComPtr<ID3D12Heap> MakeTexHeap(D3D12_HEAP_FLAGS flags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES)
{
    D3D12_HEAP_DESC hd{};
    hd.SizeInBytes = TexHeaps::kHeap;
    hd.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
    hd.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    hd.Flags = flags;
    ComPtr<ID3D12Heap> heap;
    if (FAILED(g_r.device->CreateHeap(&hd, IID_PPV_ARGS(&heap))))
        return nullptr;
    return heap;
}

// a texture placed in one of hs's heaps when it fits a class, else committed (any thread)
ComPtr<ID3D12Resource> PlacedTexture2D(TexHeaps& hs, UINT w, UINT h, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state,
                                       const D3D12_CLEAR_VALUE* clear, DXGI_FORMAT format)
{
    static const bool off = [] { const char* e = getenv("GT4_TEX_PLACED"); return e && atoi(e) == 0; }();
    if (off || hs.off)
        return Texture2D(w, h, flags, state, clear, format);
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = w;
    rd.Height = h;
    rd.DepthOrArraySize = rd.MipLevels = 1;
    rd.Format = format;
    rd.SampleDesc.Count = 1;
    rd.Flags = flags;
    // 4 KB alignment is for textures of at most 16 tiles (32 x 32 texels of 4 bytes each), never for targets
    const bool small4k = flags == D3D12_RESOURCE_FLAG_NONE && UINT64((w + 31) / 32) * ((h + 31) / 32) <= 16;
    rd.Alignment = small4k ? D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT : 0;
    const auto tA = std::chrono::steady_clock::now();
    D3D12_RESOURCE_ALLOCATION_INFO ai{};
    const uint32_t infoKey = w << 16 | h | (format == DXGI_FORMAT_R8_UNORM ? 0x8000u : 0);
    {
        std::unique_lock lock(hs.m);
        const auto known = hs.info.find(infoKey);
        if (known != hs.info.end())
            ai = known->second;
        else
        {
            lock.unlock();
            ai = g_r.device->GetResourceAllocationInfo(0, 1, &rd);
            if (small4k && ai.Alignment != D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT)
            {
                rd.Alignment = 0;
                ai = g_r.device->GetResourceAllocationInfo(0, 1, &rd);
            }
            lock.lock();
            hs.info[infoKey] = ai;
        }
    }
    if (ai.Alignment != D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT)
        rd.Alignment = 0;
    int cls = 0;
    while ((1ull << (TexHeaps::kMinShift + cls)) < ai.SizeInBytes || (1ull << (TexHeaps::kMinShift + cls)) < ai.Alignment)
        cls++;
    if (TexHeaps::kMinShift + cls > hs.maxShift)
        return Texture2D(w, h, flags, state, clear, format);
    const UINT64 size = 1ull << (TexHeaps::kMinShift + cls);
    TexHeaps::Block b{};
    {
        std::lock_guard lock(hs.m);
        auto& fl = hs.free[cls];
        if (!fl.empty())
            b = fl.back(), fl.pop_back();
        else
        {
            // a block starts on a multiple of its size (classes of all sizes share a heap; a 256 KB
            // block after a 4 KB one sat off its 64 KB alignment and CreatePlacedResource refused it)
            hs.bump = (hs.bump + size - 1) & ~(size - 1);
            if (hs.bump + size > TexHeaps::kHeap)
            {
                ComPtr<ID3D12Heap> heap = std::move(hs.spare);
                if (!heap)
                    heap = MakeTexHeap(hs.heapFlags);
                if (heap && !hs.making)
                {
                    hs.making = true;
                    std::thread([&hs] {
                        ComPtr<ID3D12Heap> next = MakeTexHeap(hs.heapFlags);
                        std::lock_guard lock(hs.m);
                        hs.spare = std::move(next);
                        hs.making = false;
                    }).detach();
                }
                if (!heap)
                {
                    hs.off = true;
                    Log("gs renderer: no %s heap could be made; they are committed resources", hs.what);
                    return Texture2D(w, h, flags, state, clear, format);
                }
                hs.heaps.push_back(heap);
                hs.bump = 0;
                static int told = 0;
                if (told < 20)
                {
                    char fls[256];
                    int at = 0;
                    for (int c = 0; c <= hs.maxShift - TexHeaps::kMinShift && at < 240; c++)
                        at += snprintf(fls + at, sizeof(fls) - at, " %zu", hs.free[c].size());
                    told++, Log("gs renderer: %s heap %zu made (%llu MB) for a %ux%u texture (class %d); free blocks by class:%s", hs.what, hs.heaps.size(), (unsigned long long)(TexHeaps::kHeap >> 20), w, h, cls, fls);
                }
            }
            b = { hs.heaps.back().Get(), hs.bump };
            hs.bump += size;
        }
    }
    ComPtr<ID3D12Resource> r;
    const auto tB = std::chrono::steady_clock::now();
    const HRESULT placed = g_r.device->CreatePlacedResource(b.heap, b.off, &rd, state, clear, IID_PPV_ARGS(&r));
    if (static const bool timing = getenv("GT4_TEX_TIMING") != nullptr; timing)
    {
        const auto tC = std::chrono::steady_clock::now();
        const double all = std::chrono::duration<double, std::milli>(tC - tA).count();
        if (all > 0.5)
            Log("gs renderer: texture %ux%u (class %llu KB) took %.2f ms: info and block %.2f, placed %.2f", w, h, (unsigned long long)(size >> 10), all,
                std::chrono::duration<double, std::milli>(tB - tA).count(), std::chrono::duration<double, std::milli>(tC - tB).count());
    }
    if (FAILED(placed))
    {
        std::lock_guard lock(hs.m);
        hs.free[cls].push_back(b);
        static int told = 0;
        if (told < 20)
            told++, Log("gs renderer: placed %ux%u %s refused (%08X); committed", w, h, hs.what, unsigned(placed));
        return Texture2D(w, h, flags, state, clear, format);
    }
    BlockReturn* ret = new BlockReturn(hs, b, cls);
    r->SetPrivateDataInterface(kBlockReturnGuid, ret); // (the resource holds it now)
    ret->Release();
    return r;
}

// Before a new texture's first use: when it is a placed one, its block may have held another (let go since), and the
// GPU has to be told that the memory is now this one's (its caches and compression state otherwise stay the old one's,
// which is undefined; suspected in the GPU hangs at race starts a player reported).
void FirstUse(ID3D12GraphicsCommandList* list, ID3D12Resource* r)
{
    UINT size = 0;
    if (!r || FAILED(r->GetPrivateData(kBlockReturnGuid, &size, nullptr)) || !size)
        return; // (a committed one has memory of its own)
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING;
    b.Aliasing.pResourceAfter = r;
    list->ResourceBarrier(1, &b);
}

// a GS texture (RGBA8, copied into, then read)
ComPtr<ID3D12Resource> GsTexture2D(UINT w, UINT h)
{
    return PlacedTexture2D(g_texHeaps, w, h, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, DXGI_FORMAT_R8G8B8A8_UNORM);
}

// a frame buffer target's colours or alpha bytes (a placed one is cleared before use: ResizeTarget)
ComPtr<ID3D12Resource> TargetTexture2D(UINT w, UINT h, const D3D12_CLEAR_VALUE* clear, DXGI_FORMAT format)
{
    return PlacedTexture2D(g_rtHeaps, w, h, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET, clear, format);
}

void MakeSrv(ID3D12Resource* res, UINT slot, DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM)
{
    D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format = format;
    sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sd.Texture2D.MipLevels = 1;
    g_r.device->CreateShaderResourceView(res, &sd, SrvCpu(slot));
}

// The shader cache (gt4_shaders.cache beside the exe): the compiled shaders, the keys of every
// pipeline made so far, and the driver's own compiled pipelines (an ID3D12PipelineLibrary). Boot
// compiled the shaders from source (0.6 s) and each pipeline was made the first time a draw needed
// it, a stall in the middle of play: 0.1 ms with the driver's cache warm, tens of ms cold (a new
// driver, a new PC). Now the pipelines known (kKnownPsos, from test runs, plus those in the file)
// are made at boot on worker threads, from the library when it still fits the driver.
struct ShaderCache
{
    uint64_t textHash = 0;
    std::map<std::string, std::vector<uint8_t>> code; // by entry point
    std::set<uint32_t> keys;
    std::vector<uint8_t> library; // as read (the library reads from it while it lives)
    std::set<uint32_t> stored;     // keys in lib (two threads can make one pipeline: the second store would fail)
    ComPtr<ID3D12PipelineLibrary> lib;
    std::mutex m;                  // keys, lib, g_r.pso
    std::atomic<bool> dirty{ false }; // keys or pipelines not yet written
    bool stale = false;            // a pipeline the library has under its name no longer fits: write none
    std::chrono::steady_clock::time_point lastNew{};
    std::atomic<bool> saving{ false };
    bool off = false; // GT4_SHADER_CACHE=0: nothing read or written (a first start, for testing)
} g_sc;
constexpr uint32_t kCacheMagic = 0x43535447, kCacheVersion = 1; // 'GTSC'

std::wstring CachePath()
{
    wchar_t path[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring w(path, n);
    const size_t slash = w.find_last_of(L"\\/");
    return (slash == std::wstring::npos ? std::wstring() : w.substr(0, slash + 1)) + L"gt4_shaders.cache";
}

uint64_t Fnv(const void* p, size_t n, uint64_t h = 0xCBF29CE484222325ull)
{
    for (size_t i = 0; i < n; i++)
        h = (h ^ static_cast<const uint8_t*>(p)[i]) * 0x100000001B3ull;
    return h;
}

// the file: magic, version, text hash, then sections (u32 count of shaders: name, size, bytes; u32
// count of keys; u64 library size, bytes), all little endian
void LoadShaderCache()
{
    g_sc.textHash = Fnv(kShader, strlen(kShader), Fnv(&kCacheVersion, 4));
    if (const char* e = getenv("GT4_SHADER_CACHE"); e && atoi(e) == 0)
    {
        g_sc.off = true;
        Log("gs renderer: GT4_SHADER_CACHE=0: the shader cache is neither read nor written");
        return;
    }
    const HANDLE h = CreateFileW(CachePath().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE)
    {
        Log("gs renderer: no shader cache yet; the shaders compile (and the cache is written once the game has drawn)");
        return;
    }
    LARGE_INTEGER size{};
    GetFileSizeEx(h, &size);
    std::vector<uint8_t> all(size_t(std::min<LONGLONG>(size.QuadPart, 256ll << 20)));
    DWORD got = 0;
    const bool ok = size.QuadPart < (256ll << 20) && ReadFile(h, all.data(), DWORD(all.size()), &got, nullptr) && got == all.size();
    CloseHandle(h);
    size_t at = 0;
    const auto take = [&](void* to, size_t n) {
        if (n > all.size() - at)
            return false;
        memcpy(to, all.data() + at, n);
        at += n;
        return true;
    };
    uint32_t magic = 0, version = 0, count = 0;
    uint64_t hash = 0;
    if (!ok || !take(&magic, 4) || !take(&version, 4) || !take(&hash, 8) || magic != kCacheMagic || version != kCacheVersion)
    {
        Log("gs renderer: the shader cache is unreadable; starting it again");
        return;
    }
    const bool sameText = hash == g_sc.textHash;
    if (!take(&count, 4))
        return;
    for (uint32_t i = 0; i < count; i++)
    {
        uint32_t nameLen = 0, codeLen = 0;
        std::string name;
        if (!take(&nameLen, 4) || nameLen > 64)
            return;
        name.resize(nameLen);
        if (!take(name.data(), nameLen) || !take(&codeLen, 4) || codeLen > all.size() - at)
            return;
        if (sameText)
            g_sc.code[name].assign(all.begin() + at, all.begin() + at + codeLen);
        at += codeLen;
    }
    if (!take(&count, 4))
        return;
    for (uint32_t i = 0; i < count; i++)
    {
        uint32_t key = 0;
        if (!take(&key, 4))
            return;
        g_sc.keys.insert(key);
    }
    uint64_t libLen = 0;
    if (take(&libLen, 8) && libLen <= all.size() - at && sameText)
        g_sc.library.assign(all.begin() + at, all.begin() + size_t(at + libLen));
    Log("gs renderer: shader cache: %zu shaders%s, %zu pipelines known, library %zu KB", g_sc.code.size(), sameText ? "" : " (old shader text: compiling)", g_sc.keys.size(), g_sc.library.size() >> 10);
}

// written on a thread of its own (the library's Serialize under the lock, the file after)
void SaveShaderCache()
{
    if (g_sc.off || g_sc.saving.exchange(true))
        return;
    std::vector<uint8_t> out;
    const auto put = [&](const void* p, size_t n) { out.insert(out.end(), static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n); };
    {
        std::lock_guard lock(g_sc.m);
        g_sc.dirty = false;
        put(&kCacheMagic, 4), put(&kCacheVersion, 4), put(&g_sc.textHash, 8);
        uint32_t count = uint32_t(g_sc.code.size());
        put(&count, 4);
        for (const auto& [name, code] : g_sc.code)
        {
            const uint32_t nameLen = uint32_t(name.size()), codeLen = uint32_t(code.size());
            put(&nameLen, 4), put(name.data(), nameLen), put(&codeLen, 4), put(code.data(), codeLen);
        }
        count = uint32_t(g_sc.keys.size());
        put(&count, 4);
        for (const uint32_t k : g_sc.keys)
            put(&k, 4);
        uint64_t libLen = g_sc.lib && !g_sc.stale ? g_sc.lib->GetSerializedSize() : 0;
        const size_t libAt = out.size() + 8;
        put(&libLen, 8);
        out.resize(libAt + size_t(libLen));
        if (libLen && FAILED(g_sc.lib->Serialize(out.data() + libAt, size_t(libLen))))
        {
            out.resize(libAt);
            libLen = 0;
            memcpy(out.data() + libAt - 8, &libLen, 8);
        }
    }
    std::thread([out = std::move(out)] {
        const std::wstring path = CachePath(), temp = path + L".new";
        const HANDLE h = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        DWORD wrote = 0;
        bool ok = h != INVALID_HANDLE_VALUE && WriteFile(h, out.data(), DWORD(out.size()), &wrote, nullptr) && wrote == out.size();
        if (h != INVALID_HANDLE_VALUE)
            CloseHandle(h);
        ok = ok && MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
        static int told = 0;
        if (told < 20)
            told++, Log("gs renderer: shader cache %s (%zu KB)", ok ? "written" : "NOT written", out.size() >> 10);
        g_sc.saving = false;
    }).detach();
}

ComPtr<ID3DBlob> Compile(const char* entry, const char* target)
{
    {
        std::lock_guard lock(g_sc.m);
        if (const auto c = g_sc.code.find(entry); c != g_sc.code.end())
        {
            ComPtr<ID3DBlob> code;
            if (SUCCEEDED(D3DCreateBlob(c->second.size(), &code)))
            {
                memcpy(code->GetBufferPointer(), c->second.data(), c->second.size());
                return code;
            }
        }
    }
    ComPtr<ID3DBlob> code, errors;
    if (FAILED(D3DCompile(kShader, strlen(kShader), "gs", nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors)))
    {
        Log("gs renderer: shader %s: %s", entry, errors ? static_cast<const char*>(errors->GetBufferPointer()) : "?");
        return nullptr;
    }
    const uint8_t* b = static_cast<const uint8_t*>(code->GetBufferPointer());
    {
        std::lock_guard lock(g_sc.m);
        g_sc.code[entry].assign(b, b + code->GetBufferSize());
    }
    g_sc.dirty = true;
    return code;
}

// What the shader compile panel and the boot screen show (pipelines made ahead and while drawing)
struct ShaderActivity
{
    std::atomic<unsigned> aheadDone{ 0 }, aheadTotal{ 0 }, aheadMade{ 0 }; // made: not from the cache
    std::atomic<bool> aheadRunning{ false };
    std::mutex m; // the rest
    unsigned drawMade = 0;
    double drawMs = 0, lastMs = 0;
    uint32_t lastKey = 0;
    std::chrono::steady_clock::time_point lastAt{}, aheadEnd{};
} g_act;

// The precompile screen: up while shaders and pipelines are made, when that is real work (no cache
// yet, a new driver) or GT4_BOOT_SCREEN=1; GT4_BOOT_SCREEN=0 never. The picture is drawn on the
// CPU and copied onto the window (no shader needed).
void BootPresent(const std::vector<uint8_t>& px, uint32_t w, uint32_t h)
{
    D3D12_CPU_DESCRIPTOR_HANDLE back;
    ID3D12GraphicsCommandList* list = PresenterBeginFrame(back);
    if (!list)
        return;
    ID3D12Resource* bb = PresenterBackBuffer();
    const D3D12_RESOURCE_DESC bd = bb->GetDesc();
    const UINT cw = std::min<UINT>(w, UINT(bd.Width)), ch = std::min<UINT>(h, bd.Height);
    const UINT pitch = (cw * 4 + 255) & ~255u;
    ComPtr<ID3D12Resource> up = cw && ch ? Buffer(UINT64(pitch) * ch, D3D12_HEAP_TYPE_UPLOAD) : nullptr;
    uint8_t* m = nullptr;
    if (up && SUCCEEDED(up->Map(0, nullptr, reinterpret_cast<void**>(&m))))
    {
        for (UINT y = 0; y < ch; y++)
            memcpy(m + size_t(y) * pitch, &px[size_t(y) * w * 4], size_t(cw) * 4);
        up->Unmap(0, nullptr);
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = bb;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
        NoteBarrier(), list->ResourceBarrier(1, &b);
        D3D12_TEXTURE_COPY_LOCATION dst{ bb, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX }, src{ up.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT };
        dst.SubresourceIndex = 0;
        src.PlacedFootprint.Footprint = { DXGI_FORMAT_R8G8B8A8_UNORM, cw, ch, 1, pitch };
        g_cnt.worked = true, g_cnt.copies++, list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        // GT4_SHOT_WIN: the first boot picture as presented, read back (boot_win.png)
        static bool shot = getenv("GT4_SHOT_WIN") == nullptr;
        ComPtr<ID3D12Resource> rb;
        if (!shot)
        {
            shot = true;
            D3D12_HEAP_PROPERTIES hp{ D3D12_HEAP_TYPE_READBACK };
            D3D12_RESOURCE_DESC rd{};
            rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            rd.Width = UINT64(pitch) * ch;
            rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1;
            rd.SampleDesc.Count = 1;
            rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            if (SUCCEEDED(g_r.device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&rb))))
            {
                b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST, b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
                NoteBarrier(), list->ResourceBarrier(1, &b);
                D3D12_TEXTURE_COPY_LOCATION rdst{ rb.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT }, rsrc{ bb, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
                rdst.PlacedFootprint.Footprint = { DXGI_FORMAT_R8G8B8A8_UNORM, cw, ch, 1, pitch };
                rsrc.SubresourceIndex = 0;
                g_cnt.worked = true, g_cnt.copies++, list->CopyTextureRegion(&rdst, 0, 0, 0, &rsrc, nullptr);
                b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE, b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
                NoteBarrier(), list->ResourceBarrier(1, &b);
            }
        }
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST, b.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
        NoteBarrier(), list->ResourceBarrier(1, &b);
        PresenterEndFrame();
        PresenterWaitIdle(); // (the upload buffer goes with this call)
        void* rm = nullptr;
        if (rb && SUCCEEDED(rb->Map(0, nullptr, &rm)))
        {
            std::vector<uint8_t> out(size_t(cw) * ch * 4);
            for (UINT y = 0; y < ch; y++)
                memcpy(&out[size_t(y) * cw * 4], static_cast<uint8_t*>(rm) + size_t(y) * pitch, size_t(cw) * 4);
            rb->Unmap(0, nullptr);
            Log("gs renderer: wrote boot_win.png (%ux%u)%s", cw, ch, WritePng("boot_win.png", cw, ch, out) ? "" : " FAILED");
        }
        return;
    }
    PresenterEndFrame();
    PresenterWaitIdle();
}

struct BootScreen
{
    int mode = -1; // GT4_BOOT_SCREEN: -1 when there is work, 0 never, 1 always (held 3 s: to look at it)
    bool shown = false;
    std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now(), shownAt{}, lastAt{};
    uint32_t total = 0;
    std::vector<uint8_t> px;
    BootScreen()
    {
        if (const char* e = getenv("GT4_BOOT_SCREEN"))
            mode = atoi(e) ? 1 : 0;
    }
    double Since(std::chrono::steady_clock::time_point t) const { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count(); }
    // work: real compiling is going on (else it comes up only when this takes over 150 ms)
    void Show(const char* title, uint32_t done, bool work)
    {
        if (mode == 0)
            return;
        if (!shown)
        {
            if (!work && mode != 1 && Since(t0) < 0.15)
                return;
            shown = true;
            shownAt = std::chrono::steady_clock::now();
            Log("gs renderer: precompile screen up (%u shader programs and pipelines to make)", total);
        }
        if (lastAt != std::chrono::steady_clock::time_point{} && Since(lastAt) < 0.03)
            return;
        lastAt = std::chrono::steady_clock::now();
        if (mode == 1) // (held 3 s: the bar runs no faster than that)
            done = std::min(done, uint32_t(total * std::min(1.0, Since(shownAt) / 3.0)));
        uint32_t w = 0, h = 0;
        PresenterOutputSize(w, h);
        char detail[96];
        snprintf(detail, sizeof detail, "%u / %u  \xB7  shader programs and pipelines", done, total);
        if (BootScreenCompose(w, h, title, done, total, detail, Since(shownAt), px))
            BootPresent(px, w, h);
    }
    // the bar full for a moment; a screen that came up stays at least 1.2 s (3.3 s when forced)
    void Finish()
    {
        if (!shown)
            return;
        const double hold = mode == 1 ? 3.3 : 1.2;
        while (Since(shownAt) < hold - 0.35)
        {
            Show("BUILDING PIPELINES", total, true);
            PresenterPump();
            Sleep(10);
        }
        const auto end = std::chrono::steady_clock::now();
        while (Since(end) < 0.35)
        {
            Show("READY", total, true);
            PresenterPump();
            Sleep(10);
        }
        Log("gs renderer: precompile screen down after %.2f s", Since(shownAt));
    }
};

UINT Scale();
void PrecompilePsos();
size_t PsoKeyCount();
UINT ScaleY();

// The renderer's first Init says it is still starting (hal::GsRendererAlive: the GS holds the boot's
// frames for it, 10 s past the last word); a retry of one that failed says nothing
bool g_firstInit = false;
void AliveIfFirst()
{
    if (g_firstInit)
        hal::GsRendererAlive();
}

bool Init()
{
    g_r.device = RenderDevice();
    if (!g_r.device)
        return false;
    D3D12_DESCRIPTOR_RANGE range{ D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0 }, range1{ D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 1, 0, 0 },
                           range2{ D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 2, 0, 0 }, range3{ D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 3, 0, 0 },
                           range4{ D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 4, 0, 0 };
    D3D12_ROOT_PARAMETER params[6]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants.Num32BitValues = kConsts;
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable.NumDescriptorRanges = 1;
    params[1].DescriptorTable.pDescriptorRanges = &range;
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    params[2] = params[1];
    params[2].DescriptorTable.pDescriptorRanges = &range1;
    params[3] = params[1]; // t2, t3: the alpha bytes of the index and CLUT targets (Target::ab)
    params[3].DescriptorTable.pDescriptorRanges = &range2;
    params[4] = params[1];
    params[4].DescriptorTable.pDescriptorRanges = &range3;
    params[5] = params[1]; // t4: TEST.DATE's copy of the target
    params[5].DescriptorTable.pDescriptorRanges = &range4;
    D3D12_STATIC_SAMPLER_DESC samp[6]{};
    samp[0].Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
    samp[0].AddressU = samp[0].AddressV = samp[0].AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    samp[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    samp[0].MaxLOD = D3D12_FLOAT32_MAX;
    samp[1] = samp[0]; // s1: linear, clamped
    samp[1].ShaderRegister = 1;
    samp[1].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    samp[1].AddressU = samp[1].AddressV = samp[1].AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    for (UINT k = 2; k < 6; k++) // s2-s5: a texture pack's pictures (repeat both, clamp both, repeat U, repeat V)
    {
        samp[k] = samp[0];
        samp[k].ShaderRegister = k;
        samp[k].Filter = D3D12_FILTER_ANISOTROPIC;
        samp[k].MaxAnisotropy = 8;
        samp[k].AddressU = k == 2 || k == 4 ? D3D12_TEXTURE_ADDRESS_MODE_WRAP : D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samp[k].AddressV = k == 2 || k == 5 ? D3D12_TEXTURE_ADDRESS_MODE_WRAP : D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    }
    D3D12_ROOT_SIGNATURE_DESC rs{ 6, params, 6, samp, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT };
    ComPtr<ID3DBlob> blob, err;
    if (!Check(D3D12SerializeRootSignature(&rs, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err), "root signature") ||
        !Check(g_r.device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&g_r.root)), "CreateRootSignature"))
        return false;

    const auto compileT0 = std::chrono::steady_clock::now();
    if (const char* dir = getenv("GT4_BOOT_SCREEN_PREVIEW"))
        BootScreenPreview(dir);
    std::thread(BootArtLoad).detach(); // (the panel's art, read off the disc now: not mid-game)
    LoadShaderCache();
    static const char* const kEntries[9][2] = { { "vs", "vs_5_0" }, { "ps", "ps_5_0" }, { "blitvs", "vs_5_0" }, { "blitps", "ps_5_0" }, { "depthvs", "vs_5_0" }, { "depthps", "ps_5_0" }, { "pickps", "ps_5_0" },
                                                { "zcopyps", "ps_5_0" }, { "upscaleps", "ps_5_0" } };
    constexpr int kCodes = 9;
    ComPtr<ID3DBlob> codes[kCodes];
    BootScreen boot;
    boot.total = uint32_t(kCodes + PsoKeyCount());
    {
        bool cached = true;
        {
            std::lock_guard lock(g_sc.m);
            for (const auto& e : kEntries)
                cached = cached && g_sc.code.count(e[0]);
        }
        if (cached)
            for (int i = 0; i < kCodes; i++)
                codes[i] = Compile(kEntries[i][0], kEntries[i][1]);
        else
        {
            // (the uber shader takes ~0.5 s a program: six threads, one each)
            std::atomic<unsigned> left{ kCodes };
            std::thread threads[kCodes];
            for (int i = 0; i < kCodes; i++)
                threads[i] = std::thread([&, i] {
                    codes[i] = Compile(kEntries[i][0], kEntries[i][1]);
                    left--;
                });
            while (left)
            {
                boot.Show("COMPILING SHADERS", kCodes - left, true);
                AliveIfFirst();
                PresenterPump(); // (this is the window's thread: it must answer, or it ghosts)
                Sleep(5);
            }
            for (auto& t : threads)
                t.join();
        }
    }
    auto vs = codes[0], ps = codes[1], bvs = codes[2], bps = codes[3];
    if (!vs || !ps || !bvs || !bps)
        return false;
    static const D3D12_INPUT_ELEMENT_DESC layout[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "FOG", 0, DXGI_FORMAT_R32_FLOAT, 0, 48, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    };
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
    pd.pRootSignature = g_r.root.Get();
    pd.VS = { vs->GetBufferPointer(), vs->GetBufferSize() };
    pd.PS = { ps->GetBufferPointer(), ps->GetBufferSize() };
    pd.InputLayout = { layout, 4 };
    pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pd.RasterizerState.DepthClipEnable = FALSE;
    pd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pd.SampleMask = UINT_MAX;
    pd.NumRenderTargets = 1;
    pd.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    pd.SampleDesc.Count = 1;
    g_r.vsCode = vs;
    g_r.psCode = ps;
    g_r.pd = pd;
    g_r.pd.DSVFormat = DXGI_FORMAT_D32_FLOAT;
    g_r.pd.NumRenderTargets = 2; // the target, its alpha bytes (Target::ab)
    g_r.pd.RTVFormats[1] = DXGI_FORMAT_R8_UNORM;
    g_r.pd.BlendState.IndependentBlendEnable = TRUE;
    pd.VS = { bvs->GetBufferPointer(), bvs->GetBufferSize() };
    pd.PS = { bps->GetBufferPointer(), bps->GetBufferSize() };
    if (!Check(g_r.device->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&g_r.psoBlit)), "blit PSO"))
        return false;
    {
        auto dvs = codes[4], dps = codes[5];
        if (!dvs || !dps)
            return false;
        D3D12_GRAPHICS_PIPELINE_STATE_DESC dd = pd;
        dd.InputLayout = {};
        dd.VS = { dvs->GetBufferPointer(), dvs->GetBufferSize() };
        dd.PS = { dps->GetBufferPointer(), dps->GetBufferSize() };
        dd.NumRenderTargets = 0;
        dd.RTVFormats[0] = DXGI_FORMAT_UNKNOWN;
        dd.BlendState.RenderTarget[0].RenderTargetWriteMask = 0;
        dd.DSVFormat = DXGI_FORMAT_D32_FLOAT;
        dd.DepthStencilState.DepthEnable = TRUE;
        dd.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        dd.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        if (!Check(g_r.device->CreateGraphicsPipelineState(&dd, IID_PPV_ARGS(&g_r.psoDepthCopy)), "depth copy PSO"))
            return false;
        if (auto zps = codes[7]) // ZCopy: the GS's vertices, the depths out
        {
            D3D12_GRAPHICS_PIPELINE_STATE_DESC zd = dd;
            zd.InputLayout = pd.InputLayout;
            zd.VS = g_r.pd.VS; // the GS vertex shader (pd's VS is the blit's by now: GS pixels taken as clip space drew almost nothing)
            zd.PS = { zps->GetBufferPointer(), zps->GetBufferSize() };
            Check(g_r.device->CreateGraphicsPipelineState(&zd, IID_PPV_ARGS(&g_r.psoZCopy)), "Z copy PSO");
        }
        // (StartReadbacks: without it, readbacks copy at the render scale)
        if (auto pps = codes[6])
        {
            D3D12_GRAPHICS_PIPELINE_STATE_DESC pk = pd;
            pk.InputLayout = {};
            pk.VS = { dvs->GetBufferPointer(), dvs->GetBufferSize() };
            pk.PS = { pps->GetBufferPointer(), pps->GetBufferSize() };
            Check(g_r.device->CreateGraphicsPipelineState(&pk, IID_PPV_ARGS(&g_r.psoPick)), "readback pick PSO");
        }
        if (auto ups = codes[8]) // UpscaledFor: over the whole new texture
        {
            D3D12_GRAPHICS_PIPELINE_STATE_DESC ud = pd;
            ud.InputLayout = {};
            ud.VS = { dvs->GetBufferPointer(), dvs->GetBufferSize() };
            ud.PS = { ups->GetBufferPointer(), ups->GetBufferSize() };
            Check(g_r.device->CreateGraphicsPipelineState(&ud, IID_PPV_ARGS(&g_r.psoUpscale)), "UI upscale PSO");
        }
    }
    g_texHeaps.spare = MakeTexHeap(); // (the first heap: made when the first texture comes, it takes this one)
    g_rtHeaps.heapFlags = D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES, g_rtHeaps.maxShift = 22, g_rtHeaps.what = "target";
    g_rtHeaps.spare = MakeTexHeap(g_rtHeaps.heapFlags);
    Log("gs renderer: shaders ready in %.0f ms", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - compileT0).count());
    PrecompilePsos();
    // With the screen up (or able to come up) the pipelines are all made before the game draws:
    // from the cache that is a few ms; made new, ~1 s the screen covers. GT4_BOOT_SCREEN=0 leaves
    // them to the worker threads while the game starts (the shader compile panel shows them).
    if (boot.mode != 0)
    {
        while (g_act.aheadRunning)
        {
            boot.Show(boot.shown || g_act.aheadMade ? "BUILDING PIPELINES" : "LOADING PIPELINES", 6 + g_act.aheadDone, g_act.aheadMade > 2);
            AliveIfFirst();
            if (boot.shown)
                PresenterPump();
            Sleep(2);
        }
        boot.Finish();
        std::lock_guard lock(g_act.m);
        g_act.aheadEnd = {}; // (all made before the game drew: nothing for the panel)
    }

    D3D12_DESCRIPTOR_HEAP_DESC hd{ D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kRtvs }; // two per frame buffer target (64 overflowed in a race load: 64 distinct FBPs, then a null write in the driver)
    g_r.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&g_r.rtvHeap));
    hd = { D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kUpRtvs };
    g_r.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&g_r.upRtvHeap));
    hd = { D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kSrvs, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE };
    g_r.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&g_r.srvHeap));
    hd = { D3D12_DESCRIPTOR_HEAP_TYPE_DSV, kDsvs };
    g_r.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&g_r.dsvHeap));
    g_r.dsvStride = g_r.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    g_r.rtvStride = g_r.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    g_r.srvStride = g_r.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    for (UINT i = 0; i < kFrames; i++)
    {
        g_r.vb[i] = Buffer(sizeof(Vertex) * kMaxVertices, D3D12_HEAP_TYPE_UPLOAD);
        g_r.vb[i]->Map(0, nullptr, reinterpret_cast<void**>(&g_r.vbMapped[i]));
    }
    g_r.white = Texture2D(1, 1, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON, nullptr);
    MakeSrv(g_r.white.Get(), 0);
    const D3D12_CLEAR_VALUE zero8{ DXGI_FORMAT_R8_UNORM, { 0, 0, 0, 0 } };
    g_r.abSink = Texture2D(kTargetW * Scale(), kTargetH * ScaleY(), D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET, &zero8, DXGI_FORMAT_R8_UNORM);
    g_r.abSinkRtv = AllocRtv();
    g_r.device->CreateRenderTargetView(g_r.abSink.Get(), nullptr, Rtv(g_r.abSinkRtv));
    g_r.ready = true;
    Log("gs renderer: up (render targets %ux%u GS pixels at scale %.2f)", kTargetW, kTargetH, GetSettings().renderScale);
    PresenterLogVideoMemory();
    return true;
}

// gt4.ini / GT4_RENDER_SCALE are read once at start, before the renderer: worked out once (a float to
// integer conversion on every vertex showed in profiles)
UINT BaseScale()
{
    static const UINT s = std::max(1u, UINT(GetSettings().renderScale + 0.5f));
    return s;
}
// Horizontally: on an ultrawide window a race's 640-pixel frame is stretched across the whole width
// (src/hal/ultrawide.h), so the targets hold that many more columns per GS pixel (the window's shape over
// 16:9, rounded) to stay as sharp as they are vertically.
UINT Scale()
{
    static const UINT s = [] {
        uint32_t ow, oh;
        PresenterOutputSize(ow, oh);
        const float k = UltrawideSqueeze(ow, oh);
        const UINT x = std::max(BaseScale(), UINT(float(BaseScale()) / k + 0.5f));
        if (x != BaseScale())
            Log("gs renderer: ultrawide %ux%u: targets %u columns per GS pixel (scale %u)", ow, oh, x, BaseScale());
        return x;
    }();
    return s;
}
// Vertically the targets hold two rows per GS line. GT4 draws 224-line fields (interlaced field
// mode), each a complete picture of the scene; drawn at twice the line count they are full
// progressive frames, so nothing has to be woven from alternate fields.
UINT ScaleY() { return BaseScale() * 2; }

// Retired textures' resources are released on a thread of their own: thousands of them at once
// took the renderer ~450 ms, which held the game past its VBLANKs.
void ReleaseLater(std::vector<ComPtr<ID3D12Resource>>&& dead)
{
    static std::mutex m;
    static std::condition_variable cv;
    static std::vector<ComPtr<ID3D12Resource>> pile;
    static const bool started = [] {
        std::thread([] {
            for (;;)
            {
                std::vector<ComPtr<ID3D12Resource>> mine;
                {
                    std::unique_lock lock(m);
                    cv.wait(lock, [] { return !pile.empty(); });
                    mine.swap(pile);
                }
                mine.clear();
            }
        }).detach();
        return true;
    }();
    (void)started;
    {
        std::lock_guard lock(m);
        for (auto& r : dead)
            pile.push_back(std::move(r));
    }
    cv.notify_one();
}

// A descriptor slot. When the heap is full, textures no frame in flight can still read are
// retired (their slots were handed out again by a plain wrap before, which overwrote live
// textures' and targets' views: a long-cached CLUT then read some other texture).
UINT AllocSrv()
{
    if (g_r.freeSrv.empty() && g_r.nextSrv < kSrvs)
        return g_r.nextSrv++;
    if (g_r.freeSrv.empty())
    {
        std::vector<ComPtr<ID3D12Resource>> dead;
        for (auto it = g_r.textures.begin(); it != g_r.textures.end();)
            if (it->second.lastUse + kFrames < g_r.number)
            {
                g_r.freeSrv.push_back(it->second.srv);
                dead.push_back(std::move(it->second.tex));
                g_texBytes -= it->second.bytes;
                it = g_r.textures.erase(it);
            }
            else
                ++it;
        ReleaseLater(std::move(dead));
        Log("gs renderer: descriptor heap full, %zu textures retired, %zu kept", g_r.freeSrv.size(), g_r.textures.size());
        if (g_r.freeSrv.empty())
            Fatal("gs renderer: out of texture descriptors (%zu textures in use)", g_r.textures.size());
    }
    const UINT srv = g_r.freeSrv.back();
    g_r.freeSrv.pop_back();
    return srv;
}

// RTV and DSV slots: those of targets and Z buffers TrimTargets let go are used again (a view
// is read when OMSetRenderTargets is recorded, so a slot is free at once). The heaps used to be
// filled once over: at a high render scale with no trimming, a long session would run off the end.
UINT AllocRtv()
{
    if (!g_r.freeRtv.empty())
    {
        const UINT i = g_r.freeRtv.back();
        g_r.freeRtv.pop_back();
        return i;
    }
    if (g_r.nextRtv >= kRtvs)
        Fatal("gs renderer: out of render target views (%zu targets)", g_r.targets.size());
    return g_r.nextRtv++;
}
UINT AllocDsv()
{
    if (!g_r.freeDsv.empty())
    {
        const UINT i = g_r.freeDsv.back();
        g_r.freeDsv.pop_back();
        return i;
    }
    if (g_r.nextDsv >= kDsvs)
        Fatal("gs renderer: out of depth stencil views (%zu Z buffers)", g_r.depths.size());
    return g_r.nextDsv++;
}

void TransitionAt(ID3D12GraphicsCommandList* list, Target& t, D3D12_RESOURCE_STATES to, int line);
#define GpuMark(target) PresenterGpuMark(uint32_t(__LINE__) << 16 | (uint32_t(target) & 0xFFFF))
#define Transition(list, t, to) TransitionAt(list, t, to, __LINE__) // (the caller's line: GT4_PROF barrier counts)
void AbTransition(ID3D12GraphicsCommandList* list, Target& t, D3D12_RESOURCE_STATES to);
Target MakeTarget(ID3D12GraphicsCommandList* list, UINT w, UINT h);
void ResizeTarget(ID3D12GraphicsCommandList* list, Target& t, UINT w, UINT h, bool keep);

// A target's extent for a need of n GS pixels: whole 64 x 32 pages with one to spare (a bilinear
// read at the edge of what is drawn sees black past it, as at full size), at most the full target
UINT ExtentW(UINT n) { return std::min(kTargetW, std::max(64u, (n + 64) & ~63u)); }
UINT ExtentH(UINT n) { return std::min(kTargetH, std::max(32u, (n + 32) & ~31u)); }

// t holds at least w x h GS pixels (what it held is kept)
void GrowTarget(ID3D12GraphicsCommandList* list, Target& t, UINT w, UINT h)
{
    if (t.w >= std::min(w, kTargetW) && t.h >= std::min(h, kTargetH))
        return;
    static int told = 0;
    const UINT nw = std::max(t.w, ExtentW(w)), nh = std::max(t.h, ExtentH(h));
    if (told < 40)
        told++, Log("gs renderer: target grows %ux%u -> %ux%u GS pixels", t.w, t.h, nw, nh);
    ResizeTarget(list, t, nw, nh, true);
}

// The video memory the targets, Z buffers and their in-between copies hold
struct TargetBytes
{
    uint64_t t = 0, c = 0, z = 0;
    uint64_t All() const { return t + c + z; }
};
TargetBytes CountTargetBytes()
{
    const uint64_t px = uint64_t(Scale()) * ScaleY();
    TargetBytes b;
    for (auto& [k, v] : g_r.targets)
        b.t += uint64_t(v.w) * v.h * px * 5;
    for (auto* m : { &g_r.snapTargets, &g_r.shadowTargets })
        for (auto& [k, v] : *m)
            if (v.t.tex)
                b.c += uint64_t(v.t.w) * v.t.h * px * 5;
    for (auto& [k, v] : g_r.depths)
        b.z += uint64_t(v.w) * v.h * px * 4;
    for (auto* m : { &g_r.snapDepths, &g_r.shadowDepths })
        for (auto& [k, v] : *m)
            if (v.d.tex)
                b.z += uint64_t(v.d.w) * v.d.h * px * 4;
    return b;
}
void LogTargetMemory(const char* why)
{
    const TargetBytes b = CountTargetBytes();
    Log("gs renderer: %s: %zu targets %llu MB, in-between copies %zu %llu MB, Z buffers %zu+%zu+%zu %llu MB", why, g_r.targets.size(), (unsigned long long)(b.t >> 20),
        g_r.snapTargets.size() + g_r.shadowTargets.size(), (unsigned long long)(b.c >> 20), g_r.depths.size(), g_r.snapDepths.size(), g_r.shadowDepths.size(),
        (unsigned long long)(b.z >> 20));
    PresenterLogVideoMemory();
}
// (every 8th new target or Z buffer, the first 64 times)
void NoteNewTarget()
{
    static int made = 0;
    if (++made % 8 == 0 && made <= 512)
        LogTargetMemory("made");
}

// (a new one made to hold w x h GS pixels: the draw that makes it would grow it at once, a second
// pair of resources)
Target& RealTargetFor(uint32_t fbp, ID3D12GraphicsCommandList* list, UINT w = 0, UINT h = 0)
{
    if (Target* t = Find(g_r.targets, g_r.targetAt, fbp, true))
        return t->lastUse = g_r.number, *t;
    Log("gs renderer: new frame buffer target for FBP %u", fbp);
    NoteNewTarget();
    Target& t = g_r.targets.emplace(fbp, MakeTarget(list, std::max(64u, w + 1), std::max(32u, h + 1))).first->second;
    return t.lastUse = g_r.number, t;
}

// a target's colours and alpha bytes into another (made its size)
void CopyTarget(ID3D12GraphicsCommandList* list, Target& from, Target& to)
{
    if (to.w != from.w || to.h != from.h)
        ResizeTarget(list, to, from.w, from.h, false);
    Transition(list, from, D3D12_RESOURCE_STATE_COPY_SOURCE);
    Transition(list, to, D3D12_RESOURCE_STATE_COPY_DEST);
    g_cnt.worked = true, g_cnt.copies++, list->CopyResource(to.tex.Get(), from.tex.Get());
    AbTransition(list, from, D3D12_RESOURCE_STATE_COPY_SOURCE);
    AbTransition(list, to, D3D12_RESOURCE_STATE_COPY_DEST);
    g_cnt.worked = true, g_cnt.copies++, list->CopyResource(to.ab.Get(), from.ab.Get());
    Transition(list, from, D3D12_RESOURCE_STATE_RENDER_TARGET);
    AbTransition(list, from, D3D12_RESOURCE_STATE_RENDER_TARGET);
    Transition(list, to, D3D12_RESOURCE_STATE_RENDER_TARGET);
    AbTransition(list, to, D3D12_RESOURCE_STATE_RENDER_TARGET);
}

// The target at FBP: in an in-between picture its copy, made at first use from the real one (or
// from its snapshot: Renderer::snapshot); a frame that keeps snapshots takes one at first use
Target& TargetFor(uint32_t fbp, ID3D12GraphicsCommandList* list, UINT w = 0, UINT h = 0)
{
    Target& real = RealTargetFor(fbp, list, w, h);
    if (g_r.snapshot)
    {
        Renderer::ShadowTarget& p = Slot(g_r.snapTargets, g_r.snapTargetAt, fbp, true);
        if (!p.t.tex)
            p.t = MakeTarget(list, real.w, real.h);
        if (p.gen != g_r.snapGen)
            p.gen = g_r.snapGen, CopyTarget(list, real, p.t);
    }
    if (!g_r.shadow)
        return real;
    Renderer::ShadowTarget& s = Slot(g_r.shadowTargets, g_r.shadowTargetAt, fbp, true);
    if (!s.t.tex)
        s.t = MakeTarget(list, real.w, real.h);
    if (s.gen != g_r.shadowGen)
    {
        s.gen = g_r.shadowGen;
        Renderer::ShadowTarget* p = Find(g_r.snapTargets, g_r.snapTargetAt, fbp, true);
        CopyTarget(list, p && p->gen == g_r.snapGen ? p->t : real, s.t);
    }
    return s.t;
}

// The target the display shows: in an in-between picture its copy when the picture drew it
Target* ShownTarget(uint32_t fbp)
{
    if (Target* real = Find(g_r.targets, g_r.targetAt, fbp, true))
        real->lastUse = g_r.number;
    if (g_r.heldGen && !g_r.shadow)
        if (Renderer::ShadowTarget* p = Find(g_r.snapTargets, g_r.snapTargetAt, fbp, true); p && p->gen == g_r.heldGen)
            return &p->t;
    if (g_r.shadow)
        if (Renderer::ShadowTarget* s = Find(g_r.shadowTargets, g_r.shadowTargetAt, fbp, true); s && s->gen == g_r.shadowGen)
            return &s->t;
    return Find(g_r.targets, g_r.targetAt, fbp, true);
}

// A frame buffer target of w x h GS pixels, cleared (black, alpha bytes 0)
Target MakeTarget(ID3D12GraphicsCommandList* list, UINT w, UINT h)
{
    g_hitch.targets++;
    Target t;
    t.rtv = AllocRtv();
    t.abRtv = AllocRtv();
    ResizeTarget(list, t, ExtentW(w ? w - 1 : 0), ExtentH(h ? h - 1 : 0), false);
    return t;
}

// t's resources remade at w x h GS pixels (its descriptor slots kept for the RTVs, new ones for
// the views shaders read: draws already recorded read the old ones), cleared, and with keep what
// it held copied over. The old resources and views are let go once the frame retires.
void ResizeTarget(ID3D12GraphicsCommandList* list, Target& t, UINT w, UINT h, bool keep)
{
    const UINT s = Scale(), sy = ScaleY();
    struct Timed { std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now(); ~Timed() { g_hitch.targetMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); } } timed;
    Target old = t;
    const float black[4] = { 0, 0, 0, 1 }, none[4] = { 0, 0, 0, 0 };
    const D3D12_CLEAR_VALUE cv{ DXGI_FORMAT_R8G8B8A8_UNORM, { 0, 0, 0, 1 } }, zero8{ DXGI_FORMAT_R8_UNORM, { 0, 0, 0, 0 } };
    t.tex = TargetTexture2D(w * s, h * sy, &cv, DXGI_FORMAT_R8G8B8A8_UNORM);
    t.ab = TargetTexture2D(w * s, h * sy, &zero8, DXGI_FORMAT_R8_UNORM);
    t.state = t.abState = D3D12_RESOURCE_STATE_RENDER_TARGET;
    t.w = w, t.h = h;
    t.srv = AllocSrv();
    t.abSrv = AllocSrv();
    g_r.device->CreateRenderTargetView(t.tex.Get(), nullptr, Rtv(t.rtv));
    g_r.device->CreateRenderTargetView(t.ab.Get(), nullptr, Rtv(t.abRtv));
    MakeSrv(t.tex.Get(), t.srv);
    MakeSrv(t.ab.Get(), t.abSrv, DXGI_FORMAT_R8_UNORM);
    FirstUse(list, t.tex.Get());
    FirstUse(list, t.ab.Get());
    list->ClearRenderTargetView(Rtv(t.rtv), black, 0, nullptr);
    list->ClearRenderTargetView(Rtv(t.abRtv), none, 0, nullptr);
    if (!old.tex)
        return;
    if (keep)
    {
        const D3D12_BOX box{ 0, 0, 0, std::min(old.w, w) * s, std::min(old.h, h) * sy, 1 };
        Transition(list, old, D3D12_RESOURCE_STATE_COPY_SOURCE);
        AbTransition(list, old, D3D12_RESOURCE_STATE_COPY_SOURCE);
        Transition(list, t, D3D12_RESOURCE_STATE_COPY_DEST);
        AbTransition(list, t, D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_TEXTURE_COPY_LOCATION dst{ t.tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX }, src{ old.tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
        g_cnt.worked = true, g_cnt.copies++, list->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
        dst.pResource = t.ab.Get(), src.pResource = old.ab.Get();
        g_cnt.worked = true, g_cnt.copies++, list->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
        Transition(list, t, D3D12_RESOURCE_STATE_RENDER_TARGET);
        AbTransition(list, t, D3D12_RESOURCE_STATE_RENDER_TARGET);
    }
    g_r.uploads[g_r.frame].push_back(std::move(old.tex));
    g_r.uploads[g_r.frame].push_back(std::move(old.ab));
    g_r.deadSrv[g_r.frame].push_back(old.srv);
    g_r.deadSrv[g_r.frame].push_back(old.abSrv);
}

D3D12_CPU_DESCRIPTOR_HANDLE Dsv(UINT i)
{
    auto h = g_r.dsvHeap->GetCPUDescriptorHandleForHeapStart();
    h.ptr += SIZE_T(i) * g_r.dsvStride;
    return h;
}

// The Z buffer at ZBUF.ZBP, the size of a frame buffer target. GS depth grows towards the viewer
// (tests are GEQUAL / GREATER), so it starts at 0.
Depth MakeDepth(ID3D12GraphicsCommandList* list, UINT w, UINT h, UINT dsv = ~0u);
Depth& RealDepthFor(uint32_t zbp, ID3D12GraphicsCommandList* list, UINT w, UINT h)
{
    if (Depth* d = Find(g_r.depths, g_r.depthAt, zbp, false))
        return d->lastUse = g_r.number, *d;
    Log("gs renderer: new Z buffer for ZBP %u", zbp);
    NoteNewTarget();
    Depth& d = g_r.depths.emplace(zbp, MakeDepth(list, ExtentW(w), ExtentH(h))).first->second;
    return d.lastUse = g_r.number, d;
}

void DepthBarrier(ID3D12GraphicsCommandList* list, ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to);
// d holds at least w x h GS pixels. A depth buffer cannot be copied in part, so the old depths are
// drawn into the new one. The caller sets its own pipeline, targets, viewport and tables after.
void GrowDepth(ID3D12GraphicsCommandList* list, Depth& d, UINT w, UINT h)
{
    if (d.w >= std::min(w, kTargetW) && d.h >= std::min(h, kTargetH))
        return;
    static int told = 0;
    const Depth old = d;
    d = MakeDepth(list, std::max(d.w, ExtentW(w)), std::max(d.h, ExtentH(h)), d.dsv); // the slot passes on (descriptors already recorded were read)
    if (told < 40)
        told++, Log("gs renderer: Z buffer grows %ux%u -> %ux%u GS pixels", old.w, old.h, d.w, d.h);
    const UINT srv = AllocSrv();
    D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format = DXGI_FORMAT_R32_FLOAT;
    sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sd.Texture2D.MipLevels = 1;
    g_r.device->CreateShaderResourceView(old.tex.Get(), &sd, SrvCpu(srv));
    DepthBarrier(list, old.tex.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    const UINT s = Scale(), sy = ScaleY();
    const D3D12_CPU_DESCRIPTOR_HANDLE dsv = Dsv(d.dsv);
    list->OMSetRenderTargets(0, nullptr, FALSE, &dsv);
    const D3D12_VIEWPORT vp{ 0, 0, float(d.w * s), float(d.h * sy), 0, 1 };
    const D3D12_RECT rect{ 0, 0, LONG(old.w * s), LONG(old.h * sy) };
    list->RSSetViewports(1, &vp);
    list->RSSetScissorRects(1, &rect);
    list->SetPipelineState(g_r.psoDepthCopy.Get());
    list->SetGraphicsRootDescriptorTable(1, SrvGpu(srv));
    g_cnt.worked = true, g_cnt.draws++, PresenterDraw(list, __LINE__, 3);
    g_r.uploads[g_r.frame].push_back(old.tex);
    g_r.deadSrv[g_r.frame].push_back(srv);
}

void DepthBarrier(ID3D12GraphicsCommandList* list, ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = r;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = from;
    b.Transition.StateAfter = to;
    NoteBarrier(), list->ResourceBarrier(1, &b);
}

// a Z buffer into another (Z buffers stay in DEPTH_WRITE between uses)
void CopyDepth(ID3D12GraphicsCommandList* list, Depth& from, Depth& to)
{
    if (to.w != from.w || to.h != from.h)
        g_r.uploads[g_r.frame].push_back(to.tex), to = MakeDepth(list, from.w, from.h, to.dsv);
    DepthBarrier(list, from.tex.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COPY_SOURCE);
    DepthBarrier(list, to.tex.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COPY_DEST);
    g_cnt.worked = true, g_cnt.copies++, list->CopyResource(to.tex.Get(), from.tex.Get());
    DepthBarrier(list, from.tex.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    DepthBarrier(list, to.tex.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_DEPTH_WRITE);
}

// The Z buffer at ZBP, as TargetFor
Depth& DepthFor(uint32_t zbp, ID3D12GraphicsCommandList* list, UINT w, UINT h)
{
    Depth& real = RealDepthFor(zbp, list, w, h);
    if (g_r.snapshot)
    {
        Renderer::ShadowDepth& p = Slot(g_r.snapDepths, g_r.snapDepthAt, zbp, false);
        if (!p.d.tex)
            p.d = MakeDepth(list, real.w, real.h);
        if (p.gen != g_r.snapGen)
            p.gen = g_r.snapGen, CopyDepth(list, real, p.d);
    }
    if (!g_r.shadow)
        return real;
    Renderer::ShadowDepth& s = Slot(g_r.shadowDepths, g_r.shadowDepthAt, zbp, false);
    if (!s.d.tex)
        s.d = MakeDepth(list, real.w, real.h);
    if (s.gen != g_r.shadowGen)
    {
        s.gen = g_r.shadowGen;
        Renderer::ShadowDepth* p = Find(g_r.snapDepths, g_r.snapDepthAt, zbp, false);
        CopyDepth(list, p && p->gen == g_r.snapGen ? p->d : real, s.d);
    }
    return s.d;
}

// a Z buffer of w x h GS pixels (rounded up as a target's), in descriptor slot dsv (~0u: a new one)
Depth MakeDepth(ID3D12GraphicsCommandList* list, UINT w, UINT h, UINT dsv)
{
    Depth d;
    d.w = ExtentW(w ? w - 1 : 0), d.h = ExtentH(h ? h - 1 : 0);
    D3D12_HEAP_PROPERTIES hp{ D3D12_HEAP_TYPE_DEFAULT };
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = d.w * Scale();
    rd.Height = d.h * ScaleY();
    rd.DepthOrArraySize = rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_R32_TYPELESS; // D32 to draw, R32 to read (GrowDepth)
    rd.SampleDesc.Count = 1;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    D3D12_CLEAR_VALUE cv{};
    cv.Format = DXGI_FORMAT_D32_FLOAT;
    const HRESULT hr = g_r.device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_DEPTH_WRITE, &cv, IID_PPV_ARGS(&d.tex));
    if (FAILED(hr))
    {
        char what[64];
        snprintf(what, sizeof what, "making a %llux%u Z buffer", (unsigned long long)rd.Width, rd.Height);
        PresenterGpuFailure(what, hr);
    }
    d.dsv = dsv != ~0u ? dsv : AllocDsv();
    D3D12_DEPTH_STENCIL_VIEW_DESC dv{};
    dv.Format = DXGI_FORMAT_D32_FLOAT;
    dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    g_r.device->CreateDepthStencilView(d.tex.Get(), &dv, Dsv(d.dsv));
    list->ClearDepthStencilView(Dsv(d.dsv), D3D12_CLEAR_FLAG_DEPTH, 0.0f, 0, 0, nullptr);
    return d;
}

// The pipeline for a blend equation / depth test / write combination.
// blend: 0 none, else 0x100 | ALPHA's A, B, C, D (two bits each) | 0x200 when the frame buffer keeps
// no alpha (PSMCT24: Ad reads as 0x80). The GS computes (A - B) * C + D with A, B, D one of Cs, Cd, 0
// and C one of As, Ad, FIX (the blend factor); alpha is written unblended.
// ztst: TEST.ZTST 1 always, 2 gequal, 3 greater. mask: the channels written, as D3D12_COLOR_WRITE_ENABLE (R 1, G 2, B 4, A 8).
// The usual blend, (Cs - Cd) C + Cd with C As or FIX, left to the blend unit, which rounds where the
// GS floors: the shader's m7.w for it (-1 As, -(2 + FIX)), so the shader takes Cs down to make the
// rounding a floor (0: none). Unfloored, every alpha-blended pixel came out half a level brighter on
// average than PCSX2's (road under the tyre marks +0.6, clouds +0.5).
float FloorBias(unsigned eq, uint64_t alpha)
{
    if (!(eq & 0x100) || (eq & 0x400))
        return 0.0f;
    const unsigned a = eq & 3, b = (eq >> 2) & 3, c = (eq >> 4) & 3, d = (eq >> 6) & 3;
    if (a != 0 || b != 1 || d != 1 || c == 1)
        return 0.0f;
    return c == 0 ? -1.0f : -2.0f - float((alpha >> 32) & 0xFF);
}

// A blend (PsoFor's key: 0x100 | ALPHA's low byte) whose result is Cd times a factor alone: Cd C,
// Cd (1 + C), Cd (1 - C). The GS floors ((A - B) C >> 7 is an arithmetic shift) where a blend unit
// rounds to nearest, and GT4 darkens every race picture by Cd * 0x7F >> 7, which on the GS takes a
// level off all but black (the blend unit left anything under 64 as it was: skies and shadows a
// level brighter, two to four after the colour curve). The shader works these out on bytes from a
// copy of the target (sprite runs: their primitives do not overlap one another).
bool BlendFloors(unsigned blend)
{
    if (!(blend & 0x100))
        return false;
    const unsigned a = std::min(blend & 3, 2u), b = std::min((blend >> 2) & 3, 2u), d = std::min((blend >> 6) & 3, 2u);
    return (a == 1 && b == 2 && d != 0) || (a == 2 && b == 1 && d == 1);
}

// A blend made of Cs alone (A, B, D each Cs or 0; C As or FIX): Cs C, Cs (1 + C), Cs (1 - C). The blend
// unit clamps the source alpha and the blend factor to 1, where the GS takes As and FIX up to 0xFF
// (2.0): GT4's light flares read back how much of each lamp's test patch survived the depth test as
// Cs As >> 7 with As up to 0xFF, and a visible lamp gave 0x7F instead of 0xFD (flares half bright, their
// steps coarse). No target colour is read, so the shader does it exactly without a copy.
bool BlendFromCs(unsigned blend)
{
    if (!(blend & 0x100))
        return false;
    const unsigned a = std::min(blend & 3, 2u), b = std::min((blend >> 2) & 3, 2u), c = (blend >> 4) & 3, d = std::min((blend >> 6) & 3, 2u);
    return a != 1 && b != 1 && d != 1 && c != 1 && a != b;
}

// key: blend | ztst << 12 | zwrite << 14 | mask << 15
D3D12_GRAPHICS_PIPELINE_STATE_DESC PsoDesc(uint32_t key)
{
    const unsigned blend = key & 0xFFF, ztst = (key >> 12) & 3, mask = key >> 15;
    const bool zwrite = (key >> 14) & 1;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pd = g_r.pd;
    pd.VS = { g_r.vsCode->GetBufferPointer(), g_r.vsCode->GetBufferSize() };
    pd.PS = { g_r.psCode->GetBufferPointer(), g_r.psCode->GetBufferSize() };
    auto& bt = pd.BlendState.RenderTarget[0];
    bt.RenderTargetWriteMask = UINT8(mask & D3D12_COLOR_WRITE_ENABLE_ALL);
    pd.BlendState.RenderTarget[1].RenderTargetWriteMask = UINT8((mask & 8) ? D3D12_COLOR_WRITE_ENABLE_RED : 0);
    bt.BlendEnable = blend != 0 && !(blend & 0x400); // 0x400: the shader blends (BlendFloors)
    if (blend)
    {
        const unsigned A = blend & 3, B = (blend >> 2) & 3, C = (blend >> 4) & 3, D = (blend >> 6) & 3;
        const bool noAd = (blend & 0x200) != 0;
        const D3D12_BLEND c = C == 0 ? D3D12_BLEND_SRC_ALPHA : C == 1 ? (noAd ? D3D12_BLEND_ONE : D3D12_BLEND_DEST_ALPHA) : D3D12_BLEND_BLEND_FACTOR;
        const D3D12_BLEND ic = C == 0 ? D3D12_BLEND_INV_SRC_ALPHA : C == 1 ? (noAd ? D3D12_BLEND_ZERO : D3D12_BLEND_INV_DEST_ALPHA) : D3D12_BLEND_INV_BLEND_FACTOR;
        const D3D12_BLEND one = D3D12_BLEND_ONE, zero = D3D12_BLEND_ZERO;
        D3D12_BLEND src = one, dst = zero;
        D3D12_BLEND_OP op = D3D12_BLEND_OP_ADD;
        const unsigned a = std::min(A, 2u), b = std::min(B, 2u), d = std::min(D, 2u); // 0 Cs, 1 Cd, 2 zero
        if (a == b)                 { src = d == 0 ? one : zero; dst = d == 1 ? one : zero; }
        else if (a == 0 && b == 1)  { if (d == 0) src = one, dst = c, op = D3D12_BLEND_OP_SUBTRACT;      // Cs (1 + C) - Cd C, nearly
                                      else if (d == 1) src = c, dst = ic;                                // the usual: Cs C + Cd (1 - C)
                                      else src = c, dst = c, op = D3D12_BLEND_OP_SUBTRACT; }
        else if (a == 0 && b == 2)  { if (d == 0) src = one, dst = zero;                                 // Cs (1 + C), nearly
                                      else if (d == 1) src = c, dst = one;                               // additive
                                      else src = c, dst = zero; }
        else if (a == 1 && b == 0)  { if (d == 0) src = ic, dst = c;
                                      else if (d == 1) src = c, dst = one, op = D3D12_BLEND_OP_REV_SUBTRACT; // Cd (1 + C) - Cs C, nearly
                                      else src = c, dst = c, op = D3D12_BLEND_OP_REV_SUBTRACT; }
        else if (a == 1 && b == 2)  { if (d == 0) src = one, dst = c;
                                      else if (d == 1) src = zero, dst = one;                            // Cd (1 + C), nearly
                                      else src = zero, dst = c; }
        else if (a == 2 && b == 0)  { if (d == 0) src = ic, dst = zero;
                                      else if (d == 1) src = c, dst = one, op = D3D12_BLEND_OP_REV_SUBTRACT; // subtractive
                                      else src = zero, dst = zero; }
        else                        { if (d == 0) src = one, dst = c, op = D3D12_BLEND_OP_SUBTRACT;      // a == 2, b == 1
                                      else if (d == 1) src = zero, dst = ic;
                                      else src = zero, dst = zero; }
        bt.SrcBlend = src;
        bt.DestBlend = dst;
        bt.BlendOp = op;
        bt.SrcBlendAlpha = D3D12_BLEND_ONE;
        bt.DestBlendAlpha = D3D12_BLEND_ZERO;
        bt.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    }
    pd.DepthStencilState.DepthEnable = ztst != 1 || zwrite;
    pd.DepthStencilState.DepthFunc = ztst == 2 ? D3D12_COMPARISON_FUNC_GREATER_EQUAL : ztst == 3 ? D3D12_COMPARISON_FUNC_GREATER : D3D12_COMPARISON_FUNC_ALWAYS;
    pd.DepthStencilState.DepthWriteMask = zwrite ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
    return pd;
}

// from the library when it has it, else made and stored there (any thread)
ComPtr<ID3D12PipelineState> MakePso(uint32_t key, bool& loaded)
{
    const D3D12_GRAPHICS_PIPELINE_STATE_DESC pd = PsoDesc(key);
    wchar_t name[10] = L"p";
    for (int d = 0; d < 8; d++)
        name[1 + d] = L"0123456789ABCDEF"[(key >> (28 - 4 * d)) & 15];
    name[9] = 0;
    ComPtr<ID3D12PipelineState> pso;
    loaded = false;
    if (g_sc.lib)
    {
        std::lock_guard lock(g_sc.m);
        loaded = SUCCEEDED(g_sc.lib->LoadGraphicsPipeline(name, &pd, IID_PPV_ARGS(&pso)));
        if (loaded)
            g_sc.stored.insert(key);
    }
    if (!loaded)
    {
        if (!Check(g_r.device->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&pso)), "primitive PSO"))
            return nullptr;
        std::lock_guard lock(g_sc.m);
        if (g_sc.lib && g_sc.stored.insert(key).second && FAILED(g_sc.lib->StorePipeline(name, pso.Get())))
            g_sc.stale = true; // (a stale one has the name: the PSO still works; the next save leaves the library out)
        g_sc.dirty = true;
    }
    return pso;
}

// pipelines seen in test runs (menus, races, replays): made at boot even with no cache file
constexpr uint32_t kKnownPsos[] = {
    0x0007E000, 0x0007D000, 0x0007A158, 0x00079164, 0x00079000, 0x00045000, 0x00042000, 0x00041000, 0x0003E144, 0x0003A344,
    0x0003A144, 0x00039364, 0x00039348, 0x00039344, 0x00039000, 0x00005000, 0x00001000, 0x0003E344, 0x0003E000, 0x00039368,
    0x0007E144, 0x0007A144, 0x0007A000, 0x000795A9, 0x00079158, 0x00079148, 0x00042144, 0x00041144, 0x0003D000, 0x0003A148,
    0x00039168, 0x00039164, 0x00039144, 0x00021364, 0x00011364, 0x00009364, 0x00005144, 0x0007A168, 0x000791A8, 0x00079188,
    0x0003A000, 0x0003A348, 0x00039321, 0x000415A9, 0x00041188, 0x0003A158,
};
std::atomic<unsigned> g_precompileLeft{ 0 };

void PrecompilePsos()
{
    if (getenv("GT4_PSO_PRECOMPILE") && atoi(getenv("GT4_PSO_PRECOMPILE")) == 0)
        return;
    {
        ComPtr<ID3D12Device1> d1;
        if (SUCCEEDED(g_r.device->QueryInterface(IID_PPV_ARGS(&d1))))
        {
            HRESULT hr = E_FAIL;
            if (!g_sc.library.empty())
                hr = d1->CreatePipelineLibrary(g_sc.library.data(), g_sc.library.size(), IID_PPV_ARGS(&g_sc.lib));
            if (FAILED(hr))
            {
                if (!g_sc.library.empty())
                    Log("gs renderer: the cached pipelines do not fit this driver (%08X); making them again", unsigned(hr));
                g_sc.library.clear();
                if (FAILED(d1->CreatePipelineLibrary(nullptr, 0, IID_PPV_ARGS(&g_sc.lib))))
                    g_sc.lib.Reset();
            }
        }
    }
    auto keys = std::make_shared<std::vector<uint32_t>>();
    {
        std::set<uint32_t> all(std::begin(kKnownPsos), std::end(kKnownPsos));
        all.insert(g_sc.keys.begin(), g_sc.keys.end());
        if (all.size() > g_sc.keys.size())
            g_sc.dirty = true;
        g_sc.keys = all;
        keys->assign(all.begin(), all.end());
    }
    auto next = std::make_shared<std::atomic<size_t>>(0);
    auto loadedN = std::make_shared<std::atomic<unsigned>>(0);
    const unsigned threads = std::max(1u, std::min(3u, std::thread::hardware_concurrency() / 2));
    g_precompileLeft = threads;
    g_act.aheadTotal = unsigned(keys->size());
    g_act.aheadDone = 0;
    g_act.aheadRunning = true;
    const auto t0 = std::chrono::steady_clock::now();
    for (unsigned t = 0; t < threads; t++)
        std::thread([=] {
            for (size_t i; (i = (*next)++) < keys->size();)
            {
                const uint32_t key = (*keys)[i];
                {
                    std::lock_guard lock(g_sc.m);
                    if (g_r.pso.count(key))
                    {
                        g_act.aheadDone++;
                        continue;
                    }
                }
                bool loaded = false;
                ComPtr<ID3D12PipelineState> pso = MakePso(key, loaded);
                *loadedN += loaded;
                g_act.aheadMade += !loaded;
                {
                    std::lock_guard lock(g_sc.m);
                    if (pso && !g_r.pso[key])
                        g_r.pso[key] = pso;
                }
                g_act.aheadDone++;
            }
            if (--g_precompileLeft == 0)
            {
                {
                    std::lock_guard lock(g_act.m);
                    g_act.aheadEnd = std::chrono::steady_clock::now();
                }
                g_act.aheadRunning = false;
                Log("gs renderer: %zu pipelines made ahead in %.0f ms (%u from the cache)", keys->size(),
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), loadedN->load());
                if (g_sc.dirty)
                    SaveShaderCache();
            }
        }).detach();
}

size_t PsoKeyCount()
{
    std::set<uint32_t> all(std::begin(kKnownPsos), std::end(kKnownPsos));
    all.insert(g_sc.keys.begin(), g_sc.keys.end());
    return all.size();
}

uint32_t PsoKey(unsigned blend, unsigned ztst, bool zwrite, unsigned mask) { return blend | ztst << 12 | unsigned(zwrite) << 14 | mask << 15; }
// the pipeline for a draw: made ahead at boot (PrecompilePsos), else now (and kept in the cache)
ID3D12PipelineState* PsoFor(unsigned blend, unsigned ztst, bool zwrite, unsigned mask)
{
    const uint32_t key = PsoKey(blend, ztst, zwrite, mask);
    // the drawing thread's last pipelines: they are never let go, so no lock or tree is needed
    struct Seen { uint32_t key = ~0u; ID3D12PipelineState* pso = nullptr; };
    thread_local Seen seen[64];
    Seen& slot = seen[(key ^ key >> 6 ^ key >> 12) & 63];
    if (slot.key == key)
        return slot.pso;
    {
        std::lock_guard lock(g_sc.m);
        if (const auto it = g_r.pso.find(key); it != g_r.pso.end() && it->second)
            return slot = { key, it->second.Get() }, slot.pso;
    }
    const auto t0 = std::chrono::steady_clock::now();
    bool loaded = false;
    ComPtr<ID3D12PipelineState> made = MakePso(key, loaded);
    std::lock_guard lock(g_sc.m);
    ComPtr<ID3D12PipelineState>& pso = g_r.pso[key];
    if (!pso)
        pso = made;
    if (g_sc.keys.insert(key).second)
        g_sc.dirty = true;
    g_sc.lastNew = std::chrono::steady_clock::now();
    static unsigned made_ = 0;
    static double msAll = 0;
    const double ms = std::chrono::duration<double, std::milli>(g_sc.lastNew - t0).count();
    made_++, msAll += ms, g_hitch.psos++;
    {
        std::lock_guard alock(g_act.m);
        g_act.drawMade++, g_act.drawMs += ms, g_act.lastKey = key, g_act.lastMs = ms, g_act.lastAt = g_sc.lastNew;
    }
    Log("gs renderer: PSO %08X made while drawing in %.2f ms (%u so far, %.1f ms in all%s)", key, ms, made_, msAll, g_precompileLeft ? "; still making ahead" : "");
    return pso.Get();
}

// A picture composed on the CPU (boot_screen.h) and copied onto the window's back buffer: the shader
// compile panel, the mouse toast.
struct OverlayPicture
{
    ComPtr<ID3D12Resource> tex;
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COPY_DEST;
    uint32_t w = 0, h = 0;
    float scale = 0;
    bool have = false, told = false;
    std::vector<uint8_t> px;
};

// px (w x h, RGBA8) into the picture's texture
bool UploadOverlay(ID3D12GraphicsCommandList* list, OverlayPicture& o, uint32_t w, uint32_t h)
{
    if (!o.tex || w != o.w || h != o.h)
    {
        if (o.tex)
            g_r.uploads[g_r.frame].push_back(std::move(o.tex)); // (pictures in flight still copy from it)
        o.tex = Texture2D(w, h, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, nullptr);
        o.state = D3D12_RESOURCE_STATE_COPY_DEST;
        o.w = w, o.h = h;
    }
    const UINT pitch = (w * 4 + 255) & ~255u;
    ComPtr<ID3D12Resource> up = Buffer(UINT64(pitch) * h, D3D12_HEAP_TYPE_UPLOAD);
    uint8_t* m = nullptr;
    if (!up || FAILED(up->Map(0, nullptr, reinterpret_cast<void**>(&m))))
        return false;
    for (UINT y = 0; y < h; y++)
        memcpy(m + size_t(y) * pitch, &o.px[size_t(y) * w * 4], size_t(w) * 4);
    up->Unmap(0, nullptr);
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = o.tex.Get();
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    if (o.state != D3D12_RESOURCE_STATE_COPY_DEST)
    {
        b.Transition.StateBefore = o.state, b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
        NoteBarrier(), list->ResourceBarrier(1, &b);
    }
    D3D12_TEXTURE_COPY_LOCATION dst{ o.tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX }, src{ up.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT };
    dst.SubresourceIndex = 0;
    src.PlacedFootprint.Footprint = { DXGI_FORMAT_R8G8B8A8_UNORM, w, h, 1, pitch };
    g_cnt.worked = true, g_cnt.copies++, list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST, b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    NoteBarrier(), list->ResourceBarrier(1, &b);
    o.state = D3D12_RESOURCE_STATE_COPY_SOURCE;
    g_r.uploads[g_r.frame].push_back(std::move(up));
    return true;
}

// the picture onto the back buffer at (x, y)
void CopyOverlay(ID3D12GraphicsCommandList* list, const OverlayPicture& o, ID3D12Resource* bb, UINT x, UINT y)
{
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = bb;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
    NoteBarrier(), list->ResourceBarrier(1, &b);
    D3D12_TEXTURE_COPY_LOCATION dst{ bb, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX }, src{ o.tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
    dst.SubresourceIndex = 0, src.SubresourceIndex = 0;
    g_cnt.worked = true, g_cnt.copies++, list->CopyTextureRegion(&dst, x, y, 0, &src, nullptr);
    std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
    NoteBarrier(), list->ResourceBarrier(1, &b);
}

// The shader compile panel: over the game's top left corner while pipelines are made (ahead, when
// that was new work, or while drawing) and 4 s after. GT4_SHADER_PANEL=0 never, 2 always.
struct ShaderPanel : OverlayPicture
{
    ShaderPanelInfo shown{};
} g_panel;

// The mouse toast: at the bottom middle while the mouse is moved with the controller or keyboard
// driving the menus, until a click hands them to the mouse (presenter.cpp).
OverlayPicture g_toast;
void DrawMouseToast(ID3D12GraphicsCommandList* list)
{
    if (!PresenterMouseToast())
        return;
    ID3D12Resource* bb = PresenterBackBuffer();
    const D3D12_RESOURCE_DESC bd = bb->GetDesc();
    const float scale = std::clamp(float(bd.Height) / 1080.0f, 0.75f, 2.0f);
    if (!g_toast.have || scale != g_toast.scale)
    {
        uint32_t w, h;
        MouseToastCompose(scale, w, h, g_toast.px);
        if (!UploadOverlay(list, g_toast, w, h))
            return;
        g_toast.scale = scale, g_toast.have = true;
    }
    const UINT margin = UINT(48 * scale);
    if (g_toast.w > bd.Width || g_toast.h + margin > bd.Height)
        return;
    if (!g_toast.told)
        g_toast.told = true, Log("gs renderer: mouse toast shown (the mouse moved while the controller or keyboard drives the menus)");
    CopyOverlay(list, g_toast, bb, UINT((bd.Width - g_toast.w) / 2), UINT(bd.Height - g_toast.h - margin));
}

// The chase camera's page (over the game at the left, middle height, while open) and the chip that
// offers it beside the race pause menu (hal/chase_camera.cpp; pictures from boot_screen.cpp)
OverlayPicture g_chasePage, g_chaseChip;
uint32_t g_chasePageVersion = 0;
bool g_chasePageActive = false;
void DrawChaseOverlay(ID3D12GraphicsCommandList* list)
{
    const bool page = ChasePageOpen(), chip = !page && ChaseChipShown();
    if (!page && !chip)
        return;
    ID3D12Resource* bb = PresenterBackBuffer();
    const D3D12_RESOURCE_DESC bd = bb->GetDesc();
    const float scale = std::clamp(float(bd.Height) / 1080.0f, 0.75f, 2.0f);
    OverlayPicture& o = page ? g_chasePage : g_chaseChip;
    if (page)
    {
        ChasePageRow rows[16];
        int selected = 0;
        uint32_t version = 0;
        const int n = ChasePageRows(rows, 16, selected, version);
        const bool active = ChaseActive();
        if (!o.have || scale != o.scale || version != g_chasePageVersion || active != g_chasePageActive)
        {
            uint32_t w, h;
            ChasePageCompose(scale, rows, n, selected, active, w, h, o.px);
            if (!UploadOverlay(list, o, w, h))
                return;
            o.scale = scale, o.have = true, g_chasePageVersion = version, g_chasePageActive = active;
        }
    }
    else if (!o.have || scale != o.scale)
    {
        uint32_t w, h;
        ChaseChipCompose(scale, w, h, o.px);
        if (!UploadOverlay(list, o, w, h))
            return;
        o.scale = scale, o.have = true;
    }
    // the page at the picture's left, middle height (the game's pause menu stays in sight in the
    // middle); the chip centred under the pause menu (GT4's is in the middle, its last button about
    // 60 % down)
    uint32_t px, py, pw, ph;
    GetSettings().PictureRect(uint32_t(bd.Width), bd.Height, px, py, pw, ph);
    const UINT margin = UINT(40 * scale);
    if (o.w + margin > pw || o.h + margin > ph)
        return;
    if (!o.told)
        o.told = true, Log("gs renderer: chase camera %s shown", page ? "page" : "chip");
    const UINT x = page ? UINT(px) + margin : UINT(px + (pw - o.w) / 2);
    const UINT y = page ? UINT(py + (ph - o.h) / 2) : UINT(py + std::min<uint32_t>(ph * 69 / 100, ph - o.h - margin / 2));
    CopyOverlay(list, o, bb, x, y);
}

uint64_t g_slotFence[kFrames] = {}; // the fence value of each frame slot's last picture (DrawPicture)

// The triple screen layout page's calibration grid: a wall 4 m ahead (lines across at 0.5 m steps of
// height, up the wall at 1 m steps) and a floor 1.1 m below the eye (lines ahead at 1 m steps and
// across at growing distances), each drawn into every window third through the geometry the game's
// last race pass used for it (TripleSlotScreens). A straight line stays straight across a bezel only
// when the layout matches the real screens. Drawn as dots (clears of small boxes on the back buffer).
void DrawTripleGrid(ID3D12GraphicsCommandList* list, UINT bw, UINT bh, float scale)
{
    float g[3][5];
    if (!TripleSlotScreens(g) || bw * 9 <= bh * 40)
        return;
    struct V3 { float x, y, z; };
    struct Line { V3 a, b; int colour; };
    static std::vector<Line> lines = [] {
        std::vector<Line> v;
        const float wall = 4.0f, floorY = -1.1f;
        for (float y = -1.5f; y <= 1.51f; y += 0.5f)
            v.push_back({ { -60, y, wall }, { 60, y, wall }, y == 0.0f ? 2 : 0 });
        for (float x = -14; x <= 14.1f; x += 1)
            v.push_back({ { x, -1.1f, wall }, { x, 3, wall }, x == 0.0f ? 2 : 1 });
        for (float x = -6; x <= 6.1f; x += 1)
            v.push_back({ { x, floorY, 0.2f }, { x, floorY, 60 }, 1 });
        for (float z : { 1.0f, 1.5f, 2.0f, 3.0f })
            v.push_back({ { -60, floorY, z }, { 60, floorY, z }, 0 });
        return v;
    }();
    const UINT sw = bw / 3;
    const LONG dot = std::max(2L, LONG(std::lround(2 * scale)));
    const float step = float(dot) * 1.5f;
    std::vector<D3D12_RECT> rects[3];
    for (int slot = 0; slot < 3; slot++)
    {
        const float yaw = g[slot][0], d = g[slot][1], l = g[slot][2], r = g[slot][3], hh = g[slot][4];
        if (!(r > l && hh > 0 && d > 0))
            continue;
        const float c = cosf(yaw), s = sinf(yaw), x0 = float(slot * sw);
        // eye space to the screen: across (u) and depth along its own forward
        const auto local = [&](const V3& p, float& u, float& dep) { u = p.x * c - p.z * s, dep = p.x * s + p.z * c; };
        for (const Line& ln : lines)
        {
            float ua, da, ub, db;
            local(ln.a, ua, da), local(ln.b, ub, db);
            float ta = 0, tb = 1;
            const float eps = 0.05f;
            if (da < eps && db < eps)
                continue;
            if (da < eps)
                ta = (eps - da) / (db - da);
            if (db < eps)
                tb = (eps - da) / (db - da);
            const auto at = [&](float t, float& px, float& py) {
                const float u = ua + (ub - ua) * t, dep = da + (db - da) * t, y = ln.a.y + (ln.b.y - ln.a.y) * t;
                const float up = u * d / dep, vp = y * d / dep;
                px = x0 + (up - l) / (r - l) * float(sw), py = (hh - vp) / (2 * hh) * float(bh);
            };
            float pax, pay, pbx, pby;
            at(ta, pax, pay), at(tb, pbx, pby);
            // (the projection of a straight line is straight: dots between the two ends, kept to the slot)
            const float len = std::hypot(pbx - pax, pby - pay);
            const int n = int(std::min(len / step, 20000.0f));
            for (int k = 0; k <= n; k++)
            {
                const float f = n ? float(k) / n : 0.0f;
                const float x = pax + (pbx - pax) * f, y = pay + (pby - pay) * f;
                if (x < x0 || x >= x0 + float(sw) - dot || y < 0 || y >= float(bh) - dot)
                    continue;
                rects[ln.colour].push_back({ LONG(x), LONG(y), LONG(x) + dot, LONG(y) + dot });
            }
        }
    }
    const float colours[3][4] = { { 1.0f, 0.85f, 0.1f, 1 }, { 0.2f, 0.9f, 1.0f, 1 }, { 1.0f, 0.2f, 0.4f, 1 } };
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = PresenterBackBufferRtv();
    for (int k = 0; k < 3; k++)
        if (!rects[k].empty())
            g_cnt.worked = true, list->ClearRenderTargetView(rtv, colours[k], UINT(rects[k].size()), rects[k].data());
}

// The triple screen layout's page (F7, hal/triple.h), on the centre screen at its left, middle height
OverlayPicture g_triplePage;
uint32_t g_triplePageVersion = 0;
void DrawTripleOverlay(ID3D12GraphicsCommandList* list)
{
    if (!TriplePageOpen())
        return;
    ID3D12Resource* bb = PresenterBackBuffer();
    const D3D12_RESOURCE_DESC bd = bb->GetDesc();
    const float scale = std::clamp(float(bd.Height) / 1080.0f, 0.75f, 2.0f);
    OverlayPicture& o = g_triplePage;
    ChasePageRow rows[16];
    int selected = 0;
    uint32_t version = 0;
    const int n = TriplePageRows(rows, 16, selected, version);
    if (!o.have || scale != o.scale || version != g_triplePageVersion)
    {
        uint32_t w, h;
        TriplePageCompose(scale, rows, n, selected, w, h, o.px);
        if (!UploadOverlay(list, o, w, h))
            return;
        o.scale = scale, o.have = true, g_triplePageVersion = version;
    }
    if (TripleGridOn())
        DrawTripleGrid(list, UINT(bd.Width), bd.Height, scale);
    // the centre screen: the window's middle third when it is three screens wide
    const UINT third = UINT(bd.Width) * 9 > UINT(bd.Height) * 40 ? UINT(bd.Width / 3) : UINT(bd.Width);
    const UINT left = third == UINT(bd.Width) ? 0 : third;
    const UINT margin = UINT(40 * scale);
    if (o.w + margin > third || o.h + margin > bd.Height)
        return;
    if (!o.told)
        o.told = true, Log("gs renderer: triple screen layout page shown");
    CopyOverlay(list, o, bb, left + margin, UINT((bd.Height - o.h) / 2));
}

bool SamePanel(const ShaderPanelInfo& a, const ShaderPanelInfo& b)
{
    return a.aheadDone == b.aheadDone && a.aheadTotal == b.aheadTotal && a.drawMade == b.drawMade && a.drawMs == b.drawMs && a.lastKey == b.lastKey &&
           a.lastMs == b.lastMs && a.building == b.building;
}

void DrawShaderPanel(ID3D12GraphicsCommandList* list)
{
    static const int mode = getenv("GT4_SHADER_PANEL") ? atoi(getenv("GT4_SHADER_PANEL")) : 1;
    if (mode == 0)
        return;
    ShaderPanelInfo info;
    info.aheadDone = g_act.aheadDone, info.aheadTotal = g_act.aheadTotal, info.building = g_act.aheadRunning;
    const auto now = std::chrono::steady_clock::now();
    bool recent;
    {
        std::lock_guard lock(g_act.m);
        info.drawMade = g_act.drawMade, info.drawMs = g_act.drawMs, info.lastKey = g_act.lastKey, info.lastMs = g_act.lastMs;
        const bool madeAhead = g_act.aheadMade > 0 && (info.building || now - g_act.aheadEnd < std::chrono::seconds(4));
        recent = madeAhead || (info.drawMade && now - g_act.lastAt < std::chrono::seconds(4));
        info.building = info.building || (info.drawMade && now - g_act.lastAt < std::chrono::milliseconds(500));
    }
    if (mode != 2 && !recent)
        return;
    ID3D12Resource* bb = PresenterBackBuffer();
    const D3D12_RESOURCE_DESC bd = bb->GetDesc();
    const float scale = std::clamp(float(bd.Height) / 1080.0f, 0.75f, 2.0f);
    if (!g_panel.have || scale != g_panel.scale || !SamePanel(info, g_panel.shown))
    {
        uint32_t w, h;
        ShaderPanelCompose(scale, info, w, h, g_panel.px);
        if (!UploadOverlay(list, g_panel, w, h))
            return;
        g_panel.shown = info, g_panel.scale = scale, g_panel.have = true;
    }
    const UINT x = UINT(16 * scale), y = UINT(16 * scale);
    if (x + g_panel.w > bd.Width || y + g_panel.h > bd.Height)
        return;
    if (!g_panel.told)
        g_panel.told = true, Log("gs renderer: shader compile panel shown (%u/%u made ahead, %u made while drawing)", info.aheadDone, info.aheadTotal, info.drawMade);
    CopyOverlay(list, g_panel, bb, x, y);
}

// a cache with new pipelines goes to disk once none have come for 3 s
void MaybeSaveShaderCache()
{
    if (g_sc.off || !g_sc.dirty || g_precompileLeft || g_sc.saving)
        return;
    {
        std::lock_guard lock(g_sc.m);
        if (std::chrono::steady_clock::now() - g_sc.lastNew < std::chrono::seconds(3))
            return;
    }
    std::thread(SaveShaderCache).detach();
}

void TransitionAt(ID3D12GraphicsCommandList* list, Target& t, D3D12_RESOURCE_STATES to, int line)
{
    if (t.state == to)
        return;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = t.tex.Get();
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = t.state;
    b.Transition.StateAfter = to;
    NoteBarrierAt(line), list->ResourceBarrier(1, &b);
    t.state = to;
}

void AbTransition(ID3D12GraphicsCommandList* list, Target& t, D3D12_RESOURCE_STATES to)
{
    if (t.abState == to)
        return;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = t.ab.Get();
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = t.abState;
    b.Transition.StateAfter = to;
    NoteBarrier(), list->ResourceBarrier(1, &b);
    t.abState = to;
}

// A draw whose texture is the frame buffer it draws into (GT4's car thumbnails: the picture drawn
// onto itself half a texel over, filtered, and alpha passes reading their own alpha) reads a copy
// made just before it; a resource cannot be read and written by one draw. Its ab plane is copied
// only for a draw reading the target as a texture (withAb); others read alpha bytes from the target itself.
Target& SelfCopy(Target& t, ID3D12GraphicsCommandList* list, const D3D12_BOX* box = nullptr, bool withAb = false)
{
    const D3D12_RESOURCE_DESC want = t.tex->GetDesc();
    // sizes of grown targets nothing has copied for 10 s go once the frames in flight are done with
    // them (counted in pictures, 600 was under a second with in-betweens: copies were made again)
    const auto now = std::chrono::steady_clock::now();
    static std::chrono::steady_clock::time_point sweptAt{};
    if (now - sweptAt > std::chrono::seconds(10))
    {
        sweptAt = now;
        for (auto it = g_r.selfCopies.begin(); it != g_r.selfCopies.end();)
            if (now - it->second.lastUse > std::chrono::seconds(10))
            {
                g_r.uploads[g_r.frame].push_back(it->second.t.tex);
                g_r.deadSrv[g_r.frame].push_back(it->second.t.srv);
                if (it->second.t.ab)
                    g_r.uploads[g_r.frame].push_back(it->second.t.ab), g_r.deadSrv[g_r.frame].push_back(it->second.t.abSrv);
                it = g_r.selfCopies.erase(it);
            }
            else
                ++it;
    }
    Renderer::SelfCopyTex& sc = g_r.selfCopies[uint64_t(want.Width) << 32 | want.Height];
    Target& c = sc.t;
    if (!c.tex)
    {
        g_hitch.selfCopies++;
        c.tex = Texture2D(UINT(want.Width), want.Height, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, nullptr);
        c.state = D3D12_RESOURCE_STATE_COPY_DEST;
        c.srv = AllocSrv();
        MakeSrv(c.tex.Get(), c.srv);
    }
    sc.lastUse = now;
    Transition(list, t, D3D12_RESOURCE_STATE_COPY_SOURCE);
    Transition(list, c, D3D12_RESOURCE_STATE_COPY_DEST);
    if (box) // (only what the draw reads: the rest of the copy is left as it was)
    {
        D3D12_TEXTURE_COPY_LOCATION dst{ c.tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX }, src{ t.tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
        dst.SubresourceIndex = src.SubresourceIndex = 0;
        g_cnt.worked = true, g_cnt.copies++, list->CopyTextureRegion(&dst, box->left, box->top, 0, &src, box);
    }
    else
        g_cnt.worked = true, g_cnt.copies++, list->CopyResource(c.tex.Get(), t.tex.Get());
    Transition(list, t, D3D12_RESOURCE_STATE_RENDER_TARGET);
    // withAb: the alpha bytes too (a draw reading its own target's alpha, which can be above 0x80)
    if (withAb && !box)
    {
        if (!c.ab)
        {
            c.ab = Texture2D(UINT(want.Width), want.Height, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, DXGI_FORMAT_R8_UNORM);
            c.abState = D3D12_RESOURCE_STATE_COPY_DEST;
            c.abSrv = AllocSrv();
            MakeSrv(c.ab.Get(), c.abSrv, DXGI_FORMAT_R8_UNORM);
        }
        AbTransition(list, t, D3D12_RESOURCE_STATE_COPY_SOURCE);
        AbTransition(list, c, D3D12_RESOURCE_STATE_COPY_DEST);
        g_cnt.worked = true, g_cnt.copies++, list->CopyResource(c.ab.Get(), t.ab.Get());
        AbTransition(list, t, D3D12_RESOURCE_STATE_RENDER_TARGET);
    }
    c.w = t.w, c.h = t.h;
    return c;
}

// Texture uploads go through one persistently mapped upload buffer per frame slot (reused once the
// slot's picture is done) instead of a buffer of their own: making and freeing a committed buffer
// per texture was ~40% of a texture's cost, and a race start or a replay cut brings in 50-75 new
// textures in one frame (20-35 ms pictures)
struct UploadRing { ComPtr<ID3D12Resource> buf; uint8_t* map = nullptr; UINT64 size = 0, used = 0; };
UploadRing g_ring[kFrames];
// room for bytes in this slot's ring (512-aligned, as texture copies need): its buffer and offset
std::pair<ID3D12Resource*, UINT64> RingAlloc(UINT64 bytes, uint8_t*& at)
{
    UploadRing& r = g_ring[g_r.frame];
    UINT64 off = (r.used + 511) & ~UINT64(511);
    if (!r.buf || off + bytes > r.size)
    {
        if (r.buf)
            g_r.uploads[g_r.frame].push_back(r.buf); // (copies recorded from it still run)
        r.size = std::max<UINT64>(std::max<UINT64>(r.size * 2, 8u << 20), bytes);
        r.buf = Buffer(r.size, D3D12_HEAP_TYPE_UPLOAD);
        r.buf->Map(0, nullptr, reinterpret_cast<void**>(&r.map));
        off = 0;
    }
    r.used = off + bytes;
    at = r.map + off;
    return { r.buf.Get(), off };
}

// the copy of a texture's pixels into its new resource, from the ring
void RecordUpload(ID3D12GraphicsCommandList* list, ID3D12Resource* tex, ID3D12Resource* from, UINT64 off, UINT tw, UINT th, UINT pitch)
{
    FirstUse(list, tex);
    D3D12_TEXTURE_COPY_LOCATION dst{ tex, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
    D3D12_TEXTURE_COPY_LOCATION src{ from, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT };
    src.PlacedFootprint.Offset = off;
    src.PlacedFootprint.Footprint = { DXGI_FORMAT_R8G8B8A8_UNORM, tw, th, 1, pitch };
    g_cnt.worked = true, g_cnt.copies++, list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = tex;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    NoteBarrier(), list->ResourceBarrier(1, &b);
}

// A texture for TEX0, decoded from local memory: 32/24/16-bit colour, and 8/4-bit indices through the CLUT.
UINT TextureFor(const hal::GsTexture& tx, ID3D12GraphicsCommandList* list)
{
    // keyed by content: one frame can hold several snapshots of the same TEX0 (glyph caches)
    const uint32_t tw = tx.w, th = tx.h;
    const std::vector<uint32_t>& pixels = tx.pixels;
    const uint64_t hash = tx.hash, key = tx.hash;
    auto it = g_r.textures.find(key);
    if (it != g_r.textures.end() && it->second.hash == hash)
    {
        it->second.lastUse = g_r.number;
        return it->second.srv;
    }
    const auto texT0 = std::chrono::steady_clock::now();
    struct TexTime { std::chrono::steady_clock::time_point t0; ~TexTime() { g_hitch.texMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); } } texTime{ texT0 };
    Texture& t = g_r.textures[key];
    g_hitch.textures++, g_hitch.uploadKb += tw * th * 4 / 1024;
    t.hash = hash;
    t.lastUse = g_r.number;
    const auto ms = [](std::chrono::steady_clock::time_point a) { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count(); };
    auto c0 = std::chrono::steady_clock::now();
    t.tex = GsTexture2D(tw, th);
    g_texBytes += uint64_t(tw) * th * 4 - t.bytes, t.bytes = tw * th * 4;
    g_hitch.createMs += ms(c0);
    if (!t.srv)
        t.srv = AllocSrv();
    MakeSrv(t.tex.Get(), t.srv);
    const UINT pitch = (tw * 4 + 255) & ~255u;
    c0 = std::chrono::steady_clock::now();
    uint8_t* p;
    const auto [from, off] = RingAlloc(UINT64(pitch) * th, p);
    g_hitch.bufMs += ms(c0);
    c0 = std::chrono::steady_clock::now();
    for (uint32_t y = 0; y < th; y++)
        memcpy(p + size_t(y) * pitch, &pixels[size_t(y) * tw], tw * 4);
    g_hitch.copyMs += ms(c0);
    RecordUpload(list, t.tex.Get(), from, off, tw, th, pitch);
    return t.srv;
}

// Texture packs (hal/texpack.h): the pictures drawn in place of the game's textures. A picture is read, shrunk
// and put into an upload buffer by two threads when a draw first wants it (the game's own texture shows until
// then), copied to the card at the start of a later picture, and let go when the packs hold more than their
// share of the video memory (the longest unseen first).
struct PackPicture
{
    enum : uint8_t { kNone, kAsked, kLive, kBad } state = kNone;
    ComPtr<ID3D12Resource> tex;
    UINT srv = 0;
    uint64_t lastUse = 0, bytes = 0;
};
std::vector<PackPicture> g_packs; // by hal::PackFile's numbers
uint64_t g_packBytes = 0;         // in the live ones
std::atomic<int64_t> g_packPending{ 0 }; // bytes read and not copied yet
struct PackReady
{
    int picture = -1;
    ComPtr<ID3D12Resource> tex, from;
    std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> at;
    UINT levels = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    uint64_t bytes = 0;
};
std::mutex g_packMutex;
std::condition_variable g_packWork;
std::deque<int> g_packAsked;
std::vector<PackReady> g_packReady;

// gt4.ini's texture_packs, and GT4_PACK_MB (test runs): the video memory they may hold
uint64_t PackBudget()
{
    static const uint64_t budget = [] {
        if (const char* e = getenv("GT4_PACK_MB"))
            return uint64_t(std::max(1, atoi(e))) << 20;
        const uint64_t b = PresenterVideoMemoryBudget();
        const uint32_t mb = b ? uint32_t(b >> 20) : 2048;
        Log("texture packs: %u MB of video memory for the game", mb);
        return uint64_t(std::clamp(mb / 3, 256u, 4096u)) << 20;
    }();
    return budget;
}

void PackLoop()
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (;;)
    {
        PackReady r;
        {
            std::unique_lock lock(g_packMutex);
            // (what is read waits in this process's memory, 32-bit: no more than 96 MB of it)
            g_packWork.wait(lock, [] { return !g_packAsked.empty() && g_packPending.load() < (96 << 20); });
            r.picture = g_packAsked.back(), g_packAsked.pop_back(); // the newest first: it is on the screen now
        }
        const std::filesystem::path file = hal::PackFile(r.picture);
        PackImage im;
        const char* why = "";
        bool ok = false;
        try
        {
            ok = LoadPackImage(file, 2048, im, why);
        }
        catch (const std::bad_alloc&)
        {
            why = "no memory left for it";
        }
        if (ok)
        {
            D3D12_HEAP_PROPERTIES hp{ D3D12_HEAP_TYPE_DEFAULT };
            D3D12_RESOURCE_DESC rd{};
            rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            rd.Width = im.levels[0].w, rd.Height = im.levels[0].h;
            rd.DepthOrArraySize = 1, rd.MipLevels = UINT16(im.levels.size());
            rd.Format = im.format;
            rd.SampleDesc.Count = 1;
            r.levels = rd.MipLevels, r.format = im.format, r.at.resize(r.levels);
            UINT64 size = 0;
            g_r.device->GetCopyableFootprints(&rd, 0, r.levels, 0, r.at.data(), nullptr, nullptr, &size);
            r.bytes = g_r.device->GetResourceAllocationInfo(0, 1, &rd).SizeInBytes;
            ok = SUCCEEDED(g_r.device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&r.tex)));
            uint8_t* p = nullptr;
            if (ok)
                r.from = Buffer(size, D3D12_HEAP_TYPE_UPLOAD);
            ok = ok && r.from && SUCCEEDED(r.from->Map(0, nullptr, reinterpret_cast<void**>(&p)));
            if (ok)
            {
                for (UINT k = 0; k < r.levels; k++)
                {
                    const PackLevel& l = im.levels[k];
                    for (UINT y = 0; y < l.rows; y++)
                        memcpy(p + r.at[k].Offset + size_t(y) * r.at[k].Footprint.RowPitch, im.bytes.data() + l.at + size_t(y) * l.pitch, l.pitch);
                }
                r.from->Unmap(0, nullptr);
            }
            else
                why = "no memory left for it";
        }
        if (!ok)
        {
            static std::atomic<int> told{ 0 };
            if (told++ < 20)
                Log("texture packs: %s left out: %s", file.filename().u8string().c_str(), why);
            r.tex = nullptr, r.from = nullptr, r.bytes = 0;
        }
        std::lock_guard lock(g_packMutex);
        g_packPending += int64_t(r.bytes);
        g_packReady.push_back(std::move(r));
    }
}

// Start of a picture: what the threads have read copied to the card, and the share of memory kept to
void PackUploads(ID3D12GraphicsCommandList* list)
{
    static std::vector<PackReady> ready;
    ready.clear();
    if (g_packs.empty())
        return;
    {
        std::lock_guard lock(g_packMutex);
        uint64_t bytes = 0; // (32 MB a picture: more would hold it up)
        size_t n = 0;
        for (; n < g_packReady.size() && (n == 0 || bytes + g_packReady[n].bytes <= (32u << 20)); n++)
            bytes += g_packReady[n].bytes, ready.push_back(std::move(g_packReady[n]));
        g_packReady.erase(g_packReady.begin(), g_packReady.begin() + ptrdiff_t(n));
        g_packPending -= int64_t(bytes);
    }
    if (!ready.empty())
        g_packWork.notify_all();
    for (PackReady& r : ready)
    {
        PackPicture& k = g_packs[size_t(r.picture)];
        if (!r.tex)
        {
            k.state = PackPicture::kBad;
            continue;
        }
        for (UINT n = 0; n < r.levels; n++)
        {
            D3D12_TEXTURE_COPY_LOCATION dst{ r.tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
            dst.SubresourceIndex = n;
            D3D12_TEXTURE_COPY_LOCATION src{ r.from.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT };
            src.PlacedFootprint = r.at[n];
            g_cnt.worked = true, g_cnt.copies++, list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        }
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = r.tex.Get();
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        NoteBarrier(), list->ResourceBarrier(1, &b);
        g_r.uploads[g_r.frame].push_back(std::move(r.from));
        k.srv = AllocSrv();
        D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = r.format;
        sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        sd.Texture2D.MipLevels = r.levels;
        g_r.device->CreateShaderResourceView(r.tex.Get(), &sd, SrvCpu(k.srv));
        k.tex = std::move(r.tex), k.bytes = r.bytes, k.lastUse = g_r.number, k.state = PackPicture::kLive;
        g_packBytes += k.bytes;
    }
    // (no more than half the views either: the game's own textures need theirs)
    static size_t live = 0;
    for (const PackReady& r : ready)
        live += g_packs[size_t(r.picture)].state == PackPicture::kLive;
    if (g_packBytes <= PackBudget() && live <= kSrvs / 2)
        return;
    static std::vector<std::pair<uint64_t, uint32_t>> order;
    order.clear();
    for (size_t i = 0; i < g_packs.size(); i++)
        if (g_packs[i].state == PackPicture::kLive && g_packs[i].lastUse + 120 < g_r.number)
            order.push_back({ g_packs[i].lastUse, uint32_t(i) });
    std::sort(order.begin(), order.end());
    size_t gone = 0;
    for (const auto& [use, i] : order)
    {
        if (g_packBytes <= PackBudget() * 3 / 4 && live <= kSrvs * 3 / 8)
            break;
        PackPicture& k = g_packs[i];
        g_r.uploads[g_r.frame].push_back(std::move(k.tex));
        g_r.deadSrv[g_r.frame].push_back(k.srv);
        g_packBytes -= k.bytes, live--, gone++;
        k = {};
    }
    static int told = 0;
    if (gone && told < 20)
        told++, Log("texture packs: %zu pictures let go, %zu kept (%llu MB)", gone, live, (unsigned long long)(g_packBytes >> 20));
}

// The pack picture for a texture the game draws (0: none, or not read yet), asked for the first time
UINT PackFor(int n)
{
    if (!GetSettings().texturePacks)
        return 0;
    if (g_packs.empty())
    {
        g_packs.resize(size_t(hal::PackCount()));
        Log("texture packs: up to %llu MB of video memory", (unsigned long long)(PackBudget() >> 20));
        for (int k = 0; k < 2; k++)
            std::thread(PackLoop).detach();
    }
    PackPicture& k = g_packs[size_t(n)];
    k.lastUse = g_r.number;
    if (k.state == PackPicture::kLive)
        return k.srv;
    // (its share full of what is on the screen: the rest stay the game's own)
    if (k.state == PackPicture::kNone && g_packBytes < PackBudget())
    {
        k.state = PackPicture::kAsked;
        std::lock_guard lock(g_packMutex);
        g_packAsked.push_back(n);
        g_packWork.notify_one();
    }
    return 0;
}

// The older upscaler: gt4.ini ui_upscale, or GT4_UI_UPSCALE (off, 1080p, 1440p, 2-4) over it
UINT UiUpscale()
{
    static const UINT s = [] {
        uint32_t v = GetSettings().uiUpscale;
        if (const char* e = getenv("GT4_UI_UPSCALE"))
            v = ParseUiUpscale(e);
        v = std::clamp<uint32_t>(v, 1, 4);
        if (v > 1)
            Log("gs renderer: UI art drawn %ux larger (ui_upscale)", v);
        return UINT(v);
    }();
    return s;
}

// Enhancements, Sharp UI: gt4.ini sharp_ui, or GT4_SHARP_HUD=0|1 over it
bool SharpHud()
{
    static const char* const e = getenv("GT4_SHARP_HUD");
    return e ? *e != '0' : GetSettings().sharpHud;
}

// A run drawing 2D art (menus, fonts, the race HUD): a texture decoded from local memory, magnified with the
// bilinear filter, at a fixed Q (UV, or STQ with Q 1: no perspective). 3D textures (Q varies), the colour
// passes' tables (point sampled, or read through the 8-bit index path) and render targets stay as they are.
bool UiArt(const hal::GsPrim& p)
{
    if (p.type < 3 || p.type > 6 || !((p.tex1 >> 5) & 1))
        return false;
    if ((p.prim >> 8) & 1)
        return true;
    for (int n = 0; n < p.count; n++)
        if (p.v[n].q != 1.0f)
            return false;
    return true;
}

// The UI texture tx drawn S times larger, made the first time it is drawn (upscaleps) from its decoded copy
// (baseSrv, as TextureFor made it): kept by tx's content hash like the others, so a glyph cache's every
// snapshot gets its own. 0: none (too large). The draw's UVs and CLAMP stay in GS texels (TexelHi), so
// nothing moves; only the texels are finer.
UINT UpscaledFor(const hal::GsTexture& tx, uint64_t tex0, UINT baseSrv, ID3D12GraphicsCommandList* list, UINT S)
{
    const uint64_t key = (tx.hash ^ (0xC2B2AE3D27D4EB4Full * S)) | 1; // (a key of its own beside the decoded texture's)
    if (const auto it = g_r.textures.find(key); it != g_r.textures.end())
    {
        it->second.lastUse = g_r.number;
        return it->second.srv;
    }
    const UINT w = tx.w * S, h = tx.h * S;
    if (!g_r.psoUpscale || !baseSrv || w > 8192 || h > 8192)
        return 0;
    static const bool tint = getenv("GT4_UI_UPSCALE_TINT") != nullptr;
    Texture& t = g_r.textures[key];
    t.hash = key;
    t.lastUse = g_r.number;
    t.tex = PlacedTexture2D(g_rtHeaps, w, h, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, DXGI_FORMAT_R8G8B8A8_UNORM);
    g_texBytes += uint64_t(w) * h * 4 - t.bytes, t.bytes = w * h * 4;
    if (!t.srv)
        t.srv = AllocSrv();
    MakeSrv(t.tex.Get(), t.srv);
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = g_r.upRtvHeap->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += SIZE_T(g_r.upRtvNext++ % kUpRtvs) * g_r.rtvStride;
    g_r.device->CreateRenderTargetView(t.tex.Get(), nullptr, rtv);
    FirstUse(list, t.tex.Get());
    list->DiscardResource(t.tex.Get(), nullptr); // (a placed target starts undefined: every texel is drawn)
    list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    const D3D12_VIEWPORT vp{ 0, 0, float(w), float(h), 0, 1 };
    const D3D12_RECT rect{ 0, 0, LONG(w), LONG(h) };
    list->RSSetViewports(1, &vp);
    list->RSSetScissorRects(1, &rect);
    list->SetPipelineState(g_r.psoUpscale.Get());
    list->SetGraphicsRootDescriptorTable(1, SrvGpu(baseSrv));
    float c[kConsts] = {};
    c[8] = float(S), c[9] = tint ? 1.0f : 0.0f; // m0
    c[12] = float(tx.w), c[13] = float(tx.h);   // m1
    list->SetGraphicsRoot32BitConstants(0, kConsts, c, 0);
    g_cnt.worked = true, g_cnt.draws++, PresenterDraw(list, __LINE__, 3);
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = t.tex.Get();
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    // a glyph atlas the game drew text from, with a PC font (ui_font): its glyphs over the upscaled ones
    uint64_t fontId = 0;
    if (const std::vector<UiGlyphImage> glyphs = UiFontGlyphs(tex0, tx, S, fontId); !glyphs.empty())
    {
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
        NoteBarrier(), list->ResourceBarrier(1, &b);
        for (const UiGlyphImage& g : glyphs)
        {
            const UINT pitch = (g.w * 4 + 255) & ~255u;
            uint8_t* p;
            const auto [from, off] = RingAlloc(UINT64(pitch) * g.h, p);
            for (uint32_t y = 0; y < g.h; y++)
                memcpy(p + size_t(y) * pitch, &g.rgba[size_t(y) * g.w], g.w * 4);
            D3D12_TEXTURE_COPY_LOCATION dst{ t.tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
            D3D12_TEXTURE_COPY_LOCATION src{ from, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT };
            src.PlacedFootprint.Offset = off;
            src.PlacedFootprint.Footprint = { DXGI_FORMAT_R8G8B8A8_UNORM, g.w, g.h, 1, pitch };
            g_cnt.worked = true, g_cnt.copies++, list->CopyTextureRegion(&dst, g.x, g.y, 0, &src, nullptr);
        }
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    }
    NoteBarrier(), list->ResourceBarrier(1, &b);
    g_hitch.textures++, g_hitch.uploadKb += w * h * 4 / 1024;
    static unsigned told = 0;
    if (told < 8)
        told++, Log("gs renderer: UI texture %ux%u drawn %ux larger (%016llX)", tx.w, tx.h, S, (unsigned long long)tx.hash);
    return t.srv;
}

// the colour bytes as floats (MakeVertex): tables of the same divisions. (Out here, not a static
// in the function: MSVC checks a function's statics through thread-local storage at every call.)
// Alpha 0x80 is 1.0 and goes on to 0xFF (2.0) as on the GS: its alpha test, the modulate and the byte
// written take the whole of it (the blend unit clamps its factor to 1 itself). Capped at 1.0, GT4's
// light flares' test patches (alpha 0xFF) read back half visible.
const struct ByteF
{
    float c[256], a[256];
    ByteF() { for (int i = 0; i < 256; i++) c[i] = float(i) / 255.0f, a[i] = float(i) / 128.0f; }
} g_byteF;

// s, sy: Scale() and ScaleY(). (Inlined: called, its result went back through memory, field by
// field stored and read back whole, a store-forwarding stall at every vertex.)
__forceinline Vertex MakeVertex(const hal::GsVertex& v, bool textured, bool fst, uint32_t tw, uint32_t th, bool gouraud, const hal::GsVertex& flat, float dy, float s, float sy)
{
    const hal::GsVertex& c = gouraud ? v : flat;
    Vertex o{};
    o.fog = -1.0f; // no fog unless the caller sets it (PRIM.FGE)
    const ByteF& bf = g_byteF;
    // GS pixel centres sit on integer coordinates, D3D's on halves
    o.x = (v.x + 0.5f) * s;
    o.y = (v.y + 0.5f + dy) * sy;
    o.w = 1;
    o.r = bf.c[c.rgba & 0xFF];
    o.g = bf.c[(c.rgba >> 8) & 0xFF];
    o.b = bf.c[(c.rgba >> 16) & 0xFF];
    o.a = bf.a[c.rgba >> 24];
    if (textured)
    {
        if (fst) // UV in texels
        {
            o.u = v.s / float(tw);
            o.v = v.t / float(th);
            o.q = 1;
        }
        else
        {
            o.u = v.s;
            o.v = v.t;
            o.q = v.q != 0 ? v.q : 1.0f;
        }
        o.textured = 1;
    }
    else
        o.q = 1;
    return o;
}
}

// A few threads for the renderer's passes over a heavy 3D scene (the garage's turning car: 25,000
// primitives a frame of ~260 bytes each; the showroom's 45,000): InBetweenPlan's pairing, a
// picture's vertices, the in-between pictures' blending.
// Run(fn) calls fn(part) for parts 0..kInParts-1 across them and the calling thread, and returns
// once all are done. (A worker that wakes late finds the parts taken: each part is claimed with
// its run's number, so it never runs one of a later run's parts with this run's job.)
constexpr unsigned kInParts = 8;
class InWorkers
{
public:
    template <class F> void Run(F&& fn)
    {
        Start();
        const auto call = [](void* c, unsigned part) { (*static_cast<std::remove_reference_t<F>*>(c))(part); };
        uint32_t gen;
        {
            std::lock_guard<std::mutex> l(m_);
            gen = ++gen_;
            call_ = call, ctx_ = &fn, left_ = kInParts;
            claim_ = uint64_t(gen) << 32;
        }
        go_.notify_all();
        Work(gen, call, &fn);
        std::unique_lock<std::mutex> l(m_);
        done_.wait(l, [&] { return left_.load() == 0; });
    }

private:
    void Start()
    {
        if (!threads_.empty())
            return;
        const unsigned n = std::clamp(std::thread::hardware_concurrency() / 4, 1u, 3u);
        for (unsigned k = 0; k < n; k++)
            threads_.emplace_back([this] { Loop(); }).detach();
    }
    void Loop()
    {
        uint32_t seen = 0;
        for (;;)
        {
            void (*call)(void*, unsigned);
            void* ctx;
            {
                std::unique_lock<std::mutex> l(m_);
                go_.wait(l, [&] { return gen_ != seen; });
                seen = gen_, call = call_, ctx = ctx_;
            }
            Work(seen, call, ctx);
        }
    }
    void Work(uint32_t gen, void (*call)(void*, unsigned), void* ctx)
    {
        for (;;)
        {
            uint64_t c = claim_.load();
            do
                if (uint32_t(c >> 32) != gen || uint32_t(c) >= kInParts)
                    return;
            while (!claim_.compare_exchange_weak(c, c + 1));
            call(ctx, uint32_t(c));
            if (left_.fetch_sub(1) == 1)
            {
                std::lock_guard<std::mutex> l(m_);
                done_.notify_all();
            }
        }
    }
    std::vector<std::thread> threads_;
    std::mutex m_;
    std::condition_variable go_, done_;
    uint32_t gen_ = 0;
    void (*call_)(void*, unsigned) = nullptr;
    void* ctx_ = nullptr;
    std::atomic<uint64_t> claim_{ 0 };
    std::atomic<unsigned> left_{ 0 };
} g_inWorkers;

// a part's share of n things: [lo, hi)
void PartOf(size_t n, unsigned part, size_t& lo, size_t& hi) { lo = n * part / kInParts, hi = n * (part + 1) / kInParts; }

// The frame's textures not made yet, made before its primitives are drawn: the resources made
// across the worker threads (device calls are free-threaded) and their pixels copied into the ring
// there, then the copies recorded here. A frame bringing in 50-75 textures took 20-35 ms, made one
// by one where each was first drawn.
// The textures kept are held to 192 MB (down to 128 MB, the longest unused first; none a frame
// in flight can still read). They went only when the 4096 descriptors ran out: the intro movie's
// 1 MB frames (one a frame) piled up to gigabytes of video memory.
void TrimTextures()
{
    // (upscaled UI textures are 9-16 times the size: more room with them on)
    const uint64_t kMax = (UiUpscale() > 1 ? 576ull : 192ull) << 20, kKeep = (UiUpscale() > 1 ? 384ull : 128ull) << 20;
    if (g_texBytes <= kMax)
        return;
    static std::vector<std::pair<uint64_t, uint64_t>> order; // lastUse, key
    order.clear();
    for (const auto& [key, t] : g_r.textures)
        if (t.lastUse + kFrames < g_r.number)
            order.push_back({ t.lastUse, key });
    std::sort(order.begin(), order.end());
    std::vector<ComPtr<ID3D12Resource>> dead;
    const uint64_t before = g_texBytes;
    for (const auto& [use, key] : order)
    {
        if (g_texBytes <= kKeep)
            break;
        const auto it = g_r.textures.find(key);
        g_r.freeSrv.push_back(it->second.srv);
        dead.push_back(std::move(it->second.tex));
        g_texBytes -= it->second.bytes;
        g_r.textures.erase(it);
    }
    g_hitch.released += unsigned(dead.size());
    static int told = 0;
    if (told < 20)
        told++, Log("gs renderer: textures trimmed from %llu to %llu MB (%zu let go, %zu kept)", (unsigned long long)(before >> 20), (unsigned long long)(g_texBytes >> 20), dead.size(), g_r.textures.size());
    ReleaseLater(std::move(dead));
}

// Targets and Z buffers are made for each FBP and ZBP the game draws at, and GT4 moves its buffers
// about between menus, movies and races: kept for the session, the boot and menus alone made 131
// of them, 8 GB at render scale 6 on a 3440x1440 screen, and a race on top went past the video
// memory budget (Windows then pages them to system memory: a few frames a second, menus included,
// until the game was restarted). When they hold more than a share of the budget, those no frame
// has drawn, read or shown for a while are let go, the longest unused first, with their in-between
// copies. A draw that later reads one let go sees black: a buffer unused for seconds is one GT4
// has moved off (it draws a buffer again before showing or reading it).
void TrimTargets()
{
    static uint64_t checked = 0;
    if (g_r.number < checked + 30) // (twice a second at 60 pictures)
        return;
    checked = g_r.number;
    static const uint64_t budget = [] {
        const unsigned long long b = PresenterVideoMemoryBudget();
        return b ? uint64_t(b) : 4ull << 30;
    }();
    // GT4_TARGET_MB: the share in MB (test runs)
    static const uint64_t kMax = getenv("GT4_TARGET_MB") ? uint64_t(atoi(getenv("GT4_TARGET_MB"))) << 20 : budget / 2;
    const uint64_t kKeep = kMax * 3 / 4;
    const bool views = (g_r.nextRtv + 16 > kRtvs && g_r.freeRtv.size() < 16) || (g_r.nextDsv + 8 > kDsvs && g_r.freeDsv.size() < 8);
    const TargetBytes b = CountTargetBytes();
    if (b.All() <= kMax && !views)
        return;
    const uint64_t idle = 600; // pictures (2-10 s: in-between pictures count too; in-flight frames are far fewer)
    const uint64_t px = uint64_t(Scale()) * ScaleY();
    struct Old { uint64_t use; uint32_t key; bool z; };
    static std::vector<Old> order;
    order.clear();
    for (const auto& [k, t] : g_r.targets)
        if (t.lastUse + idle < g_r.number)
            order.push_back({ t.lastUse, k, false });
    for (const auto& [k, d] : g_r.depths)
        if (d.lastUse + idle < g_r.number)
            order.push_back({ d.lastUse, k, true });
    std::sort(order.begin(), order.end(), [](const Old& x, const Old& y) { return x.use < y.use; });
    const uint64_t before = b.All();
    size_t gone = 0;
    auto dropTarget = [&](Target& t) {
        if (!t.tex)
            return uint64_t(0);
        const uint64_t n = uint64_t(t.w) * t.h * px * 5;
        g_r.uploads[g_r.frame].push_back(std::move(t.tex)); // (released once the frame retires)
        g_r.uploads[g_r.frame].push_back(std::move(t.ab));
        g_r.deadSrv[g_r.frame].push_back(t.srv);
        g_r.deadSrv[g_r.frame].push_back(t.abSrv);
        g_r.freeRtv.push_back(t.rtv);
        g_r.freeRtv.push_back(t.abRtv);
        return n;
    };
    auto dropDepth = [&](Depth& d) {
        if (!d.tex)
            return uint64_t(0);
        const uint64_t n = uint64_t(d.w) * d.h * px * 4;
        g_r.uploads[g_r.frame].push_back(std::move(d.tex));
        g_r.freeDsv.push_back(d.dsv);
        return n;
    };
    uint64_t now = before;
    for (const Old& o : order)
    {
        if (now <= kKeep && !(views && gone < 16))
            break;
        const uint32_t i = SlotIndex(o.key, !o.z);
        if (!o.z)
        {
            auto it = g_r.targets.find(o.key);
            now -= dropTarget(it->second);
            g_r.targets.erase(it);
            for (auto* m : { &g_r.snapTargets, &g_r.shadowTargets })
                if (auto c = m->find(o.key); c != m->end())
                    now -= dropTarget(c->second.t), m->erase(c);
            if (i < 512)
                g_r.targetAt[i] = nullptr, g_r.snapTargetAt[i] = nullptr, g_r.shadowTargetAt[i] = nullptr;
        }
        else
        {
            auto it = g_r.depths.find(o.key);
            now -= dropDepth(it->second);
            g_r.depths.erase(it);
            for (auto* m : { &g_r.snapDepths, &g_r.shadowDepths })
                if (auto c = m->find(o.key); c != m->end())
                    now -= dropDepth(c->second.d), m->erase(c);
            if (i < 512)
                g_r.depthAt[i] = nullptr, g_r.snapDepthAt[i] = nullptr, g_r.shadowDepthAt[i] = nullptr;
        }
        gone++;
    }
    static int told = 0;
    if (gone && told < 40)
    {
        told++;
        char why[96];
        snprintf(why, sizeof why, "%zu unused targets and Z buffers let go (%llu MB of %llu)", gone, (unsigned long long)((before - now) >> 20),
            (unsigned long long)(before >> 20));
        LogTargetMemory(why);
    }
}

void PrepareTextures(const hal::GsFrame& f, ID3D12GraphicsCommandList* list)
{
    struct Job { const hal::GsTexture* tx; UINT pitch; ID3D12Resource* from; UINT64 off; uint8_t* at; ComPtr<ID3D12Resource> tex; };
    static std::vector<Job> jobs;
    static std::unordered_set<uint64_t> seen;
    jobs.clear(), seen.clear();
    for (const auto& sp : f.textures)
    {
        if (!sp || sp->w == 0 || sp->h == 0 || sp->pixels.size() < size_t(sp->w) * sp->h)
            continue;
        if (g_r.textures.find(sp->hash) != g_r.textures.end() || !seen.insert(sp->hash).second)
            continue;
        jobs.push_back({ sp.get(), (sp->w * 4 + 255) & ~255u, nullptr, 0, nullptr, nullptr });
    }
    if (jobs.size() < 2)
        return; // (one: TextureFor makes it where it is drawn)
    const auto t0 = std::chrono::steady_clock::now();
    for (Job& j : jobs)
    {
        const auto [from, off] = RingAlloc(UINT64(j.pitch) * j.tx->h, j.at);
        j.from = from, j.off = off;
    }
    g_inWorkers.Run([&](unsigned part) {
        size_t lo, hi;
        PartOf(jobs.size(), part, lo, hi);
        for (size_t k = lo; k < hi; k++)
        {
            Job& j = jobs[k];
            const uint32_t tw = j.tx->w, th = j.tx->h;
            j.tex = GsTexture2D(tw, th);
            for (uint32_t y = 0; y < th; y++)
                memcpy(j.at + size_t(y) * j.pitch, &j.tx->pixels[size_t(y) * tw], tw * 4);
        }
    });
    for (Job& j : jobs)
    {
        Texture& t = g_r.textures[j.tx->hash];
        t.hash = j.tx->hash;
        t.lastUse = g_r.number;
        t.tex = std::move(j.tex);
        g_texBytes += uint64_t(j.tx->w) * j.tx->h * 4 - t.bytes, t.bytes = j.tx->w * j.tx->h * 4;
        if (!t.srv)
            t.srv = AllocSrv();
        MakeSrv(t.tex.Get(), t.srv);
        RecordUpload(list, t.tex.Get(), j.from, j.off, j.tx->w, j.tx->h, j.pitch);
        g_hitch.textures++, g_hitch.uploadKb += j.tx->w * j.tx->h * 4 / 1024;
    }
    g_hitch.texMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}


// A primitive's vertices (DrawPicture's): its run's state, then each built where the run's draw
// reads them, once the runs are all recorded (across the workers)
// A 3D layer drawn over a surface already there (GEQUAL, no depth write) is tested this many units of
// the 24-bit Z nearer. The game transforms the road twice, its picture and then the detail that
// brightens it, and the two depths come out up to 3 units apart at Laguna Seca, 9 at Seattle: where
// the second fell behind, the far road showed dark streaks, others each picture. (12 units are
// under 0.1% of the distance at Z 15000, where they showed.)
constexpr float kLayerNear = 12.0f;
struct VertexRun { float fbW, fbH, zmax, s, sy; bool textured, memAligned; float room, zNear; }; // room: texels more to draw round a sprite (HudArt); zNear: depth units nearer (kLayerNear)
struct VertexJob { uint32_t prim, at, run; };
void PrimVertices(const hal::GsFrame& f, const hal::GsPrim& p, const VertexRun& r, Vertex* vb)
{
    const bool textured = r.textured;
    const bool fst = (p.prim >> 8) & 1;
    const bool gouraud = (p.prim >> 3) & 1;
    const bool fge = (p.prim >> 5) & 1;
    const uint32_t tw = 1u << ((p.tex0 >> 26) & 0xF), th = 1u << ((p.tex0 >> 30) & 0xF);
    const hal::GsVertex& last = p.v[p.count - 1];
    const float su = r.fbW > 0 ? float(tw) / r.fbW : 1.0f, sv = r.fbW > 0 ? float(th) / r.fbH : 1.0f;
    const float iz = 1.0f / r.zmax; // (a power of two: the same as dividing by it)
    // Interlaced field mode: the game moves XYOFFSET.OFY a quarter line up or down on
    // alternate fields, so that the two fields sample the scene half a frame line
    // apart. Every field is shown full height here, where that offset would make the
    // picture shake, so it is taken out again.
    const float dy = (f.smode2 & 3) == 3 ? (float((p.xyoffset >> 32) & 0xF) - 8.0f) / 16.0f : 0.0f;
    // A full-height picture drawn one texel row per field line is itself a field of an
    // interlaced frame (the movies): its rows belong half a line lower on the lower
    // field, which a display does by placing the field there. Offsetting the geometry
    // does not move such rows on the GS, so the cancelled offset is not enough here.
    // Only a flat picture: texture rows mapped evenly (UVs, or one Q at every vertex). A
    // perspective road triangle 200+ lines tall can match the row count by chance, and
    // moved half a line it left a black seam along its neighbour for that one picture.
    float dyp = dy;
    const bool flat = fst || (p.v[0].q == p.v[1].q && (p.count < 3 || p.v[1].q == p.v[2].q));
    if (textured && dy != 0.0f && p.count >= 2 && flat)
    {
        int lo = 0, hi = 0;
        for (int k = 1; k < int(p.count) && k < 3; k++)
        {
            if (p.v[k].y < p.v[lo].y) lo = k;
            if (p.v[k].y > p.v[hi].y) hi = k;
        }
        const float lines = p.v[hi].y - p.v[lo].y;
        const float q = fst || p.v[hi].q == 0.0f ? 1.0f : p.v[hi].q;
        const float rows = std::fabs(p.v[hi].t - p.v[lo].t) * (fst ? 1.0f : float(th) / q);
        if (lines >= 200.0f && std::fabs(rows - lines) < 0.02f * lines)
            dyp = dy + (dy > 0.0f ? 0.5f : 0.0f);
    }
    if (p.type == 6) // sprite: two corners
    {
        // corners a and b; the other two are a with b's x and s (c1) or b's y and t (c2),
        // so their vertices are a's with those fields from b's
        const hal::GsVertex& a = p.v[0];
        const hal::GsVertex& b = p.v[1];
        Vertex ab[2];
        for (int k = 0; k < 2; k++)
        {
            const hal::GsVertex& v = k ? b : a;
            Vertex& o = ab[k];
            o = MakeVertex(v, textured, fst, tw, th, false, last, dyp, r.s, r.sy);
            if (r.memAligned)
                o.x = std::ceil(v.x) * r.s, o.y = std::ceil(v.y) * r.sy;
            o.u *= su, o.v *= sv;
            o.z = U32ToFloat(b.z) * iz; // a sprite is flat, at its second corner's depth
            o.fog = fge ? float(b.fog) / 255.0f : -1.0f;
        }
        if (r.room > 0 && ab[0].u != ab[1].u && ab[0].v != ab[1].v)
        {
            // the same picture at the same place and size, with more of its surroundings
            const float ru = r.room / (std::fabs(ab[1].u - ab[0].u) * float(tw)), rv = r.room / (std::fabs(ab[1].v - ab[0].v) * float(th));
            const Vertex o0 = ab[0], o1 = ab[1];
            const auto grow = [&](float Vertex::*m, float by) { ab[0].*m -= (o1.*m - o0.*m) * by, ab[1].*m += (o1.*m - o0.*m) * by; };
            grow(&Vertex::x, ru), grow(&Vertex::u, ru), grow(&Vertex::y, rv), grow(&Vertex::v, rv);
            // where that ends, for the shader: in half texels from -1, the first and the last in one number. Q
            // carries U's (U and V are divided by it) and the textured flag V's
            const auto pack = [](float a, float b, uint32_t size) {
                const auto half = [&](float t) { return float(std::clamp(int(std::lround(t * float(size) * 2)) + 2, 0, 2047)); };
                return half(std::min(a, b)) + 2048 * half(std::max(a, b));
            };
            const float cutU = pack(ab[0].u, ab[1].u, tw), cutV = pack(ab[0].v, ab[1].v, th);
            for (Vertex& o : ab)
                o.u *= cutU, o.v *= cutU, o.q = cutU, o.textured = cutV;
        }
        Vertex c1 = ab[0], c2 = ab[0];
        c1.x = ab[1].x, c1.u = ab[1].u;
        c2.y = ab[1].y, c2.v = ab[1].v;
        // vb is write-combined upload memory: each vertex stored once, whole
        vb[0] = ab[0], vb[1] = c1, vb[2] = ab[1];
        vb[3] = ab[0], vb[4] = ab[1], vb[5] = c2;
    }
    else if (p.type == 1 || p.type == 2) // line: a quad one pixel across its major axis (the GS steps
    {                                    // the major axis a pixel at a time, one pixel thick); Spec II's
                                         // license Analyzer draws its grid and graphs with lines
        const hal::GsVertex& a = p.v[0];
        const hal::GsVertex& b = p.v[1];
        const bool xMajor = std::fabs(b.x - a.x) >= std::fabs(b.y - a.y);
        const float ox = xMajor ? 0.0f : 0.5f, oy = xMajor ? 0.5f : 0.0f;
        hal::GsVertex q[4] = { a, a, b, b };
        q[0].x -= ox, q[0].y -= oy, q[1].x += ox, q[1].y += oy;
        q[2].x -= ox, q[2].y -= oy, q[3].x += ox, q[3].y += oy;
        const int order[6] = { 0, 1, 2, 1, 3, 2 };
        for (int k = 0; k < 6; k++)
        {
            const hal::GsVertex& v = q[order[k]];
            const hal::GsVertex& c = gouraud ? v : last;
            float u = 0.0f, t = 0.0f, w = 1.0f, tx = 0.0f;
            if (textured)
            {
                if (fst)
                    u = v.s / float(tw), t = v.t / float(th);
                else
                    u = v.s, t = v.t, w = v.q != 0 ? v.q : 1.0f;
                tx = 1.0f;
            }
            const ByteF& bf = g_byteF;
            Vertex* o = vb + k;
            _mm_storeu_ps(&o->x, _mm_setr_ps((v.x + 0.5f) * r.s, (v.y + 0.5f + dyp) * r.sy, (U32ToFloat(v.z) + r.zNear) * iz, 1.0f));
            _mm_storeu_ps(&o->r, _mm_setr_ps(bf.c[c.rgba & 0xFF], bf.c[(c.rgba >> 8) & 0xFF], bf.c[(c.rgba >> 16) & 0xFF], bf.a[c.rgba >> 24]));
            _mm_storeu_ps(&o->u, _mm_setr_ps(u * su, t * sv, w, tx));
            o->fog = fge ? float(v.fog) / 255.0f : -1.0f;
        }
        return;
    }
    else
        for (int k = 0; k < 3; k++)
        {
            // MakeVertex's fields, then the run's, built in registers and stored whole (a Vertex
            // built in memory was stored field by field and copied out in 16-byte loads: a
            // store-forwarding stall at every vertex)
            const hal::GsVertex& v = p.v[k];
            const hal::GsVertex& c = gouraud ? v : last;
            float u = 0.0f, t = 0.0f, q = 1.0f, tx = 0.0f;
            if (textured)
            {
                if (fst)
                    u = v.s / float(tw), t = v.t / float(th);
                else
                    u = v.s, t = v.t, q = v.q != 0 ? v.q : 1.0f;
                tx = 1.0f;
            }
            const ByteF& bf = g_byteF;
            Vertex* o = vb + k;
            _mm_storeu_ps(&o->x, _mm_setr_ps((v.x + 0.5f) * r.s, (v.y + 0.5f + dyp) * r.sy, (U32ToFloat(v.z) + r.zNear) * iz, 1.0f));
            _mm_storeu_ps(&o->r, _mm_setr_ps(bf.c[c.rgba & 0xFF], bf.c[(c.rgba >> 8) & 0xFF], bf.c[(c.rgba >> 16) & 0xFF], bf.a[c.rgba >> 24]));
            _mm_storeu_ps(&o->u, _mm_setr_ps(u * su, t * sv, q, tx));
            o->fog = fge ? float(v.fog) / 255.0f : -1.0f;
        }
    // A field picture moved the extra half line down leaves the target's top line bare on that
    // field (a black line flickering at the top of the Polyphony logo and the movies); a TV fills
    // it from the other field. The top edge is drawn up to the line instead, with its texture
    // coordinate carried along (the half line above the first texel row clamps to that row), so
    // the picture itself does not move.
    if (dyp != dy)
    {
        static const float sy = float(ScaleY());
        const int n = p.type == 6 ? 6 : 3;
        int lo = 0, hi = 0;
        for (int k = 1; k < n; k++)
        {
            if (vb[k].y < vb[lo].y) lo = k;
            if (vb[k].y > vb[hi].y) hi = k;
        }
        const float lift = (dyp - dy) * sy, ymin = vb[lo].y, span = vb[hi].y - ymin;
        if (span > 0.0f && vb[lo].q == vb[hi].q && std::fabs(ymin - lift) < 0.25f * sy)
        {
            const float dv = (vb[hi].v - vb[lo].v) / span * lift;
            for (int k = 0; k < n; k++)
                if (vb[k].y == ymin)
                    vb[k].y -= lift, vb[k].v -= dv;
        }
    }
}
std::vector<VertexRun> g_vertexRuns;
std::vector<VertexJob> g_vertexJobs;

// ---- The small pictures of the cars (hal::GsReadbackRect::Car), sharp
// GT4 draws each car's when a race or a menu page loads, reads it back and draws it as a texture from then on: 96x64
// or 64x32 texels, whatever the render scale. With the race HUD redrawn (SharpHud) the picture is also kept as it was
// drawn, at the render scale, and stands in for that texture, known by its texels (the colours the game read back).
// `at`: texel i's, as a 5:5:5 colour
template <class At>
uint64_t CarKey(uint32_t w, uint32_t h, At&& at)
{
    uint64_t v = 0xCBF29CE484222325ull ^ (w << 16 | h);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++)
            v = (v ^ at(x, y)) * 0x100000001B3ull;
    return v;
}

// a readback's, once its texels are here
void KeepCar(Renderer::Readback& rb)
{
    const uint32_t w = rb.r.w, h = rb.r.h;
    const uint64_t key = CarKey(w, h, [&](uint32_t x, uint32_t y) { return rb.px[size_t(y) * w + x] & 0x7FFF; });
    const D3D12_RESOURCE_DESC d = rb.car->GetDesc();
    const auto let = [](Renderer::CarPicture& c) { g_r.uploads[g_r.frame].push_back(std::move(c.tex)), g_r.deadSrv[g_r.frame].push_back(c.srv); };
    static uint64_t bytes = 0; // what they hold in all: the longest unused go past 128 MB (a big grid's at render scale 6: 75 MB)
    Renderer::CarPicture& c = g_r.cars[key];
    if (c.tex)
        let(c), bytes -= c.bytes;
    c.tex = std::move(rb.car), rb.car.Reset();
    c.s = uint32_t(d.Width) / w, c.sy = d.Height / h, c.bytes = uint32_t(d.Width) * d.Height * 4, c.lastUse = g_r.number;
    c.srv = AllocSrv();
    MakeSrv(c.tex.Get(), c.srv);
    bytes += c.bytes;
    while (bytes > 128u << 20)
    {
        auto old = g_r.cars.end();
        for (auto it = g_r.cars.begin(); it != g_r.cars.end(); ++it)
            if (it->first != key && (old == g_r.cars.end() || it->second.lastUse < old->second.lastUse))
                old = it;
        if (old == g_r.cars.end())
            break;
        let(old->second), bytes -= old->second.bytes;
        g_r.cars.erase(old);
    }
    if (static int told = 0; told < 40)
        told++, Log("gs renderer: a car's picture kept, %ux%u for %ux%u (%zu kept, %llu MB)", unsigned(d.Width), unsigned(d.Height), w, h, g_r.cars.size(), (unsigned long long)(bytes >> 20));
}

// the one that stands in for this texture, or null
Renderer::CarPicture* CarFor(const hal::GsTexture& tx, uint64_t tex0)
{
    const bool half = tx.w == 64 && tx.h == 32;
    if (g_r.cars.empty() || ((tex0 >> 20) & 0x3F) != 2 || !(half || (tx.w == 128 && tx.h == 64)))
        return nullptr;
    const auto c = g_r.cars.find(CarKey(half ? 64 : 96, half ? 32 : 64, [&](uint32_t x, uint32_t y) {
        const uint32_t p = tx.pixels[size_t(y) * tx.w + x];
        return ((p >> 3) & 0x1F) | ((p >> 6) & 0x3E0) | ((p >> 9) & 0x7C00);
    }));
    if (c == g_r.cars.end())
        return nullptr;
    c->second.lastUse = g_r.number;
    return &c->second;
}

// The readback rectangles in targets drawn this frame: copied out of the target (one sample per GS
// pixel is used later), into a readback buffer of this frame's slot
// A frame closed for a readback (sync) copies its targets whether or not it drew them: a buffer
// drawn a frame before its first readback had no copy yet (GT4's race-load car thumbnails: one
// car's came back as stale bytes, a clipped car in the results table).
void StartReadbacks(ID3D12GraphicsCommandList* list, const hal::GsFrame& f)
{
    const bool sync = f.sync != 0;
    const UINT s = Scale(), sy = ScaleY();
    for (const hal::GsReadbackRect& r : hal::GsReadbackRects())
    {
        if ((r.psm != 0 && r.psm != 1 && r.psm != 2 && r.psm != 0x0A) || r.w == 0 || r.h == 0 || r.x + r.w > kTargetW || r.y + r.h > kTargetH ||
            (!sync && std::find(g_r.drawn.begin(), g_r.drawn.end(), r.bp) == g_r.drawn.end()))
            continue;
        auto it = g_r.targets.find(r.bp);
        if (it == g_r.targets.end())
            continue;
        auto& slot = g_r.readbacks[g_r.frame];
        auto rb = std::find_if(slot.begin(), slot.end(), [&](const Renderer::Readback& b) { return b.r == r; });
        if (rb == slot.end())
        {
            slot.emplace_back();
            rb = slot.end() - 1;
            rb->r = r;
        }
        // Above scale 1 the GS pixels are picked out on the GPU and only they come back: copied at
        // the render scale, the two 640x224 display fields mirrored every picture were 5 MB each
        // at scale 3, ~0.75 ms a picture of the GPU's time in a race. GT4_READBACK_FULL=1: as before.
        static const bool full = getenv("GT4_READBACK_FULL") != nullptr;
        const bool pick = !full && g_r.psoPick && (s > 1 || sy > 1);
        const UINT bs = pick ? 1 : s, bsy = pick ? 1 : sy;
        const UINT w = r.w * bs, h = r.h * bsy, pitch = (w * 4 + 255) & ~255u;
        if (!rb->buf || rb->pitch != pitch || rb->s != bs || rb->sy != bsy)
        {
            D3D12_HEAP_PROPERTIES hp{ D3D12_HEAP_TYPE_READBACK };
            D3D12_RESOURCE_DESC rd{};
            rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            rd.Width = UINT64(pitch) * h;
            rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1;
            rd.SampleDesc.Count = 1;
            rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            rb->buf.Reset();
            g_r.device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&rb->buf));
            rb->pitch = pitch, rb->s = bs, rb->sy = bsy;
        }
        if (!rb->buf)
            continue;
        Target& t = it->second;
        GrowTarget(list, t, r.x + r.w, r.y + r.h);
        if (pick)
        {
            if (!rb->picked || rb->picked->GetDesc().Width != r.w || rb->picked->GetDesc().Height != r.h)
            {
                rb->picked = Texture2D(r.w, r.h, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE, nullptr);
                if (!rb->picked)
                    continue;
                if (!rb->pickedRtv)
                    rb->pickedRtv = AllocRtv();
                g_r.device->CreateRenderTargetView(rb->picked.Get(), nullptr, Rtv(rb->pickedRtv));
            }
            Transition(list, t, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            D3D12_RESOURCE_BARRIER b{};
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition.pResource = rb->picked.Get();
            b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
            b.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
            NoteBarrier(), list->ResourceBarrier(1, &b);
            const D3D12_CPU_DESCRIPTOR_HANDLE rtv = Rtv(rb->pickedRtv);
            list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
            const D3D12_VIEWPORT vp{ 0, 0, float(r.w), float(r.h), 0, 1 };
            const D3D12_RECT rect{ 0, 0, LONG(r.w), LONG(r.h) };
            list->RSSetViewports(1, &vp);
            list->RSSetScissorRects(1, &rect);
            list->SetPipelineState(g_r.psoPick.Get());
            list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            const float m0[4] = { float(s), float(sy), float(r.x * s), float(r.y * sy) };
            list->SetGraphicsRoot32BitConstants(0, 4, m0, 8); // (cbuffer C's m0)
            list->SetGraphicsRootDescriptorTable(1, SrvGpu(t.srv));
            g_cnt.worked = true, g_cnt.draws++, PresenterDraw(list, __LINE__, 3);
            std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
            NoteBarrier(), list->ResourceBarrier(1, &b);
            D3D12_TEXTURE_COPY_LOCATION dst{ rb->buf.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT }, src{ rb->picked.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
            dst.PlacedFootprint.Footprint = { DXGI_FORMAT_R8G8B8A8_UNORM, w, h, 1, pitch };
            src.SubresourceIndex = 0;
            g_cnt.worked = true, g_cnt.copies++, list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        }
        else
        {
            Transition(list, t, D3D12_RESOURCE_STATE_COPY_SOURCE);
            D3D12_TEXTURE_COPY_LOCATION dst{ rb->buf.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT }, src{ t.tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
            dst.PlacedFootprint.Footprint = { DXGI_FORMAT_R8G8B8A8_UNORM, w, h, 1, pitch };
            src.SubresourceIndex = 0;
            const D3D12_BOX box{ r.x * s, r.y * sy, 0, r.x * s + w, r.y * sy + h, 1 };
            g_cnt.worked = true, g_cnt.copies++, list->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
        }
        if (sync && r == f.syncRect && r.Car() && SharpHud())
            if (ComPtr<ID3D12Resource> car = Texture2D(r.w * s, r.h * sy, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, nullptr))
            {
                Transition(list, t, D3D12_RESOURCE_STATE_COPY_SOURCE);
                D3D12_TEXTURE_COPY_LOCATION dst{ car.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX }, src{ t.tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
                dst.SubresourceIndex = src.SubresourceIndex = 0;
                const D3D12_BOX box{ r.x * s, r.y * sy, 0, (r.x + r.w) * s, (r.y + r.h) * sy, 1 };
                g_cnt.worked = true, g_cnt.copies++, list->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
                D3D12_RESOURCE_BARRIER b{};
                b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                b.Transition = { car.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE };
                NoteBarrier(), list->ResourceBarrier(1, &b);
                rb->car = std::move(car);
            }
        Transition(list, t, D3D12_RESOURCE_STATE_RENDER_TARGET);
        rb->pending = true;
    }
}

// This slot's readbacks, from kFrames frames ago: to GS pixels (the target holds alpha 0x80 as
// 1.0, so alpha comes back as 0..0x80) for the GS back end
void FinishReadbacks()
{
    for (Renderer::Readback& rb : g_r.readbacks[g_r.frame])
    {
        if (!rb.pending)
            continue;
        rb.pending = false;
        void* m = nullptr;
        const D3D12_RANGE range{ 0, SIZE_T(rb.pitch) * rb.r.h * rb.sy };
        if (FAILED(rb.buf->Map(0, &range, &m)))
            continue;
        // the target's alpha byte (0x80 = 1.0 stored as 255) back to GS units: (A * 128 + 127) / 255
        static const struct AlphaLut
        {
            uint32_t a[256];
            AlphaLut() { for (uint32_t i = 0; i < 256; i++) a[i] = ((i * 128 + 127) / 255) << 24; }
        } lut;
        std::vector<uint32_t>& px = rb.px; // (every pixel is written below)
        if (px.size() != size_t(rb.r.w) * rb.r.h)
            px.resize(size_t(rb.r.w) * rb.r.h);
        const uint8_t* base = static_cast<const uint8_t*>(m);
        const size_t rowStep = size_t(rb.sy) * rb.pitch, colStep = size_t(rb.s) * 4;
        uint32_t* o = px.data();
        if (rb.r.psm == 2 || rb.r.psm == 0x0A) // PSMCT16(S): 5:5:5:1, the alpha bit set where A is 0x80 (stored 255) or more
            for (uint32_t y = 0; y < rb.r.h; y++)
                for (const uint8_t *c = base + y * rowStep, *e = c + rb.r.w * colStep; c != e; c += colStep)
                {
                    uint32_t v;
                    memcpy(&v, c, 4);
                    *o++ = ((v & 0xF8) >> 3) | ((v & 0xF800) >> 6) | ((v & 0xF80000) >> 9) | uint32_t((v >> 24) == 255) << 15;
                }
        else
            for (uint32_t y = 0; y < rb.r.h; y++)
                for (const uint8_t *c = base + y * rowStep, *e = c + rb.r.w * colStep; c != e; c += colStep)
                {
                    uint32_t v;
                    memcpy(&v, c, 4);
                    *o++ = (v & 0xFFFFFF) | lut.a[v >> 24];
                }
        const D3D12_RANGE none{ 0, 0 };
        rb.buf->Unmap(0, &none);
        if (rb.car)
            KeepCar(rb);
        hal::GsReadbackDrawn(rb.r, px);
    }
}

// A frame the GS back end closed early for a readback of what it drew (hal::GsFrame::sync): its
// readbacks are handed over now, not kFrames frames later
// GT4_SHOT_SEQ's copies: each mapped once the GPU is past its frame, then written on a thread
struct SeqShot
{
    ComPtr<ID3D12Resource> rb;
    uint64_t fence;
    UINT w, h, pitch;
    int index;
    double when;
    unsigned frame;
    bool between; // an in-between picture
    unsigned fbp, why, merged; // DISPFB's FBP (and DBY << 16), the frame's close (hal::GsClose), frames merged into it
    int video = 0; // GT4_VIDEO: 1 a picture of the race video, 2 the first of a new race's video
};

// GT4_VIDEO=fps[,crf]: every race picture (the high frame rate loop's, replays too) goes in order
// through a pipe to ffmpeg (on PATH, or GT4_FFMPEG), one race_<k>.mp4 per race (a new file after 2 s
// without race pictures). Every picture is a fixed share of a step with GT4_HFR_PICTURES=n fixed,
// so fps = 60 * n plays the race at its own speed. A test aid for hidden AI races: the game waits
// for the writer rather than drop pictures.
struct VideoJob { int video; UINT w, h; std::vector<uint8_t> rgba; };
struct
{
    std::mutex m;
    std::condition_variable cv, room;
    std::vector<VideoJob> queue;
    bool started = false;
    int fps = 0, crf = 18;
} g_video;
int VideoFps()
{
    static const int fps = [] {
        const char* e = getenv("GT4_VIDEO");
        if (!e)
            return 0;
        g_video.crf = strchr(e, ',') ? atoi(strchr(e, ',') + 1) : 18;
        return g_video.fps = std::clamp(atoi(e), 1, 1000);
    }();
    return fps;
}
void VideoWriter()
{
    HANDLE in = nullptr, proc = nullptr;
    UINT w = 0, h = 0;
    int file = 0;
    uint64_t pictures = 0;
    const auto close = [&] {
        if (!in)
            return;
        CloseHandle(in), in = nullptr;
        WaitForSingleObject(proc, 60000), CloseHandle(proc), proc = nullptr;
        Log("gs renderer: GT4_VIDEO: race_%03d.mp4 done, %llu pictures", file - 1, (unsigned long long)pictures);
    };
    for (;;)
    {
        VideoJob job;
        {
            std::unique_lock lock(g_video.m);
            g_video.cv.wait_for(lock, std::chrono::seconds(2), [] { return !g_video.queue.empty(); });
            if (g_video.queue.empty())
            {
                lock.unlock();
                close(); // (no race pictures for 2 s: the file is finished)
                continue;
            }
            job = std::move(g_video.queue.front());
            g_video.queue.erase(g_video.queue.begin());
        }
        g_video.room.notify_all();
        if (job.video == 2 || job.w != w || job.h != h)
            close();
        if (!in)
        {
            SECURITY_ATTRIBUTES sa{ sizeof sa, nullptr, TRUE };
            HANDLE rd = nullptr, wr = nullptr;
            if (!CreatePipe(&rd, &wr, &sa, 1 << 22))
                continue;
            SetHandleInformation(wr, HANDLE_FLAG_INHERIT, 0);
            const char* ff = getenv("GT4_FFMPEG");
            char cmd[1024];
            snprintf(cmd, sizeof cmd,
                     "\"%s\" -y -loglevel error -f rawvideo -pix_fmt rgba -s %ux%u -r %d -i - -c:v libx264 -preset veryfast -crf %d -pix_fmt yuv420p race_%03d.mp4",
                     ff ? ff : "ffmpeg", job.w, job.h, g_video.fps, g_video.crf, file);
            STARTUPINFOA si{ sizeof si };
            si.dwFlags = STARTF_USESTDHANDLES;
            si.hStdInput = rd;
            si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE), si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
            PROCESS_INFORMATION pi{};
            if (!CreateProcessA(nullptr, cmd, nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
            {
                Log("gs renderer: GT4_VIDEO: could not start ffmpeg (%lu): %s", GetLastError(), cmd);
                CloseHandle(rd), CloseHandle(wr);
                continue;
            }
            CloseHandle(rd), CloseHandle(pi.hThread);
            in = wr, proc = pi.hProcess, w = job.w, h = job.h, pictures = 0;
            Log("gs renderer: GT4_VIDEO: race_%03d.mp4 (%ux%u, %d fps)", file, w, h, g_video.fps);
            file++;
        }
        DWORD done = 0;
        if (!WriteFile(in, job.rgba.data(), DWORD(job.rgba.size()), &done, nullptr) || done != job.rgba.size())
        {
            Log("gs renderer: GT4_VIDEO: ffmpeg stopped taking pictures");
            CloseHandle(in), in = nullptr, CloseHandle(proc), proc = nullptr;
        }
        pictures++;
    }
}
struct
{
    std::vector<SeqShot> pending;
    std::mutex m;
    std::condition_variable cv;
    std::vector<std::pair<SeqShot, std::vector<uint8_t>>> ready;
    bool started = false;
    int left = 0; // pictures still to copy (DrawPicture's count, for SeqBusy)
} g_seq;
// a capture running, or its pictures still being written: the pictures' costs are not their own
// then (a readback each, the PNG writer's CPU), so the in-between controller keeps the last
bool SeqBusy()
{
    std::lock_guard lock(g_seq.m);
    return g_seq.left > 0 || !g_seq.pending.empty() || !g_seq.ready.empty();
}
// GT4_REPLAY=1: every shown picture also goes small (kReplayW x kReplayH) into a ring of the last
// kReplaySlots on the GPU, and F9 writes those out (seq_<k>.png, oldest first): the seconds
// before the key, caught without the readbacks a capture makes, which change the pictures' timing
// (a flash seen on the user's PC never showed in a capture)
constexpr UINT kReplayW = 256, kReplayH = 144, kReplayCols = 64, kReplaySlots = 4096;
struct ReplayMeta { double when; unsigned frame; bool between; unsigned fbp, why, merged; };
struct
{
    ComPtr<ID3D12Resource> tex; // kReplayCols x (kReplaySlots / kReplayCols) slots
    UINT rtv = 0;
    uint64_t count = 0;                 // pictures kept
    uint64_t drainAt = 0, drainEnd = 0; // F9: the ones still to write (none: drainAt == drainEnd)
    std::vector<ReplayMeta> meta;
    int dumps = 0; // written so far (each one's pictures numbered from dumps * 10000)
    // GT4_REPLAY_AUTO=s: also written s seconds after a screen comes up from a loading screen
    // (a frame of 300+ primitives after 10+ of 64 or fewer), at most 6 times: the user's own
    // session catches a menu's entry without a key press
    unsigned smallRun = 0;
    int autoLeft = 6;
    uint64_t allEnd = 0; // GT4_REPLAY_ALL: pictures written so far (every one, in runs of 2048)
    std::chrono::steady_clock::time_point autoDue{};
} g_replay;
bool ReplayOn()
{
    static const bool on = getenv("GT4_REPLAY") != nullptr;
    return on;
}

void SeqCollect()
{
    if (g_seq.pending.empty())
        return;
    for (SeqShot& s : g_seq.pending)
        if (!s.fence)
            s.fence = PresenterLastFence();
    for (size_t k = 0; k < g_seq.pending.size();)
    {
        SeqShot& s = g_seq.pending[k];
        if (!PresenterFenceDone(s.fence))
        {
            k++;
            continue;
        }
        std::vector<uint8_t> rgba(size_t(s.w) * s.h * 4);
        void* m = nullptr;
        const D3D12_RANGE range{ 0, SIZE_T(s.pitch) * s.h };
        if (SUCCEEDED(s.rb->Map(0, &range, &m)))
        {
            for (UINT y = 0; y < s.h; y++)
                memcpy(&rgba[size_t(y) * s.w * 4], static_cast<uint8_t*>(m) + size_t(y) * s.pitch, size_t(s.w) * 4);
            s.rb->Unmap(0, nullptr);
            for (size_t i = 3; i < rgba.size(); i += 4)
                rgba[i] = 255;
        }
        s.rb.Reset();
        if (s.video)
        {
            std::unique_lock lock(g_video.m);
            if (!g_video.started)
                g_video.started = true, std::thread(VideoWriter).detach();
            g_video.room.wait(lock, [] { return g_video.queue.size() < 32; }); // (the writer behind: wait)
            g_video.queue.push_back({ s.video, s.w, s.h, std::move(rgba) });
            lock.unlock();
            g_video.cv.notify_one();
            g_seq.pending.erase(g_seq.pending.begin() + k);
            continue;
        }
        {
            std::lock_guard lock(g_seq.m);
            g_seq.ready.emplace_back(std::move(s), std::move(rgba));
            if (!g_seq.started)
            {
                g_seq.started = true;
                for (int w = 0; w < 4; w++) // (PNG writing is slower than the pictures come)
                std::thread([] {
                    for (;;)
                    {
                        std::unique_lock lock(g_seq.m);
                        g_seq.cv.wait(lock, [] { return !g_seq.ready.empty(); });
                        auto job = std::move(g_seq.ready.front());
                        g_seq.ready.erase(g_seq.ready.begin());
                        lock.unlock();
                        char name[64];
                        snprintf(name, sizeof name, "seq_%03d.png", job.first.index);
                        bool ok = false;
                        try
                        {
                            ok = WritePng(name, job.first.w, job.first.h, job.second);
                        }
                        catch (...) // (out of memory: say so and go on)
                        {
                        }
                        Log("gs renderer: wrote %s%s, frame %u at %.4f s%s, fbp %X close %u merged %u", name, ok ? "" : " FAILED", job.first.frame, job.first.when, job.first.between ? " (in between)" : "",
                            job.first.fbp, job.first.why, job.first.merged);
                    }
                }).detach();
            }
        }
        g_seq.cv.notify_one();
        g_seq.pending.erase(g_seq.pending.begin() + k);
    }
}

void SyncReadbacksDone(const hal::GsFrame& f)
{
    if (!f.sync)
        return;
    PresenterWaitIdle();
    FinishReadbacks();
    hal::GsSyncDone(f.sync);
}


void DrawPicture(const hal::GsFrame& f, bool have, bool shadow, uint64_t displayFb);

// Ultrawide (src/hal/ultrawide.h): a race picture whose projection was widened is shown across the whole
// window, so what is drawn over the world in the shown buffer (the HUD, the pause menu, messages) is
// squeezed back by the same factor into the middle 16:9. Left as they are: the world's own buffers, the
// passes that read a frame buffer back (the composite of the world into the shown buffer, the colour
// passes' tiles), 3D drawn there (light flares: a perspective Q) and anything across the whole width (a
// fade, a clear, a vignette: a primitive, or a VU1 batch as a whole). A small buffer the HUD is put together
// in first (the tyre display's) is HUD too: only plain sprites were drawn into it.
void UltrawideHud(hal::GsFrame& f)
{
    float k = 1.0f;
    g_r.wide = UltrawidePicture(k);
    if (!g_r.wide)
        return;
    const uint32_t fbp = uint32_t(f.displayFb & 0x1FF) * 32;
    const uint64_t display = f.display;
    const uint32_t magh = uint32_t((display >> 23) & 0xF) + 1, dw = uint32_t((display >> 32) & 0xFFF) + 1;
    float w = float(dw) / float(magh);
    if (w < 64 || w > 1024)
        w = 640;
    const float x0 = float((f.displayFb >> 32) & 0x7FF), c = x0 + w * 0.5f;
    // a VU1 batch's extent as a whole: an overlay over the whole screen made of many pieces (the menus'
    // and replays' vignette, a ring of triangles reaching past every edge) stays as wide as the window
    static std::unordered_map<uint64_t, std::pair<float, float>> extent;
    extent.clear();
    for (const hal::GsPrim& p : f.prims)
        if (p.batch && uint32_t(p.frame & 0x1FF) * 32 == fbp)
        {
            auto [it, fresh] = extent.try_emplace(p.batch, p.v[0].x, p.v[0].x);
            for (int n = 0; n < p.count; n++)
                it->second.first = std::min(it->second.first, p.v[n].x), it->second.second = std::max(it->second.second, p.v[n].x);
        }
    // a fill of the whole screen (a replay's fade) is sprites side by side, 64 pixels wide each: the
    // last of those that together reach from edge to edge
    size_t across = 0;
    uint8_t drawn[512]{}; // by FBP, what this frame has drawn there so far: 1 sprites of the game's own textures, 2 anything else
    const auto fill = [&](const hal::GsPrim& p) {
        return p.type == 6 && p.count == 2 && !((p.prim >> 4) & 1) && uint32_t(p.frame & 0x1FF) * 32 == fbp;
    };
    for (size_t i = 0; i < f.prims.size(); i++)
    {
        hal::GsPrim& p = f.prims[i];
        const uint32_t into = uint32_t(p.frame & 0x1FF);
        if (into * 32 != fbp)
        {
            drawn[into] |= p.type == 6 && p.fbTex < 0 && !p.Mem() ? 1 : 2;
            continue;
        }
        if ((p.fbTex >= 0 && drawn[(uint32_t(p.fbTex) / 32) & 0x1FF] != 1) || p.Mem() || p.count < 1)
            continue;
        if (i >= across && fill(p) && p.v[0].x <= x0 + 1)
        {
            size_t e = i + 1;
            while (e < f.prims.size() && fill(f.prims[e]) && std::abs(f.prims[e].v[0].x - f.prims[e - 1].v[1].x) < 1 && f.prims[e].v[0].y == p.v[0].y && f.prims[e].v[1].y == p.v[1].y)
                e++;
            if (f.prims[e - 1].v[1].x >= x0 + w - 1)
                across = e;
        }
        if (i < across)
            continue;
        if (p.batch)
            if (const auto& e = extent[p.batch]; e.first <= x0 + 1 && e.second >= x0 + w - 1)
                continue;
        // (wheel dust and smoke, drawn here after the composite at Q 1: tested against the world's depth,
        // which nothing 2D is)
        if (((p.test >> 16) & 1) && ((p.test >> 17) & 3) >= 2)
            continue;
        // 2D: UV addressing, or Q 1 at every vertex (the world's light flares, drawn here after the
        // composite, carry their perspective Q even untextured)
        float lo = p.v[0].x, hi = p.v[0].x;
        bool perspective = false;
        for (int n = 0; n < p.count; n++)
            lo = std::min(lo, p.v[n].x), hi = std::max(hi, p.v[n].x), perspective = perspective || p.v[n].q != 1.0f;
        if ((perspective && !((p.prim >> 8) & 1)) || (lo <= x0 + 1 && hi >= x0 + w - 1))
            continue;
        for (int n = 0; n < p.count; n++)
            p.v[n].x = c + (p.v[n].x - c) * k;
    }
}
// Triple screen (src/hal/triple.h): each race pass is a frame of its own, tagged with its screen. Its
// picture goes into that screen's third of a wide picture (g_tri), presented once the right screen's is
// in. The side screens get no HUD: what UltrawideHud would squeeze (2D drawn over the world in the shown
// buffer) is left out of their frames.
struct TripleState
{
    ComPtr<ID3D12Resource> tex; // the window's picture, a third per screen
    UINT rtv = 0, srv = 0, w = 0, h = 0;
    int view = -1;              // the screen of the last frame taken (-1: not a triple screen pass)
    bool untagged = false;      // this frame is not a view's, while the views show: drawn, not shown
    int otherRun = 0;           // frames in a row since the last view's that drew something (not a view's)
    // A frame closed between two views' (a readback's: the game reading GS memory) takes the first part
    // of the next view's drawing with it; what is left of that view's frame (a third of its primitives)
    // made a wrong picture in its place. That view keeps its last picture for the step instead.
    bool split = false;
    int64_t at = 0;             // when the last screen's frame was taken (steady_clock ns)
} g_tri;
// GT4_SPLIT_KEEP=1: a view's frame after one closed between views keeps its last picture (A/B; the
// frame between is drawn as ever, so the view's picture is whole without it)
bool SplitKeeps() { static const bool on = getenv("GT4_SPLIT_KEEP") != nullptr; return on; }
int g_drawView = -1; // the triple screen / VR view the picture being drawn is (-1: none)
// Each view's own copy of the frame buffers the game reads back as last picture's (GT4's crash and
// speed blur blends the last picture into the new one): with several views the buffer holds the
// last pass's picture, another view's, and each screen showed the others' pictures blended in. Such
// buffers are learnt when a view reads one another view drew (g_viewFeedback, with the picture that
// last did), and copied for the view at the end of each of its pictures (ViewHistoryKeep).
std::map<uint64_t, Target> g_viewHist;           // view << 32 | FBP
std::map<uint32_t, uint64_t> g_viewFeedback;     // FBP -> the last picture that read it
bool g_triSkipSlot = false; // this view's frame was split (TripleState::split): its slot keeps its last picture
// VR (src/host/xr.h): the images the headset thread reads, a few of each so the next frame's drawing
// waits for no read (they go on the same queue, in order)
struct VrImage
{
    ComPtr<ID3D12Resource> tex;
    UINT rtv = 0, w = 0, h = 0;
};
constexpr int kVrRing = 3;
VrImage g_vrPair[kVrRing], g_vrFlat[kVrRing];
int g_vrPairCur = 0, g_vrFlatCur = 0;
OverlayPicture g_vrHudPage; // VR's F7 HUD adjust mode's panel (VrHudAdjustOpen), drawn into each eye
float g_vrHudPageKey = 0;
bool g_vrPairBad = false; // an eye of the pair being drawn was left out (a split frame)
int64_t TriNow() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
// the window shows the views' wide picture: from the first view's frame until the game draws something
// else for a while (20 frames that drew and were no view's: a menu). A stall that draws nothing (the race
// streaming its scenery) keeps it: it timed out after 100 ms before, and the GS buffer shown instead, one
// pass's world without the HUD, flashed up in the middle.
// VR stereo: the game draws its HUD over each eye's picture as over a flat screen, so it filled each eye's
// whole field of view, and with the headset's lopsided eye fields (each narrower towards the nose) the same
// pixel points a different way in each eye: the eyes converged on it as on something a hand's width away.
// The HUD (what UltrawideHud squeezes: 2D in the shown buffer) is put on a panel locked to the head
// instead, vr_hud_distance in front and vr_hud_size degrees wide, and drawn into each eye as that eye sees it.
void VrHud(hal::GsFrame& f, int eye)
{
    XrEyePoses ps;
    if (eye < 0 || eye > 1 || !XrPoses(f.pose, ps))
        return;
    const float tl = tanf(ps.fov[eye][0]), tr = tanf(ps.fov[eye][1]), tu = tanf(ps.fov[eye][2]), td = tanf(ps.fov[eye][3]);
    if (tr <= tl || tu <= td)
        return;
    const float dx = ps.position[1][0] - ps.position[0][0], dy = ps.position[1][1] - ps.position[0][1], dz = ps.position[1][2] - ps.position[0][2];
    const float ipd = std::clamp(sqrtf(dx * dx + dy * dy + dz * dz), 0.0f, 0.1f);
    const VrSettings& vs = GetSettings().vr;
    const float D = vs.hudDistance, ex = (eye ? 0.5f : -0.5f) * ipd;
    const float hx = tanf(vs.hudFov * 0.5f * 3.14159265f / 180.0f), hy = hx / (MultiviewGameWide() ? 16.0f / 9.0f : 4.0f / 3.0f);
    const uint32_t fbp = uint32_t(f.displayFb & 0x1FF) * 32;
    const uint64_t display = f.display;
    const uint32_t magh = uint32_t((display >> 23) & 0xF) + 1, magv = uint32_t((display >> 27) & 3) + 1;
    float w = float(uint32_t((display >> 32) & 0xFFF) + 1) / float(magh), h = float(uint32_t((display >> 44) & 0x7FF) + 1) / float(magv);
    if (w < 64 || w > 1024)
        w = 640;
    if ((f.smode2 & 3) == 3)
        h *= 0.5f;
    if (h < 64 || h > 1024)
        h = 448;
    const float x0 = float((f.displayFb >> 32) & 0x7FF), y0 = float((f.displayFb >> 43) & 0x7FF);
    const float cx = x0 + w * 0.5f, cy = y0 + h * 0.5f;
    static std::unordered_map<uint64_t, std::pair<float, float>> extent;
    extent.clear();
    for (const hal::GsPrim& p : f.prims)
        if (p.batch && uint32_t(p.frame & 0x1FF) * 32 == fbp)
        {
            auto [it, fresh] = extent.try_emplace(p.batch, p.v[0].x, p.v[0].x);
            for (int n = 0; n < p.count; n++)
                it->second.first = std::min(it->second.first, p.v[n].x), it->second.second = std::max(it->second.second, p.v[n].x);
        }
    uint8_t drawn[512]{}; // (as UltrawideHud's: a small buffer of plain sprites, the tyre display's, is HUD too)
    for (hal::GsPrim& p : f.prims)
    {
        const uint32_t into = uint32_t(p.frame & 0x1FF);
        if (into * 32 != fbp)
        {
            drawn[into] |= p.type == 6 && p.fbTex < 0 && !p.Mem() ? 1 : 2;
            continue;
        }
        if ((p.fbTex >= 0 && drawn[(uint32_t(p.fbTex) / 32) & 0x1FF] != 1) || p.Mem() || p.count < 1)
            continue;
        if (p.batch)
            if (const auto& e = extent[p.batch]; e.first <= x0 + 1 && e.second >= x0 + w - 1)
                continue;
        float lo = p.v[0].x, hi = p.v[0].x;
        bool perspective = false;
        for (int n = 0; n < p.count; n++)
            lo = std::min(lo, p.v[n].x), hi = std::max(hi, p.v[n].x), perspective = perspective || p.v[n].q != 1.0f;
        if ((perspective && !((p.prim >> 8) & 1)) || (lo <= x0 + 1 && hi >= x0 + w - 1))
            continue;
        // the interlaced field's quarter-line nudge (taken out again when drawn: DrawPicture's dy) is taken
        // out before the panel's scaling and put back after, or a part of it was left: the HUD shook up and
        // down a fraction of a line every frame
        const float fd = (f.smode2 & 3) == 3 ? (float((p.xyoffset >> 32) & 0xF) - 8.0f) / 16.0f : 0.0f;
        for (int n = 0; n < p.count; n++)
        {
            // the panel's point (head space, y up), seen from this eye: its tangents, then the eye image's NDC
            const float u = (p.v[n].x - cx) / (w * 0.5f), v = (p.v[n].y + fd - cy) / (h * 0.5f);
            const float tx = (u * hx * D - ex) / D, ty = -v * hy;
            const float nx = (2 * tx - (tr + tl)) / (tr - tl), ny = (2 * ty - (tu + td)) / (tu - td);
            p.v[n].x = cx + nx * w * 0.5f, p.v[n].y = cy - ny * h * 0.5f - fd;
        }
        // what it is cut to moves with it (the position's numeral rolls inside a window of its own); a cut at
        // the picture's own edge stays there
        const auto px = [&](float x) { return cx + (2 * (((x - cx) / (w * 0.5f) * hx * D - ex) / D) - (tr + tl)) / (tr - tl) * w * 0.5f; };
        const auto py = [&](float y) { return cy - (2 * (-(y - cy) / (h * 0.5f) * hy) - (tu + td)) / (tu - td) * h * 0.5f; };
        float c[4] = { float(p.scissor & 0x7FF), float((p.scissor >> 16) & 0x7FF) + 1, float((p.scissor >> 32) & 0x7FF), float((p.scissor >> 48) & 0x7FF) + 1 };
        if (c[0] > x0)
            c[0] = floorf(px(c[0]));
        if (c[1] < x0 + w)
            c[1] = ceilf(px(c[1]));
        if (c[2] > y0)
            c[2] = floorf(py(c[2]));
        if (c[3] < y0 + h)
            c[3] = ceilf(py(c[3]));
        const auto bits = [](float v) { return uint64_t(std::clamp(v, 0.0f, 2047.0f)); };
        p.scissor = bits(c[0]) | bits(c[1] - 1) << 16 | bits(c[2]) << 32 | bits(c[3] - 1) << 48;
    }
}
bool TripleShowing() { return MultiviewCount() > 1 && g_tri.at && g_tri.otherRun < 20; }
void TripleHud(hal::GsFrame& f)
{
    const uint32_t fbp = uint32_t(f.displayFb & 0x1FF) * 32;
    const uint64_t display = f.display;
    const uint32_t magh = uint32_t((display >> 23) & 0xF) + 1, dw = uint32_t((display >> 32) & 0xFFF) + 1;
    float w = float(dw) / float(magh);
    if (w < 64 || w > 1024)
        w = 640;
    const float x0 = float((f.displayFb >> 32) & 0x7FF);
    size_t dropped = 0;
    uint8_t drawn[512]{}; // (as UltrawideHud's: a small buffer of plain sprites, the tyre display's, is HUD too)
    std::erase_if(f.prims, [&](const hal::GsPrim& p) {
        const uint32_t into = uint32_t(p.frame & 0x1FF);
        if (into * 32 != fbp)
        {
            drawn[into] |= p.type == 6 && p.fbTex < 0 && !p.Mem() ? 1 : 2;
            return false;
        }
        if ((p.fbTex >= 0 && drawn[(uint32_t(p.fbTex) / 32) & 0x1FF] != 1) || p.Mem() || p.count < 1)
            return false;
        float lo = p.v[0].x, hi = p.v[0].x;
        bool perspective = false;
        for (int n = 0; n < p.count; n++)
            lo = std::min(lo, p.v[n].x), hi = std::max(hi, p.v[n].x), perspective = perspective || p.v[n].q != 1.0f;
        if ((perspective && !((p.prim >> 8) & 1)) || (lo <= x0 + 1 && hi >= x0 + w - 1))
            return false;
        dropped++;
        return true;
    });
    static int told = 0;
    if (told < 2 && dropped)
        told++, Log("triple: side screen frame: %zu HUD primitives left out", dropped);
}
void NoteCost(std::chrono::steady_clock::duration d);
int InBetweenPlan(hal::GsFrame& f, std::chrono::steady_clock::time_point takenAt);
void InBetweenPictures(hal::GsFrame& f, bool after);
uint64_t InShownFb();
void KeepFrame(hal::GsFrame& f);
double InCostNs();

// A double-buffered game drawing into the buffer on screen: the frame shows that buffer as it was
// before (its snapshot). At the loading screen's hand-over to the race menu the loader draws its
// last picture into the back buffer and stops before its flip, and the race's first frame draws
// into the buffer still shown; this PC finishes that frame before the next VBLANK, and the track
// with no menu over it flashed for a frame. The PS2 takes longer than a frame over it, and its
// display had scanned the buffer out before the frame's drawing reached it. (A screen that keeps
// drawing into the shown buffer, single-buffered, flips no more: only its first frame waits.)
bool HoldsShown(const hal::GsFrame& f)
{
    static uint32_t lastFb = ~0u;
    static bool flipped = false;
    if (f.why != uint8_t(hal::GsClose::Vblank))
    {
        lastFb = ~0u, flipped = false;
        return false;
    }
    const uint32_t fb = uint32_t(f.displayFb & 0x1FF);
    if (f.merged != 1) // (frames merged into one, the renderer behind: the flips between them are not seen)
    {
        lastFb = fb, flipped = false;
        return false;
    }
    bool hold = false;
    if (flipped && fb == lastFb && f.display != 0)
        for (const hal::GsPrim& b : f.prims)
            if (uint32_t(b.frame & 0x1FF) == fb)
            {
                hold = true;
                break;
            }
    static const bool prof = getenv("GT4_PROF") != nullptr;
    if (hold && prof)
        Log("gs renderer: frame %u draws into the buffer it shows (%X) after a flip: shown as it was", unsigned(g_r.number), fb);
    flipped = fb != lastFb, lastFb = fb;
    return hold;
}
double InLagNs();

void GsRendererFrame()
{
    // (the first try says the renderer is coming, so the GS holds the boot's frames for it; one
    // failing and tried again each frame does not, or it would hold the game for good)
    if (!g_r.ready)
    {
        static bool tried = false;
        g_firstInit = !std::exchange(tried, true);
        AliveIfFirst();
        const bool up = Init();
        g_firstInit = false;
        if (!up)
            return;
    }
    hal::GsFrame f;
    struct Recycle { hal::GsFrame& f; ~Recycle() { hal::GsRecycle(f); } } recycle{ f };
    const bool have = hal::GsTakeFrame(f);
    if (have && MultiviewCount() > 1)
    {
        // (study) the order of the views' frames: anything but 0, 1, (2,) 0, ... unmerged is logged
        static int last = -1;
        static unsigned odd = 0, total = 0, merged = 0, untagged = 0;
        const int n = MultiviewCount();
        total++;
        merged += f.merged > 1;
        untagged += f.view < 0;
        const bool bad = f.view < 0 || f.merged > 1 || (last >= 0 && f.view != (last + 1) % n);
        static const bool trace = getenv("GT4_MV_TRACE") != nullptr;
        if (trace)
            Log("mvtrace: frame view %d merged %u why %u prims %zu fb %X", int(f.view), unsigned(f.merged), unsigned(f.why), f.prims.size(), unsigned(f.displayFb & 0x1FF));
        if (bad && odd++ < 40)
            Log("multiview: frame %u view %d after %d, merged %u, why %u, prims %zu, fb %X", unsigned(g_r.number), int(f.view), last, unsigned(f.merged), unsigned(f.why), f.prims.size(),
                unsigned(f.displayFb & 0x1FF));
        if (total % 1800 == 0)
            Log("multiview: %u frames, %u out of order or merged (%u merged, %u untagged)", total, odd, merged, untagged);
        last = f.view;
    }
    // A race step that drew no race world (no passes: the VBLANK closed its frame) while the views
    // show: its drawing goes into the GS targets as ever, but the window keeps the views' picture (shown
    // alone it flashed a single 16:9 picture between the wide ones)
    if (have)
        g_tri.otherRun = f.view >= 0 ? 0 : g_tri.otherRun + (f.prims.empty() ? 0 : 1);
    g_tri.untagged = have && f.view < 0 && TripleShowing();
    bool skipSlot = false;
    if (g_tri.untagged)
        g_tri.split = true;
    else if (have && f.view >= 0)
        skipSlot = std::exchange(g_tri.split, false) && SplitKeeps();
    if (have && !g_tri.untagged)
    {
        g_tri.view = f.view;
        if (g_tri.view >= 0)
        {
            g_tri.at = TriNow();
            if (TripleSideScreen(g_tri.view))
                TripleHud(f);
            else if (MultiviewVr())
                VrHud(f, g_tri.view);
        }
        UltrawideHud(f);
    }
    else if (!have && TripleShowing() && g_tri.view >= 0 && g_tri.view < MultiviewCount() - 1)
        return; // (no frame, and the step's other screens are still coming: the wide picture is not whole)
    static int64_t lastDone = 0; // (steady_clock ns: the renderer free again after its last frame)
    const bool wasIdle = have && f.vblankAt && int64_t(f.vblankAt) >= lastDone;
    struct Done { ~Done() { lastDone = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); } } done;
    const auto takenAt = std::chrono::steady_clock::now();
    // the high frame rate loop's half-frame picture comes in early: it is shown at its time
    if (have && f.presentAt)
    {
        const auto at = std::chrono::steady_clock::time_point(std::chrono::nanoseconds(f.presentAt));
        const auto now = std::chrono::steady_clock::now();
        if (at > now && at - now < std::chrono::milliseconds(20))
            PreciseSleepUntil(at, 300);
    }
    // The window is presented at the monitor's rate, the game finishes frames at the PS2's: with
    // no new frame, the picture shown last stays up.
    static uint64_t lastPmode, lastSmode2, lastDispFb, lastDisplay;
    if (have)
        lastPmode = f.pmode, lastSmode2 = f.smode2, lastDispFb = f.displayFb, lastDisplay = f.display;
    if (!have)
        f.pmode = lastPmode, f.smode2 = lastSmode2, f.displayFb = lastDispFb, f.display = lastDisplay;
    // (not for the views' frames, nor those between them, a readback's say: its hold showed the buffer's
    // last picture, another view's, in the next view's place)
    const bool hold = have && f.view < 0 && !g_tri.untagged && HoldsShown(f);
    // the pictures between the last frame and this one: before it, or after it on a
    // double-buffered screen (InBetweenPlan)
    const int plan = have && !hold && g_tri.view < 0 && !g_tri.untagged ? InBetweenPlan(f, takenAt) : 0;
    if (plan == 1)
        InBetweenPictures(f, false);
    const auto t0 = std::chrono::steady_clock::now();
    const int64_t paced0 = PresenterPacedNs();
    g_r.snapshot = plan == 2 || hold;
    g_r.snapGen++;
    if (have) // (a picture with no new frame goes on showing what the last one showed)
        g_r.heldGen = hold ? g_r.snapGen : 0;
    g_triSkipSlot = skipSlot;
    g_drawView = have && !g_tri.untagged && MultiviewCount() > 1 ? f.view : -1;
    DrawPicture(f, have, false, f.displayFb);
    g_drawView = -1;
    g_triSkipSlot = false;
    g_r.snapshot = false;
    if (have)
        NoteCost(std::chrono::steady_clock::now() - t0 - std::chrono::nanoseconds(PresenterPacedNs() - paced0));
    static const bool timing = getenv("GT4_INB_TIMING") != nullptr;
    if (timing && have && f.vblankAt)
    {
        const double vb = double(f.vblankAt);
        const auto ns = [](std::chrono::steady_clock::time_point t) { return double(std::chrono::duration_cast<std::chrono::nanoseconds>(t.time_since_epoch()).count()); };
        // the primitives by the buffer they draw into (FBP: count), and the buffer shown
        uint32_t fbps[6] = {}, counts[6] = {};
        for (const hal::GsPrim& b : f.prims)
            for (int k = 0; k < 6; k++)
                if (counts[k] == 0 || fbps[k] == uint32_t(b.frame & 0x1FF))
                {
                    fbps[k] = uint32_t(b.frame & 0x1FF), counts[k]++;
                    break;
                }
        char by[160] = "";
        for (int k = 0, o = 0; k < 6 && counts[k]; k++)
            o += snprintf(by + o, sizeof by - size_t(o), " %X:%u", fbps[k], counts[k]);
        Log("inbtime: frame %u own: taken %.2f drawn %.2f..%.2f ms after its VBLANK, merged %u, plan %d, idle %d, why %u, shows %X, draws%s", unsigned(g_r.number), (ns(takenAt) - vb) / 1e6, (ns(t0) - vb) / 1e6,
            (ns(std::chrono::steady_clock::now()) - vb) / 1e6, unsigned(f.merged), plan, int(wasIdle), unsigned(f.why), unsigned(f.displayFb & 0x1FF), by);
    }
    if (plan == 2)
    {
        InBetweenPictures(f, true);
        // a picture with no new frame shows the buffer those pictures went towards (this frame's,
        // shown next), not the one shown before them: that stepped back a frame (L's Home's menu
        // icons jumped back whenever a frame came late)
        lastDispFb = InShownFb();
    }
    // GT4_PROF: frames taken outside the race, the game frames merged into them (the renderer
    // fell behind: those were never shown), and how many had in-between pictures
    static const bool prof = getenv("GT4_PROF") != nullptr;
    if (prof && have && f.why == uint8_t(hal::GsClose::Vblank))
    {
        static unsigned taken = 0, lost = 0, planned = 0;
        static double lagSum = 0, idleLagSum = 0;
        static unsigned idle = 0;
        taken++, lost += f.merged > 1 ? f.merged - 1 : 0, planned += plan != 0;
        const double lag = double(std::chrono::duration_cast<std::chrono::nanoseconds>(takenAt.time_since_epoch()).count()) - double(f.vblankAt);
        lagSum += lag;
        if (wasIdle)
            idle++, idleLagSum += lag; // (the renderer was waiting for it: its own latency)
        if (taken == 300)
        {
            Log("menuframes: 300 taken, %u game frames merged away, %u with in-between pictures, a picture %.2f ms, arrival %.2f ms (%u waited for: %.2f ms)", lost, planned, InCostNs() / 1e6,
                lagSum / 300e6, idle, idle ? idleLagSum / idle / 1e6 : 0.0);
            taken = lost = planned = idle = 0, lagSum = idleLagSum = 0;
        }
    }
    if (have)
        KeepFrame(f); // for the next frame's in-between pictures
}

// A frame's picture: its primitives drawn into the targets (an in-between picture's into their
// copies: shadow), the shown buffer into the window, presented
void DrawPicture(const hal::GsFrame& f, bool have, bool shadow, uint64_t displayFb)
{
    static const double hitchMs = getenv("GT4_HITCH") ? atof(getenv("GT4_HITCH")) : 0.0;
    struct HitchLog
    {
        std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
        const hal::GsFrame& f;
        bool have, shadow;
        ~HitchLog()
        {
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            if (hitchMs > 0 && ms >= hitchMs)
                Log("hitch: picture %u took %.1f ms (%s, %zu prims): %u textures made (%u KB, %.1f ms: create %.1f, buffer %.1f, copy %.1f), %u PSOs, %u targets (%.1f ms of target work), %u self copies, %u released (%.1f ms)",
                    unsigned(g_r.number), ms, shadow ? "in between" : have ? "frame" : "redraw", f.prims.size(), g_hitch.textures, g_hitch.uploadKb, g_hitch.texMs, g_hitch.createMs, g_hitch.bufMs, g_hitch.copyMs,
                    g_hitch.psos, g_hitch.targets, g_hitch.targetMs, g_hitch.selfCopies, g_hitch.released, g_hitch.releaseMs);
            g_hitch = {};
        }
    } hitchLog{ std::chrono::steady_clock::now(), f, have, shadow };
    g_cnt.pictures++;
    // GT4_PROF: the GPU's time per picture, every 5 s
    if (static const bool prof = getenv("GT4_PROF") != nullptr; prof)
    {
        static auto next = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        if (const auto now = std::chrono::steady_clock::now(); now >= next)
        {
            next = now + std::chrono::seconds(5);
            double mean, mx, wait;
            unsigned n;
            if (PresenterGpuStats(mean, mx, wait, n))
                Log("gpu: %u pictures in 5 s, %.2f ms a picture on the GPU (at most %.2f), %.0f ms waiting for a buffer's last picture; a picture records %.0f draws, %.0f barriers (%.0f waits), %.0f copies",
                    n, mean, mx, wait, g_cnt.pictures ? double(g_cnt.draws) / g_cnt.pictures : 0.0, g_cnt.pictures ? double(g_cnt.barriers) / g_cnt.pictures : 0.0,
                    g_cnt.pictures ? double(g_cnt.syncs) / g_cnt.pictures : 0.0, g_cnt.pictures ? double(g_cnt.copies) / g_cnt.pictures : 0.0);
            PresenterGpuSectionsLog();
            PresenterPaceLog();
            if (g_cnt.pictures)
                for (int l = 0; l < 4096; l++)
                    if (g_barrierAt[l][0] >= g_cnt.pictures * 4)
                        Log("gpu:   barriers at line %d: %.1f a picture (%.1f waits)", l, double(g_barrierAt[l][0]) / g_cnt.pictures, double(g_barrierAt[l][1]) / g_cnt.pictures);
            memset(g_barrierAt, 0, sizeof g_barrierAt);
            g_cnt = {};
        }
    }
    D3D12_CPU_DESCRIPTOR_HANDLE back;
    ID3D12GraphicsCommandList* list = PresenterBeginFrame(back);
    if (!list)
    {
        if (have && f.sync && !shadow)
            hal::GsSyncDone(f.sync); // nothing drawn (minimised): the readback goes on without it
        return;
    }
    g_r.shadow = shadow;
    struct ShadowOff { ~ShadowOff() { g_r.shadow = false; } } shadowOff;
    g_r.frame = (g_r.frame + 1) % kFrames;
    // the slot's last picture done on the GPU before its uploads, upload ring and released resources go:
    // the back buffer's wait above covers that only when every picture is presented (triple screen
    // and VR hold most pictures back, PresenterHoldPresent, and those don't wait for theirs)
    if (!PresenterFenceDone(g_slotFence[g_r.frame]))
    {
        static unsigned early = 0;
        if (early++ < 5 || early % 1000 == 0)
            Log("gs renderer: frame slot %u came round before the GPU finished its last picture (%u times): waited", unsigned(g_r.frame), early);
    }
    PresenterWaitFence(g_slotFence[g_r.frame]);
    g_hitch.released += unsigned(g_r.uploads[g_r.frame].size());
    {
        const auto r0 = std::chrono::steady_clock::now();
        g_r.uploads[g_r.frame].clear();
        g_hitch.releaseMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - r0).count();
    }
    g_ring[g_r.frame].used = 0; // (the slot's last picture is done: the fence was waited for)
    MaybeSaveShaderCache();
    g_r.freeSrv.insert(g_r.freeSrv.end(), g_r.deadSrv[g_r.frame].begin(), g_r.deadSrv[g_r.frame].end());
    g_r.deadSrv[g_r.frame].clear();
    g_r.number++;
    GpuMark(0);
    TrimTextures();
    TrimTargets();
    PackUploads(list);
    PrepareTextures(f, list);
    FinishReadbacks();
    g_r.drawn.clear();
    ID3D12DescriptorHeap* heaps[] = { g_r.srvHeap.Get() };
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootSignature(g_r.root.Get());
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    Vertex* vb = g_r.vbMapped[g_r.frame];
    UINT used = 0;
    const UINT s = Scale(), sy = ScaleY();
    // GT4_INTERP_STATS=1: how many primitives have a partner in the previous frame by VU1 batch
    // identity (GsPrim::batch, vtx), and how far they moved (frame interpolation study)
    static const bool interpStats = getenv("GT4_INTERP_STATS") != nullptr;
    if (have && interpStats && !shadow)
    {
        // fixed tables in the image, cleared by generation: a heap churn of maps per frame ran the
        // 32-bit address space out of big blocks at the car thumbnails (bad_alloc elsewhere)
        struct Pos { uint64_t key; float x, y; uint32_t gen; uint32_t pad; };
        struct Bat { uint64_t key; uint32_t vtx; uint32_t gen; };
        constexpr uint32_t kPos = 1u << 19, kBat = 1u << 16;
        static Pos pos[2][kPos];
        static Bat bat[2][kBat];
        static uint32_t gen = 0; // tables[gen & 1] are the current frame, stamped gen + 1
        static float moves[100000];
        static uint32_t nMoves = 0;
        static uint64_t tot = 0, vu1 = 0, paired = 0, frames = 0, batchKnown = 0, batchKnownSame = 0;
        Pos* cp = pos[gen & 1]; Pos* pp = pos[(gen + 1) & 1];
        Bat* cb = bat[gen & 1]; Bat* pb = bat[(gen + 1) & 1];
        const uint32_t cg = gen + 1, pg = gen; // pg 0 never matches: the tables start at gen 0
        const auto slot = [](uint64_t k, uint32_t mask) { return uint32_t((k * 0x9E3779B97F4A7C15ull) >> 40) & mask; };
        const auto batFind = [&](Bat* t, uint32_t g, uint64_t k, bool add) -> Bat* {
            for (uint32_t i = slot(k, kBat - 1), n = 0; n < kBat; i = (i + 1) & (kBat - 1), n++)
            {
                if (t[i].gen != g) { if (!add) return nullptr; t[i] = { k, 0, g }; return &t[i]; }
                if (t[i].key == k) return &t[i];
            }
            return nullptr;
        };
        const auto posFind = [&](Pos* t, uint32_t g, uint64_t k, bool add) -> Pos* {
            for (uint32_t i = slot(k, kPos - 1), n = 0; n < 64; i = (i + 1) & (kPos - 1), n++)
            {
                if (t[i].gen != g) { if (!add) return nullptr; t[i] = { k, 0, 0, g, 0 }; return &t[i]; }
                if (t[i].key == k) return &t[i];
            }
            return nullptr;
        };
        for (const hal::GsPrim& p : f.prims)
            if (p.batch)
                if (Bat* b = batFind(cb, cg, p.batch, true))
                    b->vtx = std::max(b->vtx, p.vtx);
        for (const hal::GsPrim& p : f.prims)
        {
            tot++;
            if (!p.batch)
                continue;
            vu1++;
            const uint64_t k = p.batch ^ (uint64_t(p.vtx) * 0xC2B2AE3D27D4EB4Full);
            const hal::GsVertex& v = p.v[p.count - 1];
            if (Pos* c = posFind(cp, cg, k, true))
                c->x = v.x, c->y = v.y;
            if (const Pos* o = pg ? posFind(pp, pg, k, false) : nullptr)
            {
                paired++;
                if (const float d = std::hypot(v.x - o->x, v.y - o->y); Finite(d) && nMoves < 100000)
                    moves[nMoves++] = d;
            }
            else if (const Bat* b = pg ? batFind(pb, pg, p.batch, false) : nullptr)
            {
                const Bat* c = batFind(cb, cg, p.batch, false);
                batchKnown++, batchKnownSame += c && b->vtx == c->vtx;
            }
        }
        gen++;
        if (++frames == 300)
        {
            std::sort(moves, moves + nMoves);
            const auto q = [&](double fr) { return nMoves ? moves[size_t(fr * (nMoves - 1))] : 0.0f; };
            Log("interpstats: %llu prims/frame, %.1f%% from VU1 batches, %.1f%% of those paired; unpaired in a known batch %.1f%% (same vertex total %.1f%%); moved px median %.1f p90 %.1f p99 %.1f",
                (unsigned long long)(tot / frames), 100.0 * vu1 / tot, vu1 ? 100.0 * paired / vu1 : 0.0, vu1 ? 100.0 * batchKnown / vu1 : 0.0,
                vu1 ? 100.0 * batchKnownSame / vu1 : 0.0, q(0.5), q(0.9), q(0.99));
            tot = vu1 = paired = frames = batchKnown = batchKnownSame = 0;
            nMoves = 0;
        }
    }
    if (have)
    {
        // runs of primitives with the same target, texture and blend become one draw
        size_t i = 0;
        // GT4_PRIMLOG=t: the draw runs of the first frames t seconds in go to the log (GT4_PRIMLOG_FRAMES
        // of them, 4 by default); seconds of the frame clock under GT4_INPUT_CLOCK=frames, as the pad script
        static double dumpAt = getenv("GT4_PRIMLOG") ? atof(getenv("GT4_PRIMLOG")) : -1;
        static const ULONGLONG dumpStart = GetTickCount64();
        static const bool frameClock = getenv("GT4_INPUT_CLOCK") && !strcmp(getenv("GT4_INPUT_CLOCK"), "frames");
        static const bool gameClock = getenv("GT4_PRIMLOG_GAME") != nullptr; // (GT4_PRIMLOG_GAME=1: vsync seconds, the clock GT4_REPLAY's pictures carry)
        const double nowSec = gameClock ? hal::GameSeconds() : frameClock ? hal::FrameSeconds() : (GetTickCount64() - dumpStart) / 1000.0;
        const bool dumpRuns = !shadow && dumpAt >= 0 && nowSec >= dumpAt && !f.prims.empty();
        if (dumpRuns)
        {
            static int frames = getenv("GT4_PRIMLOG_FRAMES") ? atoi(getenv("GT4_PRIMLOG_FRAMES")) : 4;
            if (--frames == 0)
                dumpAt = -1;
            Log("primlog: frame %u (%.2f s), %u prims, dispfb %llX", unsigned(g_r.number), nowSec, unsigned(f.prims.size()), (unsigned long long)f.displayFb);
        }
        g_vertexRuns.clear(), g_vertexJobs.clear();
        size_t segEnd = 0;     // the primitives from i drawn into one frame buffer in a row end here
        UINT segW = 0, segH = 0; // and reach no further than this
        while (i < f.prims.size())
        {
            const hal::GsPrim& p0 = f.prims[i];
            const uint32_t fbp = uint32_t(p0.frame & 0x1FF) * 32; // FBP in 2048-word units -> blocks of 64 words... kept as an id
            // What the target must hold: what the primitives drawn into it from here (in a row) can
            // draw, each up to its scissor's far corner. The game leaves the scissor at 1024 x 1024
            // for its render-to-texture pictures (128 x 96): sized by the scissor, each new one made
            // a 37 MB target at scale 3 (3.3 ms), and its in-between copies as many.
            if (i >= segEnd)
            {
                segW = segH = 0;
                for (segEnd = i; segEnd < f.prims.size() && f.prims[segEnd].frame == p0.frame; segEnd++)
                {
                    const hal::GsPrim& p = f.prims[segEnd];
                    float mx = 0, my = 0;
                    for (int n = 0; n < p.count; n++)
                        mx = std::max(mx, p.v[n].x), my = std::max(my, p.v[n].y);
                    const UINT sw = UINT((p.scissor >> 16) & 0x7FF) + 1, sh = UINT((p.scissor >> 48) & 0x7FF) + 1;
                    // (0..2048: through int, as float to unsigned is a library call here)
                    segW = std::max(segW, std::min(sw, UINT(int32_t(std::min(mx, 2048.0f))) + 2));
                    segH = std::max(segH, std::min(sh, UINT(int32_t(std::min(my, 2048.0f))) + 2));
                }
            }
            const UINT needW = segW, needH = segH;
            if (i == 0 || f.prims[i - 1].frame != p0.frame) // (GT4_GPU_SECTIONS)
                GpuMark(fbp);
            Target& t = TargetFor(fbp, list, needW, needH);
            GrowTarget(list, t, needW, needH);
            t.writeNum = g_r.number, t.writeView = g_drawView;
            Transition(list, t, D3D12_RESOURCE_STATE_RENDER_TARGET);
            if (std::find(g_r.drawn.begin(), g_r.drawn.end(), fbp) == g_r.drawn.end())
                g_r.drawn.push_back(fbp);
            const bool textured = (p0.prim >> 4) & 1;
            const bool blend = (p0.prim >> 6) & 1;
            // frame buffer feedback: the texture is a target drawn earlier, or a copy of this one (a target spans
            // kTargetW x kTargetH GS pixels, not TW x TH, so the coordinates are rescaled)
            // TEST.DATE reads the target's alpha bit 7 from a copy too (GT4's car thumbnails: the
            // pixels of alpha 0x80 and up set to 0x80; without the test the whole picture was)
            const bool date = (p0.test >> 14) & 1, selfTex = textured && p0.fbTex >= 0 && uint32_t(p0.fbTex) == fbp;
            // BlendFromCs: the shader blends on its own (no copy of the target), keeping As and FIX above 0x80
            const bool fromCs = blend && BlendFromCs(0x100 | unsigned(p0.alpha & 0xFF));
            const bool shaderBlend = blend && ((p0.type == 6 && BlendFloors(0x100 | unsigned(p0.alpha & 0xFF))) || fromCs);
            const bool needDst = shaderBlend && !fromCs; // the shader's blend reads Cd or Ad from a copy
            // A draw reading its own target where it draws (DATE, the shader's blend) gets a copy of only
            // the box its primitives cover, made once the run is known: whole-target copies were most of
            // the showroom's GPU time. One reading it as a texture (selfTex) can read anywhere: all of it.
            static const bool fullCopies = getenv("GT4_SELFCOPY_FULL") != nullptr; // GT4_SELFCOPY_FULL=1: whole copies (to compare)
            const bool dcBox = (date || needDst) && !selfTex && !fullCopies;
            Target* dc = selfTex || ((date || needDst) && fullCopies) ? &SelfCopy(t, list, nullptr, selfTex) : nullptr;
            Target* fb = textured && p0.fbTex >= 0 ? (selfTex ? dc : &TargetFor(uint32_t(p0.fbTex), list)) : nullptr;
            // another view's last picture read as this one's: this view's own copy of it (ViewHistory)
            if (fb && !selfTex && g_drawView >= 0 && fb->writeNum != g_r.number && fb->writeView >= 0 && fb->writeView != g_drawView)
            {
                if (!g_viewFeedback.count(uint32_t(p0.fbTex)))
                    Log("gs renderer: views: FBP %u read as the last picture: kept per view from now on", unsigned(p0.fbTex));
                g_viewFeedback[uint32_t(p0.fbTex)] = g_r.number;
                const auto h = g_viewHist.find(uint64_t(g_drawView) << 32 | uint32_t(p0.fbTex));
                if (h != g_viewHist.end() && h->second.tex)
                    fb = &h->second;
            }
            if (dc)
                Transition(list, *dc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            if (fb)
                Transition(list, *fb, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            // an 8-bit texture read through GS addressing (hal::GsPrim::Mem): t0 the indices (a target, or
            // the raw indices), t1 the CLUT (a target, or its colours)
            const bool mem = textured && p0.Mem();
            Target* mi = mem && p0.memIdxFbp >= 0 ? &TargetFor(uint32_t(p0.memIdxFbp), list) : nullptr;
            Target* mc = mem && p0.memClutFbp >= 0 ? &TargetFor(uint32_t(p0.memClutFbp), list) : nullptr;
            // PSMT8H: the indices are the alpha bytes alone (the index target may be the one drawn into,
            // when the draw writes no alpha)
            const bool idxAlpha = mem && ((p0.tex0 >> 20) & 0x3F) == 0x1B;
            if (mi && !idxAlpha)
                Transition(list, *mi, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            if (mi)
                AbTransition(list, *mi, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            if (mc)
                Transition(list, *mc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE), AbTransition(list, *mc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            // a target read as a texture: its alpha bytes too (t2), for alphas above 0x80 (the target holds
            // 1.0 at most). GT4's light flares copy and reduce each lamp's test patch, alpha 0xFF where it
            // passed, and use the result as As in Cs As >> 7.
            Target* fbAb = fb && !mi && fb->ab && ((p0.tex0 >> 20) & 0x3F) == 0 ? fb : nullptr; // (PSMCT32 reads: 16 and 24 bit alpha comes from TEXA)
            if (fbAb)
                AbTransition(list, *fbAb, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            UINT srv = mem ? (mi ? (idxAlpha ? 0 : mi->srv) : TextureFor(*f.textures[p0.memIdx], list))
                     : fb ? fb->srv : textured && p0.tex >= 0 ? TextureFor(*f.textures[p0.tex], list) : 0;
            // Enhancements, sharp UI: 2D art from a texture drawn larger (UpscaledFor), read through m6.x
            float uiScale = 1.0f;
            UINT uiBase = 0; // (t1: the texture as decoded, for a region clamp's edge texels: TexelHi)
            // the race HUD's pictures redrawn as shapes (hud_art.h; the fraction marks them for the shader)
            float hudRoom = 0;
            int hudSome = 0;
            const hal::GsTexture* hudLive = nullptr;
            // a texture pack's picture goes before the port's own art: it was put there by hand
            const UINT pack = srv && !mem && !fb && textured && p0.pack >= 0 ? PackFor(p0.pack / 4) : 0;
            const hal::GsTexture* hud = !pack && srv && !mem && !fb && textured && p0.tex >= 0 && SharpHud() ? hal::HudArt(*f.textures[p0.tex], p0.clamp, hudRoom, hudSome, hudLive) : nullptr;
            // (text with any character that is not redrawn keeps the game's own throughout: the two do not mix in a line)
            if (hud && hudSome)
                for (size_t k = i; hud && k < f.prims.size() && f.prims[k].tex == p0.tex && f.prims[k].tex0 == p0.tex0 && ((f.prims[k].prim >> 4) & 1); k++)
                {
                    const hal::GsPrim& p = f.prims[k];
                    const bool fst = (p.prim >> 8) & 1; // (UVs, or S and T over Q)
                    const auto at = [&](const hal::GsVertex& v, bool t) { return fst ? (t ? v.t : v.s) : (t ? v.t : v.s) / (v.q != 0 ? v.q : 1.0f) * float(1u << ((p.tex0 >> (t ? 30 : 26)) & 0xF)); };
                    // a letter is a sprite (the race HUD) or two triangles (the menus), each from corner to corner of it
                    float u0 = 1e9f, v0 = 1e9f, u1 = -1e9f, v1 = -1e9f;
                    for (int n = 0; n < p.count; n++)
                        u0 = std::min(u0, at(p.v[n], false)), u1 = std::max(u1, at(p.v[n], false)), v0 = std::min(v0, at(p.v[n], true)), v1 = std::max(v1, at(p.v[n], true));
                    // (the room is for sprites only: the menus' letters have no edge)
                    if ((!(p.type == 6 && p.count == 2) && !(hudRoom <= 0 && p.type >= 3 && p.type <= 5 && p.count == 3 && (fst || (p.v[0].q == p.v[1].q && p.v[1].q == p.v[2].q)))) || !hal::HudArtHas(hudSome, u0, v0, u1, v1))
                        hud = nullptr, hudRoom = 0;
                }
            const Renderer::CarPicture* car = !hud && !pack && srv && !mem && !fb && textured && p0.tex >= 0 && SharpHud() ? CarFor(*f.textures[p0.tex], p0.tex0) : nullptr;
            if (pack)
                srv = pack, uiScale = float(p0.pack & 3);
            else if (hud)
            {
                srv = TextureFor(*hud, list), uiScale = float(hal::kHudArtScale) + (hudRoom > 0 ? 0.75f : 0.25f);
                if (hudLive)
                    uiBase = TextureFor(*hudLive, list), uiScale = float(hal::kHudArtScale) + 0.5f;
            }
            else if (car) // a car's small picture as it was drawn, at the render scale
                srv = car->srv, uiScale = float(car->s) + 0.25f;
            else if (const UINT up = UiUpscale(); up > 1 && srv && !mem && !fb && textured && p0.tex >= 0 && UiArt(p0) && ((p0.tex0 >> 20) & 0x3F) != 0x3F) // (a race gauge's picture, dial_art.h, is sharp already)
                if (const UINT hs = UpscaledFor(*f.textures[p0.tex], p0.tex0, srv, list, up))
                    uiBase = srv, srv = hs, uiScale = float(up);
            const UINT srv1 = mem ? (mc ? mc->srv : TextureFor(*f.textures[p0.memPal], list)) : uiBase;
            const uint32_t tfx = uint32_t((p0.tex0 >> 35) & 3);
            // TEST: the alpha test and what a failing pixel still writes, the depth test; ZBUF: the Z buffer
            const uint64_t test = p0.test;
            const unsigned atst = (test & 1) ? unsigned((test >> 1) & 7) : 1, aref = unsigned((test >> 4) & 0xFF), afail = unsigned((test >> 12) & 3);
            const bool zte = (test >> 16) & 1;
            const unsigned ztst = zte ? unsigned((test >> 17) & 3) : 1;
            const bool zwrite = zte && !((p0.zbuf >> 32) & 1);
            const unsigned zpsm = unsigned((p0.zbuf >> 24) & 0xF);
            const float zmax = zpsm == 0 ? 4294967296.0f : zpsm == 1 ? 16777216.0f : 65536.0f;
            const UINT first = used;
            const size_t firstJob = g_vertexJobs.size();
            size_t j = i;
            // The 8-bit index passes (GT4's colour curves: a target read as indices, written back
            // through a CLUT drawn into another, in 8x16 and 8x32 sprites): GS pixel i covers target
            // pixels [i, i+1) * scale, not from the middle of i, or above scale 1 each sprite would
            // leave a column and row to its neighbour and read the wrong texel there. Field mode too
            // (photo mode's develop): there the CLUT tiles came out half a line low, and the photo
            // took black dots and lines on a 64 x 32 grid.
            const bool memAligned = mem && p0.type == 6 && ((p0.xyoffset >> 32) & 0xF) == 0;
            // GT4_GPU_SECTIONS=2: every run timed, by its kind (as "line": textured, blend, shader blend,
            // own-target copy, 8-bit index, target texture, type << 6, DATE, Z test, self texture)
            if (static const bool runs = getenv("GT4_GPU_SECTIONS") && atoi(getenv("GT4_GPU_SECTIONS")) == 2; runs)
                PresenterGpuMark((uint32_t(textured) | uint32_t(blend) << 1 | uint32_t(shaderBlend) << 2 | uint32_t(dc || dcBox) << 3 | uint32_t(mem) << 4 |
                                  uint32_t(fb != nullptr) << 5 | uint32_t(p0.type & 7) << 6 | uint32_t(date) << 9 | uint32_t(zte) << 10 | uint32_t(selfTex) << 11) << 16 | (fbp & 0xFFFF));
            const uint32_t run = uint32_t(g_vertexRuns.size());
            static const float layerNear = getenv("GT4_LAYER_NEAR") ? float(atof(getenv("GT4_LAYER_NEAR"))) : kLayerNear; // GT4_LAYER_NEAR=n: that many units (0: as the game has it)
            const bool layer = p0.batch && p0.type >= 3 && p0.type <= 5 && ztst == 2 && !zwrite && zpsm == 1;
            g_vertexRuns.push_back({ fb ? float(fb->w) : 0.0f, fb ? float(fb->h) : 0.0f, zmax, float(s), float(sy), textured, memAligned, hudRoom, layer ? layerNear : 0.0f });
            // the last 6 vertices are the present quad's (a merged frame filled the buffer to the end and
            // the quad was written past it)
            for (; j < f.prims.size() && used + 12 <= kMaxVertices; j++)
            {
                const hal::GsPrim& p = f.prims[j];
                if (p.frame != p0.frame || p.scissor != p0.scissor || ((p.prim >> 4) & 1) != textured || ((p.prim >> 6) & 1) != blend || (blend && p.alpha != p0.alpha) || (textured && (p.tex0 != p0.tex0 || p.tex != p0.tex || p.fbTex != p0.fbTex || p.memIdxFbp != p0.memIdxFbp ||
                                  p.memClutFbp != p0.memClutFbp || p.clamp != p0.clamp || p.tex1 != p0.tex1 || p.memIdx != p0.memIdx || p.memPal != p0.memPal)) ||
                    p.test != p0.test || p.zbuf != p0.zbuf || ((p.prim >> 5) & 1 && (p.fogcol & 0xFFFFFF) != (p0.fogcol & 0xFFFFFF)) || (blend && p.type != p0.type && (p.type == 6 || p0.type == 6) && BlendFloors(0x100 | unsigned(p0.alpha & 0xFF))))
                    break;
                // (its vertices built below, once all runs are recorded)
                // (a line, PRIM 1 or 2: a quad one GS pixel wide, as two triangles)
                const UINT n = p.type == 6 ? 6 : p.type >= 3 && p.type <= 5 ? 3 : (p.type == 1 || p.type == 2) && p.count >= 2 ? 6 : 0;
                if (n)
                    g_vertexJobs.push_back({ uint32_t(j), used, run }), used += n;
            }
            if (dumpRuns) // GT4_PRIMLOG
            {
                float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
                for (size_t k = i; k < j; k++)
                    for (int n = 0; n < f.prims[k].count; n++)
                    {
                        const hal::GsVertex& v = f.prims[k].v[n];
                        x0 = std::min(x0, v.x), y0 = std::min(y0, v.y), x1 = std::max(x1, v.x), y1 = std::max(y1, v.y);
                    }
                // GT4_PRIMLOG_MINAREA=n: only runs whose box covers n GS pixels or more (full-screen passes)
                static const float minArea = getenv("GT4_PRIMLOG_MINAREA") ? float(atof(getenv("GT4_PRIMLOG_MINAREA"))) : 0.0f;
                // GT4_PRIMLOG_PIXEL=x,y: only the runs with a triangle or sprite over that pixel's middle, and those primitives' vertices
                static const float pix[2] = { getenv("GT4_PRIMLOG_PIXEL") ? float(atof(getenv("GT4_PRIMLOG_PIXEL"))) + 0.5f : -1.0f,
                                              getenv("GT4_PRIMLOG_PIXEL") && strchr(getenv("GT4_PRIMLOG_PIXEL"), ',') ? float(atof(strchr(getenv("GT4_PRIMLOG_PIXEL"), ',') + 1)) + 0.5f : -1.0f };
                const auto covers = [&](const hal::GsPrim& p) {
                    if (p.type == 6 && p.count >= 2)
                        return std::min(p.v[0].x, p.v[1].x) <= pix[0] && pix[0] < std::max(p.v[0].x, p.v[1].x) && std::min(p.v[0].y, p.v[1].y) <= pix[1] && pix[1] < std::max(p.v[0].y, p.v[1].y);
                    if (p.type < 3 || p.type > 5 || p.count < 3)
                        return false;
                    const auto e = [&](const hal::GsVertex& a, const hal::GsVertex& b) { return (b.x - a.x) * (pix[1] - a.y) - (b.y - a.y) * (pix[0] - a.x); };
                    const float e0 = e(p.v[0], p.v[1]), e1 = e(p.v[1], p.v[2]), e2 = e(p.v[2], p.v[0]);
                    return (e0 >= 0 && e1 >= 0 && e2 >= 0) || (e0 <= 0 && e1 <= 0 && e2 <= 0);
                };
                // GT4_PRIMLOG_TBP=tbp: only the runs textured from that base
                static const int onlyTbp = getenv("GT4_PRIMLOG_TBP") ? atoi(getenv("GT4_PRIMLOG_TBP")) : -1;
                bool hit = pix[0] < 0;
                for (size_t k = i; k < j && !hit; k++)
                    hit = covers(f.prims[k]);
                hit = hit && (onlyTbp < 0 || (textured && int(p0.tex0 & 0x3FFF) == onlyTbp));
                // GT4_PRIMLOG_ALPHA=hex: only the runs blended with that ALPHA register (GT4's light flares: 48), with their vertices
                static const long long vertsAlpha = getenv("GT4_PRIMLOG_ALPHA") ? strtoll(getenv("GT4_PRIMLOG_ALPHA"), nullptr, 16) : -1;
                hit = hit && (vertsAlpha < 0 || (blend && (long long)p0.alpha == vertsAlpha));
                if (hit && (x1 - x0) * (y1 - y0) >= minArea) {
                Log("primlog: %4u prims type %d fbp %u fbw %u fpsm %X mask %08X zbp %u zpsm %X zmsk %u | tme %d tbp %u tbw %u psm %X tw %u th %u tex %d fb %d tcc %d tfx %d rgba %08X | abe %d alpha %llX test %llX | box %.0f,%.0f-%.0f,%.0f | batch %llX scissor %llX",
                    unsigned(j - i), p0.type, unsigned(p0.frame & 0x1FF) * 32, unsigned((p0.frame >> 16) & 0x3F), unsigned((p0.frame >> 24) & 0x3F),
                    unsigned(p0.frame >> 32), unsigned(p0.zbuf & 0x1FF) * 32, unsigned((p0.zbuf >> 24) & 0xF), unsigned((p0.zbuf >> 32) & 1), int(textured), unsigned(p0.tex0 & 0x3FFF), unsigned((p0.tex0 >> 14) & 0x3F),
                    unsigned((p0.tex0 >> 20) & 0x3F), 1u << ((p0.tex0 >> 26) & 0xF), 1u << ((p0.tex0 >> 30) & 0xF), p0.tex, p0.fbTex, int((p0.tex0 >> 34) & 1), int(tfx), p0.v[0].rgba, int(blend),
                    (unsigned long long)p0.alpha, (unsigned long long)p0.test, x0, y0, x1, y1, (unsigned long long)p0.batch, (unsigned long long)p0.scissor);
                static const bool texPng = getenv("GT4_PRIMLOG_TEX") != nullptr; // GT4_PRIMLOG_TEX=1: also its texture as primtex_<frame>_<tex>.png
                if (texPng && textured && p0.tex >= 0 && f.textures[p0.tex])
                {
                    const hal::GsTexture& tx = *f.textures[p0.tex];
                    char nm[64];
                    snprintf(nm, sizeof nm, "primtex_%u_%d.png", unsigned(g_r.number), p0.tex);
                    std::vector<uint8_t> px(tx.pixels.size() * 4);
                    memcpy(px.data(), tx.pixels.data(), px.size());
                    WritePng(nm, tx.w, tx.h, px);
                }
                // GT4_PRIMLOG_VERTS=tbp: every vertex of the runs textured from that base (x, y, z, s, t, q, colour, fog, PRIM)
                static const int vertsTbp = getenv("GT4_PRIMLOG_VERTS") ? atoi(getenv("GT4_PRIMLOG_VERTS")) : -1; // (tbp,tbp: a second one, to compare two passes; -2: every 3D run)
                static const int vertsTbp2 = getenv("GT4_PRIMLOG_VERTS") && strchr(getenv("GT4_PRIMLOG_VERTS"), ',') ? atoi(strchr(getenv("GT4_PRIMLOG_VERTS"), ',') + 1) : -1;
                if ((vertsTbp == -2 && p0.batch) || (textured && (int(p0.tex0 & 0x3FFF) == vertsTbp || int(p0.tex0 & 0x3FFF) == vertsTbp2)) || pix[0] >= 0 || vertsAlpha >= 0)
                    for (size_t k = i; k < j; k++)
                        for (int n = 0; n < f.prims[k].count && (pix[0] < 0 || covers(f.prims[k])); n++)
                        {
                            const hal::GsVertex& v = f.prims[k].v[n];
                            Log("primlog:      vert %zu.%d %.4f %.4f %u %.9g %.9g %.9g rgba %08X fog %u prim %X", k - i, n, v.x, v.y, unsigned(v.z), v.s, v.t, v.q, v.rgba, unsigned(v.fog), unsigned(f.prims[k].prim));
                        }
                if (mem)
                    Log("primlog:      mem: indices %s %d (fbw %u), clut %s %d (fbw %u)", mi ? "target" : "local", mi ? p0.memIdxFbp : p0.memIdx, p0.memIdxFbw,
                        mc ? "target" : "local", mc ? p0.memClutFbp : p0.memPal, p0.memClutFbw);
                Log("primlog:      xyoff %llX v0 %.3f,%.3f z %X st %.5f,%.5f,%.3f v1 %.3f,%.3f z %X st %.5f,%.5f", (unsigned long long)p0.xyoffset, p0.v[0].x, p0.v[0].y, p0.v[0].z, p0.v[0].s, p0.v[0].t, p0.v[0].q,
                    p0.v[1].x, p0.v[1].y, p0.v[1].z, p0.v[1].s, p0.v[1].t);
                Log("primlog:      tex0 cbp %X cpsm %X csm %d csa %d cld %d | tex1 %llX | clamp %llX | texa %llX | colclamp %d pabe %d fba %d dthe %d fogcol %06X",
                    unsigned((p0.tex0 >> 37) & 0x3FFF), unsigned((p0.tex0 >> 51) & 0xF), int((p0.tex0 >> 55) & 1), int((p0.tex0 >> 56) & 0x1F), int((p0.tex0 >> 61) & 7),
                    (unsigned long long)p0.tex1, (unsigned long long)p0.clamp, (unsigned long long)p0.texa, int(p0.regBits & 1), int((p0.regBits >> 1) & 1), int((p0.regBits >> 2) & 1), int((p0.regBits >> 3) & 1),
                    unsigned(p0.fogcol & 0xFFFFFF));
                }
            }
            if (ztst == 0) // depth test NEVER: nothing is drawn
                used = first, g_vertexJobs.resize(firstJob);
            // GT4's flicker filter: the scene copied into the field buffer (a 2:1 vertical sprite
            // copy of a target), then copied again one source line lower, blended half and half
            // ((Cs - Cd) * FIX + Cd, FIX 0x40). On a progressive screen that only blurs: with
            // deflicker off the second copy is left out.
            if (fb && !selfTex && blend && p0.type == 6 && !GetSettings().deflicker && used > first)
            {
                if (p0.alpha == 0x4000000064ull && g_r.flickerCopy.from == p0.fbTex && g_r.flickerCopy.to == int32_t(fbp) && g_r.flickerCopy.number == g_r.number &&
                    p0.v[0].s == g_r.flickerCopy.s && p0.v[0].t == g_r.flickerCopy.t + 1.0f)
                {
                    used = first, g_vertexJobs.resize(firstJob);
                    static bool told = false;
                    if (!told)
                        told = true, Log("gs renderer: flicker filter pass left out (deflicker off), FBP %u from %d", fbp, p0.fbTex);
                }
            }
            if (fb && !selfTex && !blend && p0.type == 6)
                g_r.flickerCopy = { p0.fbTex, int32_t(fbp), g_r.number, p0.v[0].s, p0.v[0].t };
            if (used > first && dcBox)
            {
                float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
                for (size_t k = i; k < j; k++)
                    for (int n = 0; n < f.prims[k].count; n++)
                    {
                        const hal::GsVertex& v = f.prims[k].v[n];
                        x0 = std::min(x0, v.x), y0 = std::min(y0, v.y), x1 = std::max(x1, v.x), y1 = std::max(y1, v.y);
                    }
                // two GS pixels to spare (the half line a field picture moves, pixel centres), within the
                // scissor (all the draws are cut to it) and the copy
                const uint64_t sc = p0.scissor;
                const float sx0 = float(sc & 0x7FF), sx1 = float((sc >> 16) & 0x7FF) + 1.0f, sy0 = float((sc >> 32) & 0x7FF), sy1 = float((sc >> 48) & 0x7FF) + 1.0f;
                x0 = std::max(x0 - 2.0f, sx0), y0 = std::max(y0 - 2.0f, sy0), x1 = std::min(x1 + 3.0f, sx1), y1 = std::min(y1 + 3.0f, sy1);
                const D3D12_RESOURCE_DESC td = t.tex->GetDesc();
                const UINT tw = UINT(td.Width), th = td.Height;
                D3D12_BOX box{ 0, 0, 0, 0, 0, 1 };
                if (x1 > x0 && y1 > y0)
                {
                    box.left = std::min(tw, UINT(int32_t(std::max(x0, 0.0f))) * s), box.top = std::min(th, UINT(int32_t(std::max(y0, 0.0f))) * sy);
                    box.right = std::min(tw, UINT(int32_t(std::min(x1, 4096.0f))) * s), box.bottom = std::min(th, UINT(int32_t(std::min(y1, 4096.0f))) * sy);
                }
                dc = &SelfCopy(t, list, box.right > box.left && box.bottom > box.top ? &box : nullptr);
                Transition(list, *dc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            }
            // A Z buffer read as a texture of its own Z format (PSMZ32/24/16/16S) into a frame buffer of
            // that format: on the GS both are local memory, so the frame buffer is then a Z buffer of those
            // depths. Here Z buffers are their own resources, so the copy is also drawn into the Z buffer at
            // FBP. GT4's wet-weather spray copies the scene's depths 0 -> 13376 and halves them into 12224,
            // the Z buffer its particles test GEQUAL against: without this they were tested against an empty
            // one and the mist covered the cars (the PS2 leaves it off them, in blocks).
            const uint32_t fpsm = uint32_t((p0.frame >> 24) & 0x3F);
            const bool zcopy = fb && !selfTex && !blend && !mem && atst == 1 && g_r.psoZCopy && (fpsm & 0x30) == 0x30 && uint32_t((p0.tex0 >> 20) & 0x3F) == fpsm &&
                               uint32_t(p0.fbTex) != fbp && (tfx == 1 || (tfx == 0 && (p0.v[0].rgba & 0xFFFFFF) == 0x808080)) && (uint32_t(p0.frame >> 32) & 0xFFFFFF) == 0 &&
                               Find(g_r.depths, g_r.depthAt, uint32_t(p0.fbTex) / 32, false) != nullptr;
            if (used > first)
            {
                // RT1: the target's alpha bytes when the draw writes alpha, else a sink
                const bool writesAlpha = (p0.frame >> 56) != 0xFF && ((p0.frame >> 24) & 0xF) != 1;
                if (writesAlpha)
                    AbTransition(list, t, D3D12_RESOURCE_STATE_RENDER_TARGET);
                Depth& zb = DepthFor(uint32_t(p0.zbuf & 0x1FF), list, needW, needH);
                GrowDepth(list, zb, needW, needH);
                const D3D12_CPU_DESCRIPTOR_HANDLE rtvs[2] = { Rtv(t.rtv), Rtv(writesAlpha ? t.abRtv : g_r.abSinkRtv) }, dsv = Dsv(zb.dsv);
                list->OMSetRenderTargets(2, rtvs, FALSE, &dsv);
                const D3D12_VIEWPORT vp{ 0, 0, float(kTargetW * s), float(kTargetH * sy), 0, 1 };
                const uint64_t sc = p0.scissor;
                // inside the target and Z buffer as allocated (the scissor's far corner can be past 1024)
                const UINT xe = std::min(UINT((sc >> 16) & 0x7FF) + 1, std::min(t.w, zb.w)), ye = std::min(UINT((sc >> 48) & 0x7FF) + 1, std::min(t.h, zb.h));
                const UINT xs = UINT(sc & 0x7FF), ys = UINT((sc >> 32) & 0x7FF);
                const D3D12_RECT rect{ LONG(xs * s), LONG(ys * sy), LONG(std::max(xe, xs) * s), LONG(std::max(ye, ys) * sy) };
                list->RSSetViewports(1, &vp);
                list->RSSetScissorRects(1, &rect);
                list->SetGraphicsRootDescriptorTable(1, SrvGpu(srv));
                list->SetGraphicsRootDescriptorTable(2, SrvGpu(srv1));
                list->SetGraphicsRootDescriptorTable(3, SrvGpu(mi ? mi->abSrv : fbAb ? fbAb->abSrv : 0));
                list->SetGraphicsRootDescriptorTable(4, SrvGpu(mc ? mc->abSrv : 0));
                list->SetGraphicsRootDescriptorTable(5, SrvGpu(date || needDst ? dc->srv : 0));
                D3D12_VERTEX_BUFFER_VIEW vbv{ g_r.vb[g_r.frame]->GetGPUVirtualAddress() + UINT64(first) * sizeof(Vertex), (used - first) * UINT(sizeof(Vertex)),
                                              sizeof(Vertex) };
                list->IASetVertexBuffers(0, 1, &vbv);
                // the pixels that pass the alpha test, then those that fail it with what TEST.AFAIL
                // leaves them: nothing (KEEP), colour only (FB_ONLY, RGB_ONLY) or depth only (ZB_ONLY)
                for (int failing = 0; failing < 2; failing++)
                {
                    bool zw = zwrite, colour = true;
                    if (!failing && atst == 0)
                        continue;
                    if (failing)
                    {
                        if (atst == 1 || afail == 0 || (afail == 2 && !zwrite))
                            continue;
                        if (afail == 2)
                            colour = false;
                        else
                            zw = false;
                    }
                    // FRAME.FBMSK, per channel: a channel wholly masked is not written (partial masks within a
                    // channel are not kept)
                    const uint32_t fbmsk = uint32_t(p0.frame >> 32);
                    const bool noAlpha = ((p0.frame >> 24) & 0xF) == 1; // PSMCT24: no alpha channel
                    unsigned mask = 0;
                    for (int c = 0; colour && c < 4; c++)
                        if (((fbmsk >> (c * 8)) & 0xFF) != 0xFF && !(c == 3 && noAlpha))
                            mask |= 1u << c;
                    const unsigned eq = blend && colour ? 0x100 | unsigned(p0.alpha & 0xFF) | (noAlpha ? 0x200 : 0) | (shaderBlend ? 0x400 : 0) : 0;
                    const float fix = float((p0.alpha >> 32) & 0xFF) / 128.0f;
                    const float factor[4] = { std::min(fix, 1.0f), std::min(fix, 1.0f), std::min(fix, 1.0f), std::min(fix, 1.0f) };
                    list->OMSetBlendFactor(factor);
                    list->SetPipelineState(PsoFor(eq, ztst, zw, mask));
                    const uint32_t tbp = uint32_t(p0.tex0 & 0x3FFF), cbp = uint32_t((p0.tex0 >> 37) & 0x3FFF);
                    const float consts[kConsts] = { 2.0f / float(kTargetW * s), 2.0f / float(kTargetH * sy), float(atst), float(aref),
                                              float(tfx), float((p0.tex0 >> 34) & 1), float(failing),
                                              fb && ((p0.tex0 >> 20) & 0x3F) == 1 ? 1.0f + float(p0.texa & 0xFF) / 128.0f : 0.0f, // PSMCT24: alpha is TEXA.TA0
                                              // m0..m3: MemTexel
                                              mem ? 1.0f : 0.0f, mi ? 1.0f : 0.0f, mc ? 1.0f : 0.0f, float((p0.tex1 >> 19) & 3), // TEX1.L
                                              float(1u << std::min<uint32_t>(10, uint32_t((p0.tex0 >> 26) & 0xF))), float(1u << std::min<uint32_t>(10, uint32_t((p0.tex0 >> 30) & 0xF))),
                                              float((p0.tex0 >> 14) & 0x3F), float(p0.memIdxFbw),
                                              mi ? float((tbp - uint32_t(p0.memIdxFbp)) * 64) : 0.0f, mc ? float((cbp - uint32_t(p0.memClutFbp)) * 64) : 0.0f, float(p0.memClutFbw), idxAlpha ? 1.0f : 0.0f,
                                              float(s), float(sy), float(p0.clamp & 15), (f.smode2 & 3) == 3 ? (float((p0.xyoffset >> 32) & 0xF) - 8.0f) / 16.0f : 0.0f,
                                              // m4: CLAMP's region (a car's picture: all of it)
                                              car ? 0.0f : float((p0.clamp >> 4) & 0x3FF), car ? (f.textures[p0.tex]->w == 64 ? 63.0f : 95.0f) : float((p0.clamp >> 14) & 0x3FF),
                                              car ? 0.0f : float((p0.clamp >> 24) & 0x3FF), car ? float(f.textures[p0.tex]->h - 1) : float((p0.clamp >> 34) & 0x3FF),
                                              // m5: TEX1 MMAG linear, MMIN linear (LINEAR, LINEAR_MIPMAP_*: the base level filtered), LCM, K (signed 7.4)
                                              float((p0.tex1 >> 5) & 1), (((p0.tex1 >> 6) & 7) == 1 || ((p0.tex1 >> 6) & 7) >= 4) ? 1.0f : 0.0f,
                                              float(p0.tex1 & 1), float(int32_t(uint32_t(p0.tex1 >> 32) << 20) >> 20) / 16.0f,
                                              // m6: a render target bound whole: its GS size (the UVs' unit), on; TEST.DATE (1 + DATM). Else
                                              // x: a UI texture's scale (UpscaledFor; HudArt's and a quarter, three with room round the sprites, or a half with live colours;
                                              // a car's picture's and a quarter); y: those two's scale down
                                              fb ? float(fb->w) : uiScale, float(fb ? fb->h : car ? car->sy : hal::kHudArtScale), fb ? (fbAb ? 2.0f : 1.0f) : pack ? -1.0f : 0.0f, date ? 1.0f + float((p0.test >> 15) & 1) : 0.0f,
                                              // m7: clarity, the sprites cover whole target pixels (memAligned), FOGCOL
                                              GetSettings().clarity ? 1.0f : 0.0f, memAligned ? 1.0f : 0.0f, float(uint32_t(p0.fogcol) & 0xFFFFFF), (eq & 0x400) ? float(1 + (eq & 0xFF) + ((eq & 0x200) ? 256 : 0) + (((p0.alpha >> 32) & 0xFF) << 9)) : FloorBias(eq, p0.alpha) };
                    list->SetGraphicsRoot32BitConstants(0, kConsts, consts, 0);
                    g_cnt.worked = true, g_cnt.draws++, PresenterDraw(list, __LINE__, used - first, fbp, uint32_t(p0.tex0 & 0x3FFF), PsoKey(eq, ztst, zw, mask), UINT(rect.right - rect.left), UINT(rect.bottom - rect.top));
                    if (zcopy && !failing)
                    {
                        Depth& zd = DepthFor(uint32_t(p0.frame & 0x1FF), list, needW, needH);
                        GrowDepth(list, zd, needW, needH); // (sets its own pipeline, targets, viewport and table 1)
                        Depth& zs = DepthFor(uint32_t(p0.fbTex) / 32, list, needW, needH);
                        const UINT zsrv = AllocSrv();
                        D3D12_SHADER_RESOURCE_VIEW_DESC sd{};
                        sd.Format = DXGI_FORMAT_R32_FLOAT;
                        sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
                        sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
                        sd.Texture2D.MipLevels = 1;
                        g_r.device->CreateShaderResourceView(zs.tex.Get(), &sd, SrvCpu(zsrv));
                        g_r.deadSrv[g_r.frame].push_back(zsrv);
                        DepthBarrier(list, zs.tex.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                        const D3D12_CPU_DESCRIPTOR_HANDLE zdsv = Dsv(zd.dsv);
                        list->OMSetRenderTargets(0, nullptr, FALSE, &zdsv);
                        const D3D12_RECT zrect{ rect.left, rect.top, std::min(rect.right, LONG(zd.w * s)), std::min(rect.bottom, LONG(zd.h * sy)) };
                        list->RSSetViewports(1, &vp);
                        list->RSSetScissorRects(1, &zrect);
                        list->SetPipelineState(g_r.psoZCopy.Get());
                        list->SetGraphicsRootDescriptorTable(1, SrvGpu(zsrv));
                        g_cnt.worked = true, g_cnt.draws++, PresenterDraw(list, __LINE__, used - first, fbp, uint32_t(p0.tex0 & 0x3FFF), PsoKey(eq, ztst, zw, mask), UINT(rect.right - rect.left), UINT(rect.bottom - rect.top));
                        DepthBarrier(list, zs.tex.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);
                        static int told = 0;
                        if (told < 4)
                            told++, Log("gs renderer: Z buffer %u read as a texture into the Z buffer at %u", uint32_t(p0.fbTex), fbp);
                    }
                }
            }
            i = std::max(j, i + 1);
        }
        // the vertices, before the draws run (a few thousand on this thread)
        const auto build = [&](size_t lo, size_t hi) {
            for (size_t x = lo; x < hi; x++)
            {
                const VertexJob& jb = g_vertexJobs[x];
                PrimVertices(f, f.prims[jb.prim], g_vertexRuns[jb.run], vb + jb.at);
            }
        };
        if (g_vertexJobs.size() < 4096)
            build(0, g_vertexJobs.size());
        else
            g_inWorkers.Run([&](unsigned part) {
                size_t lo, hi;
                PartOf(g_vertexJobs.size(), part, lo, hi);
                build(lo, hi);
            });
    }

    // this view's copies of the buffers read back as the last picture (g_viewHist), as it left them;
    // a buffer not read that way for 10 s of pictures is let go
    if (have && !shadow && g_drawView >= 0)
        for (auto it = g_viewFeedback.begin(); it != g_viewFeedback.end();)
        {
            if (it->second + 3600 < g_r.number)
            {
                for (auto h = g_viewHist.begin(); h != g_viewHist.end();)
                    if (uint32_t(h->first) == it->first)
                    {
                        Target& d = h->second; // (as TrimTargets drops one)
                        g_r.uploads[g_r.frame].push_back(std::move(d.tex));
                        g_r.uploads[g_r.frame].push_back(std::move(d.ab));
                        g_r.deadSrv[g_r.frame].push_back(d.srv);
                        g_r.deadSrv[g_r.frame].push_back(d.abSrv);
                        g_r.freeRtv.push_back(d.rtv);
                        g_r.freeRtv.push_back(d.abRtv);
                        h = g_viewHist.erase(h);
                    }
                    else
                        ++h;
                it = g_viewFeedback.erase(it);
                continue;
            }
            if (Target* real = Find(g_r.targets, g_r.targetAt, it->first, true); real && real->tex && real->writeNum == g_r.number)
            {
                Target& h = g_viewHist[uint64_t(g_drawView) << 32 | it->first];
                if (!h.tex)
                    h = MakeTarget(list, real->w, real->h);
                CopyTarget(list, *real, h);
            }
            ++it;
        }
    GpuMark(0);
    if (have && !shadow)
        StartReadbacks(list, f);
    GpuMark(0);

    // the displayed buffer into the window's picture rectangle
    const uint64_t dispfb = displayFb, display = f.display;
    const uint32_t fbp = uint32_t(dispfb & 0x1FF) * 32;
    Target* shown = ShownTarget(fbp);
    if (shown && display != 0) // DISPLAY not set: nothing is shown (black)
    {
        Target& t = *shown;
        Transition(list, t, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        uint32_t ow, oh, px, py, pw, ph;
        PresenterOutputSize(ow, oh);
        GetSettings().PictureRect(ow, oh, px, py, pw, ph);
        if (g_r.wide) // (a widened race picture: the whole window, UltrawideHud)
            px = 0, py = 0, pw = ow, ph = oh;
        // DISPLAY: DW/DH are in video clock units / lines; the frame buffer picture is magnified
        const uint32_t magh = uint32_t((display >> 23) & 0xF) + 1, magv = uint32_t((display >> 27) & 3) + 1;
        uint32_t dw = uint32_t((display >> 32) & 0xFFF) + 1, dh = uint32_t((display >> 44) & 0x7FF) + 1;
        float srcW = dw ? float(dw) / float(magh) : 640.0f, srcH = dh ? float(dh) / float(magv) : 448.0f;
        if (srcW < 64 || srcW > 1024)
            srcW = 640;
        // interlaced field mode (INT and FFMD): each field shows every other line, so the buffer
        // holds half of DH
        if ((f.smode2 & 3) == 3)
            srcH *= 0.5f;
        if (srcH < 64 || srcH > 1024)
            srcH = 448;
        const float x0 = float((dispfb >> 32) & 0x7FF), y0 = float((dispfb >> 43) & 0x7FF);
        GrowTarget(list, t, UINT(x0 + srcW), UINT(y0 + srcH));
        Transition(list, t, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        const float u0 = x0 / t.w, v0 = y0 / t.h, u1 = (x0 + srcW) / t.w, v1 = (y0 + srcH) / t.h;
        Vertex* q = vb + used;
        const float L = 2.0f * px / ow - 1, R = 2.0f * (px + pw) / ow - 1, T = 1 - 2.0f * py / oh, B = 1 - 2.0f * (py + ph) / oh;
        // colour: the shown rectangle (the filter stays inside it); w: filtered (clarity) or point
        const float fw = GetSettings().clarity ? 1.0f : 0.0f;
        const Vertex corners[6] = { { L, T, 0, 1, u0, v0, u1, v1, u0, v0, 1, fw }, { R, T, 0, 1, u0, v0, u1, v1, u1, v0, 1, fw }, { R, B, 0, 1, u0, v0, u1, v1, u1, v1, 1, fw },
                                    { L, T, 0, 1, u0, v0, u1, v1, u0, v0, 1, fw }, { R, B, 0, 1, u0, v0, u1, v1, u1, v1, 1, fw }, { L, B, 0, 1, u0, v0, u1, v1, u0, v1, 1, fw } };
        memcpy(q, corners, sizeof(corners));
        list->OMSetRenderTargets(1, &back, FALSE, nullptr);
        const D3D12_VIEWPORT vp{ 0, 0, float(ow), float(oh), 0, 1 };
        const D3D12_RECT rect{ 0, 0, LONG(ow), LONG(oh) };
        list->RSSetViewports(1, &vp);
        list->RSSetScissorRects(1, &rect);
        list->SetPipelineState(g_r.psoBlit.Get());
        list->SetGraphicsRootDescriptorTable(1, SrvGpu(t.srv));
        list->SetGraphicsRootDescriptorTable(2, SrvGpu(0));
        list->SetGraphicsRootDescriptorTable(3, SrvGpu(0));
        list->SetGraphicsRootDescriptorTable(4, SrvGpu(0));
        list->SetGraphicsRootDescriptorTable(5, SrvGpu(0));
        D3D12_VERTEX_BUFFER_VIEW vbv{ g_r.vb[g_r.frame]->GetGPUVirtualAddress() + UINT64(used) * sizeof(Vertex), 6 * sizeof(Vertex), sizeof(Vertex) };
        list->IASetVertexBuffers(0, 1, &vbv);
        // triple screen / VR stereo: a screen's or eye's frame into its part of the wide picture (which
        // goes to the window with the last one's); a picture with no new frame shows it again. VR also
        // draws each eye into the headset's pair image, and other pictures into the virtual screen's.
        const int views = MultiviewCount();
        const bool tri = !shadow && TripleShowing() && g_tri.view >= 0 && g_tri.view < views && used + 18 <= kMaxVertices;
        bool triHold = false; // (a picture before the last view's: nothing presented)
        // the shown picture over a whole target (its own viewport), at used + 6
        Vertex* fq = vb + used + 6;
        const Vertex full[6] = { { -1, 1, 0, 1, u0, v0, u1, v1, u0, v0, 1, fw }, { 1, 1, 0, 1, u0, v0, u1, v1, u1, v0, 1, fw }, { 1, -1, 0, 1, u0, v0, u1, v1, u1, v1, 1, fw },
                                 { -1, 1, 0, 1, u0, v0, u1, v1, u0, v0, 1, fw }, { 1, -1, 0, 1, u0, v0, u1, v1, u1, v1, 1, fw }, { -1, -1, 0, 1, u0, v0, u1, v1, u0, v1, 1, fw } };
        D3D12_VERTEX_BUFFER_VIEW fv{ vbv.BufferLocation + 6 * sizeof(Vertex), 6 * sizeof(Vertex), sizeof(Vertex) };
        if (used + 18 <= kMaxVertices)
            memcpy(fq, full, sizeof full);
        auto drawFull = [&](D3D12_CPU_DESCRIPTOR_HANDLE rt, float x, float y, float w, float h) {
            const D3D12_VIEWPORT v{ x, y, w, h, 0, 1 };
            const D3D12_RECT r{ LONG(x), LONG(y), LONG(x + w), LONG(y + h) };
            list->OMSetRenderTargets(1, &rt, FALSE, nullptr);
            list->RSSetViewports(1, &v);
            list->RSSetScissorRects(1, &r);
            list->IASetVertexBuffers(0, 1, &fv);
            g_cnt.worked = true, g_cnt.draws++, PresenterDraw(list, __LINE__, 6);
            list->OMSetRenderTargets(1, &back, FALSE, nullptr);
            list->RSSetViewports(1, &vp);
            list->RSSetScissorRects(1, &rect);
            list->IASetVertexBuffers(0, 1, &vbv);
        };
        // a ring of render targets the headset thread reads (src/host/xr.h): made at w x h
        auto vrTarget = [&](VrImage* ring, int& cur, uint32_t w, uint32_t h) -> VrImage& {
            VrImage& im = ring[cur];
            if (!im.tex || im.w != w || im.h != h)
            {
                if (im.tex)
                    ReleaseLater({ std::move(im.tex) });
                const D3D12_CLEAR_VALUE cv{ DXGI_FORMAT_R8G8B8A8_UNORM, { 0, 0, 0, 1 } };
                im.tex = Texture2D(w, h, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET, &cv);
                if (!im.rtv)
                    im.rtv = g_r.nextRtv++;
                g_r.device->CreateRenderTargetView(im.tex.Get(), nullptr, Rtv(im.rtv));
                const float black[4] = { 0, 0, 0, 1 };
                list->ClearRenderTargetView(Rtv(im.rtv), black, 0, nullptr);
                im.w = w, im.h = h;
            }
            return im;
        };
        if (tri)
        {
            if (!g_tri.tex || g_tri.w != ow || g_tri.h != oh)
            {
                if (g_tri.tex)
                    ReleaseLater({ std::move(g_tri.tex) });
                const D3D12_CLEAR_VALUE cv{ DXGI_FORMAT_R8G8B8A8_UNORM, { 0, 0, 0, 1 } };
                g_tri.tex = Texture2D(ow, oh, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET, &cv);
                if (!g_tri.rtv)
                    g_tri.rtv = g_r.nextRtv++, g_tri.srv = AllocSrv();
                g_r.device->CreateRenderTargetView(g_tri.tex.Get(), nullptr, Rtv(g_tri.rtv));
                MakeSrv(g_tri.tex.Get(), g_tri.srv);
                g_tri.w = ow, g_tri.h = oh;
                const float black[4] = { 0, 0, 0, 1 };
                list->ClearRenderTargetView(Rtv(g_tri.rtv), black, 0, nullptr);
                Log("%s: the window's picture %ux%u, %d views of %ux%u", MultiviewVr() ? "vr" : "triple", ow, oh, views, ow / unsigned(views), oh);
            }
            D3D12_RESOURCE_BARRIER tb{};
            tb.Transition.pResource = g_tri.tex.Get();
            tb.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            if (have && !g_tri.untagged && !g_triSkipSlot)
            {
                const float sw = float(ow) / float(views);
                // (whole pixels: a width the views don't divide evenly left a black column between two)
                const uint32_t xa = ow * uint32_t(g_tri.view) / uint32_t(views), xb = ow * uint32_t(g_tri.view + 1) / uint32_t(views);
                drawFull(Rtv(g_tri.rtv), float(xa), 0, float(xb - xa), float(oh));
                if (MultiviewVr())
                {
                    // the eye into its half of the headset's pair image
                    uint32_t ew, eh;
                    XrEyeSize(ew, eh);
                    if (ew && eh)
                    {
                        VrImage& im = vrTarget(g_vrPair, g_vrPairCur, ew * 2, eh);
                        drawFull(Rtv(im.rtv), float(ew * unsigned(g_tri.view)), 0, float(ew), float(eh));
                        // F7's HUD adjust mode: its panel in the eye, where the HUD's middle is (at the HUD's depth)
                        XrEyePoses ps;
                        if (VrHudAdjustOpen() && XrPoses(f.pose, ps))
                        {
                            const VrSettings& vs = GetSettings().vr;
                            const float s = std::clamp(float(ew) * 0.32f / 560.0f, 0.75f, 3.0f);
                            const float key = s * 7919.0f + vs.hudDistance * 101.0f + vs.hudFov;
                            OverlayPicture& o = g_vrHudPage;
                            bool ok = o.have && key == g_vrHudPageKey;
                            if (!ok)
                            {
                                ChasePageRow rows[2] = {};
                                strncpy_s(rows[0].label, "HUD distance", _TRUNCATE);
                                snprintf(rows[0].value, sizeof rows[0].value, "%.1f m", double(vs.hudDistance));
                                rows[0].fill = std::clamp((vs.hudDistance - 0.3f) / (5.0f - 0.3f), 0.0f, 1.0f);
                                strncpy_s(rows[1].label, "HUD size", _TRUNCATE);
                                snprintf(rows[1].value, sizeof rows[1].value, "%.0f deg", double(vs.hudFov));
                                rows[1].fill = std::clamp((vs.hudFov - 15.0f) / (100.0f - 15.0f), 0.0f, 1.0f);
                                uint32_t pw, ph;
                                VrHudPageCompose(s, rows, 2, -1, pw, ph, o.px);
                                ok = UploadOverlay(list, o, pw, ph);
                                if (ok)
                                    o.have = true, g_vrHudPageKey = key;
                            }
                            const int e = int(g_tri.view);
                            const float tl = tanf(ps.fov[e][0]), tr = tanf(ps.fov[e][1]), tu = tanf(ps.fov[e][2]), td = tanf(ps.fov[e][3]);
                            const float dx = ps.position[1][0] - ps.position[0][0], dy = ps.position[1][1] - ps.position[0][1], dz = ps.position[1][2] - ps.position[0][2];
                            const float ipd = std::clamp(sqrtf(dx * dx + dy * dy + dz * dz), 0.0f, 0.1f);
                            const float ex = (e ? 0.5f : -0.5f) * ipd;
                            if (ok && tr > tl && tu > td && o.w < ew && o.h < eh)
                            {
                                const float nx = (2 * (-ex / vs.hudDistance) - (tr + tl)) / (tr - tl), ny = -(tu + td) / (tu - td);
                                const float cxp = (nx + 1) * 0.5f * float(ew), cyp = (1 - ny) * 0.5f * float(eh);
                                const UINT px = UINT(std::clamp(cxp - float(o.w) * 0.5f, 0.0f, float(ew - o.w)));
                                const UINT py = UINT(std::clamp(cyp - float(o.h) * 0.5f, 0.0f, float(eh - o.h)));
                                CopyOverlay(list, o, im.tex.Get(), ew * unsigned(e) + px, py);
                                // and on the window's side by side picture, in the eye's half (as it fits)
                                const float sx = sw / float(ew), sy2 = float(oh) / float(eh);
                                if (sx > 0.999f && sy2 > 0.999f || (o.w <= UINT(sw) && o.h <= oh))
                                {
                                    const UINT wx = UINT(std::clamp(sw * float(e) + cxp * sx - float(o.w) * 0.5f, sw * float(e), sw * float(e + 1) - float(o.w)));
                                    const UINT wy = UINT(std::clamp(cyp * sy2 - float(o.h) * 0.5f, 0.0f, float(oh - o.h)));
                                    CopyOverlay(list, o, g_tri.tex.Get(), wx, wy);
                                }
                            }
                        }
                        if (g_tri.view == views - 1)
                        {
                            if (!g_vrPairBad) // (an eye left out: the headset keeps the last pair)
                            {
                                XrSubmitPair(im.tex.Get(), f.pose);
                                g_vrPairCur = (g_vrPairCur + 1) % kVrRing;
                            }
                            g_vrPairBad = false;
                        }
                    }
                }
            }
            if (have && !g_tri.untagged && g_triSkipSlot && MultiviewVr())
                g_vrPairBad = g_tri.view != views - 1; // (the last eye's: nothing is handed over this step)
            const bool present = g_tri.view == views - 1; // (the set whole: the last view's is in)
            if (present)
            {
                tb.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
                tb.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
                NoteBarrier(), list->ResourceBarrier(1, &tb);
                Vertex* wq = vb + used + 12;
                const Vertex whole[6] = { { -1, 1, 0, 1, 0, 0, 1, 1, 0, 0, 1, fw }, { 1, 1, 0, 1, 0, 0, 1, 1, 1, 0, 1, fw }, { 1, -1, 0, 1, 0, 0, 1, 1, 1, 1, 1, fw },
                                          { -1, 1, 0, 1, 0, 0, 1, 1, 0, 0, 1, fw }, { 1, -1, 0, 1, 0, 0, 1, 1, 1, 1, 1, fw }, { -1, -1, 0, 1, 0, 0, 1, 1, 0, 1, 1, fw } };
                memcpy(wq, whole, sizeof whole);
                D3D12_VERTEX_BUFFER_VIEW wv{ vbv.BufferLocation + 12 * sizeof(Vertex), 6 * sizeof(Vertex), sizeof(Vertex) };
                list->SetGraphicsRootDescriptorTable(1, SrvGpu(g_tri.srv));
                list->IASetVertexBuffers(0, 1, &wv);
                g_cnt.worked = true, g_cnt.draws++, PresenterDraw(list, __LINE__, 6);
                std::swap(tb.Transition.StateBefore, tb.Transition.StateAfter);
                NoteBarrier(), list->ResourceBarrier(1, &tb);
                list->SetGraphicsRootDescriptorTable(1, SrvGpu(t.srv));
                list->IASetVertexBuffers(0, 1, &vbv);
            }
            else
            {
                PresenterHoldPresent();
                triHold = true;
            }
        }
        else
        {
            g_cnt.worked = true, g_cnt.draws++, PresenterDraw(list, __LINE__, 6);
            // VR: the picture for the virtual screen (16:9, at the headset's eye height)
            if (!shadow && have && XrWantsFlat() && used + 18 <= kMaxVertices)
            {
                uint32_t ew, eh;
                XrEyeSize(ew, eh);
                const uint32_t h = std::clamp(eh ? eh : 1080u, 720u, 2160u) & ~1u, w = (h * 16 / 9) & ~1u;
                VrImage& im = vrTarget(g_vrFlat, g_vrFlatCur, w, h);
                drawFull(Rtv(im.rtv), 0, 0, float(w), float(h));
                XrSubmitFlat(im.tex.Get());
                g_vrFlatCur = (g_vrFlatCur + 1) % kVrRing;
            }
        }
        if (ReplayOn() && g_replay.drainAt == g_replay.drainEnd)
        {
            if (!g_replay.tex)
            {
                const D3D12_CLEAR_VALUE cv{ DXGI_FORMAT_R8G8B8A8_UNORM, { 0, 0, 0, 1 } };
                g_replay.tex = Texture2D(kReplayW * kReplayCols, kReplayH * (kReplaySlots / kReplayCols), D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET, &cv);
                g_replay.rtv = AllocRtv();
                g_r.device->CreateRenderTargetView(g_replay.tex.Get(), nullptr, Rtv(g_replay.rtv));
                g_replay.meta.resize(kReplaySlots);
                Log("gs renderer: GT4_REPLAY keeps the last %u pictures; F9 writes them", kReplaySlots);
            }
            const UINT slot = UINT(g_replay.count % kReplaySlots);
            const LONG sx = LONG(slot % kReplayCols * kReplayW), sy0 = LONG(slot / kReplayCols * kReplayH);
            const D3D12_RECT sr{ sx, sy0, sx + LONG(kReplayW), sy0 + LONG(kReplayH) };
            const float black[4] = { 0, 0, 0, 1 };
            const D3D12_CPU_DESCRIPTOR_HANDLE rr = Rtv(g_replay.rtv);
            list->ClearRenderTargetView(rr, black, 1, &sr);
            list->OMSetRenderTargets(1, &rr, FALSE, nullptr);
            const D3D12_VIEWPORT svp{ float(sx), float(sy0), float(kReplayW), float(kReplayH), 0, 1 };
            list->RSSetViewports(1, &svp);
            list->RSSetScissorRects(1, &sr);
            g_cnt.worked = true, g_cnt.draws++, PresenterDraw(list, __LINE__, 6);
            list->OMSetRenderTargets(1, &back, FALSE, nullptr);
            list->RSSetViewports(1, &vp);
            list->RSSetScissorRects(1, &rect);
            g_replay.meta[slot] = { hal::GameSeconds(), unsigned(g_r.number), shadow, unsigned((dispfb & 0x1FF) | ((dispfb >> 43) & 0x7FF) << 16), unsigned(f.why), unsigned(f.merged) };
            g_replay.count++;
        }
        // GT4_SHOT=t1,t2,...: at those seconds after the first frame, copy the shown picture to a
        // readback buffer and write it to frame_<t>.png in the working directory (a test aid that
        // never touches the desktop)
        static std::vector<double> shots = [] {
            std::vector<double> v;
            if (const char* e = getenv("GT4_SHOT"))
                for (const char* c = e; *c;)
                {
                    v.push_back(atof(c));
                    while (*c && *c != ',') c++;
                    if (*c) c++;
                }
            return v;
        }();
        const double now = hal::GameSeconds(); // game time, as GT4_INPUT
        if (!shadow && !triHold && !shots.empty() && now >= shots.front())
        {
            const double when = shots.front();
            shots.erase(shots.begin());
            // GT4_SHOT_PAD=n: also capture n target rows/columns past the shown picture
            static const UINT pad = getenv("GT4_SHOT_PAD") ? UINT(atoi(getenv("GT4_SHOT_PAD"))) : 0;
            // GT4_SHOT_WIN=1: capture the window's back buffer (what is presented) instead of the target
            static const bool win = getenv("GT4_SHOT_WIN") != nullptr;
            const UINT sc = Scale(), w = win ? ow : (UINT(srcW) + pad) * sc, h = win ? oh : (UINT(srcH) + pad) * sy;
            const UINT pitch = (w * 4 + 255) & ~255u;
            D3D12_HEAP_PROPERTIES hp{ D3D12_HEAP_TYPE_READBACK };
            D3D12_RESOURCE_DESC rd{};
            rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            rd.Width = UINT64(pitch) * h * 2; // (GT4_SHOT_FBP2: its copy in the second half)
            rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1;
            rd.SampleDesc.Count = 1;
            rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            ComPtr<ID3D12Resource> rb;
            if (SUCCEEDED(g_r.device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&rb))))
            {
                // GT4_SHOT_FBP=<fbp in blocks>: capture that render target instead of the shown one
                Target* tt = &t;
                if (const char* e = getenv("GT4_SHOT_FBP"))
                    if (auto f2 = g_r.targets.find(uint32_t(atoi(e))); f2 != g_r.targets.end())
                        tt = &f2->second, Transition(list, *tt, D3D12_RESOURCE_STATE_RENDER_TARGET);
                // GT4_SHOT_FBP2=<fbp>: also that target, from the same picture, to frame_<t>_b.png
                // (a pass's input and output side by side: two runs never quite agree)
                Target* t2 = nullptr;
                if (const char* e = getenv("GT4_SHOT_FBP2"); e && !win)
                    if (auto f2 = g_r.targets.find(uint32_t(atoi(e))); f2 != g_r.targets.end() && &f2->second != tt)
                        t2 = &f2->second, Transition(list, *t2, D3D12_RESOURCE_STATE_RENDER_TARGET);
                if (!win)
                    GrowTarget(list, *tt, UINT(x0) + UINT(srcW) + pad, UINT(y0) + UINT(srcH) + pad);
                DrawShaderPanel(list); // (this picture is presented here: the panel and toast go on it too)
                DrawMouseToast(list);
                DrawChaseOverlay(list);
                DrawTripleOverlay(list);
                ID3D12Resource* from = win ? PresenterBackBuffer() : tt->tex.Get();
                D3D12_RESOURCE_BARRIER bb{};
                bb.Transition.pResource = from;
                bb.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                bb.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
                bb.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
                if (win)
                    NoteBarrier(), list->ResourceBarrier(1, &bb);
                else
                    Transition(list, *tt, D3D12_RESOURCE_STATE_COPY_SOURCE);
                D3D12_TEXTURE_COPY_LOCATION dst{ rb.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT }, src{ from, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
                dst.PlacedFootprint.Footprint = { DXGI_FORMAT_R8G8B8A8_UNORM, w, h, 1, pitch };
                src.SubresourceIndex = 0;
                const D3D12_BOX box{ win ? 0 : UINT(x0) * sc, win ? 0 : UINT(y0) * sy, 0, (win ? 0 : UINT(x0) * sc) + w, (win ? 0 : UINT(y0) * sy) + h, 1 };
                g_cnt.worked = true, g_cnt.copies++, list->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
                if (t2)
                {
                    GrowTarget(list, *t2, UINT(x0) + UINT(srcW) + pad, UINT(y0) + UINT(srcH) + pad);
                    Transition(list, *t2, D3D12_RESOURCE_STATE_COPY_SOURCE);
                    D3D12_TEXTURE_COPY_LOCATION dst2 = dst, src2{ t2->tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
                    dst2.PlacedFootprint.Offset = UINT64(pitch) * h;
                    src2.SubresourceIndex = 0;
                    g_cnt.copies++, list->CopyTextureRegion(&dst2, 0, 0, 0, &src2, &box);
                    Transition(list, *t2, D3D12_RESOURCE_STATE_RENDER_TARGET);
                }
                if (win)
                {
                    std::swap(bb.Transition.StateBefore, bb.Transition.StateAfter);
                    NoteBarrier(), list->ResourceBarrier(1, &bb);
                }
                Transition(list, *tt, D3D12_RESOURCE_STATE_RENDER_TARGET);
                Transition(list, t, D3D12_RESOURCE_STATE_RENDER_TARGET);
                PresenterEndFrame();
                g_slotFence[g_r.frame] = PresenterLastFence();
                PresenterWaitIdle();
                SyncReadbacksDone(f);
                std::vector<uint8_t> rgba(size_t(w) * h * 4);
                void* m = nullptr;
                const D3D12_RANGE range{ 0, SIZE_T(rd.Width) };
                if (SUCCEEDED(rb->Map(0, &range, &m)))
                {
                    for (UINT y = 0; y < h; y++)
                        memcpy(&rgba[size_t(y) * w * 4], static_cast<uint8_t*>(m) + size_t(y) * pitch, size_t(w) * 4);
                    std::vector<uint8_t> rgba2;
                    if (t2)
                    {
                        rgba2.resize(rgba.size());
                        for (UINT y = 0; y < h; y++)
                            memcpy(&rgba2[size_t(y) * w * 4], static_cast<uint8_t*>(m) + size_t(pitch) * h + size_t(y) * pitch, size_t(w) * 4);
                        for (size_t i = 3; i < rgba2.size(); i += 4)
                            rgba2[i] = 255;
                    }
                    rb->Unmap(0, nullptr);
                    // GT4_SHOT_ALPHA=1: the alpha channel as grey (white: GS alpha 0x80) instead of the colours
                    static const bool shotAlpha = getenv("GT4_SHOT_ALPHA") != nullptr;
                    for (size_t i = 3; i < rgba.size(); i += 4)
                    {
                        if (shotAlpha)
                            rgba[i - 3] = rgba[i - 2] = rgba[i - 1] = rgba[i];
                        rgba[i] = 255;
                    }
                    char name[64];
                    if (t2)
                    {
                        snprintf(name, sizeof name, "frame_%g_b.png", when);
                        WritePng(name, w, h, rgba2);
                    }
                    snprintf(name, sizeof name, "frame_%g.png", when);
                    Log("gs renderer: wrote %s (%ux%u)%s frame %u dispfb %llX prims %u, frame clock %.2f s", name, w, h, WritePng(name, w, h, rgba) ? "" : " FAILED", unsigned(g_r.number), (unsigned long long)dispfb, unsigned(f.prims.size()), hal::FrameSeconds());
                    // GT4_SHOT_RAM=1: also write EE RAM from 0x600000 (the first mapped byte) to ram_<t>.bin, to set
                    // beside a PCSX2 state's eeMemory.bin (tools/pcsx2_drive.py --ram)
                    if (getenv("GT4_SHOT_RAM"))
                    {
                        snprintf(name, sizeof name, "ram_%g.bin", when);
                        if (FILE* fp = fopen(name, "wb"))
                        {
                            fwrite(reinterpret_cast<const void*>(uintptr_t(0x600000)), 1, (32u << 20) - 0x600000, fp);
                            fclose(fp);
                        }
                    }
                }
                return;
            }
        }
        // GT4_SHOT_SEQ=t,n[,t,n...]: from t seconds on, each of the next n shown pictures to
        // seq_<k>.png, copied out and written while the game runs on (a test aid for the pictures
        // between two VBLANKs, which GT4_SHOT's wait would make it miss); more pairs, later runs;
        // a time +t is t seconds after hal::MarkSeconds (GT4_SPEED_PC)
        static double seqFrom = 0;
        static std::vector<std::pair<double, int>> seqNext; // (a time +t: -1 - t)
        static int seqLeft = [] {
            const char* e = getenv("GT4_SHOT_SEQ");
            if (!e)
                return 0;
            for (const char* c = e; *c;)
            {
                const double t = *c == '+' ? -1.0 - atof(c + 1) : atof(c);
                c = strchr(c, ',');
                const int n = c ? std::min(atoi(c + 1), 1500) : 120;
                seqNext.emplace_back(t, n);
                if (c)
                    c = strchr(c + 1, ',');
                if (!c)
                    break;
                c++;
            }
            return 0;
        }();
        // F9: the next 150 pictures likewise (as many as wait to be written before any are skipped)
        static const double replayAuto = getenv("GT4_REPLAY_AUTO") ? atof(getenv("GT4_REPLAY_AUTO")) : 0.0;
        bool autoNow = false;
        if (ReplayOn() && replayAuto > 0 && have && !shadow)
        {
            const size_t np = f.prims.size();
            if (np >= 300 && g_replay.smallRun >= 10 && g_replay.autoLeft > 0)
                g_replay.autoDue = std::chrono::steady_clock::now() + std::chrono::nanoseconds(int64_t(replayAuto * 1e9));
            g_replay.smallRun = np <= 64 ? g_replay.smallRun + 1 : 0;
            if (g_replay.autoDue != std::chrono::steady_clock::time_point{} && std::chrono::steady_clock::now() >= g_replay.autoDue)
                autoNow = true;
        }
        // GT4_REPLAY_ALL=1: every shown picture is written, 512 at a time, numbered by its place in
        // the run (seq_<n>): a whole scripted tour without gaps
        static const bool replayAll = getenv("GT4_REPLAY_ALL") != nullptr;
        if (ReplayOn() && replayAll && g_replay.tex && g_replay.drainAt == g_replay.drainEnd && !shadow && g_replay.count - g_replay.allEnd >= 512)
        {
            g_replay.drainEnd = g_replay.count;
            g_replay.drainAt = std::max(g_replay.allEnd, g_replay.count > kReplaySlots ? g_replay.count - kReplaySlots : 0);
            if (g_replay.drainAt != g_replay.allEnd)
                Log("gs renderer: GT4_REPLAY_ALL: pictures %llu to %llu were overwritten before being written", (unsigned long long)g_replay.allEnd, (unsigned long long)g_replay.drainAt);
            g_replay.allEnd = g_replay.count;
            D3D12_RESOURCE_BARRIER bb{};
            bb.Transition = { g_replay.tex.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE };
            NoteBarrier(), list->ResourceBarrier(1, &bb);
        }
        else if (ReplayOn() && g_replay.tex && g_replay.drainAt == g_replay.drainEnd && !shadow && (autoNow || PresenterTakeCapture()))
        {
            if (autoNow)
                g_replay.autoDue = {}, g_replay.autoLeft--;
            g_replay.dumps++;
            g_replay.drainEnd = g_replay.count, g_replay.drainAt = g_replay.count > kReplaySlots ? g_replay.count - kReplaySlots : 0;
            D3D12_RESOURCE_BARRIER bb{};
            bb.Transition = { g_replay.tex.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE };
            NoteBarrier(), list->ResourceBarrier(1, &bb);
            Log("gs renderer: %s: writing the last %llu pictures (GT4_REPLAY) from seq_%d", autoNow ? "GT4_REPLAY_AUTO" : "F9", (unsigned long long)(g_replay.drainEnd - g_replay.drainAt), (g_replay.dumps - 1) * 10000);
        }
        if (g_replay.drainAt != g_replay.drainEnd)
        {
            size_t queued;
            {
                std::lock_guard lock(g_seq.m);
                queued = g_seq.ready.size() + g_seq.pending.size();
            }
            const UINT pitch = (kReplayW * 4 + 255) & ~255u;
            const uint64_t first = g_replay.drainEnd > kReplaySlots ? g_replay.drainEnd - kReplaySlots : 0;
            for (int k = 0; k < 16 && queued < 96 && g_replay.drainAt != g_replay.drainEnd; k++, queued++)
            {
                D3D12_HEAP_PROPERTIES hp{ D3D12_HEAP_TYPE_READBACK };
                D3D12_RESOURCE_DESC rd{};
                rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
                rd.Width = UINT64(pitch) * kReplayH;
                rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1;
                rd.SampleDesc.Count = 1;
                rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
                ComPtr<ID3D12Resource> rb;
                if (FAILED(g_r.device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&rb))))
                    break;
                const UINT slot = UINT(g_replay.drainAt % kReplaySlots);
                D3D12_TEXTURE_COPY_LOCATION dst{ rb.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT }, src{ g_replay.tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
                dst.PlacedFootprint.Footprint = { DXGI_FORMAT_R8G8B8A8_UNORM, kReplayW, kReplayH, 1, pitch };
                src.SubresourceIndex = 0;
                const UINT bx = slot % kReplayCols * kReplayW, by = slot / kReplayCols * kReplayH;
                const D3D12_BOX box{ bx, by, 0, bx + kReplayW, by + kReplayH, 1 };
                g_cnt.worked = true, g_cnt.copies++, list->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
                const ReplayMeta& m = g_replay.meta[slot];
                g_seq.pending.push_back({ std::move(rb), 0, kReplayW, kReplayH, pitch, replayAll ? int(g_replay.drainAt) : int(g_replay.drainAt - first) + (g_replay.dumps - 1) * 10000, m.when, m.frame, m.between, m.fbp, m.why, m.merged });
                g_replay.drainAt++;
            }
            if (g_replay.drainAt == g_replay.drainEnd)
            {
                D3D12_RESOURCE_BARRIER bb{};
                bb.Transition = { g_replay.tex.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET };
                NoteBarrier(), list->ResourceBarrier(1, &bb);
                Log("gs renderer: F9: the replay pictures are queued; keeping pictures again");
            }
        }
        if (!ReplayOn() && !shadow && PresenterTakeCapture() && seqLeft <= 0)
        {
            seqFrom = now, seqLeft = 150;
            Log("gs renderer: F9 capture: the next 150 pictures to seq_<k>.png");
        }
        if (seqLeft <= 0 && !seqNext.empty() && (seqNext.front().first >= 0.0 || hal::MarkSeconds() >= 0.0))
        {
            const double t = seqNext.front().first;
            seqFrom = t >= 0.0 ? t : hal::MarkSeconds() - 1.0 - t, seqLeft = seqNext.front().second;
            seqNext.erase(seqNext.begin());
        }
        size_t seqQueued = 0; // waiting to be written: past 150 (1.1 MB each), skip rather than run out of memory
        if (seqLeft > 0 && now >= seqFrom)
        {
            std::lock_guard lock(g_seq.m);
            seqQueued = g_seq.ready.size() + g_seq.pending.size();
        }
        if (seqLeft > 0 && now >= seqFrom && seqQueued > 150)
        {
            static bool told = false;
            if (!told)
                told = true, Log("gs renderer: GT4_SHOT_SEQ skips pictures, %zu waiting to be written", seqQueued);
        }
        // GT4_VIDEO: a race picture (the race loop showed one in the last 0.2 s) when no
        // GT4_SHOT_SEQ run is taking it
        int video = 0;
        if (VideoFps() && !(seqLeft > 0 && now >= seqFrom) && !shadow)
        {
            const int64_t at = hal::HfrRaceAt(), nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
            static int64_t lastVideo = 0;
            if (at && nowNs - at < 200000000)
            {
                video = lastVideo && nowNs - lastVideo < 2000000000 ? 1 : 2;
                lastVideo = nowNs;
            }
        }
        if (video || (seqLeft > 0 && now >= seqFrom && seqQueued <= 150))
        {
            const UINT sc = Scale(), w = UINT(srcW) * sc, h = UINT(srcH) * sy;
            const UINT pitch = (w * 4 + 255) & ~255u;
            D3D12_HEAP_PROPERTIES hp{ D3D12_HEAP_TYPE_READBACK };
            D3D12_RESOURCE_DESC rd{};
            rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            rd.Width = UINT64(pitch) * h;
            rd.Height = rd.DepthOrArraySize = rd.MipLevels = 1;
            rd.SampleDesc.Count = 1;
            rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            ComPtr<ID3D12Resource> rb;
            if (SUCCEEDED(g_r.device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&rb))))
            {
                Transition(list, t, D3D12_RESOURCE_STATE_COPY_SOURCE);
                D3D12_TEXTURE_COPY_LOCATION dst{ rb.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT }, src{ t.tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX };
                dst.PlacedFootprint.Footprint = { DXGI_FORMAT_R8G8B8A8_UNORM, w, h, 1, pitch };
                src.SubresourceIndex = 0;
                const D3D12_BOX box{ UINT(x0) * sc, UINT(y0) * sy, 0, UINT(x0) * sc + w, UINT(y0) * sy + h, 1 };
                g_cnt.worked = true, g_cnt.copies++, list->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
                static int seqIndex = 0;
                g_seq.pending.push_back({ std::move(rb), 0, w, h, pitch, video ? -1 : seqIndex++, now, unsigned(g_r.number), shadow, unsigned((dispfb & 0x1FF) | ((dispfb >> 43) & 0x7FF) << 16), unsigned(f.why), unsigned(f.merged), video });
                if (!video)
                    seqLeft--;
                g_seq.left = seqLeft;
            }
        }
        Transition(list, t, D3D12_RESOURCE_STATE_RENDER_TARGET);
    }
    DrawShaderPanel(list);
    DrawMouseToast(list);
    DrawChaseOverlay(list);
    DrawTripleOverlay(list);
    PresenterEndFrame();
    g_slotFence[g_r.frame] = PresenterLastFence();
    SeqCollect();
    if (!shadow)
        SyncReadbacksDone(f);
}

// ---- In-between pictures outside the race (menus, car previews, movies' surroundings) ----
// The race draws its own pictures between two simulation steps (the high frame rate loop,
// func_001016E8); everywhere else the game draws once a VBLANK. There the renderer draws the
// pictures in between itself, from the last frame and this one: each primitive of this frame that
// was drawn in the last one too (the same VU1 batch and vertex, or the same place in the order of
// the primitives of its kind and texture coordinates) is drawn where it was a part of the way back
// (positions, depth, colours and fog blended), the others as this frame has them. Picture k of n
// shows the frame (n-k)/n of a frame back, k/n of a frame after the frame's VBLANK; this frame
// comes last, (n-1)/n of a frame late. The pictures draw into copies of the targets (shadow).
extern "C" int gt4_hfr_on(void);
extern "C" int gt4_hfr_fixed(void);

namespace
{
constexpr int kInMax = 16;
constexpr int kMenuPictures = 2; // the adaptive menu pictures' cap: 120 fps
const double kFrameNs = 1e9 / 59.94;

// keys to indices, cleared by generation (tables that only grow: no allocations a frame). Clear
// sizes the table in use to the entries to come: a frame's tables are random reads, and tables
// bigger than they need (4 MB each) missed the caches on every one (the showroom: 12 ms a frame)
struct FlatMap
{
    struct E { uint64_t key; uint32_t value, gen; };
    std::vector<E> e;
    uint32_t mask = 0, gen = 1;
    void Clear(size_t entries)
    {
        size_t n = 1024;
        while (n < entries * 2 && n < (size_t(1) << 22))
            n <<= 1;
        if (n > e.size())
            e.assign(n, E{ 0, 0, 0 });
        mask = uint32_t(n - 1), gen++;
    }
    uint32_t Slot(uint64_t k) const { return uint32_t((k * 0x9E3779B97F4A7C15ull) >> 40) & mask; }
    uint32_t* Find(uint64_t k, bool add)
    {
        if (e.empty())
            return nullptr;
        for (uint32_t i = Slot(k), n = 0; n < 256; i = (i + 1) & mask, n++)
        {
            if (e[i].gen != gen)
            {
                if (!add)
                    return nullptr;
                e[i] = { k, 0, gen };
                return &e[i].value;
            }
            if (e[i].key == k)
                return &e[i].value;
        }
        return nullptr;
    }
};

struct InState
{
    hal::GsFrame prev;          // the frame before
    FlatMap byKey, count, total; // the frame before's primitives by key; occurrences of a kind; the frame before's
    std::vector<uint8_t> used;  // by the frame before's primitive: paired already
    struct Pair { Pair() {} uint32_t i; hal::GsVertex from[3], to[3]; }; // (left unset: a vector of them grows without clearing)
    std::vector<Pair> pairs;    // this frame's primitives that were drawn before
    std::vector<uint8_t> paired; // by this frame's primitive: paired by its key
    std::vector<int32_t> partner; // by this frame's primitive: the frame before's it goes with, or -1
    FlatMap moves, movesXY;     // a 3D vertex of this frame (VertexKey, PlaceKey) to a paired one sharing it: 1 + its primitive * 4 + vertex
    std::vector<uint32_t> batchPaired; // this frame's 3D primitives paired, in drawing order
    // PairBatchesInPlace: the frame before's batches (VU1 batch -> run index + 1, or ~0 when two
    // runs share it) and their runs; which of this frame's primitives the key search takes, which of
    // the frame before's it may pick; how far each one paired in place moved
    FlatMap batchRun;
    std::vector<uint32_t> runStart, runLen, orphans; // (orphans: this frame's new batches, start and length)
    std::vector<float> runMoveX, runMoveY; // (the moves of the runs paired in place: the scene's, by median)
    struct OrphanCand { double move; uint32_t o, r; }; // (a new batch's candidate run and how far it moved)
    std::vector<OrphanCand> orphanCands;
    std::vector<uint8_t> orphanDone;
    std::vector<uint8_t> runClaimed;
    std::vector<uint8_t> search, listed;
    std::vector<float> placeMoved;
    std::vector<uint32_t> fRuns; // this frame's batch runs with the frame before's of their batch: start, length, run
    std::vector<uint32_t> left;  // this frame's 3D primitives left unpaired (for the shared vertices)
    std::vector<uint32_t> strays; // of those, the ones sharing no vertex with a paired one
    struct Part { std::vector<Pair> pairs; std::vector<uint32_t> batchPaired, left; } parts[kInParts]; // (InWorkers' parts)
    double costNs = 0;         // a picture's cost (drawing and presenting), smoothed
    double lagNs = 0;           // a frame's arrival after its VBLANK, smoothed
    double planNsPerPrim = 0;   // InBetweenPlan's pairing, a primitive (this frame's and the one before's), smoothed
    int offFor = 0;             // frames in a row off (InBetweenPlan's probe)
    bool on = true;             // in-between pictures (adaptive: InBetweenPlan)
    int n = 1;                  // this frame's pictures (its own included)
    uint64_t shownFb = 0;       // DISPFB the in-between pictures show
    uint64_t prevShownBefore = 0; // DISPFB of the frame before the frame before
    double base = 0;            // steady_clock ns: the frame's VBLANK and the usual lag
} g_in;

uint64_t Mix(uint64_t h, uint64_t v) { return (h ^ v) * 0x100000001B3ull + (h >> 29); }

// FRAME and ZBUF without the buffer's address: a double-buffered screen draws its frames into
// two buffers by turns
uint64_t FrameState(uint64_t frame) { return frame & ~uint64_t(0x1FF); }
uint64_t ZbufState(uint64_t zbuf) { return zbuf & ~uint64_t(0x1FF); }

// The kind of a primitive that is not from a VU1 batch: its state (the texture as TEX0 selects
// it, not the per-frame texture index; what it reads from frame buffers is left out, as their
// buffers too go by turns)
bool Textured(const hal::GsPrim& p) { return (p.prim >> 4) & 1; }
// TEX0 without the texture's address when the texture is a frame buffer (double-buffered too),
// and without the texture's and CLUT's addresses when it is read from local memory: the game
// streams one image through slots that take turns (the event list's labels move from slot to slot
// as it scrolls); which image it is, SameTexels tells from the decoded pixels
uint64_t TexState(const hal::GsPrim& p)
{
    if (p.Mem())
        return p.tex0;
    return p.fbTex >= 0 ? p.tex0 & ~uint64_t(0x3FFF) : p.tex0 & ~(uint64_t(0x3FFF) | uint64_t(0x3FFF) << 37);
}
uint64_t Kind(const hal::GsPrim& p)
{
    uint64_t h = 0xCBF29CE484222325ull;
    h = Mix(h, uint64_t(p.type) | uint64_t(p.count) << 8 | uint64_t(p.prim) << 16);
    if (Textured(p)) // (an untextured one's TEX0 is whatever was left there)
        h = Mix(h, TexState(p)), h = Mix(h, p.tex1), h = Mix(h, p.clamp);
    h = Mix(h, p.alpha), h = Mix(h, p.test);
    return Mix(Mix(h, FrameState(p.frame)), ZbufState(p.zbuf));
}

// Each primitive's key in its frame: its VU1 batch and texture coordinates (a batch's vertex
// numbers shift as its culling drops other triangles: a model turning), or batch and vertex when
// untextured; else its kind, and a textured one's texture coordinates too: one glyph of a font,
// not every glyph (a menu draws its rows in another order from frame to frame, and a glyph is
// paired with its nearest copy among few) (BaseKey). Then how many with that came before it (WithOcc).
uint64_t BaseKey(const hal::GsPrim& p)
{
    uint64_t k;
    if (p.batch && !Textured(p))
        return p.batch ^ (uint64_t(p.vtx) * 0xC2B2AE3D27D4EB4Full);
    if (p.batch || Textured(p))
    {
        k = p.batch ? Mix(p.batch, uint64_t(p.type) | uint64_t(p.count) << 8) : Kind(p);
        const bool fst = (p.prim >> 8) & 1;
        for (int i = 0; i < p.count; i++)
        {
            const hal::GsVertex& v = p.v[i];
            const float q = fst || v.q == 0.0f ? 1.0f : v.q;
            k = Mix(k, uint64_t(uint32_t(int32_t(std::lround(v.s / q * 4096.0f)))) | uint64_t(uint32_t(int32_t(std::lround(v.t / q * 4096.0f)))) << 32);
        }
    }
    else
        k = Kind(p);
    return k;
}
uint64_t WithOcc(uint64_t k, uint32_t occ) { return Mix(k, 0x5bd1e995ull + occ) | 1ull << 63; }
uint32_t Occurrence(uint64_t k, FlatMap& count)
{
    uint32_t* n = count.Find(k, true);
    return n ? (*n)++ : 0xFFFFFFFFu;
}

// a vertex by its place (x, y, z exactly: the passes of a model and its neighbouring triangles
// share them), or by x and y alone (a pass drawn a little nearer or further)
uint64_t PlaceKey(const hal::GsVertex& v)
{
    uint32_t x, y;
    memcpy(&x, &v.x, 4), memcpy(&y, &v.y, 4);
    return Mix(uint64_t(x) | uint64_t(y) << 32, 0x165667B19E3779F9ull);
}
uint64_t VertexKey(const hal::GsVertex& v) { return Mix(Mix(PlaceKey(v), v.z), 0x27D4EB2Full); }

// the interlaced field's offset the picture takes out of a primitive again (DrawPicture's dy): the
// game moves XYOFFSET a quarter line on alternate fields, so a still primitive's vertices go half a
// line up and down by turns, and it is shown where y + this is
float FieldDy(const hal::GsFrame& f, const hal::GsPrim& p)
{
    return (f.smode2 & 3) == 3 ? (float((p.xyoffset >> 32) & 0xF) - 8.0f) / 16.0f : 0.0f;
}

bool Near(float a, float b) { return std::fabs(a - b) <= 1e-3f * std::max(1.0f, std::fabs(b)); }

// whether a primitive covers any pixels and, blended by its alpha, leaves any mark
bool Shows(const hal::GsPrim& p)
{
    const hal::GsVertex *v = p.v;
    if (p.type < 3)
        return true; // (points and lines are not drawn)
    if (p.type == 6 ? std::fabs(v[1].x - v[0].x) < 0.5f || std::fabs(v[1].y - v[0].y) < 0.5f
                    : std::fabs((v[1].x - v[0].x) * (v[2].y - v[0].y) - (v[2].x - v[0].x) * (v[1].y - v[0].y)) < 0.5f)
        return false;
    // ALPHA (A - B) * C + D with A Cs, B Cd, C As, D Cd: the usual blend, nothing at As 0
    if (((p.prim >> 6) & 1) && (p.alpha & 0xFF) == 0x44)
    {
        bool any = false;
        for (int k = 0; k < p.count; k++)
            any |= (p.v[k].rgba >> 24) != 0;
        return any;
    }
    return true;
}

// whether a primitive of the frame before (a, from fa) shows the same texels as one of this frame
// (b): the game streams different images through one place in local memory (the event list's
// banners take turns in a few), so the same TEX0 is not the same picture. Textures are shared by
// content (gs.cpp), and else compared over the texels b reads.
uint64_t g_texelBytes = 0, g_texelCalls = 0, g_searchSteps = 0, g_searches = 0; // (GT4_INB_TIMING)
bool SameTexels(const hal::GsFrame& fa, const hal::GsPrim& a, const hal::GsFrame& fb, const hal::GsPrim& b)
{
    if (!Textured(b) || a.Mem() || b.Mem() || a.fbTex >= 0 || b.fbTex >= 0)
        return true; // (frame buffers and indices read from targets: as TEX0 says)
    if (a.tex < 0 || b.tex < 0 || size_t(a.tex) >= fa.textures.size() || size_t(b.tex) >= fb.textures.size())
        return a.tex < 0 && b.tex < 0;
    const hal::GsTexture *ta = fa.textures[size_t(a.tex)].get(), *tb = fb.textures[size_t(b.tex)].get();
    if (ta == tb)
        return true;
    if (!ta || !tb || ta->w != tb->w || ta->h != tb->h || ta->w == 0 || ta->h == 0)
        return false;
    if (ta->hash == tb->hash)
        return true; // (DecodeTexture's hash of the pixels)
    const bool fst = (b.prim >> 8) & 1;
    float u0 = 1e30f, u1 = -1e30f, v0 = 1e30f, v1 = -1e30f;
    for (int k = 0; k < b.count; k++)
    {
        const hal::GsVertex& v = b.v[k];
        const float q = fst || v.q == 0.0f ? 1.0f : v.q;
        const float u = fst ? v.s : v.s / q * float(tb->w), t = fst ? v.t : v.t / q * float(tb->h);
        u0 = std::min(u0, u), u1 = std::max(u1, u), v0 = std::min(v0, t), v1 = std::max(v1, t);
    }
    if (!Finite(u0) || !Finite(u1) || !Finite(v0) || !Finite(v1))
        return false;
    // the texels it can show: u0..u1 are texel edges (the last one ceil(u1) - 1), and a region
    // clamp (CLAMP WMS/WMT 2) keeps reads inside MINU..MAXU, MINV..MAXV. L's Home's icons sit in
    // 128 x 128 slots that move each frame, clamped to their 94 x 88 texels; the texels past those
    // are whatever the slot held, and compared they left every icon unpaired (drawn a frame ahead
    // in each in-between picture, then back where the real picture has it: the icons flickered)
    float ux0 = std::floor(u0), ux1 = std::max(ux0, std::ceil(u1) - 1.0f), vy0 = std::floor(v0), vy1 = std::max(vy0, std::ceil(v1) - 1.0f);
    if ((b.clamp & 3) == 2)
        ux0 = std::max(ux0, float((b.clamp >> 4) & 0x3FF)), ux1 = std::min(ux1, float((b.clamp >> 14) & 0x3FF));
    if (((b.clamp >> 2) & 3) == 2)
        vy0 = std::max(vy0, float((b.clamp >> 24) & 0x3FF)), vy1 = std::min(vy1, float((b.clamp >> 34) & 0x3FF));
    if (ux1 < ux0 || vy1 < vy0)
        return false;
    const uint32_t x0 = uint32_t(std::clamp(ux0, 0.0f, float(tb->w - 1))), x1 = uint32_t(std::clamp(ux1, 0.0f, float(tb->w - 1)));
    const uint32_t y0 = uint32_t(std::clamp(vy0, 0.0f, float(tb->h - 1))), y1 = uint32_t(std::clamp(vy1, 0.0f, float(tb->h - 1)));
    g_texelCalls++, g_texelBytes += uint64_t(y1 - y0 + 1) * (x1 - x0 + 1) * 4;
    for (uint32_t y = y0; y <= y1; y++)
        if (memcmp(&ta->pixels[size_t(y) * ta->w + x0], &tb->pixels[size_t(y) * tb->w + x0], size_t(x1 - x0 + 1) * 4) != 0)
            return false;
    return true;
}

// how far apart two primitives of one key are: their vertices' furthest x or y (GS pixels)
float Apart(const hal::GsPrim& a, const hal::GsPrim& b)
{
    if (a.count != b.count)
        return INFINITY;
    float d = 0.0f;
    for (int k = 0; k < b.count; k++)
    {
        const float e = std::max(std::fabs(a.v[k].x - b.v[k].x), std::fabs(a.v[k].y - b.v[k].y));
        if (!Finite(e))
            return INFINITY;
        d = std::max(d, e);
    }
    return d;
}

// whether a and b (a the frame before's, fa; b this frame's, fb) are one primitive that moved; how far it went
bool SamePrim(const hal::GsFrame& fa, const hal::GsPrim& a, const hal::GsFrame& fb, const hal::GsPrim& b, float& moved)
{
    if (a.type != b.type || a.count != b.count || a.prim != b.prim || (Textured(b) && TexState(a) != TexState(b)) || FrameState(a.frame) != FrameState(b.frame) || a.alpha != b.alpha ||
        a.test != b.test || ZbufState(a.zbuf) != ZbufState(b.zbuf))
        return false;
    const bool fst = (b.prim >> 8) & 1;
    moved = 0.0f;
    for (int k = 0; k < b.count; k++)
    {
        const hal::GsVertex &u = a.v[k], &v = b.v[k];
        // a pair is one primitive only where it shows the same texels
        // (STQ: S/Q and T/Q; Q itself goes with the depth of a quad drawn in perspective)
        if (Textured(b))
        {
            if (fst ? !Near(u.s, v.s) || !Near(u.t, v.t)
                    : u.q == 0.0f || v.q == 0.0f || !Near(u.s / u.q, v.s / v.q) || !Near(u.t / u.q, v.t / v.q))
                return false;
        }
        if (!Finite(u.x) || !Finite(u.y))
            return false;
        moved = std::max(moved, std::max(std::fabs(u.x - v.x), std::fabs(u.y - v.y)));
    }
    // one that shows nothing at either end (no area, or blended in wholly transparent) is not
    // blended: halfway it would show (a bar shrunk to nothing as it fades in)
    return moved <= 128.0f && Shows(a) && Shows(b) && SameTexels(fa, a, fb, b); // GS pixels: further is another thing, or a cut
}

size_t g_runsMissing = 0, g_runsOrder = 0, g_runsOtherLen = 0, g_runsUnlined = 0; // (GT4_INB_TIMING: triangles)

// this frame's batch run f[i, i + len) against the frame before's p[s, s + len), triangle by
// triangle (partner and placeMoved set for each); how many line up, and their moves summed
uint32_t LineUp(const hal::GsFrame& p, const hal::GsFrame& f, uint32_t s, uint32_t i, uint32_t len, double& sum)
{
    uint32_t lined = 0;
    sum = 0.0;
    for (uint32_t k = 0; k < len; k++)
    {
        const hal::GsPrim &a = p.prims[s + k], &b = f.prims[i + k];
        float moved = 0.0f;
        bool ok = !g_in.used[s + k] && a.vtx == b.vtx && a.type == b.type && a.count == b.count && a.prim == b.prim && (!Textured(b) || TexState(a) == TexState(b)) &&
                  FrameState(a.frame) == FrameState(b.frame) && a.alpha == b.alpha && a.test == b.test && ZbufState(a.zbuf) == ZbufState(b.zbuf);
        for (int q = 0; q < b.count && ok; q++)
        {
            ok = Finite(a.v[q].x) && Finite(a.v[q].y);
            moved = std::max(moved, std::max(std::fabs(a.v[q].x - b.v[q].x), std::fabs(a.v[q].y - b.v[q].y)));
        }
        ok = ok && moved <= 128.0f; // (shown or not: a triangle edge-on or culled to nothing in one frame turns into view in the next)
        g_in.partner[i + k] = ok ? int32_t(s + k) : -1;
        g_in.placeMoved[i + k] = moved;
        lined += ok;
        sum += ok ? moved : 0.0f;
        if ((k + 1 - lined) * 10 > len)
            break; // (it will not line up: the rest left unset)
    }
    return lined;
}

// whether the frame before's run p[s, s + len) shows the same image as this frame's f[i, i + len):
// the texels of each textured triangle whose texture differs from the one before it. The world
// map's country flags are one model each drawn with its own flag through one texture slot, so by
// shape and state any flag lines up with any other, and an in-between swung a flag's triangles
// across to its neighbour (torn flags); the event rings share their ring texture and differ only
// in the inset flag (American Events swung in from European Events as it came on screen).
bool SameImage(const hal::GsFrame& p, uint32_t s, const hal::GsFrame& f, uint32_t i, uint32_t len)
{
    const hal::GsPrim* last = nullptr;
    for (uint32_t k = 0; k < len; k++)
    {
        const hal::GsPrim &a = p.prims[s + k], &b = f.prims[i + k];
        if (!Textured(b) || (last && last->tex0 == b.tex0 && last->tex1 == b.tex1 && last->clamp == b.clamp))
            continue;
        last = &b;
        if (Textured(a) && !SameTexels(p, a, f, b))
            return false;
    }
    return true;
}

// 3D batches in place. A VU1 batch (GsPrim::batch: its program and data, unique within a frame)
// drawn with as many triangles as the frame before drew in it is the same model with the same
// culling: its k-th triangle is the frame before's k-th, its vertex number (vtx) too. Those
// pair by place, one table lookup a batch rather than several a triangle (the garage's turning
// car: 25,000 triangles, 10 ms by key). Their texture coordinates need not match: a
// reflection pass's follow the view (by key those went unpaired, then by shared vertices), and
// the in-betweens draw this frame's coordinates where the triangle was. A batch the frame before
// did not have (its data built at another address each frame: two fifths of the car) goes with
// one of the frame before's unclaimed batches in drawing order: of the next few as long, the
// one that lines up and moved least (not the wheel beside it). A batch with another count
// (culling changed), or whose triangles do not line up (nine in ten: same state, vertex number,
// under 128 GS pixels off, shown or not), is left to the key search. Returns the triangles of this
// frame in batches paired in place.
size_t PairBatchesInPlace(const hal::GsFrame& p, const hal::GsFrame& f)
{
    g_runsMissing = g_runsOrder = g_runsOtherLen = g_runsUnlined = 0;
    g_in.search.assign(f.prims.size(), 1);
    g_in.listed.assign(p.prims.size(), 1);
    g_in.placeMoved.resize(f.prims.size());
    g_in.runStart.clear(), g_in.runLen.clear(), g_in.runClaimed.clear(), g_in.orphans.clear();
    g_in.batchRun.Clear(p.prims.size() / 8 + 64);
    for (uint32_t i = 0; i < p.prims.size();)
    {
        const uint64_t batch = p.prims[i].batch;
        uint32_t e = i + 1;
        if (!batch)
        {
            i = e;
            continue;
        }
        while (e < p.prims.size() && p.prims[e].batch == batch)
            e++;
        if (uint32_t* v = g_in.batchRun.Find(batch, true))
            *v = *v ? ~0u : uint32_t(g_in.runStart.size() + 1); // (~0: the batch came twice)
        g_in.runStart.push_back(i), g_in.runLen.push_back(e - i), g_in.runClaimed.push_back(0);
        i = e;
    }
    const auto accept = [&](uint32_t s, uint32_t i, uint32_t len) {
        for (uint32_t k = 0; k < len; k++)
        {
            g_in.search[i + k] = 0, g_in.listed[s + k] = 0;
            if (g_in.partner[i + k] >= 0)
                g_in.used[s + k] = 1;
        }
    };
    const auto drop = [&](uint32_t i, uint32_t len) {
        for (uint32_t k = 0; k < len; k++)
            g_in.partner[i + k] = -1;
    };
    // this frame's batches: with the frame before's run of the same batch (each claimed once), or new
    g_in.fRuns.clear();
    for (uint32_t i = 0; i < f.prims.size();)
    {
        const uint64_t batch = f.prims[i].batch;
        uint32_t e = i + 1;
        if (!batch)
        {
            i = e;
            continue;
        }
        while (e < f.prims.size() && f.prims[e].batch == batch)
            e++;
        const uint32_t len = e - i;
        const uint32_t* v = g_in.batchRun.Find(batch, false);
        if (!v || *v == 0 || *v == ~0u || g_in.runClaimed[*v - 1])
        {
            g_in.orphans.push_back(i), g_in.orphans.push_back(len); // (by drawing order below)
            i = e;
            continue;
        }
        const uint32_t r = *v - 1;
        g_in.runClaimed[r] = 1;
        if (g_in.runLen[r] != len)
            g_runsOtherLen += len;
        else
            g_in.fRuns.push_back(i), g_in.fRuns.push_back(len), g_in.fRuns.push_back(r);
        i = e;
    }
    // lined up across the workers (each run its own triangles), a part by drawing place
    std::atomic<size_t> placedAll{ 0 }, unlinedAll{ 0 };
    g_inWorkers.Run([&](unsigned part) {
        size_t lo, hi, placedHere = 0, unlinedHere = 0;
        PartOf(f.prims.size(), part, lo, hi);
        for (size_t x = 0; x < g_in.fRuns.size(); x += 3)
        {
            const uint32_t i = g_in.fRuns[x], len = g_in.fRuns[x + 1], s = g_in.runStart[g_in.fRuns[x + 2]];
            if (i < lo || i >= hi)
                continue;
            double sum;
            if (LineUp(p, f, s, i, len, sum) * 10 >= len * 9)
                accept(s, i, len), placedHere += len;
            else
                unlinedHere += len, drop(i, len);
        }
        placedAll += placedHere, unlinedAll += unlinedHere;
    });
    size_t placed = placedAll.load();
    g_runsUnlined = unlinedAll.load();
    // the scene's move: the median of the runs paired in place (each its first vertex). A new batch
    // goes only where it moved about as the scene did: by shape, state and texels one event ring is
    // another, and American Events coming on screen took European Events' ring 128 pixels off
    // (swung in from it). Few runs paired in place (a model all new): any move, as before.
    g_in.runMoveX.clear(), g_in.runMoveY.clear();
    for (size_t x = 0; x < g_in.fRuns.size(); x += 3)
    {
        const uint32_t i = g_in.fRuns[x];
        if (g_in.search[i] || g_in.partner[i] < 0)
            continue;
        const hal::GsVertex &a = p.prims[size_t(g_in.partner[i])].v[0], &b = f.prims[i].v[0];
        g_in.runMoveX.push_back(b.x - a.x), g_in.runMoveY.push_back(b.y - a.y);
    }
    const bool sceneKnown = g_in.runMoveX.size() >= 4;
    float sceneX = 0.0f, sceneY = 0.0f;
    if (sceneKnown)
    {
        const size_t mid = g_in.runMoveX.size() / 2;
        std::nth_element(g_in.runMoveX.begin(), g_in.runMoveX.begin() + ptrdiff_t(mid), g_in.runMoveX.end());
        std::nth_element(g_in.runMoveY.begin(), g_in.runMoveY.begin() + ptrdiff_t(mid), g_in.runMoveY.end());
        sceneX = g_in.runMoveX[mid], sceneY = g_in.runMoveY[mid];
    }
    // the batches new to this frame, against the frame before's unclaimed ones: each one's
    // candidates that line up (of the next few unclaimed after the one the new batch before it
    // liked best, and of those about as far into the frame before as it is into this frame), then
    // taken least move first across all of them. First come first served in drawing order, a
    // section of the License Center cone whose triangle count changed took the one other section
    // with its new count, 6 pixels below, from the section it belonged to (the cone pulled apart).
    g_in.orphanCands.clear();
    g_in.orphanDone.assign(g_in.orphans.size() / 2, 0);
    size_t cursor = 0;
    for (size_t o = 0; o < g_in.orphans.size(); o += 2)
    {
        const uint32_t i = g_in.orphans[o], len = g_in.orphans[o + 1];
        while (cursor < g_in.runStart.size() && g_in.runClaimed[cursor])
            cursor++;
        size_t liked = SIZE_MAX;
        double likedMove = INFINITY;
        const auto consider = [&](size_t r) {
            if (g_in.runLen[r] != len || !SameImage(p, g_in.runStart[r], f, i, len))
                return;
            if (sceneKnown)
            {
                const hal::GsVertex &a = p.prims[g_in.runStart[r]].v[0], &b = f.prims[i].v[0];
                if (!(std::max(std::fabs(b.x - a.x - sceneX), std::fabs(b.y - a.y - sceneY)) <= 48.0f))
                    return;
            }
            double sum;
            const uint32_t lined = LineUp(p, f, g_in.runStart[r], i, len, sum);
            if (lined * 10 < len * 9)
                return;
            const double move = sum / double(std::max(lined, 1u));
            g_in.orphanCands.push_back({ move, uint32_t(o / 2), uint32_t(r) });
            if (move < likedMove)
                liked = r, likedMove = move;
        };
        for (size_t r = cursor, tried = 0; r < g_in.runStart.size() && tried < 8; r++)
            if (!g_in.runClaimed[r])
                tried++, consider(r);
        const size_t at = size_t(std::lower_bound(g_in.runStart.begin(), g_in.runStart.end(), i) - g_in.runStart.begin());
        for (size_t r = at, tried = 0; r < g_in.runStart.size() && tried < 8; r++)
            if (r >= cursor + 8 && !g_in.runClaimed[r])
                tried++, consider(r);
        for (size_t r = at, tried = 0; r > 0 && tried < 8; r--)
            if (!g_in.runClaimed[r - 1])
                tried++, r - 1 < cursor || r - 1 >= cursor + 8 ? consider(r - 1) : void();
        if (liked != SIZE_MAX)
            cursor = liked + 1;
    }
    std::sort(g_in.orphanCands.begin(), g_in.orphanCands.end(), [](const InState::OrphanCand& x, const InState::OrphanCand& y) {
        return x.move != y.move ? x.move < y.move : x.o != y.o ? x.o < y.o : x.r < y.r;
    });
    for (const InState::OrphanCand& c : g_in.orphanCands)
    {
        if (g_in.orphanDone[c.o] || g_in.runClaimed[c.r])
            continue;
        const uint32_t i = g_in.orphans[size_t(c.o) * 2], len = g_in.orphans[size_t(c.o) * 2 + 1];
        double sum;
        LineUp(p, f, g_in.runStart[c.r], i, len, sum);
        accept(g_in.runStart[c.r], i, len);
        placed += len;
        g_in.runClaimed[c.r] = 1, g_in.orphanDone[c.o] = 1, g_runsOrder += len;
    }
    for (size_t o = 0; o < g_in.orphans.size(); o += 2)
        if (!g_in.orphanDone[o / 2])
            g_runsMissing += g_in.orphans[o + 1], drop(g_in.orphans[o], g_in.orphans[o + 1]);
    return placed;
}

// v (not from or to) a of the way from from to to. (Field by field into v: a vertex built whole and
// copied out went through memory in parts, stored and loaded back in other sizes, and stalled.)
__forceinline void Blend(hal::GsVertex& v, const hal::GsVertex& from, const hal::GsVertex& to, float a, bool stq)
{
    // texture coordinates as this frame has them; in perspective, Q blended
    if (stq && to.q != 0.0f && Finite(from.q))
    {
        const float q = from.q + (to.q - from.q) * a;
        v.q = q, v.s = to.s / to.q * q, v.t = to.t / to.q * q;
    }
    else
        v.s = to.s, v.t = to.t, v.q = to.q;
    v.x = from.x + (to.x - from.x) * a;
    v.y = from.y + (to.y - from.y) * a;
    v.z = TruncU32(U32ToDouble(from.z) + (U32ToDouble(to.z) - U32ToDouble(from.z)) * double(a) + 0.5);
    // the four colour bytes x + (y - x) * a + 0.5, truncated: in one register, the same float
    // operations lane by lane
    const __m128i zero = _mm_setzero_si128();
    const __m128 x = _mm_cvtepi32_ps(_mm_unpacklo_epi16(_mm_unpacklo_epi8(_mm_cvtsi32_si128(int(from.rgba)), zero), zero));
    const __m128 y = _mm_cvtepi32_ps(_mm_unpacklo_epi16(_mm_unpacklo_epi8(_mm_cvtsi32_si128(int(to.rgba)), zero), zero));
    const __m128i c = _mm_cvttps_epi32(_mm_add_ps(_mm_add_ps(x, _mm_mul_ps(_mm_sub_ps(y, x), _mm_set1_ps(a))), _mm_set1_ps(0.5f)));
    v.rgba = uint32_t(_mm_cvtsi128_si32(_mm_packus_epi16(_mm_packs_epi32(c, zero), zero)));
    v.fog = uint8_t(float(from.fog) + (float(to.fog) - float(from.fog)) * a + 0.5f);
}

// GT4_MENU_HFR=0 turns the renderer's in-between pictures off (frame_interpolation does both)
bool InBetweenOn()
{
    static const bool on = !(getenv("GT4_MENU_HFR") && atoi(getenv("GT4_MENU_HFR")) == 0);
    return on && gt4_hfr_on();
}
}

// this frame becomes the frame before (the one before that goes back: GsRecycle)
void KeepFrame(hal::GsFrame& f)
{
    g_in.prevShownBefore = g_in.prev.displayFb;
    std::swap(g_in.prev, f);
}
double InCostNs() { return g_in.costNs; }
uint64_t InShownFb() { return g_in.shownFb; }
double InLagNs() { return g_in.lagNs; }
// a picture's cost: every frame's own picture and each in-between one (drawing and presenting;
// the wait for a free frame slot included)
void NoteCost(std::chrono::steady_clock::duration d)
{
    if (SeqBusy())
        return;
    const double ns = double(std::chrono::duration_cast<std::chrono::nanoseconds>(d).count());
    g_in.costNs = g_in.costNs > 0 ? g_in.costNs + (ns - g_in.costNs) * 0.1 : ns;
}

namespace
{
void Box(const hal::GsPrim& q, float& x0, float& y0, float& x1, float& y1)
{
    x0 = y0 = INFINITY, x1 = y1 = -INFINITY;
    for (int k = 0; k < q.count; k++)
        x0 = std::min(x0, q.v[k].x), x1 = std::max(x1, q.v[k].x), y0 = std::min(y0, q.v[k].y), y1 = std::max(y1, q.v[k].y);
}

// where a primitive of this frame (b) was, as its partner of the frame before (a) has it, in this frame's field
void Was(const hal::GsFrame& p, const hal::GsPrim& a, const hal::GsFrame& f, const hal::GsPrim& b, hal::GsVertex* was)
{
    const float field = FieldDy(p, a) - FieldDy(f, b);
    for (int k = 0; k < b.count; k++)
        was[k] = a.v[k], was[k].y += field;
}

// b (this frame's i-th) paired with a: its move from where a was shown, in this frame's field (its
// own field's offset taken out with this one's), unless it is unchanged
void AddPair(const hal::GsFrame& p, const hal::GsPrim& a, const hal::GsFrame& f, const hal::GsPrim& b, uint32_t i, std::vector<InState::Pair>& pairs)
{
    hal::GsVertex was[3];
    Was(p, a, f, b, was);
    bool same = true;
    for (int k = 0; k < b.count; k++)
    {
        const hal::GsVertex &u = was[k], &v = b.v[k];
        same = same && u.x == v.x && u.y == v.y && u.z == v.z && u.rgba == v.rgba && u.fog == v.fog;
    }
    if (same)
        return; // (unchanged: as it is)
    InState::Pair& q = pairs.emplace_back();
    q.i = i;
    for (int k = 0; k < b.count; k++)
        q.from[k] = was[k], q.to[k] = b.v[k];
}

// The glyphs of a line of text move as one. Each glyph is paired with the nearest copy of itself,
// and a list that re-bases as it scrolls (the event list: its rows shift one down while the
// scroll moves on) leaves the nearest copy of a word's letters in another row, another word: the
// in-between pictures tore "4WD Challenge" apart. A line (2D primitives of one look, side by side
// along one row, in whatever order they are drawn: a word's letters and their shadows take turns)
// takes the move most of its glyphs make, each glyph the copy of itself that move puts it on. On
// a line moving sideways, the glyphs with no such copy at the end it comes from go that way too,
// from where the move puts them before: L's Home slides
// its menu in from the screen's edge, letters appear at the edge as it comes, and drawn where they
// end up in every in-between picture they jumbled the words ("Stfaus"). A line with no clear move
// is not blended (it jumps, as the game's frames do).
void AgreeRuns(const hal::GsFrame& p, const hal::GsFrame& f)
{
    const size_t n = f.prims.size();
    std::vector<uint8_t> changed(n, 0);
    bool any = false;
    // the candidates, by look and then left edge
    struct Cand { uint64_t tex, tex1, alpha, frame; uint32_t shape, i; float x0, y0, x1, y1; };
    std::vector<Cand> cand;
    for (uint32_t i = 0; i < n; i++)
    {
        const hal::GsPrim& h = f.prims[i];
        if (h.batch || !Textured(h) || h.type < 3)
            continue;
        Cand& c = cand.emplace_back();
        c.tex = TexState(h), c.tex1 = h.tex1, c.alpha = h.alpha, c.frame = h.frame, c.shape = uint32_t(h.type) | uint32_t(h.count) << 8, c.i = i;
        Box(h, c.x0, c.y0, c.x1, c.y1);
    }
    if (cand.size() < 3)
        return;
    const auto sameLook = [](const Cand& a, const Cand& b) { return a.tex == b.tex && a.tex1 == b.tex1 && a.alpha == b.alpha && a.frame == b.frame && a.shape == b.shape; };
    std::sort(cand.begin(), cand.end(), [](const Cand& a, const Cand& b) {
        if (a.tex != b.tex) return a.tex < b.tex;
        if (a.tex1 != b.tex1) return a.tex1 < b.tex1;
        if (a.alpha != b.alpha) return a.alpha < b.alpha;
        if (a.frame != b.frame) return a.frame < b.frame;
        if (a.shape != b.shape) return a.shape < b.shape;
        return a.x0 < b.x0 || (a.x0 == b.x0 && a.i < b.i);
    });
    // lines: boxes overlapping by half a glyph's height along a row, at most two glyph heights apart
    std::vector<uint32_t> up(cand.size());
    for (uint32_t u = 0; u < up.size(); u++)
        up[u] = u;
    const auto root = [&](uint32_t u) {
        while (up[u] != u)
            up[u] = up[up[u]], u = up[u];
        return u;
    };
    for (size_t u = 0; u < cand.size(); u++)
    {
        const Cand& a = cand[u];
        const float ah = std::max(1.0f, a.y1 - a.y0);
        for (size_t v = u + 1, looked = 0; v < cand.size() && looked < 256 && sameLook(a, cand[v]) && cand[v].x0 <= a.x1 + 2.0f * ah; v++, looked++)
        {
            const Cand& b = cand[v];
            const float gh = std::max(1.0f, std::min(ah, b.y1 - b.y0));
            if (std::min(a.y1, b.y1) - std::max(a.y0, b.y0) >= 0.5f * gh && b.x0 - a.x1 <= 2.0f * gh)
                up[root(uint32_t(v))] = root(uint32_t(u));
        }
    }
    std::vector<uint32_t> order(cand.size());
    for (uint32_t u = 0; u < order.size(); u++)
        order[u] = u;
    std::vector<uint32_t> line(cand.size());
    for (uint32_t u = 0; u < line.size(); u++)
        line[u] = root(u);
    std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return line[a] < line[b]; });
    struct Slide { uint32_t i; float dx, dy; };
    std::vector<Slide> slides;
    std::vector<uint32_t> slid;
    std::vector<uint32_t> idx;
    std::vector<float> dx, dy;
    for (size_t s = 0; s < order.size();)
    {
        size_t e = s + 1;
        while (e < order.size() && line[order[e]] == line[order[s]])
            e++;
        const size_t run = e - s;
        idx.clear();
        for (size_t k = s; k < e; k++)
            idx.push_back(cand[order[k]].i);
        s = e;
        if (run < 3)
            continue;
        // each paired glyph's move (its first vertex); the move most make
        dx.assign(run, NAN), dy.assign(run, NAN);
        size_t pairedCount = 0;
        for (size_t r = 0; r < run; r++)
            if (const int32_t j = g_in.partner[idx[r]]; j >= 0)
            {
                hal::GsVertex was[3];
                Was(p, p.prims[size_t(j)], f, f.prims[idx[r]], was);
                dx[r] = f.prims[idx[r]].v[0].x - was[0].x, dy[r] = f.prims[idx[r]].v[0].y - was[0].y;
                pairedCount++;
            }
        size_t best = run, votes = 0;
        for (size_t a = 0; a < run; a++)
        {
            if (IsNan(dx[a]))
                continue;
            size_t c = 0;
            for (size_t b = 0; b < run; b++)
                c += !IsNan(dx[b]) && std::fabs(dx[b] - dx[a]) <= 1.5f && std::fabs(dy[b] - dy[a]) <= 1.5f;
            if (c > votes)
                best = a, votes = c;
        }
        if (votes == run)
            continue; // (all one way)
        const float mx = best < run ? dx[best] : 0.0f, my = best < run ? dy[best] : 0.0f;
        const bool moving = std::fabs(mx) > 1.5f || std::fabs(my) > 1.5f;
        // a clear move: at least two glyphs, and most of those paired
        const bool clear = best < run && votes >= 2 && votes * 2 > pairedCount;
        const bool sideways = moving && std::fabs(mx) > 2.0f * std::fabs(my);
        slid.clear();
        // the others: the copy of themselves that move puts them on, else (moving) slid that way
        size_t follow = 0;
        for (size_t r = 0; r < run; r++)
        {
            const uint32_t i = idx[r];
            if (!IsNan(dx[r]) && std::fabs(dx[r] - mx) <= 1.5f && std::fabs(dy[r] - my) <= 1.5f)
            {
                follow++;
                continue;
            }
            const hal::GsPrim& b = f.prims[i];
            if (g_in.partner[i] < 0 && !moving)
                continue; // (new, on a line that stays: drawn where it is)
            if (g_in.partner[i] >= 0)
                g_in.used[size_t(g_in.partner[i])] = 0;
            g_in.partner[i] = -1, g_in.paired[i] = 0, changed[i] = 1, any = true;
            if (best == run)
                continue;
            const uint64_t k = BaseKey(b);
            const uint32_t* t = g_in.total.Find(k, false);
            const uint32_t all = t ? std::min(*t, 512u) : 0;
            for (uint32_t o = 0; o < all; o++)
            {
                const uint32_t* v = g_in.byKey.Find(WithOcc(k, o), false);
                if (!v || g_in.used[*v])
                    continue;
                const hal::GsPrim& a = p.prims[*v];
                if (a.count != b.count)
                    continue;
                hal::GsVertex was[3];
                Was(p, a, f, b, was);
                bool at = true;
                for (int q = 0; q < b.count && at; q++)
                    at = std::fabs(b.v[q].x - was[q].x - mx) <= 1.5f && std::fabs(b.v[q].y - was[q].y - my) <= 1.5f;
                float m = 0.0f;
                if (at && SamePrim(p, a, f, b, m))
                {
                    g_in.partner[i] = int32_t(*v), g_in.paired[i] = 1, g_in.used[*v] = 1;
                    follow++;
                    break;
                }
            }
            if (g_in.partner[i] < 0 && sideways && clear)
                slid.push_back(i);
        }
        // the glyphs to slide: only at the end the line comes from (letters the screen's edge hid
        // before), all of them; a row that a list re-bases gets other words, which jump
        if (!slid.empty())
        {
            float lo = INFINITY, hi = -INFINITY;
            for (size_t r = 0; r < run; r++)
                if (g_in.partner[idx[r]] >= 0)
                {
                    float x0, y0, x1, y1;
                    Box(f.prims[idx[r]], x0, y0, x1, y1);
                    lo = std::min(lo, x0), hi = std::max(hi, x1);
                }
            bool atEnd = lo <= hi;
            for (const uint32_t i : slid)
            {
                float x0, y0, x1, y1;
                Box(f.prims[i], x0, y0, x1, y1);
                atEnd = atEnd && (mx < 0.0f ? x0 >= hi - 0.5f * (x1 - x0) : x1 <= lo + 0.5f * (x1 - x0));
            }
            if (atEnd)
                for (const uint32_t i : slid)
                    slides.push_back({ i, mx, my }), follow++;
        }
        // a line moving that cannot all go one way: none of it is blended
        if (follow < run && moving)
            for (size_t r = 0; r < run; r++)
            {
                const uint32_t i = idx[r];
                if (g_in.partner[i] >= 0)
                {
                    g_in.used[size_t(g_in.partner[i])] = 0;
                    g_in.partner[i] = -1, g_in.paired[i] = 0, changed[i] = 1, any = true;
                }
                for (Slide& w : slides)
                    if (w.i == i)
                        w.i = UINT32_MAX;
            }
    }
    if (!any)
        return;
    g_in.pairs.erase(std::remove_if(g_in.pairs.begin(), g_in.pairs.end(), [&](const InState::Pair& q) { return changed[q.i] != 0; }), g_in.pairs.end());
    for (uint32_t i = 0; i < n; i++)
    {
        if (!changed[i] || g_in.partner[i] < 0)
            continue;
        const hal::GsPrim& b = f.prims[i];
        hal::GsVertex was[3];
        Was(p, p.prims[size_t(g_in.partner[i])], f, b, was);
        bool same = true;
        for (int k = 0; k < b.count; k++)
            same = same && was[k].x == b.v[k].x && was[k].y == b.v[k].y && was[k].z == b.v[k].z && was[k].rgba == b.v[k].rgba && was[k].fog == b.v[k].fog;
        if (same)
            continue;
        InState::Pair& q = g_in.pairs.emplace_back();
        q.i = i;
        for (int k = 0; k < b.count; k++)
            q.from[k] = was[k], q.to[k] = b.v[k];
    }
    // the glyphs that came with their line's move (from where it puts them before)
    for (const Slide& w : slides)
    {
        if (w.i == UINT32_MAX)
            continue;
        const hal::GsPrim& b = f.prims[w.i];
        InState::Pair& q = g_in.pairs.emplace_back();
        q.i = w.i;
        for (int k = 0; k < b.count; k++)
            q.to[k] = q.from[k] = b.v[k], q.from[k].x -= w.dx, q.from[k].y -= w.dy;
    }
}
}

// What this frame's in-between pictures are: 0 none, 1 drawn before it (the screen shows what
// the frame drew), 2 after it (a double-buffered screen: the frame drew into the buffer shown at
// the next VBLANK, while the one it shows was drawn by the frame before). Pairs the primitives.
bool InProf()
{
    static const bool prof = getenv("GT4_PROF") != nullptr;
    return prof;
}

// The strays (3D primitives with neither a partner nor a vertex shared with a paired one: a model
// streaming in, its batches split anew each frame) move with the paired depth-writing ones around
// them on the screen, in the same target. Drawn where they are, a decal over a body that moved
// failed its depth test in the in-betweens: the Shell lettering of a dealer's car blinked out as
// it loaded. A decal (no depth write) takes the nearest depth move around it, so it stays on top.
// The moves in a table of 16-pixel cells, fixed and cleared by generation (no heap churn a frame).
struct MotionCell { uint64_t key; uint32_t gen, n; double dx, dy, dz, dzMax; };
constexpr uint32_t kMotionCells = 1u << 15;
MotionCell g_motion[kMotionCells];
uint32_t g_motionGen = 0;

MotionCell* MotionFind(uint64_t k, bool add)
{
    for (uint32_t i = uint32_t((k * 0x9E3779B97F4A7C15ull) >> 49), n = 0; n < 64; i = (i + 1) & (kMotionCells - 1), n++)
    {
        MotionCell& c = g_motion[i];
        if (c.gen != g_motionGen)
        {
            if (!add)
                return nullptr;
            c = { k, g_motionGen, 0, 0.0, 0.0, 0.0, -1e300 };
            return &c;
        }
        if (c.key == k)
            return &c;
    }
    return nullptr;
}

int MotionCellOf(float v) { return int(std::floor(std::clamp(v, -8192.0f, 8191.0f) / 16.0f)); }
uint64_t MotionKey(uint32_t fbp, int cx, int cy) { return (uint64_t(fbp) << 32) | (uint64_t(uint16_t(cx)) << 16) | uint16_t(cy); }

void MoveStrays(const hal::GsFrame& f)
{
    g_motionGen++;
    for (const InState::Pair& q : g_in.pairs)
    {
        const hal::GsPrim& b = f.prims[q.i];
        if (!b.batch || ((b.zbuf >> 32) & 1))
            continue;
        const uint32_t fbp = uint32_t(b.frame & 0x1FF);
        for (int k = 0; k < b.count; k++)
            if (MotionCell* c = MotionFind(MotionKey(fbp, MotionCellOf(q.to[k].x), MotionCellOf(q.to[k].y)), true))
            {
                const double dz = double(q.from[k].z) - double(q.to[k].z);
                c->n++, c->dx += double(q.from[k].x) - double(q.to[k].x), c->dy += double(q.from[k].y) - double(q.to[k].y), c->dz += dz;
                c->dzMax = std::max(c->dzMax, dz);
            }
    }
    for (const uint32_t i : g_in.strays)
    {
        const hal::GsPrim& b = f.prims[i];
        const bool decal = (b.zbuf >> 32) & 1;
        const uint32_t fbp = uint32_t(b.frame & 0x1FF);
        InState::Pair q;
        q.i = i;
        int k = 0;
        for (; k < b.count; k++)
        {
            // the cells around the vertex, wider until a few paired vertices (at most 9 cells out)
            const int cx = MotionCellOf(b.v[k].x), cy = MotionCellOf(b.v[k].y);
            uint32_t n = 0;
            double dx = 0.0, dy = 0.0, dz = 0.0, dzMax = -1e300;
            for (int r = 1; r <= 9 && n < 6; r += 2)
            {
                n = 0, dx = dy = dz = 0.0, dzMax = -1e300;
                for (int y = cy - r; y <= cy + r; y++)
                    for (int x = cx - r; x <= cx + r; x++)
                        if (const MotionCell* c = MotionFind(MotionKey(fbp, x, y), false))
                            n += c->n, dx += c->dx, dy += c->dy, dz += c->dz, dzMax = std::max(dzMax, c->dzMax);
            }
            if (!n)
                break;
            q.to[k] = q.from[k] = b.v[k];
            q.from[k].x = float(double(b.v[k].x) + dx / n), q.from[k].y = float(double(b.v[k].y) + dy / n);
            q.from[k].z = uint32_t(std::clamp(double(b.v[k].z) + (decal ? dzMax : dz / n), 0.0, 4294967295.0));
        }
        if (k == b.count)
            g_in.pairs.push_back(q);
    }
}

int InBetweenPlan(hal::GsFrame& f, std::chrono::steady_clock::time_point takenAt)
{
    const hal::GsFrame& p = g_in.prev;
    // VBLANK frames one VBLANK apart, whole (no readback cut, none merged), both drawn
    if (!InBetweenOn() || f.why != uint8_t(hal::GsClose::Vblank) || p.why != uint8_t(hal::GsClose::Vblank) || f.sync || p.sync || f.merged != 1 || p.merged != 1 ||
        !f.vblankAt || !p.vblankAt || f.prims.empty() || p.prims.empty())
        return 0;
    const double gap = double(f.vblankAt - p.vblankAt);
    // GT4_INB_TEST=1 (test runs slowed by GT4_SPEED): any gap and any lag, so each game frame is
    // paired whole on a busy PC (the pairing does not depend on the timing)
    static const bool anyGap = getenv("GT4_INB_TEST") != nullptr;
    if (!anyGap && (gap < 0.5 * kFrameNs || gap > 1.5 * kFrameNs))
        return 0;
    // not in the race, whose loop draws its own pictures: a step that missed its VBLANK has none
    // after its first, so its frames close at VBLANKs too
    if (const int64_t race = hal::HfrRaceAt(); race && f.vblankAt - race < int64_t(250e6))
        return 0;
    const auto vblank = std::chrono::steady_clock::time_point(std::chrono::nanoseconds(f.vblankAt));
    const double lag = double(std::chrono::duration_cast<std::chrono::nanoseconds>(takenAt - vblank).count());
    g_in.lagNs = g_in.lagNs > 0 ? g_in.lagNs + (lag - g_in.lagNs) * 0.1 : lag;
    if (lag > 0.6 * kFrameNs && !anyGap) // late: no room for pictures
        return 0;
    // pictures: GT4_HFR_PICTURES, else as many as 14 ms of the frame hold after the pairing below
    // (its cost a primitive, smoothed: the showroom's car is 20,000 of them); a vsynced screen's
    // refresh bounds them. Once off, they come back only with room to spare: a scene that
    // just fits went on and off frame by frame, and the pictures that did not fit pushed the next
    // frames late (merged: never shown), choppier than no in-between pictures at all.
    const int fixed = gt4_hfr_fixed();
    // The pairing is only timed when it runs, so off, every two seconds a frame is paired as a
    // probe: timed afresh, and its pictures drawn only if that timing leaves room for them. (The
    // garage's car view was timed once at 20 ms, its first frame against the list before it, and
    // stayed off; a probe that does not fit costs that frame's pairing, not late pictures.)
    const size_t prims = f.prims.size() + p.prims.size();
    g_in.offFor = g_in.on ? 0 : g_in.offFor + 1;
    const bool probe = fixed <= 0 && g_in.offFor >= 120;
    if (probe)
        g_in.offFor = 0;
    const double planNs = probe ? 0.0 : g_in.planNsPerPrim * double(prims);
    const double room = g_in.costNs > 0 ? (0.85 * kFrameNs - planNs) / g_in.costNs : 2.0;
    if (fixed <= 0)
    {
        const bool was = g_in.on;
        g_in.on = g_in.on ? room >= 2.0 : room >= 2.3;
        if (InProf() && was != g_in.on && !probe)
            Log("inbetween: %s, room %.2f pictures: pairing %.2f ms (%zu primitives), a picture %.2f ms", g_in.on ? "on" : "off", room, planNs / 1e6, prims, g_in.costNs / 1e6);
        if (!g_in.on)
            return 0;
    }
    // menus at most 120 fps (two pictures a frame): more only burns the CPU on still screens
    int n = fixed > 0 ? fixed : std::min(int(room), kMenuPictures);
    if (const unsigned cap = PresenterPicturesPerFrame(); cap && n > int(cap))
        n = int(cap);
    n = std::clamp(n, 1, kInMax);
    if (n < 2)
        return 0;
    g_in.n = n;

    // pair this frame's primitives with the frame before's
    const auto planT0 = std::chrono::steady_clock::now();
    struct PlanCost
    {
        std::chrono::steady_clock::time_point t0;
        size_t prims;
        bool fresh;
        std::chrono::steady_clock::duration aside{}; // (GT4_INB_TIMING's logging: not the pairing's)
        double Ns() const { return double(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0 - aside).count()); }
        ~PlanCost()
        {
            if (SeqBusy())
                return; // (a capture's PNG writer shares the CPU)
            const double ns = Ns() / double(std::max<size_t>(prims, 1));
            g_in.planNsPerPrim = g_in.planNsPerPrim > 0 && !fresh ? g_in.planNsPerPrim + (ns - g_in.planNsPerPrim) * 0.1 : ns;
        }
    } planCost{ planT0, prims, probe };
    g_texelBytes = 0, g_texelCalls = 0, g_searchSteps = 0, g_searches = 0;
    g_in.used.assign(p.prims.size(), 0);
    g_in.partner.assign(f.prims.size(), -1);
    const size_t placed = PairBatchesInPlace(p, f);
    const auto planTp = std::chrono::steady_clock::now();
    // the rest by key: the frame before's primitives not in a batch paired in place
    size_t listed = 0;
    for (uint32_t i = 0; i < p.prims.size(); i++)
        listed += g_in.listed[i];
    g_in.byKey.Clear(listed), g_in.total.Clear(listed);
    for (uint32_t i = 0; i < p.prims.size(); i++)
    {
        if (!g_in.listed[i])
            continue;
        const uint64_t k = BaseKey(p.prims[i]);
        if (uint32_t* v = g_in.byKey.Find(WithOcc(k, Occurrence(k, g_in.total)), true))
            *v = i;
    }
    const auto planTk = std::chrono::steady_clock::now();
    g_in.count.Clear(f.prims.size() - std::min(placed, f.prims.size()));
    g_in.paired.assign(f.prims.size(), 0);
    const uint32_t shownFbp = uint32_t(f.displayFb & 0x1FF), lastShownFbp = uint32_t(p.displayFb & 0x1FF);
    // those paired in place, across the workers (and the buffers each frame drew into)
    std::atomic<uint32_t> drawsShownAll{ 0 }, drawsLastShownAll{ 0 }, lastDrewShownAll{ 0 }, batchPairsAll{ 0 }, batchFarAll{ 0 };
    g_inWorkers.Run([&](unsigned part) {
        InState::Part& c = g_in.parts[part];
        c.pairs.clear(), c.batchPaired.clear(), c.left.clear();
        uint32_t drawsShownHere = 0, drawsLastShownHere = 0, lastDrewShownHere = 0, pairsHere = 0, farHere = 0;
        size_t lo, hi;
        PartOf(f.prims.size(), part, lo, hi);
        for (size_t i = lo; i < hi; i++)
        {
            const hal::GsPrim& b = f.prims[i];
            drawsShownHere += uint32_t(b.frame & 0x1FF) == shownFbp, drawsLastShownHere += uint32_t(b.frame & 0x1FF) == lastShownFbp;
            if (g_in.search[i])
                continue;
            const int32_t j = g_in.partner[i];
            if (j < 0)
            {
                if (b.batch && b.type >= 3)
                    c.left.push_back(uint32_t(i));
                continue;
            }
            g_in.paired[i] = 1; // (its partner marked used in place)
            pairsHere++, farHere += g_in.placeMoved[i] > 48.0f;
            c.batchPaired.push_back(uint32_t(i));
            AddPair(p, p.prims[size_t(j)], f, b, uint32_t(i), c.pairs);
        }
        PartOf(p.prims.size(), part, lo, hi);
        for (size_t i = lo; i < hi; i++)
            lastDrewShownHere += uint32_t(p.prims[i].frame & 0x1FF) == shownFbp;
        drawsShownAll += drawsShownHere, drawsLastShownAll += drawsLastShownHere, lastDrewShownAll += lastDrewShownHere, batchPairsAll += pairsHere, batchFarAll += farHere;
    });
    const uint32_t drawsShown = drawsShownAll, drawsLastShown = drawsLastShownAll, lastDrewShown = lastDrewShownAll;
    size_t batchPairs = batchPairsAll, batchFar = batchFarAll;
    {
        size_t pairs = 0, batch = 0, left = 0, at[kInParts];
        for (unsigned c = 0; c < kInParts; c++)
            at[c] = pairs, pairs += g_in.parts[c].pairs.size(), batch += g_in.parts[c].batchPaired.size(), left += g_in.parts[c].left.size();
        g_in.pairs.resize(pairs), g_in.batchPaired.clear(), g_in.left.clear();
        g_inWorkers.Run([&](unsigned c) { std::copy(g_in.parts[c].pairs.begin(), g_in.parts[c].pairs.end(), g_in.pairs.begin() + ptrdiff_t(at[c])); });
        for (unsigned c = 0; c < kInParts; c++)
        {
            g_in.batchPaired.insert(g_in.batchPaired.end(), g_in.parts[c].batchPaired.begin(), g_in.parts[c].batchPaired.end());
            g_in.left.insert(g_in.left.end(), g_in.parts[c].left.begin(), g_in.parts[c].left.end());
        }
    }
    // the rest by key
    for (uint32_t i = 0; i < f.prims.size(); i++)
    {
        if (!g_in.search[i])
            continue;
        const hal::GsPrim& b = f.prims[i];
        const uint64_t k = BaseKey(b);
        const uint32_t occ = Occurrence(k, g_in.count);
        int64_t j = -1, pick = -1;
        float moved = 0.0f, pickAt = 0.0f;
        // a thing drawn more than once (the car thumbnails at car select, their boxes) may draw its
        // copies in another order: then each goes with the nearest copy, not the one
        // drawn as many times before (another car: the in-between pictures swing it over). The one
        // drawn as many times before stays unless the other is much nearer (a list scrolling).
        // The copy is the nearest showing the same image (the event list's A-spec and B-spec labels
        // share a key once their slot addresses are left out), then paired only if it is the same
        // thing: when that copy is taken or shows nothing (L's Home's icon shadows fade in and
        // out), it stays unpaired rather than going with a copy further off (the in-between
        // pictures would swing it across to another icon).
        if (occ == 0xFFFFFFFFu)
        {
            if (const uint32_t* v = g_in.byKey.Find(WithOcc(k, occ), false); v && !g_in.used[*v] && SamePrim(p, p.prims[*v], f, b, moved))
                j = *v;
        }
        else
        {
            // (all of a kind's copies when they are few: a glyph's, the rows of a list drawn in
            // another order)
            const uint32_t* t = g_in.total.Find(k, false);
            const uint32_t all = t ? *t : 0, span = all <= 48 ? all : 8;
            const uint32_t lo = occ > span ? occ - span : 0, hi = std::min(all, occ + span + 1);
            int64_t same = -1, nearest = -1;
            float sameAt = 0.0f, nearestAt = INFINITY;
            g_searchSteps += hi > lo ? hi - lo : 0, g_searches++;
            for (uint32_t o = lo; o < hi; o++)
                if (const uint32_t* v = g_in.byKey.Find(WithOcc(k, o), false); v && SameTexels(p, p.prims[*v], f, b))
                {
                    const float d = Apart(p.prims[*v], b);
                    if (o == occ)
                        same = *v, sameAt = d;
                    if (d < nearestAt)
                        nearest = *v, nearestAt = d;
                }
            pick = same >= 0 && sameAt <= 2.0f * nearestAt ? same : nearest;
            pickAt = pick == same ? sameAt : nearestAt;
            if (pick >= 0 && !g_in.used[size_t(pick)] && SamePrim(p, p.prims[size_t(pick)], f, b, moved))
                j = pick;
        }
        // GT4_INB_DEBUG=d: each 2D primitive's pairing, those that moved more than d GS pixels and
        // those left unpaired (a pairing study: "frame" is the picture number before this frame's)
        static const float dbg = getenv("GT4_INB_DEBUG") ? float(atof(getenv("GT4_INB_DEBUG"))) : -1.0f;
        if (dbg >= 0.0f && !b.batch && j < 0)
        {
            float m = 0.0f;
            const hal::GsPrim* a = pick >= 0 ? &p.prims[size_t(pick)] : nullptr;
            Log("inb: frame %u prim %u occ %u unpaired type %d tex0 %016llX at (%.1f,%.1f) st %.1f,%.1f rgba %08X: copy %lld %.1f away%s%s%s%s", unsigned(g_r.number), i, occ, int(b.type),
                (unsigned long long)b.tex0, b.v[0].x, b.v[0].y, b.v[0].s, b.v[0].t, b.v[0].rgba, (long long)pick, pickAt, a && g_in.used[size_t(pick)] ? " taken" : "",
                a && !(Shows(*a) && Shows(b)) ? " not shown" : "", a && !SameTexels(p, *a, f, b) ? " other texels" : "", a && !SamePrim(p, *a, f, b, m) ? " not same" : "");
            Log("inb:   tex1 %llX clamp %llX alpha %llX test %llX frame %llX zbuf %llX prim %X st %.6f,%.6f,%.6f / %.6f,%.6f,%.6f kind %016llX key %016llX", (unsigned long long)b.tex1, (unsigned long long)b.clamp,
                (unsigned long long)b.alpha, (unsigned long long)b.test, (unsigned long long)b.frame, (unsigned long long)b.zbuf, unsigned(b.prim), b.v[0].s, b.v[0].t, b.v[0].q, b.v[1].s, b.v[1].t, b.v[1].q,
                (unsigned long long)Kind(b), (unsigned long long)BaseKey(b));
        }
        if (j < 0)
        {
            if (b.batch && b.type >= 3)
                g_in.left.push_back(i);
            continue;
        }
        if (dbg >= 0.0f && !b.batch && moved > dbg)
            Log("inb: frame %u prim %u occ %u -> prev %lld moved %.1f type %d tex0 %016llX (%.1f,%.1f)->(%.1f,%.1f) st %.1f,%.1f fdy %.2f->%.2f", unsigned(g_r.number), i, occ, (long long)j, moved, int(b.type),
                (unsigned long long)b.tex0, p.prims[size_t(j)].v[0].x, p.prims[size_t(j)].v[0].y, b.v[0].x, b.v[0].y, b.v[0].s, b.v[0].t, FieldDy(p, p.prims[size_t(j)]), FieldDy(f, b));
        g_in.used[size_t(j)] = 1;
        g_in.paired[i] = 1;
        g_in.partner[i] = int32_t(j);
        if (b.batch)
        {
            batchPairs++, batchFar += moved > 48.0f;
            g_in.batchPaired.push_back(i); // (where each of its vertices was: looked up by place below)
        }
        AddPair(p, p.prims[size_t(j)], f, b, i, g_in.pairs);
    }
    const auto planT1 = std::chrono::steady_clock::now();
    AgreeRuns(p, f);
    const auto planT2 = std::chrono::steady_clock::now();
    // the rest of the 3D primitives go with the vertices they share with paired ones (their other
    // passes, whose texture coordinates follow the view; a neighbour whose vertex number shifted):
    // each part of a model moves one way, without cracks between parts. (The paired vertices by
    // place only when some are left: most frames have none.)
    const size_t left = g_in.left.size();
    if (left)
    {
        // the vertices of those left are listed (none found yet: 0), then one pass over the paired
        // ones (across the workers) finds each its last (1 + where): a small table for a turning
        // car's few hundred left rather than one of all its 60,000 paired vertices
        g_in.moves.Clear(left * 3), g_in.movesXY.Clear(left * 3);
        for (const uint32_t i : g_in.left)
            for (int k = 0; k < f.prims[i].count; k++)
                g_in.moves.Find(VertexKey(f.prims[i].v[k]), true), g_in.movesXY.Find(PlaceKey(f.prims[i].v[k]), true);
        const auto last = [](uint32_t* m, uint32_t at) {
            std::atomic_ref<uint32_t> v(*m);
            for (uint32_t was = v.load(std::memory_order_relaxed); was < at && !v.compare_exchange_weak(was, at, std::memory_order_relaxed);)
                ;
        };
        g_inWorkers.Run([&](unsigned part) {
            size_t lo, hi;
            PartOf(g_in.batchPaired.size(), part, lo, hi);
            for (size_t x = lo; x < hi; x++)
            {
                const uint32_t i = g_in.batchPaired[x];
                for (int k = 0; k < f.prims[i].count; k++)
                {
                    if (uint32_t* m = g_in.moves.Find(VertexKey(f.prims[i].v[k]), false))
                        last(m, i * 4 + k + 1);
                    if (uint32_t* m = g_in.movesXY.Find(PlaceKey(f.prims[i].v[k]), false))
                        last(m, i * 4 + k + 1);
                }
            }
        });
    }
    g_in.strays.clear();
    for (const uint32_t i : g_in.left)
    {
        const hal::GsPrim& b = f.prims[i];
        uint32_t at[3];
        int k = 0;
        for (; k < b.count; k++)
        {
            const uint32_t* m = g_in.moves.Find(VertexKey(b.v[k]), false);
            if ((!m || !*m) && (!(m = g_in.movesXY.Find(PlaceKey(b.v[k]), false)) || !*m))
                break;
            at[k] = *m - 1;
        }
        if (k < b.count)
        {
            g_in.strays.push_back(i);
            continue;
        }
        bool same = true;
        InState::Pair q;
        q.i = i;
        for (k = 0; k < b.count; k++)
        {
            q.to[k] = q.from[k] = b.v[k]; // (its own colours)
            // where the vertex it shares was; its own depth as far from that (a pass's offset)
            const hal::GsPrim &tp = f.prims[at[k] / 4], &wp = p.prims[size_t(g_in.partner[at[k] / 4])];
            const hal::GsVertex& t = tp.v[at[k] % 4];
            hal::GsVertex w = wp.v[at[k] % 4];
            w.y += FieldDy(p, wp) - FieldDy(f, tp);
            const double z = double(b.v[k].z) + double(w.z) - double(t.z);
            q.from[k].x = w.x, q.from[k].y = w.y, q.from[k].z = uint32_t(std::clamp(z, 0.0, 4294967295.0));
            if (t.q != 0.0f)
                q.from[k].q = b.v[k].q * (w.q / t.q);
            same = same && w.x == b.v[k].x && w.y == b.v[k].y && w.z == t.z;
        }
        if (!same)
            g_in.pairs.push_back(q);
    }
    if (!g_in.strays.empty())
        MoveStrays(f);
    const auto planT3 = std::chrono::steady_clock::now();
    static const bool timing = getenv("GT4_INB_TIMING") != nullptr;
    if (timing)
    {
        const auto logT0 = std::chrono::steady_clock::now();
        struct Aside { PlanCost& c; std::chrono::steady_clock::time_point t; ~Aside() { c.aside += std::chrono::steady_clock::now() - t; } } aside{ planCost, logT0 };
        const auto ms = [](auto d) { return double(std::chrono::duration_cast<std::chrono::nanoseconds>(d).count()) / 1e6; };
        size_t batch = 0;
        for (const hal::GsPrim& b : f.prims)
            batch += b.batch != 0;
        Log("inbtime: plan %zu prims (%zu batch), before %zu: in place %.2f ms, keys %.2f ms, pairing %.2f ms, lines %.2f ms, shared %.2f ms (%zu left); texel compares %llu, %.1f MB; %llu searches, %llu steps; to keys %.2f ms; %zu in place (%zu by order; not: %zu new batch, %zu other count, %zu unlined)", f.prims.size(), batch, p.prims.size(), ms(planTp - planT0), ms(planTk - planTp), ms(planT1 - planTk),
            ms(planT2 - planT1), ms(planT3 - planT2), left, (unsigned long long)g_texelCalls, double(g_texelBytes) / 1e6, (unsigned long long)g_searches, (unsigned long long)g_searchSteps, ms(planTk - planT0), placed,
            g_runsOrder, g_runsMissing, g_runsOtherLen, g_runsUnlined);
    }
    // a probe: on only if this frame's pairing leaves room for the pictures
    if (probe)
    {
        const double ns = planCost.Ns(), left = g_in.costNs > 0 ? (0.85 * kFrameNs - ns) / g_in.costNs : 2.0;
        g_in.on = left >= 2.3;
        if (InProf())
            Log("inbetween: probe %s, room %.2f pictures: pairing %.2f ms (%zu primitives), a picture %.2f ms", g_in.on ? "on" : "still off", left, ns / 1e6, prims, g_in.costNs / 1e6);
        if (!g_in.on)
            return 0;
    }
    // a camera cut in a 3D scene: most of its batches jumped (each within the limit or not)
    if (batchPairs && batchFar * 2 > batchPairs)
        g_in.pairs.erase(std::remove_if(g_in.pairs.begin(), g_in.pairs.end(), [&](const InState::Pair& q) { return f.prims[q.i].batch != 0; }), g_in.pairs.end());
    if (g_in.pairs.empty())
        return 0; // nothing moves: the frame as it is
    // Double-buffered: the shown buffer changed, and this frame drew into the one shown before (to
    // be shown next) rather than the one it shows. Only a whole frame: a game frame longer than a
    // VBLANK is cut in two by it (car select), and a half has far fewer primitives in that buffer
    // than the frame before drew into its own; the other half and its flip come with the next.
    // And only where the frame before flipped too: a game slower than the VBLANK (30 frames a
    // second) flips every other one, its frames cut in two.
    const bool flips = shownFbp != lastShownFbp && drawsLastShown && !drawsShown;
    if (flips && (drawsLastShown * 10 < lastDrewShown * 9 || uint32_t(g_in.prevShownBefore & 0x1FF) == lastShownFbp))
        return 0;
    // nor a frame with less of its 2D than the frame before had (the pointer, a button: its other
    // half), each in the buffer it drew for showing
    {
        const uint32_t into = flips ? lastShownFbp : shownFbp, lastInto = flips ? shownFbp : lastShownFbp;
        uint32_t flat = 0, lastFlat = 0;
        for (const hal::GsPrim& b : f.prims)
            flat += !b.batch && uint32_t(b.frame & 0x1FF) == into;
        for (const hal::GsPrim& a : p.prims)
            lastFlat += !a.batch && uint32_t(a.frame & 0x1FF) == lastInto;
        if (flat < lastFlat)
            return 0;
    }
    // else pictures before the frame only where it draws into the buffer it shows
    if (!flips && !drawsShown)
        return 0;
    g_in.shownFb = flips ? p.displayFb : f.displayFb;
    g_in.base = double(f.vblankAt) + std::min(g_in.lagNs, 0.5 * kFrameNs);
    return flips ? 2 : 1;
}

// The in-between pictures (InBetweenPlan's): picture k of n shows this frame's primitives that
// were drawn before too k/n of the way from where they were; before this frame, picture k goes up
// (k-1)/n of a frame after its VBLANK and the frame itself (n-1)/n; after it, picture k goes up k/n.
void InBetweenPictures(hal::GsFrame& f, bool after)
{
    const int n = g_in.n;
    // each pair's primitive k/n of the way (a = 1: where it is), across the workers when many
    const auto blendAll = [&](float a) {
        const auto blend = [&](size_t lo, size_t hi) {
            for (size_t x = lo; x < hi; x++)
            {
                const InState::Pair& q = g_in.pairs[x];
                hal::GsPrim& b = f.prims[q.i];
                const bool stq = Textured(b) && !((b.prim >> 8) & 1);
                for (int v = 0; v < b.count; v++)
                    if (a < 1.0f)
                        Blend(b.v[v], q.from[v], q.to[v], a, stq);
                    else
                        b.v[v] = q.to[v];
            }
        };
        if (g_in.pairs.size() < 4096)
            blend(0, g_in.pairs.size());
        else
            g_inWorkers.Run([&](unsigned part) {
                size_t lo, hi;
                PartOf(g_in.pairs.size(), part, lo, hi);
                blend(lo, hi);
            });
    };
    for (int k = 1; k < n; k++)
    {
        const float a = float(k) / float(n);
        const auto at = std::chrono::steady_clock::time_point(std::chrono::nanoseconds(int64_t(g_in.base + (after ? k : k - 1) * kFrameNs / n)));
        // behind (the pictures cost more than planned: the GPU's queue full), a picture whose next
        // is due already is left out. Drawn late, a frame's last pictures ran 10 ms past the next
        // VBLANK at L's Home and held the next frame back (late: none of its own)
        if (std::chrono::steady_clock::now() >= at + std::chrono::nanoseconds(int64_t(kFrameNs / n)))
            continue;
        blendAll(a);
        if (at > std::chrono::steady_clock::now())
            PreciseSleepUntil(at, 300);
        const auto t0 = std::chrono::steady_clock::now();
        const int64_t paced0 = PresenterPacedNs();
        g_r.shadowGen++;
        DrawPicture(f, true, true, g_in.shownFb);
        NoteCost(std::chrono::steady_clock::now() - t0 - std::chrono::nanoseconds(PresenterPacedNs() - paced0));
        // GT4_INB_TIMING=1: each in-between picture's start (ms after the VBLANK) and cost
        static const bool timing = getenv("GT4_INB_TIMING") != nullptr;
        if (timing)
        {
            const double vb = double(f.vblankAt);
            const double s = double(std::chrono::duration_cast<std::chrono::nanoseconds>(t0.time_since_epoch()).count());
            const double e = double(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
            Log("inbtime: frame %u picture %d of %d: due %.2f started %.2f ms cost %.2f ms", unsigned(g_r.number), k, n, (double(at.time_since_epoch().count()) - vb) / 1e6, (s - vb) / 1e6, (e - s) / 1e6);
        }
    }
    blendAll(1.0f);
    if (!after)
    {
        // this frame, at its time
        const auto at = std::chrono::steady_clock::time_point(std::chrono::nanoseconds(int64_t(g_in.base + (n - 1) * kFrameNs / n)));
        if (at > std::chrono::steady_clock::now())
            PreciseSleepUntil(at, 300);
    }
    // GT4_PROF: pictures a frame, every 300 frames
    static const bool prof = getenv("GT4_PROF") != nullptr;
    static unsigned frames = 0, pictures = 0, paired = 0, afters = 0;
    if (prof)
    {
        frames++, pictures += unsigned(n), paired += unsigned(g_in.pairs.size()), afters += after;
        if (frames == 300)
        {
            Log("inbetween: %.2f pictures a frame (%u of 300 frames after it), a picture %.2f ms, %.0f primitives blended a frame, arrival %.2f ms after the VBLANK",
                pictures / 300.0, afters, g_in.costNs / 1e6, paired / 300.0, g_in.lagNs / 1e6);
            frames = pictures = paired = afters = 0;
        }
    }
}


