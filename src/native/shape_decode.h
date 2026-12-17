// What a VU1 program start (MSCAL) asks for, read from VU1 data memory: one of GT4's shapes (up to
// 63 vertices in strips, src/native/shape_math.inl) or something else, which the old way draws.
//
// VU1 data memory at a start, from TOP (docs/NATIVE-RENDERER.md):
//   00..3F positions   40..7F texture coordinates (w: [40] the number of strips, [41+k] 3 * triangles
//   of strip k)   80..BF colours or normals   C0 x: vertex pairs (rounded up)   C0 the packet's GIF tag (programs 20xx
//   on: C0 for the plain, BF + vi02 for the others)   C1..C4 matrix C5 scale C6 offset C7 limits C8 guard band
//   C9.. lighting constants   D9.. GS registers to set first
#pragma once
#include <cstdint>
#include <cstring>

namespace native
{
struct ShapeCall
{
    uint32_t top = 0, entry = 0;
    uint32_t pre = 0, light = 0;
    uint32_t cull = 0;   // 0 none, 1 and 2 the two facings
    float mix = 0;       // how far from the first set of vertices to the second (SH_PRE_MIX)
    bool nothing = false; // the program draws nothing this time (2DF: a light that is off)
    bool clips = false;  // the program clips against the view volume
    bool state = false;  // GS registers at TOP+D9 go first
    bool loads = false;  // the matrix and viewport are read from memory, into the registers
    uint32_t verts = 0, strips = 0;
    uint8_t strip[64];   // vertices in each
    alignas(16) float k[24][4]; // shape_math.inl's constants
};

inline const uint8_t* Q(const uint8_t* mem, uint32_t a) { return mem + (a & 0x3FF) * 16; }

// the ITOP entry: a lighting routine, entered 0xA, 8 or 6 instructions early for a prefix
inline bool DecodeItop(uint32_t itop, uint32_t& pre, uint32_t& light)
{
    static const struct { uint16_t at; uint8_t light; } kAt[] = { { 0x16, 0 }, { 0x23, 1 }, { 0x52, 2 }, { 0x83, 3 }, { 0x169, 4 }, { 0x1D4, 5 }, { 0x215, 6 }, { 0x2A1, 7 }, { 0x2C1, 8 }, { 0x259, 9 }, { 0x2DF, 10 },
                                                             { 0xB6, 11 }, { 0xF1, 12 }, { 0x12C, 13 }, { 0x195, 14 } };
    for (const auto& a : kAt)
    {
        const uint32_t d = a.at - itop;
        if (d <= 10 && !(d & 1))
        {
            static const uint8_t kPre[6] = { 0, 5, 4, 1, 2, 3 };
            pre = kPre[d / 2], light = a.light;
            return true;
        }
    }
    return false;
}

// vf: the VU's registers as they are at the start (the programs that don't load use vf24..vf31)
inline bool DecodeCall(const uint8_t* mem, uint32_t top, uint32_t itop, uint32_t entry, const float* vf, ShapeCall& c)
{
    // the jump table at 1B08: 12 programs in fours of five instructions (GS registers first or not,
    // each with the load of the constants or entered after it); the first six without lighting
    const uint32_t from = entry - 0x361;
    if (entry < 0x361 || from >= 120)
        return false;
    const uint32_t slot = from / 5, at = from % 5;
    if (at > 1)
        return false;
    c.top = top & 0x3FF, c.entry = entry;
    c.loads = at == 0, c.state = (slot & 1) == 0;
    const uint32_t kind = slot / 2 % 6; // 1EC8, 2058, 2070, 2300, 27A8, 2AD8
    const bool lit = slot >= 12;
    c.clips = kind >= 3;
    c.cull = kind == 1 || kind == 4 ? 1 : kind == 2 || kind == 5 ? 2 : 0;
    c.pre = c.light = 0;
    if (lit && !DecodeItop(itop, c.pre, c.light))
        return false;
    uint32_t w[4];
    memcpy(w, Q(mem, c.top + 0x40), 16);
    c.strips = w[3];
    if (c.strips == 0 || c.strips > 31)
        return false;
    c.verts = 0;
    for (uint32_t n = 0; n < c.strips; n++)
    {
        memcpy(w, Q(mem, c.top + 0x41 + n), 16);
        if (w[3] == 0 || w[3] % 3 || w[3] > 3 * 62)
            return false;
        c.strip[n] = uint8_t(w[3] / 3 + 2);
        c.verts += c.strip[n];
    }
    if (c.verts > 64)
        return false;
    if (c.loads)
        for (int i = 0; i < 4; i++)
            memcpy(c.k[i], Q(mem, c.top + 0xC1 + i), 16);
    else
        memcpy(c.k[0], vf + 28 * 4, 64);
    const int regs[4] = { 25, 26, 24, 23 };
    for (int i = 0; i < 4; i++)
        memcpy(c.k[4 + i], c.loads ? Q(mem, c.top + 0xC5 + i) : reinterpret_cast<const uint8_t*>(vf + regs[i] * 4), 16);
    for (int i = 0; i < 16; i++)
        memcpy(c.k[8 + i], Q(mem, c.top + 0xC9 + i), 16);
    c.mix = 0, c.nothing = false;
    if (c.pre >= 4)
    {
        if (c.verts > 32)
            return false;
        memcpy(&c.mix, Q(mem, c.top + 0xF2) + 12, 4);
    }
    if (c.light == 10) // 2DF: a tint whose alpha is an entry (0..255) of a table after it: lights that blink
    {
        uint32_t at, v;
        memcpy(&at, Q(mem, c.top + 0xCA), 4);
        memcpy(&v, Q(mem, c.top + (at & 0xFFFF) + 0xCB), 4);
        c.nothing = (v & 0xFFFF) == 0;
        c.light = 7;
        c.k[8][3] = float(int32_t(v)) * 0.00392156886f;
        for (int j = 0; j < 4; j++)
            c.k[9][j] = 255.0f, c.k[10][j] = 0.0f;
    }
    return true;
}
}
