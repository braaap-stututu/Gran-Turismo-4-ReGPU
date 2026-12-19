#include "native/shape.h"
#include "native/mesh_window.h"

#include <atomic>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <mutex>
#include <emmintrin.h>

#include "hal/gif.h"
#include "hal/kernel.h"
#include "host/log.h"
#include "host/settings.h"
#include "native/shape_decode.h"

namespace hal { void GifShape(const native::ShapeDraw& s); } // src/hal/gif.cpp

namespace native
{
namespace
{
std::atomic<bool> g_allowed{ false };

struct Mesh
{
    uint64_t hash = 0;
    uint64_t at = 0; // absolute byte position, including wraps
    uint32_t offset = 0, bytes = 0;
    uint32_t indices = 0;
    float lo[3], hi[3];   // its box, as the vertex shader reads the positions
    uint8_t alpha[2] = {}; // the colour slot's least and greatest w, when it is a colour's
    bool used = false;
};
constexpr uint32_t kSets = 1u << 14, kWays = 4;
Mesh* g_mesh = new Mesh[size_t(kSets) * kWays];
MeshWindow g_window(getenv("GT4_MESH_MB") ? uint32_t(std::clamp(atoi(getenv("GT4_MESH_MB")), 1, 64)) << 20 : kMeshRing);

std::mutex g_upM;
std::vector<MeshUpload> g_up;
std::vector<uint8_t> g_upData;

// Two 64-bit lanes over 128 bits a step, the step's number in the key (the vertices' order counts)
struct Hash
{
    __m128i a = _mm_set_epi32(int(0x9E3779B9), int(0x7F4A7C15), int(0xC2B2AE3D), int(0x27D4EB4F)), key = _mm_set_epi32(int(0x165667B1), int(0x9E3779F9), int(0x85EBCA77), int(0xC2B2AE63));
    __forceinline void Add(__m128i x)
    {
        const __m128i d = _mm_xor_si128(x, key);
        a = _mm_add_epi64(a, _mm_add_epi64(_mm_mul_epu32(d, _mm_shuffle_epi32(d, _MM_SHUFFLE(2, 3, 0, 1))), _mm_shuffle_epi32(x, _MM_SHUFFLE(1, 0, 3, 2))));
        key = _mm_add_epi32(key, _mm_set_epi32(int(0x2F73B4E5), int(0x9E3779B1), int(0x7C9DCCA7), int(0x85EBCA6B)));
    }
    uint64_t End() const
    {
        uint64_t v[2];
        _mm_storeu_si128(reinterpret_cast<__m128i*>(v), a);
        uint64_t h = v[0] ^ (v[1] << 23 | v[1] >> 41);
        h = (h ^ h >> 33) * 0xFF51AFD7ED558CCDull, h = (h ^ h >> 33) * 0xC4CEB9FE1A85EC53ull;
        return (h ^ h >> 33) | 1;
    }
};

// the mesh in the ring: found, or put there
const Mesh* MeshFor(const uint8_t* mem, const ShapeCall& c)
{
    const __m128i xyz = _mm_set_epi32(0, -1, -1, -1);
    const auto q = [&](uint32_t a) { return _mm_load_si128(reinterpret_cast<const __m128i*>(Q(mem, a))); };
    Hash h;
    for (uint32_t n = 0; n < c.verts; n++)
    {
        h.Add(_mm_and_si128(q(c.top + n), xyz));
        h.Add(_mm_and_si128(q(c.top + 0x40 + n), xyz));
        h.Add(q(c.top + 0x80 + n));
        if (c.pre >= 4) // (the second set)
            h.Add(_mm_and_si128(q(c.top + 32 + n), xyz)), h.Add(_mm_and_si128(q(c.top + 0x60 + n), xyz)), h.Add(q(c.top + 0xA0 + n));
    }
    for (uint32_t n = 0; n < c.strips; n++)
        h.Add(_mm_cvtsi32_si128(int(c.strip[n] | 0x100 | (c.pre ? 0x200 : 0) | (c.pre >= 4 ? 0x400 : 0))));
    const uint64_t hash = h.End();
    Mesh* set = g_mesh + size_t(uint32_t(hash >> 20) & (kSets - 1)) * kWays;
    Mesh* old = set;
    for (uint32_t w = 0; w < kWays; w++)
    {
        Mesh& m = set[w];
        const bool live = m.used && g_window.Live(m.at);
        if (live && m.hash == hash)
            return &m;
        if (!live)
            m.used = false;
        if (old->used && (!m.used || m.at < old->at))
            old = &m;
    }
    Mesh& m = *old;
    const uint32_t stored = c.pre >= 4 ? c.verts * 2 : c.verts; // (two sets to mix: the second after the first)
    const uint32_t vb = (stored * kVertexBytes + 15) & ~15u;
    uint32_t tris = 0;
    for (uint32_t n = 0; n < c.strips; n++)
        tris += c.strip[n] - 2u;
    const uint32_t bytes = (vb + tris * 6 + 15) & ~15u;
    std::lock_guard lock(g_upM);
    // If drawing stalls, keep all promised uploads. The caller can still run
    // this program on the CPU since no VU or GS state has been changed yet.
    if (g_upData.size() + bytes > g_window.Capacity() * 3 / 4 || !g_window.Allocate(bytes, m.at))
        return nullptr;
    m.hash = hash, m.used = true, m.indices = tris * 3;
    m.offset = uint32_t(m.at % g_window.Capacity()), m.bytes = bytes;
    const size_t from = g_upData.size();
    g_upData.resize(from + bytes);
    const uint32_t at = m.offset;
    if (!g_up.empty() && g_up.back().at + g_up.back().bytes == at && g_up.back().from + g_up.back().bytes == from)
        g_up.back().bytes += bytes;
    else
        g_up.push_back({ at, uint32_t(from), bytes });
    uint8_t* d = g_upData.data() + from;
    __m128 lo = _mm_set1_ps(1e30f), hi = _mm_set1_ps(-1e30f);
    for (uint32_t n = 0; n < stored; n++)
    {
        const uint32_t a = n < c.verts ? n : 32 + n - c.verts;
        const uint8_t* p = Q(mem, c.top + a);
        memcpy(d + n * 40, p, 12), memcpy(d + n * 40 + 12, Q(mem, c.top + 0x40 + a), 12), memcpy(d + n * 40 + 24, Q(mem, c.top + 0x80 + a), 16);
        const __m128 v = c.pre && c.pre < 4 ? _mm_cvtepi32_ps(_mm_load_si128(reinterpret_cast<const __m128i*>(p))) : _mm_load_ps(reinterpret_cast<const float*>(p));
        lo = _mm_min_ps(lo, v), hi = _mm_max_ps(hi, v);
    }
    float f[4];
    _mm_storeu_ps(f, lo), memcpy(m.lo, f, 12);
    _mm_storeu_ps(f, hi), memcpy(m.hi, f, 12);
    uint32_t a0 = 255, a1 = 0;
    for (uint32_t n = 0; n < stored; n++)
    {
        uint32_t w;
        memcpy(&w, d + n * 40 + 36, 4);
        a0 = (std::min)(a0, (std::min)(w, 255u)), a1 = (std::max)(a1, (std::min)(w, 255u));
    }
    m.alpha[0] = uint8_t(a0), m.alpha[1] = uint8_t(a1);
    // every triangle turned as its strip's first
    uint16_t* x = reinterpret_cast<uint16_t*>(d + vb);
    uint32_t a = 0;
    for (uint32_t n = 0; n < c.strips; a += c.strip[n++])
        for (uint32_t i = 2; i < c.strip[n]; i++, x += 3)
        {
            const uint16_t v = uint16_t(a + i);
            x[0] = uint16_t(v - 2 + (i & 1)), x[1] = uint16_t(v - 1 - (i & 1)), x[2] = v;
        }
    return &m;
}

// flat shading (PRIM.IIP 0) takes each triangle's last vertex's colour: the same when there is only one
bool OneColour(const uint8_t* mem, const ShapeCall& c)
{
    if ((c.light != 0 && c.light != 7 && c.light != 8) || c.pre >= 4)
        return false;
    for (uint32_t n = 1; n < c.verts; n++)
        if (memcmp(Q(mem, c.top + 0x80), Q(mem, c.top + 0x80 + n), 16))
            return false;
    return true;
}

struct Count { uint32_t taken = 0, left = 0, unseen = 0, flat = 0; } g_n;

// its box on the screen from the mesh's corners; false: wholly outside the view volume (nothing to draw)
bool Box(const ShapeCall& c, const Mesh& m, ShapeDraw& s, bool& behind)
{
    __m128 r[4];
    for (int i = 0; i < 4; i++)
        r[i] = _mm_load_ps(c.k[i]);
    uint32_t out = 0x3F;
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    s.z = s.q = 0;
    for (int n = 0; n < 8; n++)
    {
        const float px = n & 1 ? m.hi[0] : m.lo[0], py = n & 2 ? m.hi[1] : m.lo[1], pz = n & 4 ? m.hi[2] : m.lo[2];
        alignas(16) float v[4];
        _mm_store_ps(v, _mm_add_ps(_mm_add_ps(_mm_mul_ps(r[0], _mm_set1_ps(px)), _mm_mul_ps(r[1], _mm_set1_ps(py))), _mm_add_ps(_mm_mul_ps(r[2], _mm_set1_ps(pz)), r[3])));
        out &= (v[0] > v[3] ? 1u : 0) | (v[0] < -v[3] ? 2u : 0) | (v[1] > v[3] ? 4u : 0) | (v[1] < -v[3] ? 8u : 0) | (v[2] > v[3] ? 16u : 0) | (v[2] < -v[3] ? 32u : 0);
        if (!(v[3] > 1e-4f))
        {
            behind = true;
            continue;
        }
        const float q = 1.0f / v[3], x = v[0] * q * c.k[4][0] + c.k[5][0], y = v[1] * q * c.k[4][1] + c.k[5][1];
        x0 = (std::min)(x0, x), x1 = (std::max)(x1, x), y0 = (std::min)(y0, y), y1 = (std::max)(y1, y);
        s.z = v[2] * q * c.k[4][2] + c.k[5][2], s.q = q;
    }
    if (c.clips && out)
        return false;
    if (behind || !(x0 > -1e6f && x1 < 1e6f && y0 > -1e6f && y1 < 1e6f))
        x0 = y0 = 0.0f, x1 = y1 = 4096.0f;
    s.box[0] = x0, s.box[1] = y0, s.box[2] = x1, s.box[3] = y1;
    return true;
}
}

// The least alpha a vertex of it can get (shape_math.inl): the light terms are never negative
int AlphaMin(const ShapeCall& c, const Mesh& m)
{
    const float (*l)[4] = c.k + 8;
    const float lo = float(m.alpha[0]), hi = float(m.alpha[1]);
    float a = 0.0f;
    switch (c.light)
    {
    case 0: a = lo; break;
    case 1: case 2: case 3: case 4:
        a = l[3][3];
        for (int i = 4; i < 8; i++)
            if (!(l[i][3] >= 0.0f))
                return 0;
        a = (std::min)(a, l[8][3]);
        break;
    case 5: case 14: a = 127.0f; break;
    case 11: case 12: case 13:
        a = l[3][3];
        for (int i = 4; i < 15; i++)
            if ((i < 8 || i > 10) && !(l[i][3] >= 0.0f))
                return 0;
        a = (std::min)(a, l[15][3]);
        break;
    case 6: case 9: a = lo * ((std::min)(l[4][3], l[4][3] - l[5][3])); break; // (the fresnel term is -1 to 0)
    case 7: a = (std::min)((std::min)(lo * l[0][3], hi * l[0][3]) + l[2][3], l[1][3]); break;
    case 8: a = l[4][3]; break;
    }
    return a > 1.0f ? (a < 255.0f ? int(a - 0.01f) : 255) : 0;
}

void Allow(bool on) { g_allowed.store(on, std::memory_order_relaxed); }

// GT4_NATIVE=0: never; 2: every other second (to compare)
bool On()
{
    static const int mode = getenv("GT4_NATIVE") ? atoi(getenv("GT4_NATIVE")) : getenv("GT4_VU_WORKERS") && atoi(getenv("GT4_VU_WORKERS")) ? 0 : 1;
    return mode && g_allowed.load(std::memory_order_relaxed) && (mode != 2 || (int(hal::GameSeconds()) & 1));
}

bool TryShape(uint8_t* mem, hal::Vu1& vu, uint32_t entry)
{
    static thread_local ShapeCall c;
    static const bool log = getenv("GT4_NATIVE_LOG") != nullptr;
    if (!DecodeCall(mem, vu.top, vu.itop, entry, &vu.vf[0].f[0], c))
    {
        if (log) // the programs still run on the CPU, each once
        {
            static std::map<uint32_t, uint32_t> seen;
            if (const uint32_t n = ++seen[entry << 16 | (entry >= 0x39D && entry < 0x3D9 ? vu.itop : 0)]; n == 1 || n == 10000)
                Log("native: program %03X itop %03X left to the old way (%u times)", entry, vu.itop, n);
        }
        return g_n.left++, false;
    }
    // flat art (the HUD, menus: no perspective in the matrix) keeps the old way, which draws it sharper (ui_upscale)
    if (c.k[0][3] == 0.0f && c.k[1][3] == 0.0f && c.k[2][3] == 0.0f)
        return g_n.flat++, false;
    // the packet it would have sent: a strip of ST, RGBAQ, XYZF2, gouraud, STQ coordinates
    uint32_t tag[4];
    memcpy(tag, Q(mem, c.top + 0xC0), 16);
    const uint32_t prim = tag[1] >> 15 & 0x7FF;
    if ((tag[0] & 0x7FFF) != c.verts || (tag[1] >> 28) != 3 || (tag[1] >> 26 & 3) != 0 || !(tag[1] >> 14 & 1) || (tag[2] & 0xFFF) != 0x412 || (prim & 7) != 4 || (prim & 0x100) || (!(prim & 8) && !OneColour(mem, c)))
    {
        static unsigned told = 0;
        if (told < 12)
            told++, Log("native: a packet left to the old way: tag %08X %08X %08X, %u vertices, program %03X", tag[0], tag[1], tag[2], c.verts, entry);
        return g_n.left++, false;
    }
    const Mesh* mesh = c.nothing ? nullptr : MeshFor(mem, c);
    if (!mesh && !c.nothing)
    {
        static unsigned pressure = 0;
        if (pressure++ < 3)
            Log("native: mesh ring busy, keeping queued draws and running this shape on VU1");
        return g_n.left++, false;
    }
    ShapeDraw s;
    bool behind = false;
    const bool visible = mesh && Box(c, *mesh, s, behind);
    // VU1 clips before calculating fog for the new vertices. A vertex at
    // or behind the eye has no usable projected fog value for interpolation
    // on the GPU. Fall back before emitting any registers or GIF commands.
    if (visible && behind && c.clips && (prim & 32) && GetSettings().profile != Profile::Enhanced)
        return g_n.left++, false;
    if (c.loads)
    {
        memcpy(&vu.vf[28], c.k[0], 64);
        memcpy(&vu.vf[25], c.k[4], 16), memcpy(&vu.vf[26], c.k[5], 16), memcpy(&vu.vf[24], c.k[6], 16), memcpy(&vu.vf[23], c.k[7], 16);
    }
    if (c.state)
        hal::GifPath1(mem, (c.top + 0xD9) & 0x3FF);
    g_n.taken++;
    if (c.nothing)
        return g_n.unseen++, true;
    const Mesh& m = *mesh;
    if (visible)
    {
        memcpy(s.k, c.k, 7 * 16), memcpy(s.k + 7, c.k + 8, sizeof s.k - 7 * 16);
        s.mix = c.mix; // retain the VU clipping limits in k[6]
        s.mesh = m.offset, s.indices = m.indices;
        s.ticket = g_window.Pin(m.offset, m.bytes);
        s.index = (s.mesh + (((c.pre >= 4 ? c.verts * 2 : c.verts) * kVertexBytes + 15) & ~15u)) / 2;
        s.pre = uint8_t(c.pre), s.light = uint8_t(c.light), s.cull = 0, s.clips = c.clips;
        // (the culling programs judge the facing before the viewport, whose y runs the other way; here the
        // triangles that stay: 1 clockwise on the screen, 2 the others)
        if (c.cull)
            s.cull = uint8_t((c.k[4][0] * c.k[4][1] > 0.0f) == (c.cull == 1) ? 1 : 2);
        s.prim = prim, s.verts = uint16_t(c.verts), s.alphaMin = uint8_t(AlphaMin(c, m));
        hal::GifShape(s);
    }
    else
        g_n.unseen++;
    if (log)
    {
        static double next = 5;
        if (const double now = hal::GameSeconds(); now >= next)
        {
            next = now + 5;
            static uint64_t head = 0;
            Log("native: %u shapes, %u of them out of sight, %u starts left to the old way (and %u flat ones), %u KB of new meshes in 5 s", g_n.taken, g_n.unseen, g_n.left, g_n.flat, unsigned((g_window.Head() - head) / 1024));
            head = g_window.Head(), g_n = {};
        }
    }
    return true;
}

void RetireMeshes(uint64_t ticket) { g_window.Retire(ticket); }

void TakeUploads(std::vector<MeshUpload>& list, std::vector<uint8_t>& data)
{
    list.clear(), data.clear();
    std::lock_guard lock(g_upM);
    list.swap(g_up), data.swap(g_upData);
}
}
