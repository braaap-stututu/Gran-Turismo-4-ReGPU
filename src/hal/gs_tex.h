// A GS texture decoded to RGBA8 from local memory: 32/24/16-bit colour, and 8/4-bit indices
// through the CLUT (CSM1). Decoded when a primitive is recorded (gs.cpp), so each draw sees local
// memory as it was then; a frame can reuse one area for several textures (font glyph caches).
#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>
#include <smmintrin.h>

#include "hal/gs_mem.h"

namespace hal
{
struct GsTexture
{
    uint32_t w = 0, h = 0;
    uint64_t hash = 0;
    std::vector<uint32_t> pixels; // RGBA8, alpha already scaled (GS 0x80 = 255)
};

// The GS's CLUT buffer: palettes are loaded into it when TEX0/TEX2 is written (CLD), a 4-bit
// texture uses the 16 entries at CSA * 16, an 8-bit one all 256. 32-bit and 16-bit entries are
// kept apart (a game mixing the two in one buffer would need the real halves layout).
struct GsClut
{
    uint32_t c32[256] = {};
    uint32_t c16[512] = {};
    uint32_t cbp0 = ~0u, cbp1 = ~0u;
    // ClutLoad's memo: what last filled each 16-entry part of a buffer (c32: 16 parts, c16: 32),
    // and a whole 256-entry load (the last element)
    struct Fill { uint64_t key = ~0ull, pages = 0; };
    Fill fill32[17], fill16[33];
};
inline bool PsmIndexed(uint32_t psm) { return psm == 0x13 || psm == 0x14 || psm == 0x1B || psm == 0x24 || psm == 0x2C; }
// A 32-bit CLUT column (16 entries, 64 bytes at src) into dst: words 0,1,4,5,8,9,12,13 are the
// column's first row (entries 0-7), 2,3,6,7,... its second, so entries pair up as 8-byte halves
inline void ClutColumn32(const uint8_t* src, uint32_t* dst, __m128i& diff)
{
    const __m128i c0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src)), c1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + 16));
    const __m128i c2 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + 32)), c3 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + 48));
    const __m128i e[4] = { _mm_unpacklo_epi64(c0, c1), _mm_unpacklo_epi64(c2, c3), _mm_unpackhi_epi64(c0, c1), _mm_unpackhi_epi64(c2, c3) };
    __m128i* d = reinterpret_cast<__m128i*>(dst);
    for (int k = 0; k < 4; k++)
    {
        diff = _mm_or_si128(diff, _mm_xor_si128(_mm_loadu_si128(d + k), e[k]));
        _mm_storeu_si128(d + k, e[k]);
    }
}
// A TEX0 write (or TEX0 as TEX2 left it): load the CLUT as CLD says. true: an entry changed.
// pagesVersion(tex0): what the source pages hold (any change to them changes it), asked only when
// a load is due: when the entries it writes were last filled by a load of the same entries from the
// same bytes, nothing changes.
template <class PagesVersion>
inline bool ClutLoad(const uint8_t* mem, uint64_t tex0, GsClut& b, PagesVersion&& pagesVersionOf)
{
    const uint32_t psm = uint32_t((tex0 >> 20) & 0x3F), cbp = uint32_t((tex0 >> 37) & 0x3FFF), cpsm = uint32_t((tex0 >> 51) & 0xF);
    const uint32_t csa = uint32_t((tex0 >> 56) & 0x1F), cld = uint32_t((tex0 >> 61) & 7);
    if (!PsmIndexed(psm))
        return false;
    bool load = false;
    switch (cld)
    {
    case 1: load = true; break;
    case 2: load = true; b.cbp0 = cbp; break;
    case 3: load = true; b.cbp1 = cbp; break;
    case 4: load = cbp != b.cbp0; b.cbp0 = cbp; break;
    case 5: load = cbp != b.cbp1; b.cbp1 = cbp; break;
    default: break;
    }
    if (!load)
        return false;
    const uint64_t pagesVersion = pagesVersionOf(tex0);
    const bool c16 = cpsm != 0;
    const uint32_t n = (psm == 0x13 || psm == 0x1B) ? 256 : 16;
    const uint32_t off = n == 16 ? csa * 16 : 0;
    {
        const uint64_t key = tex0 & ((0x3Full << 20) | (0x3FFFull << 37) | (0xFull << 51) | (0x1Full << 56));
        GsClut::Fill* const f = c16 ? b.fill16 : b.fill32;
        const uint32_t parts = c16 ? 32 : 16, part = n == 256 ? parts : (off / 16) & (parts - 1);
        if (f[part].key == key && f[part].pages == pagesVersion)
            return false;
        f[part] = { key, pagesVersion };
        if (n == 256) // entries 0-255: the first 16 parts
            for (uint32_t k = 0; k < 16; k++)
                f[k] = {};
        else
            f[parts] = {};
    }
    // Entry i's byte address is the CLUT's base (cbp * 256) plus an offset that depends on i alone
    // (Addr32/Addr16 add bp linearly), wrapped at 4 MB: the offsets are worked out once.
    struct Offsets
    {
        uint32_t t[3][2][256]; // [32-bit, 16-bit, 16-bit S][16 entries, 256 entries]
        Offsets()
        {
            for (uint32_t k = 0; k < 2; k++)
                for (uint32_t i = 0; i < (k ? 256u : 16u); i++)
                {
                    uint32_t x, y;
                    if (k)
                    {
                        const uint32_t j = (i & 0xE7) | ((i & 0x08) << 1) | ((i & 0x10) >> 1); // CSM1 swaps bits 3 and 4
                        x = j & 15;
                        y = j >> 4;
                    }
                    else
                    {
                        x = i & 7;
                        y = i >> 3;
                    }
                    t[0][k][i] = gsmem::Addr32(0, 1, x, y);
                    t[1][k][i] = gsmem::Addr16(0, 1, x, y, false);
                    t[2][k][i] = gsmem::Addr16(0, 1, x, y, true);
                }
        }
    };
    static const Offsets offsets;
    const uint32_t base = cbp * 256;
    const uint32_t* const t = offsets.t[c16 ? (cpsm == 0xA ? 2 : 1) : 0][n == 256];
    uint32_t diff = 0;
    if (!c16 && base + 1024 <= gsmem::kMemMask + 1)
    {
        // whole columns: 16 entries are one, a 256-entry CLUT (CSM1) sixteen, column (g >> 1) & 3 of
        // block 2 * (g >> 3) + (g & 1) for entries 16g..16g+15 (no wrap: under 4 MB)
        __m128i d = _mm_setzero_si128();
        if (n == 16)
            ClutColumn32(mem + base, b.c32 + (off & 255), d);
        else
            for (uint32_t g = 0; g < 16; g++)
                ClutColumn32(mem + base + (((((g >> 3) * 2 + (g & 1)) * 4) + ((g >> 1) & 3)) * 64), b.c32 + g * 16, d);
        return !_mm_testz_si128(d, d);
    }
    if (c16)
        for (uint32_t i = 0; i < n; i++)
        {
            const uint32_t raw = gsmem::Load16(mem, (base + t[i]) & gsmem::kMemMask);
            uint32_t& e = b.c16[(off + i) & 511];
            diff |= e ^ raw;
            e = raw;
        }
    else
        for (uint32_t i = 0; i < n; i++)
        {
            const uint32_t raw = gsmem::Load32(mem, (base + t[i]) & gsmem::kMemMask);
            uint32_t& e = b.c32[(off + i) & 255];
            diff |= e ^ raw;
            e = raw;
        }
    return diff != 0;
}
// the entries a texture with this TEX0 reads from the buffer (raw: 16-bit ones in the low half)
inline uint32_t ClutEntries(const GsClut& b, uint64_t tex0, uint32_t out[256])
{
    const uint32_t psm = uint32_t((tex0 >> 20) & 0x3F), cpsm = uint32_t((tex0 >> 51) & 0xF), csa = uint32_t((tex0 >> 56) & 0x1F);
    const uint32_t n = (psm == 0x13 || psm == 0x1B) ? 256 : 16, off = n == 16 ? csa * 16 : 0;
    for (uint32_t i = 0; i < n; i++)
        out[i] = cpsm != 0 ? b.c16[(off + i) & 511] : b.c32[(off + i) & 255];
    return n;
}

