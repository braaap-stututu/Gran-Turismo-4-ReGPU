// Compares src/native/shape_math.inl with recorded runs of GT4's VU1 programs (GT4_VU1_RECORD,
// src/hal/vu1.cpp): the programs run as the game runs them, and every vertex they send to the GS is
// held against ours. Usage: native_check.exe REC   (build: tools\native_check.cmd)
#include "hal/vu1_rt.h"
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <cmath>
#include <map>
#include <vector>
typedef uint32_t uint;
static const float (*g_k)[4];
#define SH_OUT(n) float& n
#define SH_K(i, j) g_k[i][j]
static float BitsF(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
#define SH_F(b) BitsF(b)
#define SH_I(b) float(int32_t(b))
static uint32_t FBits(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }
#define SH_BITS(f) FBits(f)
#define SH_IBITS(f) uint32_t(int32_t(f))
#include "native/shape_math.inl"
#include "native/shape_decode.h"
namespace hal
{
uint32_t Vu1Exec(Vu1& v, uint32_t pc);
uint32_t g_path1Kicks = 0;
static std::vector<std::vector<uint8_t>> g_kicks;
void GifPath1(const uint8_t* mem, uint32_t q)
{
    std::vector<uint8_t> k(0x4000);
    for (uint32_t i = 0; i < 0x400; i++) memcpy(&k[i * 16], mem + ((q + i) & 0x3FF) * 16, 16);
    g_kicks.push_back(std::move(k));
}
}
using namespace hal;
struct Stat { uint32_t calls = 0, verts = 0, badPos = 0, badZ = 0, badFog = 0, badUv = 0, badCol = 0, tris = 0, badCull = 0, told = 0; double maxPos = 0, maxUv = 0, maxCol = 0; };
int main(int argc, char** argv)
{
    if (argc < 2 || argc > 3)
        return fprintf(stderr, "usage: native_check REC [itop]\n"), 2;
    FILE* f = fopen(argv[1], "rb");
    if (!f)
        return perror(argv[1]), 2;
    const char* want = argc > 2 ? argv[2] : nullptr;
    static uint8_t mem[0x4000], before[0x4000];
    uint32_t head[2];
    std::map<uint64_t, Stat> stats;
    std::map<uint64_t, uint32_t> skipped;
    uint64_t records = 0, compared = 0, errors = 0, vertices = 0;
    for (;;)
    {
        Vu1 v;
        const size_t bytes = fread(head, 1, sizeof head, f);
        if (!bytes && feof(f))
            break;
        records++;
        if (bytes != sizeof head || head[1] != sizeof v || (head[0] & 7) || head[0] >= 0x4000 ||
            fread(&v, sizeof v, 1, f) != 1 || fread(mem, sizeof mem, 1, f) != 1)
            return fprintf(stderr, "invalid, incompatible or incomplete VU1 record %llu\n", (unsigned long long)records), 2;
        memcpy(before, mem, sizeof mem);
        v.mem = mem;
        native::ShapeCall c;
        const uint64_t id = uint64_t(head[0] / 8) << 32 | v.itop;
        // (the registers of the constants: from memory when the program loads them)
        const bool ok = native::DecodeCall(before, v.top, v.itop, head[0] / 8, &v.vf[0].f[0], c);
        g_kicks.clear();
        const unsigned csr = _mm_getcsr();
        _mm_setcsr(csr | 0x8040u);
        Vu1Exec(v, head[0]);
        _mm_setcsr(csr);
        if (!ok) { skipped[id]++; continue; }
        Stat& s = stats[id];
        s.calls++, compared++;
        if (c.nothing)
        {
            for (auto& q : g_kicks) { uint32_t t[4]; memcpy(t, q.data(), 16); s.badPos += (t[1] >> 28) == 3 && (t[0] & 0x7FFF) != 0; }
            continue;
        }
        const std::vector<uint8_t>* k = nullptr;
        for (auto& q : g_kicks) { uint32_t t[4]; memcpy(t, q.data(), 16); if ((t[1] >> 28) == 3 && (t[0] & 0x7FFF) == c.verts) k = &q; } // (the last: clipped triangles go out before it)
        if (!k) { s.badPos += 1000000; continue; }
        g_k = c.k;
        std::vector<float> px, py;
        std::vector<uint32_t> adc, in; // (in: well inside the view volume)
        for (uint32_t n = 0; n < c.verts; n++)
        {
            uint32_t p[4], t[4], col[4];
            memcpy(p, before + ((c.top + n) & 0x3FF) * 16, 16), memcpy(t, before + ((c.top + 0x40 + n) & 0x3FF) * 16, 16), memcpy(col, before + ((c.top + 0x80 + n) & 0x3FF) * 16, 16);
            float X, Y, Z, W, S, T, R, G, B, A;
            if (c.pre >= SH_PRE_MIX)
            {
                uint32_t p2[4], t2[4], c2[4];
                memcpy(p2, before + ((c.top + 32 + n) & 0x3FF) * 16, 16), memcpy(t2, before + ((c.top + 0x60 + n) & 0x3FF) * 16, 16), memcpy(c2, before + ((c.top + 0xA0 + n) & 0x3FF) * 16, 16);
                for (int j = 0; j < 4; j++)
                    p[j] = ShMix(p[j], p2[j], c.mix), t[j] = ShMix(t[j], t2[j], c.mix), col[j] = c.pre == SH_PRE_MIX ? ShMix(col[j], c2[j], c.mix) : ShMixI(col[j], c2[j], c.mix);
            }
            ShShape(c.pre >= SH_PRE_MIX ? SH_PRE_NONE : c.pre, c.light, p[0], p[1], p[2], t[0], t[1], t[2], col[0], col[1], col[2], col[3], X, Y, Z, W, S, T, R, G, B, A);
            const float q = 1.0f / W;
            const float gx = std::min(X, c.k[6][0]) * q * c.k[4][0] + c.k[5][0], gy = std::min(Y, c.k[6][1]) * q * c.k[4][1] + c.k[5][1];
            const float gz = std::min(Z, c.k[6][2]) * q * c.k[4][2] + c.k[5][2], gf = std::min(W, c.k[6][3]) * q * c.k[4][3] + c.k[5][3];
            float st[4]; int32_t rgba[4], xyz[4];
            memcpy(st, k->data() + 16 + n * 48, 16), memcpy(rgba, k->data() + 32 + n * 48, 16), memcpy(xyz, k->data() + 48 + n * 48, 16);
            s.verts++;
            adc.push_back(uint32_t(xyz[3]) >> 15 & 1);
            px.push_back(gx), py.push_back(gy);
            in.push_back(W > 0.0f && std::fabs(X) < W && std::fabs(Y) < W && std::fabs(Z) < W);
            const bool sane = std::fabs(gx) < 4096 && std::fabs(gy) < 4096 && W > 0.0f;
            if (!sane) continue;
            vertices++;
            const double dp = std::max(std::fabs(gx - xyz[0] / 16.0), std::fabs(gy - xyz[1] / 16.0));
            const double du = std::max({ std::fabs(double(S * q) - st[0]), std::fabs(double(T * q) - st[1]), std::fabs(double(q) - st[2]) });
            const double dc = std::max({ std::fabs(double(std::trunc(R)) - rgba[0]), std::fabs(double(std::trunc(G)) - rgba[1]), std::fabs(double(std::trunc(B)) - rgba[2]), std::fabs(double(std::trunc(A)) - rgba[3]) });
            s.badPos += dp > 0.13, s.badZ += std::fabs(gz - xyz[2] / 16.0) > std::max(4.0, std::fabs(gz) * 2e-6), s.badFog += std::fabs(gf - float((xyz[3] >> 4) & 0xFF)) > 1.1f && adc.back() == 0 && std::fabs(gf) < 4096;
            s.badUv += du > 1e-4 * std::max(1.0, std::fabs(double(S * q)) + std::fabs(double(T * q))), s.badCol += dc > 1.01;
            s.maxPos = std::max(s.maxPos, dp), s.maxUv = std::max(s.maxUv, du), s.maxCol = std::max(s.maxCol, dc);
            if (want && strtoul(want, nullptr, 16) == v.itop && s.told++ < 12)
                printf("  v%u ours %.3f %.3f %.0f f %.2f st %.5f %.5f %.6f rgba %.1f %.1f %.1f %.1f | vu %.3f %.3f %.0f f %.2f st %.5f %.5f %.6f rgba %d %d %d %d\n", n, gx, gy, gz, gf, S * q, T * q, q, R, G, B, A,
                       xyz[0] / 16.0, xyz[1] / 16.0, xyz[2] / 16.0, xyz[3] / 16.0, st[0], st[1], st[2], rgba[0], rgba[1], rgba[2], rgba[3]);
        }
        // the triangles drawn: the strips' own and, for the culling programs, the facing
        uint32_t at = 0;
        for (uint32_t n = 0; n < c.strips; n++)
        {
            for (uint32_t i = 0; i < c.strip[n]; i++)
            {
                const uint32_t a = at + i;
                if (i < 2) { s.badCull += !adc[a]; continue; }
                const double area = double(px[a - 1] - px[a - 2]) * (py[a] - py[a - 2]) - double(py[a - 1] - py[a - 2]) * (px[a] - px[a - 2]);
                if (std::fabs(area) < 0.05 || !(std::fabs(area) < 1e7)) continue;
                const bool front = ((area > 0) == ((i & 1) == 0)) == (c.k[4][0] * c.k[4][1] > 0);
                const bool draw = c.cull == 0 || front == (c.cull == 1);
                s.tris++;
                if (!c.clips) s.badCull += draw == (adc[a] != 0);
                else if ((!draw && !adc[a]) || (draw && adc[a] && in[a] && in[a - 1] && in[a - 2])) // (a clipped one is drawn by a packet of its own)
                {
                    s.badCull++;
                    static int told = 0;
                    if (told++ < 25) printf("  %03X %03X strip %u of %u i %u adc %u area %.2f cull %u scale %.1f %.1f | %.1f %.1f  %.1f %.1f  %.1f %.1f\n", head[0] / 8, v.itop, n, c.strips, i, adc[a], area, c.cull, c.k[4][0], c.k[4][1], px[a-2], py[a-2], px[a-1], py[a-1], px[a], py[a]);
                }
            }
            at += c.strip[n];
        }
    }
    fclose(f);
    for (auto& [id, s] : stats)
    {
        errors += uint64_t(s.badPos) + s.badZ + s.badFog + s.badUv + s.badCol + s.badCull;
        printf("%03X itop %03X: %6u calls %7u verts: off in pos %u z %u fog %u uv %u colour %u | %u tris, cull off %u | max %.3f px %.5f uv %.0f col\n", unsigned(id >> 32), unsigned(id), s.calls, s.verts, s.badPos, s.badZ, s.badFog,
               s.badUv, s.badCol, s.tris, s.badCull, s.maxPos, s.maxUv, s.maxCol);
    }
    for (auto& [id, n] : skipped) printf("%03X itop %03X: %u calls left to the old way\n", unsigned(id >> 32), unsigned(id), n);
    printf("records %llu, decoded %llu (%zu kinds), compared vertices %llu, mismatches %llu\n",
           (unsigned long long)records, (unsigned long long)compared, stats.size(),
           (unsigned long long)vertices, (unsigned long long)errors);
    if (!vertices)
        return fprintf(stderr, "no comparable vertices (record with GT4_NATIVE=0)\n"), 2;
    return errors ? 1 : 0;
}
