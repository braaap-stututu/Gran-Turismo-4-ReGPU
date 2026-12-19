
cbuffer C : register(b0) { float2 scale; float2 pad; float4 mode; float4 m0; float4 m1; float4 m2; float4 m3; float4 m4; float4 m5; float4 m6; float4 m7; float4 m8; float4 m9; float4 m10; };
// m8, m9: a car paint reflection drawn as a clear coat (PaintCoat): m8 x its strength (0: GT4's), y depthK (the view
// distance w = y / depth), zw the camera's fx, fy; m9 xy its ox, oy, zw the world's picture in GS pixels (sslight.h);
// m10 xyz the sun's direction in the view, w 1 when there is one (its glint on the coat)
Texture2D tex : register(t0);
Texture2D pal : register(t1);
Texture2D abi : register(t2); // the alpha bytes (0..255) of the index target, or of a target read as a texture (m6.z 2)
Texture2D abc : register(t3);
Texture2D dstc : register(t4); // TEST.DATE: the target as it was before the draw (its alpha bit 7)
SamplerState samp : register(s0);
SamplerState sampA : register(s2); // SHARP: anisotropic over the mipmaps, repeating
SamplerState sampW : register(s3); // and bilinear, repeating
SamplerState sampL : register(s1); // linear, clamped: targets read at their own resolution, the picture to the window
SamplerState packRR : register(s4); // a texture pack's pictures (Packed): repeat or clamp along U and V
SamplerState packCC : register(s5);
SamplerState packRC : register(s6);
SamplerState packCR : register(s7);
// m7: x clarity (settings.h: target reads keep every sample, not one per GS pixel), y the run's sprites cover
// whole target pixels (GS pixel i at [i, i+1) * m3.xy: the 8-bit index passes), z FOGCOL (24 bits), w the
// shader's own blend (BlendFloors): 1 + ALPHA's low byte | PSMCT24 << 8 | FIX << 9, 0 for none
// PLAIN (PsoFast): a draw that is none of the special kinds, known when the shader is compiled; FILTERED, its texture
// always read bilinear; REPEATED, with CLAMP at repeat on both axes: the same arithmetic without the rest
#ifdef PLAIN
#define IS_MEM false
#ifdef TARGET // (a render target for its texture)
#define IS_TARGET true
#else
#define IS_TARGET false
#endif
#define IS_UPSCALED false
#ifdef DATED // (with TEST.DATE)
#define IS_DATE true
#else
#define IS_DATE false
#endif
#ifdef GLARE // (FoldDarken's pass)
#define OWN_BLEND true
#else
#define OWN_BLEND false
#endif
#define IS_COAT false
#ifdef CURVED // (and the picture's colour curves applied: FoldCurves)
#define IS_CURVED true
#else
#define IS_CURVED false
#endif
#else
#define IS_MEM (m0.x > 0.5)
#define IS_TARGET (m6.z > 0.5)
#define IS_UPSCALED (m6.x > 1.5 && m0.x < 0.5)
#define IS_DATE (m6.w > 0.5)
#define OWN_BLEND (m7.w > 0.5)
#define IS_CURVED (m0.y > 1.5 && m0.x < 0.5)
#define IS_COAT (m8.x > 0.0 || (m8.x < 0.0 && i.p.x / m3.x < m9.z * 0.5))
#endif
static uint g_page;     // pages (2048 words) on from the target's address: the tile this sprite is of (BatchTiles)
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
        uint a = (uint(m2.x) + g_page * 2048) * 4 + (((y >> 6) * ppr + (x >> 7)) * 2048 + kB32[((y >> 4) & 3) * 8 + ((x >> 4) & 7)] * 64) * 4 + kC8[(y & 15) * 16 + (x & 15)];
        uint2 p = WordPixel(a >> 2, uint(m1.w));
        float4 c = tex.Load(SubLoad(p));
        uint lane = a & 3;
        float v = lane == 0 ? c.r * 255.0 : lane == 1 ? c.g * 255.0 : lane == 2 ? c.b * 255.0 : abi.Load(SubLoad(p)).r * 255.0;
        idx = min(uint(v + 0.5), 255u);
    } else
        idx = min(uint(tex.Load(int3(x, y, 0)).r * 255.0 + 0.5), 255u);
    if (m0.z > 0.5) { // CSM1: entry i at (j & 15, j >> 4) of a 16x16 32-bit block group, bits 3 and 4 of i swapped
        uint j = (idx & 0xE7) | ((idx & 8) << 1) | ((idx & 16) >> 1), cx = j & 15, cy = j >> 4;
        uint2 p = WordPixel(uint(m2.y) + (m0.y > 0.5 ? 0u : g_page * 2048) + kB32[((cy >> 3) & 3) * 8 + ((cx >> 3) & 7)] * 64 + kC32[(cy & 7) * 8 + (cx & 7)], uint(m2.z));
        int3 l = SubLoad(p);
        return float4(pal.Load(l).rgb, abc.Load(l).r * (255.0 / 128.0)); // alpha 0x80 = 1.0, up to 0xFF
    }
    float4 e = pal.Load(int3(idx, 0, 0)); // the colours as they are (hal::MemTexture): alpha 0x80 = 1.0 here
    return float4(e.rgb, e.a * (255.0 / 128.0));
}
// One texel of the texture at integer texel coordinates, CLAMP (m3.z, m4) applied
float4 Texel(int2 tc) {
    uint tw = uint(m1.x), th = uint(m1.y);
#ifdef REPEATED
    return tex.Load(int3(uint(tc.x) & (tw - 1), uint(tc.y) & (th - 1), 0));
#else
    uint x = GsWrap(tc.x, tw, uint(m3.z) & 3, uint(m4.x), uint(m4.y)), y = GsWrap(tc.y, th, uint(m3.z) >> 2, uint(m4.z), uint(m4.w));
#ifdef PLAIN
    return tex.Load(int3(x, y, 0));
#else
    return m0.x > 0.5 ? MemTexel(x, y) : tex.Load(int3(x, y, 0));
#endif
#endif
}
#ifdef LIVERY
// How solid a point of a cut-out picture is (the cockpit's window frames): its alpha, or whether that passes the test. Read
// plainly: Texel in the loops that ask for it took the compiler ten seconds
float CutAlpha(int2 p, int2 turn, int4 cut, bool glass, float aref) {
    p = clamp(p & turn, cut.xz, cut.yw);
    const float a = tex.Load(int3(p, 0)).a;
    return glass ? a : step(aref, floor(a * 128.0 + 0.5));
}
#endif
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
    uint tw, th; // (its own samples a GS pixel: a target drawn with fewer lines, SceneSy)
    tex.GetDimensions(tw, th);
    const int3 at = int3(int(float(x) * float(tw) / m6.x + 0.01), int(float(y) * float(th) / m6.y + 0.01), 0);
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
// One step of the GS's bilinear filter, on bytes: a + ((b - a) * w >> 4), w in 1/16ths (colours;
// alpha, kept in its own scale, mixes as before)
float4 Lerp16(float4 a, float4 b, float w) {
    const float3 A = floor(a.rgb * 255.0 + 0.5), B = floor(b.rgb * 255.0 + 0.5);
    precise float alpha = a.a + (b.a - a.a) * w;
    return float4((A + floor((B - A) * w)) / 255.0, alpha);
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
#ifdef FILTERED
    const bool bilinear = true;
#else
    if (m6.z < -0.5) return Packed(uv);
    float lod = m5.z > 0.5 ? m5.w : log2(1.0 / max(abs(q), 1e-30)) * exp2(m0.w) + m5.w;
    bool bilinear = lod <= 0.0 ? m5.x > 0.5 : m5.y > 0.5;
#endif
    if (IS_TARGET) { // a render target bound whole (m6.xy: its GS size, the UVs' unit)
        if (!bilinear) // at the target's own scale: an upscaled copy keeps its detail
            return FbAlpha(tex.Sample(samp, uv), m6.z > 1.5 ? abi.Sample(samp, uv).r : 0.0);
        if (m7.x > 0.5) { // clarity: filtered at the target's own resolution, over the sample's footprint
            uint tw, th;
            tex.GetDimensions(tw, th);
            const float2 dim = float2(tw, th), per = dim / m6.xy;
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
            lo = ceil(lo * per - 0.01) + 0.5, hi = max(floor(hi * per + 0.01) - 0.5, lo); // (whole samples inside)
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
#ifndef PLAIN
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
#endif
    if (IS_UPSCALED) { // a UI texture drawn m6.x times larger: the same UVs and filter, its finer texels
        const uint s = uint(m6.x);
        float2 hs = size * float(s);
        if (!bilinear)
            return TexelHi(int2(floor(uv * hs + 1.0 / 64.0)), s);
        float2 fh = uv * hs - 0.5, ih = floor(fh), wh = fh - ih;
        int2 b = int2(ih);
        return lerp(lerp(TexelHi(b, s), TexelHi(b + int2(1, 0), s), wh.x), lerp(TexelHi(b + int2(0, 1), s), TexelHi(b + int2(1, 1), s), wh.x), wh.y);
    }
#ifdef SHARP
    // (sharp_textures) the same texels through the GPU's own filter: mipmaps (MipLevels), 16x anisotropic. Up close,
    // where a texel covers several pixels, Catmull-Rom instead of bilinear: crisper, no blur between texels
    const float2 gx = ddx(uv), gy = ddy(uv);
#ifndef REPEATED
    const uint wms = uint(m3.z) & 3u, wmt = uint(m3.z) >> 2; // (1: the whole texture, 2: MIN to MAX)
    const float2 lo = float2(wms == 0u ? -1e9 : wms == 2u ? m4.x + 0.5 : 0.5, wmt == 0u ? -1e9 : wmt == 2u ? m4.z + 0.5 : 0.5) / size;
    const float2 hi = float2(wms == 0u ? 1e9 : wms == 2u ? m4.y + 0.5 : size.x - 0.5, wmt == 0u ? 1e9 : wmt == 2u ? m4.w + 0.5 : size.y - 0.5) / size;
    uv = clamp(uv, lo, hi);
#else
    const float2 lo = -1e9, hi = 1e9;
#endif
    const float texels = max(dot(gx * size, gx * size), dot(gy * size, gy * size)); // across a pixel, squared
    if (texels > 0.5)
        return tex.SampleGrad(sampA, uv, gx, gy);
    const float2 at = uv * size, c = floor(at - 0.5) + 0.5, f = at - c;
    const float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f)), w1 = 1.0 + f * f * (-2.5 + 1.5 * f), w2 = f * (0.5 + f * (2.0 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f);
    const float2 w12 = w1 + w2, p0 = max((c - 1.0) / size, lo), p3 = min((c + 2.0) / size, hi), p12 = clamp((c + w2 / w12) / size, lo, hi);
    float4 s = tex.SampleLevel(sampW, float2(p12.x, p0.y), 0) * w12.x * w0.y + tex.SampleLevel(sampW, float2(p0.x, p12.y), 0) * w0.x * w12.y +
               tex.SampleLevel(sampW, p12, 0) * w12.x * w12.y + tex.SampleLevel(sampW, float2(p3.x, p12.y), 0) * w3.x * w12.y +
               tex.SampleLevel(sampW, float2(p12.x, p3.y), 0) * w12.x * w3.y;
    s = saturate(s / (w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y));
    return lerp(s, tex.SampleGrad(sampA, uv, gx, gy), smoothstep(0.25, 0.5, texels));
#else
    if (!bilinear)
        return Texel(int2(floor(uv * size + 1.0 / 64.0))); // GS UVs are exact fixed point: a texel edge must not round down
    // (precise: no fused multiply-adds, which the driver picks shader by shader: PLAIN's texels and weights are ps's)
    precise float2 f = uv * size - 0.5;
    precise float2 i0 = floor(f + 1.0 / 64.0);
    precise float2 w = floor((f - i0) * 16.0 + 1.0 / 64.0) / 16.0;
    int2 a = int2(i0);
    return Lerp16(Lerp16(Texel(a), Texel(a + int2(1, 0)), w.x), Lerp16(Texel(a + int2(0, 1)), Texel(a + int2(1, 1)), w.x), w.y);
#endif
}

struct V { float4 p : POSITION; float4 c : COLOR; float4 t : TEXCOORD; float f : FOG; };
struct P { float4 p : SV_Position; noperspective float4 c : COLOR; float4 t : TEXCOORD; noperspective float f : FOG;
#ifdef LIVERY
    float4 mp : TEXCOORD1; // a car body's point from its box's middle (metres), w 1: the livery's decals go on it (livery.h)
    float4 mn : TEXCOORD2; // the surface's direction, model space; w how lit it is against its first light's full (the livery's colours lit so), -1 not known
    nointerpolation float4 k0 : TEXCOORD3; // half the box's size (metres), w the livery's number
    nointerpolation float4 k1 : TEXCOORD4; // sk[28] and sk[29]: the eye's place, the light's direction
    nointerpolation float4 k2 : TEXCOORD5;
#endif
};
P vs(V i) { P o; o.p = float4(i.p.x * scale.x - 1.0, 1.0 - i.p.y * scale.y, i.p.z, 1.0); o.c = i.c; o.t = i.t; o.f = i.f; return o; }
struct PO { float4 c : SV_Target0; float a : SV_Target1; };

#ifdef NATIVE
// GT4's shapes (src/native, docs/NATIVE-RENDERER.md): the mesh from the ring, the constants baked for this
// picture (BakeShape): 0..3 VU transform, 4 fog (scale, offset, w's limit) and the mix of two shapes, 5 the texture's size in
// its target, the mesh's place in the ring, the flags, 6 VU limits, 7..22 light, 23..25 viewport
ByteAddressBuffer meshes : register(t8);
#ifdef MERGED
// (GT4_SHAPE_MERGE: many shapes in one draw, each index carrying its shape's number in its top 16 bits: the constants
// read from the picture's buffer of them)
ByteAddressBuffer shapeK : register(t9);
static float4 sk[26];
#else
// (the livery's, handed on to its pixel shader as they are (a root parameter more cost every shape 3 %): 26, 27 a car body's box and livery (livery.h), 28 the eye's place from
// the box's middle (metres), w 1: the vertices have normals; 29 towards the main light, w 1: known)
cbuffer S2 : register(b2) { float4 sk[30]; };
#endif
#define SH_OUT(n) out float n
#define SH_K(i, j) sk[(i) < 4 ? (i) : (i) - 1][j]
#define SH_F(b) asfloat(b)
#define SH_I(b) float(asint(b))
#define SH_BITS(f) asuint(f)
#define SH_IBITS(f) asuint(int(f))
#include "native/shape_math.inl"
struct NV { P v; float2 cd : SV_ClipDistance0; };
#ifdef LIVERY
// (LIVERY: a car body's shapes with a livery on it alone, kLiveryBit; carried by every shape of the picture it took a
// fifth of the frame rate, whether a car had a livery or not)
// The livery (livery.h): its table at the end of the mesh ring, then a 2048 x 2048 RGBA atlas
static const uint kLivery = 64u << 20;
float4 LiveryPaintTexel(uint at, int2 p) {
    const uint v = meshes.Load(at + (uint(p.y) * 512u + uint(p.x)) * 4u);
    return float4(v & 255u, (v >> 8) & 255u, (v >> 16) & 255u, v >> 24) / 255.0;
}
float4 LiveryTexel(int2 at) {
    const uint v = meshes.Load(kLivery + 4096u + (uint(at.y) * 2048u + uint(at.x)) * 4u);
    return float4(v & 255u, (v >> 8) & 255u, (v >> 16) & 255u, v >> 24) / 255.0;
}
// Metallic paint (how much of it: 0 solid, 1 heavy flake): aluminium flakes lying about flat in the colour. They throw the
// light back the way they face: bright where the surface looks at you or halfway to the light, dark towards its edges,
// and each flake, a little tilted, flashes by itself. Set by ps for the pixel: the surface's, the eye's and the light's
// directions and the point (metres), all in the car's own space
static float3 g_mN, g_mV, g_mL, g_mP;
static float g_mPixel;
float3 LiveryHash(int3 c) {
    uint3 h = uint3(c) * uint3(73856093u, 19349663u, 83492791u);
    uint n = h.x ^ h.y ^ h.z;
    n = (n ^ (n >> 13)) * 1274126177u; const uint a = n ^ (n >> 16);
    n = a * 2246822519u; const uint b = n ^ (n >> 15);
    n = b * 3266489917u; const uint d = n ^ (n >> 14);
    return float3(a & 65535u, b & 65535u, d & 65535u) / 65535.0;
}
float LiveryFlakes(float3 H, float size) {
    const float3 at = g_mP / size;
    const int3 cell = int3(floor(at));
    const float3 r = LiveryHash(cell), r2 = LiveryHash(cell + 7919);
    const float3 n = normalize(g_mN + (r - 0.5) * 1.1);
    // (a flake in its cell, off its middle, round)
    const float spot = 1.0 - smoothstep(0.3, 0.62, length(frac(at) - 0.5 - (r2 - 0.5) * 0.3));
    return spot * (pow(saturate(dot(n, H)), 48.0) * 1.1 + pow(saturate(dot(n, g_mV)), 60.0) * 0.35);
}
float3 LiveryMetal(float3 rgb, float shade, float metal) {
    if (metal < 0.004) return saturate(rgb * shade);
    const float3 H = normalize(g_mL + g_mV + 1e-5);
    const float nv = abs(dot(g_mN, g_mV)), nh = saturate(dot(g_mN, H)), nl = smoothstep(-0.1, 0.25, dot(g_mN, g_mL));
    // (the sky from above, whichever way the light is)
    const float sheen = 0.38 + 0.42 * nv * nv + 0.3 * saturate(g_mN.y) + nl * (0.55 * pow(nh, 6.0) + 0.75 * pow(nh, 28.0));
    // (flakes no smaller than a pixel: further off, fewer and larger ones, fainter; two sizes blended as it changes)
    const float level = log2(max(g_mPixel * 1.1 / 0.0012, 1.0)), l0 = floor(level);
    float two = 0.0;
    [loop] for (int f = 0; f < 2; f++) two += LiveryFlakes(H, 0.0012 * exp2(l0 + float(f))) * (f ? level - l0 : 1.0 - level + l0); // (loops, here and over the faces: written out they took the compiler ten seconds)
    const float sparkle = two * exp2(-0.3 * level) * (0.25 + 0.75 * nl);
    const float3 flash = lerp(rgb / max(max(rgb.r, max(rgb.g, rgb.b)), 0.05), 1.0, 0.25);
    float3 m = rgb * shade * sheen + flash * shade * (sparkle * 1.25 * metal + 0.10 * nl * pow(nh, 40.0));
    // (a light colour, silver above all, is seen by its shades: kept from going white)
    m *= lerp(1.0, 0.66, dot(rgb, float3(0.299, 0.587, 0.114))), m /= 1.0 + 0.3 * m * m;
    return saturate(lerp(rgb * shade, m, saturate(metal * 1.6)));
}
// (GT4's reflection over it: in the paint's colour, as its flakes throw it back)
float3 LiverySheen(float3 rgb, float metal) { return lerp(1.0, rgb / max(max(rgb.r, max(rgb.g, rgb.b)), 0.05) * 1.15, 0.6 * saturate(metal * 1.6)); }
float LiveryMetalTexel(uint at, int2 p) {
    const uint i = at + uint(p.y) * 512u + uint(p.x);
    return float((meshes.Load(i & ~3u) >> ((i & 3u) * 8u)) & 255u) / 255.0;
}
// The livery's paint (the editor's brush and spray can): for each kind of surface (paint, lights and trim, glass) a
// 512 x 512 picture for each face of the body's box, in slot s after the atlas; each face's where the surface faces it,
// blended where two meet. Its colour goes on c, how much of it covers there on cover, its gloss on gloss
void LiveryPaint(float3 mp, float4 mh, float3 nrm, uint surf, uint s, float shade, float paintGloss, bool metallic, float keep, inout float3 c, inout float cover, inout float gloss, inout float3 sheen) {
    const uint base = kLivery + 4096u + 2048u * 2048u * 4u + (s * 15u + surf * 5u) * 512u * 512u * 4u;
    [loop] for (uint face = 0; face < 5; face++) {
        const uint axis = face < 2u ? 0u : face == 2u ? 1u : 2u;
        const float sign = face == 0u || face == 4u ? -1.0 : 1.0;
        const float along = axis == 0u ? mp.x : axis == 1u ? mp.y : mp.z;
        const float facing = abs(axis == 0u ? nrm.x : axis == 1u ? nrm.y : nrm.z);
        // (the top: whatever its height, a bumper's upper edge too; every surface has a face it is turned to enough)
        if ((axis != 1u && along * sign < 0.0) || facing < 0.3) continue;
        const float2 uv = axis == 0u ? mp.zy / mh.zy : axis == 1u ? mp.xz / mh.xz : mp.xy / mh.xy;
        const float2 px = clamp((float2(uv.x, -uv.y) * 0.5 + 0.5) * 512.0 - 0.5, 0.0, 511.0);
        const int2 i0 = int2(floor(px)), i1 = min(i0 + 1, 511);
        const float2 w = px - float2(i0);
        const uint at = base + face * 512u * 512u * 4u;
        const float4 t = lerp(lerp(LiveryPaintTexel(at, i0), LiveryPaintTexel(at, int2(i1.x, i0.y)), w.x),
                              lerp(LiveryPaintTexel(at, int2(i0.x, i1.y)), LiveryPaintTexel(at, i1), w.x), w.y);
        const float a = t.a * smoothstep(0.3, 0.55, facing) * keep;
        float metal = 0.0;
        if (metallic && a > 0.0) { // (how metallic it is: a byte a point, after all the paint)
            const uint mt = kLivery + 4096u + 2048u * 2048u * 4u + 60u * 512u * 512u * 4u + (s * 15u + surf * 5u + face) * 512u * 512u;
            metal = lerp(lerp(LiveryMetalTexel(mt, i0), LiveryMetalTexel(mt, int2(i1.x, i0.y)), w.x),
                         lerp(LiveryMetalTexel(mt, int2(i0.x, i1.y)), LiveryMetalTexel(mt, i1), w.x), w.y);
        }
        c = lerp(c, LiveryMetal(t.rgb, shade, metal), a);
        sheen = lerp(sheen, LiverySheen(t.rgb, metal), a);
        cover = max(cover, a), gloss = lerp(gloss, paintGloss, a);
    }
}
// The livery on a car body's shape of kind cls (0 paint, 1 lights and trim, 2 glass, 3 GT4's reflection layer: the
// paint's livery, for its gloss alone): its paint, then its decals over it
void LiveryApply(float3 mp, float4 mh, uint cls, float3 vc, float lit, float tex, float shine, inout float3 c, out float cover, out float gloss, out float3 sheen) {
    cover = 0.0, gloss = 1.0, sheen = 1.0;
    const uint n = min(meshes.Load(kLivery), 51u);
    const float livery = floor(mh.w + 0.001), paintLum = mh.w - livery; // (the body's livery; its paint's own brightness, 0 unknown)
    const uint surf = cls == 3u ? 0u : cls; // (4: a badge)
    mp.xz = -mp.xz; // (GT4's cars face -z, their left at +x: x made + on the right, z + at the front)
    // the surface's direction (the plane of this pixel's 2x2 quad): a decal only where the surface faces its side
    const float3 nrm = normalize(cross(ddx(mp), ddy(mp)) + 1e-12);
    // How lit the surface is here, for the decal's and paint's own colour. On the paint: its brightness as drawn over its
    // own (its texture's: GT4's light, shading and the scene's darkness all in it, as a white decal there would be lit).
    // Elsewhere, and where the paint's is not known: GT4's lighting, the vertex colour's brightness (the texture times it
    // twice over: half is as the texture is)
    // (lit: GT4's lighting against its first light's full, from the shape's lighting constants; the most trusted, where
    // the shape is lit by them.) GT4's textures are made darker than the colours they show, its lighting taking them up
    // 1.4 to 2 times; a picture's colours are full: they are brought down as a texture's would be (kTexture: a red stripe on
    // a silver bumper in the garage came out at 202 of 255 where the light the bumper shows gives 150-180, and white
    // decals stood out from any GT4 white)
    static const float kTexture = 0.62;
    const float3 kLum = float3(0.299, 0.587, 0.114);
    // GT4's shadows drawn into its textures stay as they are: nothing on black (the inside of a wheel arch, behind a grille),
    // and on the paint less where its texture is much darker than the paint's own (panel gaps, seams, a bumper's slots)
    // (a near-black paint's own shades lie that low too: the limits come down with it, and its texture shades less)
    const bool painted = surf == 0u && paintLum > 0.002 && shine < 1.5;
    const float dark = painted ? 1.0 - smoothstep(0.08, 0.25, paintLum) : 0.0;
    // (black paint, a stripe or lettering or a black bonnet, is not a shadow: GT4's reflection runs over it, by the texture's
    // alpha (shine: 0.4 up); its drawn-in shadows are matte (0 to 0.25). The livery covers it, and takes no shade from its black)
    const float black = painted ? smoothstep(0.3, 0.38, shine) : 0.0;
    const float keep = surf == 2u || cls == 3u || shine > 1.5 ? 1.0 : max(black, smoothstep(min(0.02 - 0.015 * dark, painted ? 0.15 * paintLum : 1.0), min(0.05 - 0.035 * dark, painted ? 0.6 * paintLum : 1.0), tex) * (painted ? smoothstep(0.3 - 0.2 * dark, 0.6 - 0.35 * dark, tex / paintLum) : 1.0));
    // ... and what is drawn a little darker or lighter into the paint's texture (a recess, a fold, the lower bumper) shades
    // the livery as it does the paint
    const float baked = painted ? lerp(clamp(tex / paintLum, 0.0, 1.2), 1.0, max(0.7 * dark, black * (1.0 - smoothstep(0.15, 0.35, tex / paintLum)))) : 1.0;
    const float light = lit >= 0.0 ? lit * kTexture * baked
                      : painted ? max(c.r, max(c.g, c.b)) / paintLum * (kTexture / 0.85)
                      : dot(vc, kLum) * (255.0 / 128.0) * (kTexture / 0.85);
    // (ever slower the stronger the light, to 1 at most: a limit made a brightly lit front one flat colour)
    const float shade = max(light / sqrt(1.0 + light * light), 0.02);
    for (uint k = 0; k < n; k++) {
        const uint at = kLivery + 16u + k * 80u;
        const float4 e0 = asfloat(meshes.Load4(at)), e1 = asfloat(meshes.Load4(at + 16u)), e2 = asfloat(meshes.Load4(at + 32u)),
                     e3 = asfloat(meshes.Load4(at + 48u)), e4 = asfloat(meshes.Load4(at + 64u));
        if (abs(e3.z - livery) > 0.5) continue; // (another car's livery)
        if (uint(e0.x) == 5u) { // its paint (the decals after it go over it; on badges the paint's, when it is to go over them: e1.y)
            if (surf != 4u || e1.y > 0.5)
                LiveryPaint(mp, mh, nrm, surf == 4u ? 0u : surf, uint(e2.x), shade, e1.x, e1.z > 0.5, keep, c, cover, gloss, sheen);
            continue;
        }
        // (e4.x: 1 on glass too, 2 on lights and trim too, 4 on badges too)
        const uint on = uint(e4.x + 0.5);
        if ((surf == 1u && !(on & 2u)) || (surf == 2u && !(on & 1u)) || (surf == 4u && !(on & 4u))) continue;
        const uint axis = uint(e0.x);
        const float along = axis == 0u ? mp.x : axis == 1u ? mp.y : mp.z;
        const float facing = abs(axis == 0u ? nrm.x : axis == 1u ? nrm.y : nrm.z);
        float side = e0.y;
        if (e0.z > 0.5) side = along >= 0.0 ? 1.0 : -1.0; // mirrored onto the other side
        if ((axis != 1u && along * side < 0.0) || facing < 0.35) continue; // (the top: whatever its height)
        // (u, v) on that face in metres: sides along the car and up; top across and along; ends across and up. The
        // picture's middle at e1.xy of the face (-1..1), half its size e1.zw, turned by e3.xy (cos, sin)
        const float2 p = axis == 0u ? mp.zy : axis == 1u ? mp.xz : mp.xy;
        const float2 half = axis == 0u ? mh.zy : axis == 1u ? mh.xz : mh.xy;
        const float2 d = p - e1.xy * half;
        const float2 r = float2(d.x * e3.x + d.y * e3.y, -d.x * e3.y + d.y * e3.x);
        float2 f = r / (2.0 * e1.zw) + 0.5;
        if (any(f < 0.0) || any(f > 1.0)) continue;
        f.y = 1.0 - f.y; // (picture rows go down)
        // the picture the right way round from outside: on the right side the front is to the viewer's left, and on the
        // back the car's left is
        if ((axis == 0u && side > 0.0) || (axis == 2u && side < 0.0)) f.x = 1.0 - f.x;
        // bilinear, in the picture's rectangle of the atlas
        const float2 px = e2.xy + clamp(f * e2.zw - 0.5, 0.0, e2.zw - 1.0);
        const int2 i0 = int2(floor(px));
        const float2 w = px - float2(i0);
        const int2 i1 = min(i0 + 1, int2(e2.xy + e2.zw - 1.0));
        const float4 t = lerp(lerp(LiveryTexel(i0), LiveryTexel(int2(i1.x, i0.y)), w.x), lerp(LiveryTexel(int2(i0.x, i1.y)), LiveryTexel(i1), w.x), w.y);
        const float a = t.a * e0.w * smoothstep(0.35, 0.5, facing) * keep;
        c = lerp(c, LiveryMetal(t.rgb, shade, e4.z), a);
        cover = max(cover, a), gloss = lerp(gloss, e4.y, a), sheen = lerp(sheen, LiverySheen(t.rgb, e4.z), a);
        // the decal being edited: its frame drawn (editor, livery.cpp)
        if (e3.w > 0.5) {
            const float2 edge = min(f, 1.0 - f) * 2.0 * e1.zw; // metres from the frame
            if (min(edge.x, edge.y) < 0.012) c = float3(1.0, 0.85, 0.1), cover = 1.0;
        }
    }
}
#endif
NV vsn(uint vid : SV_VertexID) {
#ifdef MERGED
    const uint slot = vid >> 16, id = vid & 0xFFFFu;
    [unroll] for (uint k = 0; k < 26; k++) sk[k] = asfloat(shapeK.Load4(slot * 512u + k * 16u));
#else
    const uint id = vid;
#endif
    const uint at = asuint(sk[5].z) + id * 40, flags = asuint(sk[5].w);
    uint3 p = meshes.Load3(at), t = meshes.Load3(at + 12);
    uint4 c = meshes.Load4(at + 24);
    uint pre = flags & 255u;
    if (pre >= SH_PRE_MIX) { // two sets of vertices, the second right after the first: sk[4].w of the way between
        const uint b = at + ((flags >> 18) & 127u) * 40;
        const uint3 p2 = meshes.Load3(b), t2 = meshes.Load3(b + 12);
        const uint4 c2 = meshes.Load4(b + 24);
        const float m = sk[4].w;
        p = uint3(ShMix(p.x, p2.x, m), ShMix(p.y, p2.y, m), ShMix(p.z, p2.z, m));
        t = uint3(ShMix(t.x, t2.x, m), ShMix(t.y, t2.y, m), ShMix(t.z, t2.z, m));
        if (pre == SH_PRE_MIX) c = uint4(ShMix(c.x, c2.x, m), ShMix(c.y, c2.y, m), ShMix(c.z, c2.z, m), ShMix(c.w, c2.w, m));
        else c = uint4(ShMixI(c.x, c2.x, m), ShMixI(c.y, c2.y, m), ShMixI(c.z, c2.z, m), ShMixI(c.w, c2.w, m));
        pre = SH_PRE_NONE;
    }
    float X, Y, Z, W, S, T, R, G, B, A;
    ShShape(pre, (flags >> 8) & 255u, p.x, p.y, p.z, t.x, t.y, t.z, c.x, c.y, c.z, c.w, X, Y, Z, W, S, T, R, G, B, A);
    // Keep clip tests in VU space. The GS gets FTOI4 X/Y, integer
    // XYZF depth and perspective-correct STQ. Behind the eye, keep the
    // homogeneous position finite so the hardware can clip crossing edges.
    NV o;
    precise float3 h = float3(X, Y, Z);
    if (W > 0.0) {
        precise float q = 1.0 / W;
        precise float3 gs = min(h, sk[6].xyz) * q * sk[23].xyz + sk[24].xyz;
        gs.xy = trunc(gs.xy * 16.0) / 16.0;
        gs.z = floor(gs.z) + sk[24].w;
        h = gs * W;
    } else {
        h = h * sk[23].xyz + W * sk[24].xyz;
    }
    o.v.p = float4((h.xy + sk[25].xy * W) * sk[25].zw + float2(-W, W), h.z * sk[23].w, W);
    o.v.c = float4(saturate(floor(float3(R, G, B)) / 255.0), clamp(trunc(A), 0.0, 255.0) / 128.0);
    o.v.t = float4(S * sk[5].x, T * sk[5].y, W, float((flags >> 25) & 1u));
    o.v.f = !((flags >> 17) & 1u) ? -1.0 : W <= 0.0 ? 1.0 : saturate(floor(min(W, sk[4].z) / W * sk[4].x + sk[4].y) / 255.0);
    o.cd = (flags >> 16) & 1u ? float2(W - Z, W + Z) : float2(1.0, 1.0);
#ifdef LIVERY
    const float3 pos = pre == SH_PRE_NONE ? asfloat(p) : float3(asint(p));
    // a car body's piece (flag 26, BakeShape): its point from the body's middle (sk[26], w the livery), half the box (sk[27])
    // (sk[27].w: metres to the unit: about 1 / 4096 for a race's whole-number vertices, 1 for the menus' models)
    // (w: 1 + what the shape is: 1 paint, 2 lights and trim, 3 glass, 4 GT4's reflection layer, 5 a badge)
    o.v.mp = (flags >> 26) & 1u ? float4((pos - sk[26].xyz) * sk[27].w, 1.0 + float((flags >> 27) & 7u)) : float4((pos - sk[26].xyz) * sk[27].w, 0.0);
    o.v.mp.w += 16.0 * float((flags >> 30) & 1u); // (the car the eye is in)
    // (GT4's lighting: the ambient and each light's colour, the material's in them, times how much the surface faces
    // it. Over the first light's colour: how lit it is, whatever the paint's colour, 1 facing that light fully)
    const uint lk = (flags >> 8) & 255u;
    const float keyLum = dot(sk[11].xyz, float3(0.299, 0.587, 0.114));
    o.v.k0 = float4(sk[27].xyz * sk[27].w, sk[26].w), o.v.k1 = sk[28], o.v.k2 = sk[29];
    o.v.mn.xyz = sk[28].w > 0.5 ? (pre == SH_PRE_INT_NORMAL ? float3(asint(c.xyz)) / 127.0 : asfloat(c.xyz)) : float3(0.0, 0.0, 0.0);
    o.v.mn.w = ((lk >= SH_LIGHT_SPEC4 && lk <= SH_LIGHT_DIFFUSE) || (lk >= SH_LIGHT_FULL4 && lk <= SH_LIGHT_FULL16)) && keyLum > 1.0
           ? dot(float3(R, G, B), float3(0.299, 0.587, 0.114)) / keyLum : -1.0;
#endif
    return o;
}
#endif

// SV_Target1: the alpha byte as the GS writes it (Target::ab), beside the target's own alpha (0x80 = 1.0 at most)
PO ps(P i) {
#ifdef LEAN
    // A render target drawn over the screen by sprites, filtered, no larger than it is (one sample does): the passes over a
    // whole race picture. What is below for such a draw and nothing else (MODULATE, no fog, no alpha test): a few
    // instructions where the rest, though it was skipped, took several times as long.
    uint lw, lh;
    tex.GetDimensions(lw, lh);
    const float2 ldim = float2(lw, lh), lper = ldim / m6.xy;
    const uint lu = uint(m3.z) & 3, lv = uint(m3.z) >> 2;
    float2 lmin = 0, lmax = m6.xy;
    if (lu == 1) lmax.x = min(lmax.x, m1.x);
    if (lu == 2) lmin.x = m4.x, lmax.x = min(lmax.x, m4.y + 1.0);
    if (lv == 1) lmax.y = min(lmax.y, m1.y);
    if (lv == 2) lmin.y = m4.z, lmax.y = min(lmax.y, m4.w + 1.0);
    lmin = ceil(lmin * lper - 0.01) + 0.5, lmax = max(floor(lmax * lper + 0.01) - 0.5, lmin);
    float4 lt = tex.SampleLevel(sampL, clamp(i.t.xy / i.t.z * ldim, lmin, lmax) / ldim, 0);
    if (mode.w > 0.5) lt.a = mode.w - 1.0;
    const float3 lc = floor(floor(i.c.rgb * 255.0 + 0.01) + 0.5);
    PO lo;
    lo.c.rgb = min(floor(floor(lt.rgb * 255.0 + 0.5) * lc / 128.0), 255.0);
#ifdef GLARE
    const float4 ld = dstc.Load(int3(i.p.xy, 0));
    const uint lcode = uint(m7.w) - 1u;
    lo.c.rgb = min(floor(lo.c.rgb * ld.a + floor(ld.rgb * 255.0 + 0.5) + 0.5), 255.0);
    lo.c.rgb = floor(lo.c.rgb * float((lcode >> 9) & 255u) / 128.0);
#ifdef CURVED
    const uint lby = uint(m2.z);
    lo.c.rgb = min(floor(lo.c.rgb * float3(lby & 255u, (lby >> 8) & 255u, lby >> 16) / 128.0), 255.0);
#endif
    lo.c.a = min(m2.x / 128.0, 1.0);
    lo.a = clamp(floor(m2.x + 0.5), 0.0, 255.0) / 255.0;
#else
    const float la = mode.y > 0.5 ? floor(floor(lt.a * 128.0 + 0.5) * floor(i.c.a * 128.0 + 0.5) / 128.0) / 128.0 : i.c.a;
    lo.c.a = mode.y > 0.5 ? saturate(la) : i.c.a;
    lo.a = clamp(floor(la * 128.0 + 0.5), 0.0, 255.0) / 255.0;
#endif
#ifdef CURVED
    const uint3 lk = uint3(lo.c.rgb);
    lo.c.rgb = float3(pal.Load(int3(lk.r, 0, 0)).r, pal.Load(int3(lk.g, 0, 0)).g, pal.Load(int3(lk.b, 0, 0)).b);
#else
    lo.c.rgb /= 255.0;
#endif
    return lo;
#else

#ifdef NATIVE
    const float gsq = 1.0 / i.t.z; // (S, T, w, each in perspective)
#endif
    // TEST.DATE (m6.w: 1 + DATM): only pixels whose alpha bit 7 is DATM are drawn. The target holds
    // alpha 0x80 as 1.0 and nothing above it, so bit 7 is set exactly where it is 1.0.
    if (IS_DATE) {
        // (m6.w 3 and up: the copy is of the target's alpha bytes instead, in red: a quarter of the data, and the
        // colours stay as the GPU has them compressed)
        const float4 was = dstc.Load(int3(i.p.xy, 0));
        if (m6.w > 2.5 ? (was.r > 127.5 / 255.0) != (m6.w > 3.5) : (was.a > 254.5 / 255.0) != (m6.w > 1.5)) discard;
    }
    float4 c = i.c;
    // the GS steps colours across a primitive in fixed point and keeps the integer part (a float
    // interpolation written to an 8-bit target rounds instead: gouraud skies came out a level brighter)
    precise float3 stepped = floor(c.rgb * 255.0 + 0.01) / 255.0;
    c.rgb = stepped;
    float ga = c.a * 128.0; // alpha in GS units (0x80 = 1.0), for the alpha test
    float af = c.a;
#ifdef LIVERY
    float liveryAlpha = 1.0; // (and how solid)
    float insideCut = -1.0; // (the car the eye is in: how solid the picture is about here, -1 as GT4 has it)
    float liveryTex = 1.0; // (the texture's brightness here, for the livery: its baked shadows and gaps; 1 untextured)
#endif
    if (i.t.w > 0.5) {
        g_page = uint(i.t.w + 0.5) - 1u;
#ifdef NATIVE
        precise float2 uv = i.t.xy;
#else
        const float gsq = i.t.z;
        precise float2 uv = i.t.xy / i.t.z;
#endif
        // GS addressing samples at the GS pixel's own position: with more than one target row per
        // GS line, a target row's centre is a fraction of a line off it, which a minifying
        // sprite (the colour-LUT tiles read every 4th row) turns into the wrong texel
        float2 duvx = ddx(uv), duvy = ddy(uv);
        g_dx = duvx, g_dy = duvy, g_cut = i.t.zw;
        if (IS_MEM) {
            // both target rows of a GS line take the line's own sample point: its centre, where the
            // geometry (moved by the field offset m3.w) puts it
            float2 p0 = floor(i.p.xy / m3.xy + 1.0 / 1024.0) * m3.xy + 0.5; // the GS line's first target row
            g_sub = int2(i.p.xy - p0);
            float2 g = m7.y > 0.5 ? p0 / m3.xy : float2(p0.x / m3.x - 0.5, p0.y / m3.y - 0.5 - m3.w);
            float2 dh = (floor(g + 0.5 - 1.0 / 64.0) - g) * m3.xy + (p0 - i.p.xy);
            if (m3.x > 1.5 || m7.y > 0.5) uv += duvx * dh.x;
            uv += duvy * dh.y;
        }
        float4 t = Sampled(uv, gsq);
        if (mode.w > 0.5) t.a = mode.w - 1.0;
#ifdef LIVERY
        // The car the eye is in: its window frames, mirrors and wheel are cut out of small pictures whose points are solid
        // or clear, nothing between: steps as large as a finger from the driver's seat. How solid it is about this point,
        // seen a little out of focus, and cut where that is half: a smooth edge
        const bool glass = i.mp.w > 15.5 && i.mp.w < 16.5 && i.k2.w > 0.5; // (a frame drawn with its tinted glass, blended: out of focus alone)
        if (i.mp.w > 15.5 && (glass || (pad.x > 4.5 && pad.x < 6.5)) && m6.z > -0.5 && !IS_TARGET) {
            const float aref = pad.y + (pad.x > 5.5 ? 1.0 : 0.0); // (at least this much: GT4's test is "more than")
            const uint wms = uint(m3.z) & 3, wmt = uint(m3.z) >> 2;
            const int4 cut = int4(wms == 2 ? int2(m4.xy) : int2(0, m1.x - 1.0), wmt == 2 ? int2(m4.zw) : int2(0, m1.y - 1.0)); // (CLAMP's: the places read stay in it)
            const int2 turn = int2(wms == 0 ? int(m1.x) - 1 : -1, wmt == 0 ? int(m1.y) - 1 : -1);
            const float2 at = uv * m1.xy - 0.5, base = floor(at), w = at - base;
            float sum = 0.0, all = 0.0;
            [loop] for (int n = 0; n < 36; n++) {
                const int2 o = int2(n % 6, n / 6) - 2;
                const float2 d = float2(o) - w;
                const float g = exp(-dot(d, d) / (2.0 * 1.25 * 1.25)), ta = CutAlpha(int2(base) + o, turn, cut, glass, aref);
                sum += g * ta, all += g;
            }
            // Near an edge: a slope of one point in ten is a wave of steps ten points long, more than that evens out. The edge's
            // way from a wider look, then how solid it is along it, ten points to each side
            [branch] if (sum > 0.002 * all && sum < 0.998 * all) {
                float2 grad = 0.0;
                [loop] for (int m = 0; m < 100; m++) {
                    const int2 o = int2(m % 10, m / 10) - 4;
                    const float2 d = float2(o) - w;
                    const float near_ = saturate(1.0 - dot(d, d) / 20.25); // (none left at the window's rim: cut off there, it jumped from point to point)
                    grad += d * (near_ * near_ * CutAlpha(int2(base) + o, turn, cut, glass, aref));
                }
                const float strong = length(grad);
                [branch] if (strong > 5.0) { // (a straight edge's is about 14; a corner's or a thin bar's less: those stay as they are)
                    const float2 along = float2(-grad.y, grad.x) / strong;
                    float line_ = 0.0, weights = 0.0;
                    [loop] for (int k = 0; k < 84; k++) { // (21 places, the four points about each)
                        const float far_ = float(k / 4 - 10);
                        const float2 p = at + along * far_, pb = floor(p), pw = p - pb;
                        const int2 o = int2(k & 1, (k >> 1) & 1);
                        const float g = exp(-far_ * far_ / (2.0 * 5.0 * 5.0)) * (o.x ? pw.x : 1.0 - pw.x) * (o.y ? pw.y : 1.0 - pw.y);
                        line_ += g * CutAlpha(int2(pb) + o, turn, cut, glass, aref), weights += g;
                    }
                    sum = lerp(sum / all, line_ / weights, smoothstep(5.0, 10.0, strong)) * all;
                }
            }
            if (glass) t.a = sum / all, t.a *= lerp(0.25, 1.0, smoothstep(0.80, 0.97, t.a)); // (GT4 tints it against looking in: nearly clear from inside)
            else insideCut = sum / all;
            if (!glass && insideCut < 0.999) t.rgb *= saturate(t.a); // (what lies under the clear part is a marker colour)
        }
        liveryAlpha = t.a;
        liveryTex = max(t.r, max(t.g, t.b)); // (its strongest colour: a red or blue logo is not a shadow, GT4's are dark in all three)
#endif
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
#ifdef LIVERY
    // the livery's decals (livery.h): projected from the sides, top or ends of the car body's box onto its paint
    const float body = i.mp.w > 15.5 ? i.mp.w - 16.0 : i.mp.w;
    if (i.mp.w > 15.5 && body < 0.5 && i.k0.w >= 0.0) {
        // the cabin (GT4_CABIN_LIGHT=1): GT4 draws it black, to be seen through glass from outside. A little of the daylight in it, from
        // above and ahead, so that a dashboard, a door and a pillar have a shape
        const float3 to = normalize(i.k1.xyz - i.mp.xyz);
        float3 n = normalize(i.k1.w > 0.5 && dot(i.mn.xyz, i.mn.xyz) > 0.01 ? i.mn.xyz : cross(ddx(i.mp.xyz), ddy(i.mp.xyz)) + 1e-12);
        if (dot(n, to) < 0.0) n = -n;
        const float day = 0.15 + 0.85 * i.k0.w;
        const float lit = 0.020 + 0.055 * saturate(n.y) * saturate(0.4 - i.mp.z * i.k2.x * 0.6) + 0.018 * saturate(-n.z * i.k2.x) + 0.016 * abs(n.x);
        c.rgb += max(lit * day - max(c.r, max(c.g, c.b)), 0.0) * saturate(c.a) * float3(0.97, 1.0, 1.04); // (what has a colour of its own keeps it)
    }
    if (body > 0.5) {
        uint cls = uint(body + 0.5) - 1u;
        // (shine: the texture's alpha, how much of GT4's reflection runs over it; 2 a sticker's sheet, whose alpha is its shape)
        float shine = cls == 0u ? liveryAlpha : 0.0;
        if (cls == 5u) cls = liveryAlpha > 0.98 ? 0u : 2u; // (a body part drawn with the windows: paint where it is solid)
        else if (cls == 6u) cls = 0u, shine = 2.0;         // (a sticker on the paint: the livery goes over it)
        else if (cls == 7u) cls = 0u;                      // (paint whose black is something else's: it stays)
        float3 lc = c.rgb, sheen;
        float cover, gloss;
        // (metallic paint: the directions; without the mesh's normal, the triangle's own)
        const float3 dx = ddx(i.mp.xyz), dy = ddy(i.mp.xyz);
        g_mP = i.mp.xyz, g_mPixel = max(length(dx), length(dy));
        g_mV = normalize(i.k1.xyz - i.mp.xyz);
        const bool normals = i.k1.w > 0.5 && dot(i.mn.xyz, i.mn.xyz) > 0.01;
        g_mN = normalize(normals ? i.mn.xyz : cross(dx, dy) + 1e-12);
        if (!normals && dot(g_mN, g_mV) < 0.0) g_mN = -g_mN;
        g_mL = i.k2.w > 0.5 ? i.k2.xyz : float3(0.0, 1.0, 0.0);
        LiveryApply(i.mp.xyz, i.k0, cls, i.c.rgb, i.mn.w, liveryTex, shine, lc, cover, gloss, sheen);
        if (cls == 3u)
            // GT4's reflection layer: less of it over matte vinyl and paint, and not in the colour of the paint under them
            // (GT4 tints some cars' reflections: teal ones turned orange paint yellow)
            c.rgb = lerp(c.rgb, dot(c.rgb, float3(0.299, 0.587, 0.114)) * sheen, cover) * gloss;
        else {
            c.rgb = lc;
            if (cls == 2u) c.a = max(c.a, cover); // (a sticker on glass is not see-through)
        }
        if (meshes.Load(kLivery + 4u) != 0u) // GT4_LIVERY_CLASSES=1: what each shape is taken for, tinted (badges magenta)
            c.rgb = lerp(c.rgb, cls == 0u ? float3(0.1, 0.9, 0.1) : cls == 1u ? float3(0.9, 0.1, 0.1) : cls == 2u ? float3(0.1, 0.3, 1.0) : cls == 4u ? float3(1.0, 0.1, 1.0) : float3(1.0, 0.9, 0.1), 0.6);
    }
#endif
    // fog (PRIM.FGE), on the GS's bytes: ((C - FOGCOL) * F >> 8) + FOGCOL, FOGCOL in m7.z
    if (i.f >= 0.0) {
        const uint fc = uint(m7.z);
        const float3 fog = float3(fc & 255u, (fc >> 8) & 255u, (fc >> 16) & 255u);
        const float F = floor(i.f * 255.0 + 0.5);
        c.rgb = (floor((floor(c.rgb * 255.0 + 0.5) - fog) * F / 256.0) + fog) / 255.0;
    }
    // Clear-coat paint (PaintCoat; m8.x its strength): GT4 adds a car's reflection (its environment map times the
    // body's alpha) at one strength across the body. A coat's reflection follows Fresnel: a few percent face on,
    // nearly a mirror at a grazing angle. The surface's direction from this pixel's depth (the plane of its 2x2
    // quad), the reflection weighted by Schlick's Fresnel, with a lacquer's contrast (dark reflections deeper,
    // the sky's brighter).
    // (m8.x < 0: GT4_PAINT_SPLIT, only the left half: before and after in one picture)
    if (IS_COAT) {
        const float w = m8.y / max(i.p.z, 1e-9);
        const float2 gs = i.p.xy / m3.xy;
        const float2 ndc = float2(gs.x / m9.z * 2.0 - 1.0, 1.0 - gs.y / m9.w * 2.0);
        const float3 P = float3((ndc.x - m9.x) / m8.z * w, (ndc.y - m9.y) / m8.w * w, w);
        float3 N = cross(ddx(P), ddy(P));
        const float3 V = normalize(-P);
        N = dot(N, N) > 1e-12 ? normalize(N) : V;
        const float cv = abs(dot(N, V));
        const float fres = pow(1.0 - cv, 5.0);
        float3 coat = pow(saturate(c.rgb), 1.35) * 1.45 * lerp(0.9, 2.6, fres);
        if (m10.w > 0.5) {
            // the sun in the coat: a tight highlight (Blinn-Phong, its half vector), stronger at grazing angles
            const float3 H = normalize(m10.xyz + V);
            const float nh = saturate(dot(N, H));
            coat += float3(1.0, 0.96, 0.88) * (pow(nh, 90.0) * 2.5 + pow(nh, 12.0) * 0.12) * (0.6 + fres) * step(0.0, dot(N, m10.xyz));
        }
        c.rgb = lerp(c.rgb, coat, saturate(abs(m8.x)));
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
#ifdef LIVERY
    if (insideCut >= 0.0) ok = insideCut >= 0.57; // (over half: a tint drawn as a chequerboard, the Lupos, is glass)
#endif
#ifndef NOTEST // (known to pass: without the discard the GPU drops hidden pixels, and writes depth, before shading)
    if (ok == (mode.z > 0.5)) discard;
#endif
    PO o;
    o.c = c;
    if (OWN_BLEND) { // BlendFloors: the GS blend on bytes, the target's colour from its copy (dstc)
        const uint code = uint(m7.w) - 1u, sel = code & 255u;
        const bool cd = (sel & 3u) == 1u || ((sel >> 2) & 3u) == 1u || ((sel >> 6) & 3u) == 1u || (((sel >> 4) & 3u) == 1u && !(code & 256u));
        const float4 dst = cd ? dstc.Load(int3(i.p.xy, 0)) : float4(0, 0, 0, 0); // (BlendFromCs: no copy bound)
        const float3 Cs = floor(o.c.rgb * 255.0 + 0.5), Cd = floor(dst.rgb * 255.0 + 0.5);
        const float As = clamp(floor(af * 128.0 + 0.5), 0.0, 255.0), Ad = (code & 256u) ? 128.0 : floor(dst.a * 128.0 + 0.5);
        const float3 A = (sel & 3u) == 0u ? Cs : (sel & 3u) == 1u ? Cd : float3(0, 0, 0);
        const float3 B = ((sel >> 2) & 3u) == 0u ? Cs : ((sel >> 2) & 3u) == 1u ? Cd : float3(0, 0, 0);
        const float C = ((sel >> 4) & 3u) == 0u ? As : ((sel >> 4) & 3u) == 1u ? Ad : float((code >> 9) & 255u);
        const float3 D = ((sel >> 6) & 3u) == 0u ? Cs : ((sel >> 6) & 3u) == 1u ? Cd : float3(0, 0, 0);
        o.c.rgb = clamp(floor((A - B) * C / 128.0) + D, 0.0, 255.0) / 255.0;
        if (code >> 17) { // FoldDarken: this pass as the blend unit rounds it (Cs Ad + Cd), then the one after it, the target
                          // times FIX, floored (its alpha in m2.x)
            o.c.rgb = min(floor(Cs * dst.a + Cd + 0.5), 255.0) / 255.0;
            o.c.rgb = floor(floor(o.c.rgb * 255.0 + 0.5) * float((code >> 9) & 255u) / 128.0) / 255.0;
            o.c.a = min(m2.x / 128.0, 1.0), af = m2.x / 128.0;
#if !defined(PLAIN) || (defined(GLARE) && defined(CURVED))
            if (IS_CURVED && m2.z > 0.5) {
            // FoldScene: what would have been the scene then, through the copy into the display buffer (MODULATE by its
            // colour, m2.z), the curves below after it
            const uint by = uint(m2.z);
            o.c.rgb = min(floor(floor(o.c.rgb * 255.0 + 0.5) * float3(by & 255u, (by >> 8) & 255u, by >> 16) / 128.0), 255.0) / 255.0;
            }
#endif
        }
    }

    if (m7.w < -0.5) { // the blend unit's Cs C + Cd (1 - C), floored as the GS's ((Cs - Cd) C >> 7) + Cd
        // (C: As, or FIX -(m7.w + 2)/128). The blend rounds to nearest; Cs pulled down by just under half a
        // level over C makes that the floor. (A copy of the target would do it exactly, but these runs'
        // triangles overlap: tyre marks, clouds, smoke.)
        const float C = m7.w > -1.5 ? saturate(o.c.a) : min((-m7.w - 2.0) / 128.0, 1.0);
        if (C > 0.0 && C < 1.0)
            o.c.rgb = saturate(o.c.rgb - (127.0 / 256.0) / (255.0 * C));
    }
    if (IS_CURVED) { // each channel through its curve (t1: 256 colours), on the byte the target would have held
        const uint3 k = uint3(floor(saturate(o.c.rgb) * 255.0 + 0.5));
        o.c.rgb = float3(pal.Load(int3(k.r, 0, 0)).r, pal.Load(int3(k.g, 0, 0)).g, pal.Load(int3(k.b, 0, 0)).b);
    }
    o.a = clamp(floor(af * 128.0 + 0.5), 0.0, 255.0) / 255.0;
    return o;
#endif
}
struct BV { float4 p : POSITION; float4 c : COLOR; float4 t : TEXCOORD; };
// A grown Z buffer: the old one's depths (t0), pixel for pixel, by a triangle over the viewport
float4 depthvs(uint id : SV_VertexID) : SV_Position { float2 p = float2((id << 1) & 2, id & 2); return float4(p * float2(2, -2) + float2(-1, 1), 0, 1); }
float depthps(float4 p : SV_Position) : SV_Depth { return tex.Load(int3(p.xy, 0)).r; }
// (the same for another number of lines: RescaleDepth)
float depthscaleps(float4 p : SV_Position, float2 uv : TEXCOORD) : SV_Depth { return tex.SampleLevel(samp, uv, 0).r; }
// A Z buffer read as a texture of its own Z format, drawn into the Z buffer at FBP (ZCopy): the source
// depth (t0) at the sample the UVs point at (m6.xy the texture target's GS size, m3.xy its samples per
// GS pixel), point sampled as the copies are
float zcopyps(P i) : SV_Depth {
    uint w, h;
    tex.GetDimensions(w, h);
    int2 p = int2(floor(i.t.xy / i.t.z * m6.xy * m10.xy)); // (m10.xy: the depths' own samples a GS pixel; their buffer may be taller than the target)
    return tex.Load(int3(clamp(p, int2(0, 0), int2(w, h) - 1), 0)).r;
}
// A readback's GS pixels: each one's first texel (m0.xy the scale, m0.zw the rectangle's corner),
// as FinishReadbacks took them from a copy at the render scale
float4 pickps(float4 p : SV_Position) : SV_Target { return tex.Load(int3(int2(floor(p.xy) * m0.xy + m0.zw + 0.01), 0)); }
// A target drawn again with another number of lines (RescaleTarget): its colours and its alpha bytes
Texture2D<float4> tex1b : register(t1);
struct Two { float4 c : SV_Target0; float a : SV_Target1; };
struct RV { float4 p : SV_Position; float2 uv : TEXCOORD; };
RV rescalevs(uint id : SV_VertexID) { RV o; o.uv = float2((id << 1) & 2, id & 2); o.p = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1); return o; }
Two rescaleps(RV i) { Two o; o.c = tex.SampleLevel(sampL, i.uv, 0); o.a = tex1b.SampleLevel(sampL, i.uv, 0).r; return o; }

// MSAA (MsSeed): a target's colours and alpha bytes into every sample of its multisampled copy
Two msseedps(RV i) { Two o; o.c = tex.Load(int3(i.p.xy, 0)); o.a = tex1b.Load(int3(i.p.xy, 0)).r; return o; }
#ifdef MSDEPTH
// (MsDepthResolve) the nearest of a pixel's sample depths: GS depth grows towards the viewer
Texture2DMS<float> msz : register(t0);
float msdepthps(float4 p : SV_Position) : SV_Depth {
    uint w, h, n;
    msz.GetDimensions(w, h, n);
    float d = 0.0;
    for (uint k = 0; k < n; k++) d = max(d, msz.Load(int2(p.xy), k));
    return d;
}
#endif
// A target through the colour curves (CurvePass): t0 what it holds, t1 the 256 colours; m0: the rectangle, in its pixels
float4 curvesps(float4 p : SV_Position) : SV_Target {
    float4 c = tex.Load(int3(p.xy, 0));
    if (p.x > m0.x && p.y > m0.y && p.x < m0.z && p.y < m0.w) {
        const uint3 k = uint3(floor(c.rgb * 255.0 + 0.5));
        c.rgb = float3(pal.Load(int3(k.r, 0, 0)).r, pal.Load(int3(k.g, 0, 0)).g, pal.Load(int3(k.b, 0, 0)).b);
    }
    return c;
}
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