// False for formats with no decoder (the primitive then draws untextured). With pal, an indexed
// texture takes its colours from those CLUT buffer entries (ClutEntries) instead of memory at CBP.
// content hash of the pixels (the renderer keys its textures by it): two 32-bit lanes
inline void HashTexture(GsTexture& out)
{
    const uint32_t tw = out.w, th = out.h;
    uint32_t h1 = 2166136261u ^ tw, h2 = 0x9E3779B9u ^ th;
    const uint32_t* px = out.pixels.data();
    const size_t count = out.pixels.size(); // a power of two, at least 1
    for (size_t i = 0; i + 1 < count; i += 2)
    {
        h1 = (h1 ^ px[i]) * 16777619u;
        h2 = (h2 + px[i + 1]) * 0x85EBCA6Bu;
        h2 ^= h2 >> 15;
    }
    if (count & 1)
        h1 = (h1 ^ px[0]) * 16777619u;
    out.hash = (uint64_t(h1) << 32 | h2) ^ (uint64_t(tw) << 20) ^ th;
}
// (at(address): local memory from there to the end of its 256-byte block; mem: for the CLUT at CBP alone)
template <class At>
inline bool DecodeTextureAt(const At& at, const uint8_t* mem, uint64_t tex0, uint64_t texa, GsTexture& out, const uint32_t* pal)
{
    const uint32_t tbp = uint32_t(tex0 & 0x3FFF), tbw = uint32_t((tex0 >> 14) & 0x3F), psm = uint32_t((tex0 >> 20) & 0x3F);
    const uint32_t tw = 1u << std::min<uint32_t>(10, uint32_t((tex0 >> 26) & 0xF)), th = 1u << std::min<uint32_t>(10, uint32_t((tex0 >> 30) & 0xF));
    const bool tcc = (tex0 >> 34) & 1;
    const uint32_t bits = gsmem::TransferBits(psm);
    if (!bits)
        return false;
    // 16-bit colour to RGBA8: 5:5:5, alpha TA1/TA0 by the stored bit (AEM: black is transparent)
    const uint32_t ta0 = uint32_t(texa & 0xFF), ta1 = uint32_t((texa >> 32) & 0xFF);
    const bool aem = (texa >> 15) & 1;
    auto expand16 = [&](uint32_t h) {
        const uint32_t r = (h & 0x1F) << 3, g = ((h >> 5) & 0x1F) << 3, b = ((h >> 10) & 0x1F) << 3;
        const uint32_t a = (h & 0x8000) ? ta1 : (aem && !(h & 0x7FFF) ? 0 : ta0);
        return r | g << 8 | b << 16 | a << 24;
    };
    // palettized formats: from the CLUT buffer (pal), else the CLUT at CBP in CPSM (32 or
    // 16-bit), CSM1 layout; a 4-bit CLUT is then the 8x2 block at CBP
    const bool indexed = bits <= 8 && psm != 0x01;
    uint32_t clut[256] = {};
    if (indexed && pal)
    {
        const bool c16 = ((tex0 >> 51) & 0xF) != 0;
        const uint32_t n = bits == 8 ? 256 : 16;
        for (uint32_t i = 0; i < n; i++)
            clut[i] = c16 ? expand16(pal[i]) : pal[i];
    }
    else if (indexed)
    {
        const uint32_t cbp = uint32_t((tex0 >> 37) & 0x3FFF), cpsm = uint32_t((tex0 >> 51) & 0xF);
        const bool c16 = cpsm != 0;
        const uint32_t n = bits == 8 ? 256 : 16;
        for (uint32_t i = 0; i < n; i++)
        {
            uint32_t x, y;
            if (n == 256)
            {
                const uint32_t j = (i & 0xE7) | ((i & 0x08) << 1) | ((i & 0x10) >> 1); // CSM1 swaps bits 3 and 4
                x = j & 15;
                y = j >> 4;
            }
            else
            {
                x = i & 7;
                y = i >> 3;
            }
            const uint32_t raw = gsmem::ReadPixel(mem, c16 ? (cpsm == 0xA ? 0x0A : 0x02) : 0x00, cbp, 1, x, y);
            clut[i] = c16 ? expand16(raw) : raw;
        }
    }
    out.w = tw;
    out.h = th;
    out.pixels.resize(size_t(tw) * th);
    // GS alpha 0x80 = 1.0; without TCC the texture's alpha is not used
    auto fix = [tcc](uint32_t c) { return (c & 0xFFFFFF) | ((tcc ? std::min(255u, (c >> 24) * 2) : 255u) << 24); };
    if (indexed)
        for (uint32_t& c : clut)
            c = fix(c);
    // row by row, and a block's width at a time: its address worked out once (a block is contiguous and
    // aligned, so only its start wraps), its pixels then follow from the column table. Worked out for
    // each pixel, a stretch of road that brings 300-470 textures at once (the Nurburgring, Hong Kong) held
    // the GS thread 11 ms in one picture.
    const uint32_t pw = tbw ? tbw : 1, ppr = tbw >= 2 ? tbw / 2 : 1, base = tbp * 64;
    using namespace gsmem;
    const auto rows32 = [&](auto&& pixel) {
        for (uint32_t y = 0; y < th; y++)
        {
            uint32_t* o = &out.pixels[size_t(y) * tw];
            const uint32_t row = base + (y / 32) * pw * 2048;
            const uint8_t* blk = kBlock32[(y / 8) & 3];
            const uint8_t* col = kColumn32[y & 7];
            for (uint32_t x = 0; x < tw; x += 8)
            {
                const uint8_t* b = at(((row + (x / 64) * 2048 + blk[(x / 8) & 7] * 64) * 4) & kMemMask);
                const uint32_t n = std::min(8u, tw - x);
                for (uint32_t k = 0; k < n; k++)
                    o[x + k] = pixel(Load32(b, col[k] * 4u));
            }
        }
    };
    switch (psm)
    {
    case 0x00: rows32([&](uint32_t raw) { return fix(raw); }); break;
    case 0x01: rows32([&](uint32_t raw) { return fix((raw & 0xFFFFFF) | (aem && !(raw & 0xFFFFFF) ? 0 : ta0 << 24)); }); break; // TA0 for 24-bit
    case 0x1B: rows32([&](uint32_t raw) { return clut[raw >> 24]; }); break;
    case 0x24: rows32([&](uint32_t raw) { return clut[(raw >> 24) & 0xF]; }); break;
    case 0x2C: rows32([&](uint32_t raw) { return clut[raw >> 28]; }); break;
    case 0x02: case 0x0A:
        for (uint32_t y = 0; y < th; y++)
        {
            uint32_t* o = &out.pixels[size_t(y) * tw];
            const uint32_t row = base + (y / 64) * pw * 2048;
            const uint8_t* blk = psm == 0x0A ? kBlock16S[(y / 8) & 7] : kBlock16[(y / 8) & 7];
            const uint8_t* col = kColumn16[y & 7];
            for (uint32_t x = 0; x < tw; x += 16)
            {
                const uint8_t* b = at(((row + (x / 64) * 2048 + blk[(x / 16) & 3] * 64) * 4) & kMemMask);
                const uint32_t n = std::min(16u, tw - x);
                for (uint32_t k = 0; k < n; k++)
                    o[x + k] = fix(expand16(Load16(b, col[k] * 2u)));
            }
        }
        break;
    case 0x13:
        for (uint32_t y = 0; y < th; y++)
        {
            uint32_t* o = &out.pixels[size_t(y) * tw];
            const uint32_t row = base + (y / 64) * ppr * 2048;
            const uint8_t* blk = kBlock32[(y / 16) & 3];
            const uint8_t* col = kColumn8[y & 15];
            for (uint32_t x = 0; x < tw; x += 16)
            {
                const uint8_t* b = at(((row + (x / 128) * 2048 + blk[(x / 16) & 7] * 64) * 4) & kMemMask);
                const uint32_t n = std::min(16u, tw - x);
                for (uint32_t k = 0; k < n; k++)
                    o[x + k] = clut[b[col[k]]];
            }
        }
        break;
    case 0x14:
        for (uint32_t y = 0; y < th; y++)
        {
            uint32_t* o = &out.pixels[size_t(y) * tw];
            const uint32_t row = base + (y / 128) * ppr * 2048;
            const uint8_t* blk = kBlock16[(y / 16) & 7];
            const uint8_t* col = kColumn4[y & 7];
            const uint32_t hi = (y & 8) ? 128 : 0;
            for (uint32_t x = 0; x < tw; x += 32)
            {
                const uint8_t* b = at(((row + (x / 128) * 2048 + blk[(x / 32) & 3] * 64) * 4) & kMemMask) + hi;
                const uint32_t n = std::min(32u, tw - x);
                for (uint32_t k = 0; k < n; k++)
                    o[x + k] = clut[(b[col[k] >> 1] >> ((col[k] & 1) * 4)) & 0xF];
            }
        }
        break;
    default: break;
    }
    HashTexture(out);
    return true;
}
inline bool DecodeTexture(const uint8_t* mem, uint64_t tex0, uint64_t texa, GsTexture& out, const uint32_t* pal = nullptr)
{
    return DecodeTextureAt([mem](uint32_t a) { return mem + a; }, mem, tex0, texa, out, pal);
}
}
