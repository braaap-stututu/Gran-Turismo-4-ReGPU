// The GS back end: register state, vertex queue and drawing kicks, local-memory uploads.
//
// The GS draws a primitive when a vertex write (XYZ2/XYZF2) completes one; its state then
// (PRIM, the context registers TEX0/ALPHA/TEST/FRAME/ZBUF/...) travels with it. Primitives are
// gathered per frame and handed to the D3D12 renderer at each VBLANK; uploads (BITBLTBUF/TRXPOS/
// TRXREG/TRXDIR + HWREG) go into a host copy of the GS's 4 MB local memory in its own block
// layout, from which the renderer decodes textures.
#include "hal/game_abi.h"
#include "hal/low_memory.h"
#include "hal/packed_args.h"
#include <iterator>
#include <bit>
#include "hal/dial_art.h"
#include "hal/texpack.h"
#include "hal/gs.h"
#include "hal/triple.h"
#include "host/xr.h"
#include "hal/gs_mem.h"
#include "hal/gs_upload.h"

#include <intrin.h>
#include <smmintrin.h>

#include <cmath>
#include <cstdarg>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <atomic>
#include <map>
#include <set>
#include <mutex>
#include <thread>
#include <algorithm>
#include <condition_variable>
#include <deque>
#include <thread>
#include <unordered_map>

#include <windows.h>

#include "hal/bytes.h"
#include "hal/gif.h"
#include "hal/kernel.h"
#include "host/log.h"
#include "host/presenter.h"
#include "host/settings.h"
#include <chrono>

namespace
{
std::mutex g_mutex;
std::condition_variable g_frameReady;
std::condition_variable g_frameTaken; // the renderer took the finished frame (FinishBuilding's back-pressure)
// local -> host readbacks: the rectangles read back so far, and what the renderer drew in them
// Rectangles read back once per screen change are mirrored from the start: a one-off read before the
// renderer has copied one out got the bytes last uploaded there instead. GT4 captures both display
// fields (PSMCT24 640x224 at 0 and 0x1180) and two 64x64 PSMCT16 buffers as a license test starts,
// then fades the capture out; stale bytes made that fade red, pink or blue (gt4.log "gs readback").
std::vector<hal::GsReadbackRect> g_rbRects = {
    { 0x0000, 10, 1, 0, 0, 640, 224 }, { 0x1180, 10, 1, 0, 0, 640, 224 },
    { 0x3C80, 1, 2, 0, 0, 64, 64 }, { 0x3CE0, 1, 2, 0, 0, 64, 64 },
};
struct RbDrawn
{
    hal::GsReadbackRect r;
    std::vector<uint32_t> px;
    void Pixel(uint32_t x, uint32_t y, uint32_t& v) const
    {
        if (x >= r.x && y >= r.y && x - r.x < r.w && y - r.y < r.h)
            v = px[size_t(y - r.y) * r.w + (x - r.x)];
    }
};
std::vector<RbDrawn> g_rbDrawn;
RbDrawn g_lampDrawn{};    // the light flares' test as the renderer last drew it, wherever it was
uint64_t g_lampDrawnAt = 0; // (g_frameNumber then)
std::vector<float> g_lampDrawnXY; // and where each pixel's lamp was then (GsFrame::lampAt)
// The GS thread's own state on cache lines of its own (alignas): sharing a line with what the back
// thread or the renderer writes (versions, counters, condition variables) stalled every Kick.
alignas(64) uint64_t g_regs[0x100];
alignas(64) uint64_t g_prim = 0;
// the drawing attributes (IIP..CTXT): PRIM's own with PRMODECONT.AC set, else PRMODE's; the type is always PRIM's
const bool g_prmodecontReset = (g_regs[0x1A] = 1, true); // PRMODECONT.AC is 1 after reset
uint64_t Attr() { return (g_regs[0x1A] & 1) ? g_prim : ((g_prim & 7) | (g_regs[0x1B] & 0x7F8)); }
uint32_t g_rgbaq = 0xFF808080;
float g_q = 1.0f;
uint8_t g_fog = 0; // the vertex F (XYZF2/3, FOG); XYZ2/3 kick with it
float g_s = 0, g_t = 0;
uint32_t g_u = 0, g_v = 0;
hal::GsVertex g_queue[3];
int g_queued = 0;
hal::GsFrame g_building, g_done;
bool g_haveDone = false;
// GT4_VIEWS_AHEAD=n (default 3, 0: none): a triple screen's finished view frames (never merged) queue here, oldest
// first, ahead of g_done, instead of the GS waiting for the renderer to take each. Under a frame cap the renderer sleeps to its next slot: with one frame held the GS, VIF1 and the game
// stopped one view into the next set, and Hong Kong's sets did not always come in time (presents 11-13 ms apart; with 3:
// 95% within 7 ms). Uncapped it stays empty. Capped it can add up to two views' time before a picture shows.
std::deque<hal::GsFrame> g_ready;
const size_t g_readyMost = [] { const char* e = getenv("GT4_VIEWS_AHEAD"); return e ? size_t(std::max(0, atoi(e))) : size_t(3); }();
alignas(64) std::atomic<unsigned> g_doneBehind{0}; // g_doneFrames while the renderer has not taken g_done, else 0 (gt4_hfr_render_behind)
unsigned g_doneFrames = 0; // frames g_done holds: more than one when the renderer fell behind
alignas(64) std::atomic<int> g_rendering{0}; // the renderer has taken a frame and not finished it (GsTakeFrame to GsRecycle)
uint64_t g_frameNumber = 0;
uint64_t g_primCount = 0, g_uploadCount = 0;
// Decoded textures kept across uploads and frames. An entry stays valid until an upload touches
// one of the 8 KB pages of local memory it was decoded from (texels or CLUT).
struct TexEntry
{
    std::shared_ptr<hal::GsTexture> tex; // null: no decoder for the format
    uint64_t pages[8] = {};              // pages read, one bit each (512 pages of 8 KB)
    uint64_t stamp = 0;                  // g_uploadCount when decoded
    uint64_t frame = ~0ull;              // g_frameNumber of the frame whose list holds it at `index`
    int index = -1;
    uint64_t checked = 0;                // g_uploadCount + 1 when its pages were last found unchanged
    uint64_t pagesFor = ~0ull;           // the TEX0 fields `pages` was made for (they decide it alone)
};
std::unordered_map<uint64_t, TexEntry> g_texCache;
hal::GsClut g_clut; // the CLUT buffer
uint64_t g_pageStamp[512]; // g_uploadCount of the last upload into each page
// decoded textures by a hash of TEX0, TEXA and the bytes of every page they were read from
// (first: the texture, null when the format has no decoder; second: decoded; used: g_buildSerial
// of the frame that last looked it up)
struct ContentEntry { std::shared_ptr<hal::GsTexture> first; bool second = false; uint64_t used = 0; };
std::unordered_map<uint64_t, ContentEntry> g_texByContent;
size_t g_texByContentBytes = 0; // their pixels (a 32-bit process: kept under 96 MB)
// 16 lanes of 32-bit multiply-xorshift over the 8 KB page, folded to 64 bits: 64-bit multiplies
// are library calls in a 32-bit build, and this ran on every texture whose pages were rewritten
uint64_t PageHash(uint64_t h, const uint8_t* page)
{
    const __m128i seed = _mm_set_epi32(int(uint32_t(h >> 32) ^ 0x27D4EB4Fu), int(uint32_t(h) ^ 0x165667B1u), int(uint32_t(h >> 32) ^ 0x9E3779B1u), int(uint32_t(h)));
    __m128i a = seed, b = _mm_xor_si128(seed, _mm_set1_epi32(int(0x85EBCA77u))), c = _mm_xor_si128(seed, _mm_set1_epi32(int(0xC2B2AE3Du))),
            d = _mm_xor_si128(seed, _mm_set1_epi32(int(0x61C88647u)));
    const __m128i p1 = _mm_set1_epi32(int(0x9E3779B1u)), p2 = _mm_set1_epi32(int(0x85EBCA77u));
    const __m128i* q = reinterpret_cast<const __m128i*>(page);
    for (int i = 0; i < 512; i += 4)
    {
        a = _mm_mullo_epi32(_mm_xor_si128(a, _mm_loadu_si128(q + i)), p1);
        b = _mm_mullo_epi32(_mm_xor_si128(b, _mm_loadu_si128(q + i + 1)), p2);
        c = _mm_mullo_epi32(_mm_xor_si128(c, _mm_loadu_si128(q + i + 2)), p1);
        d = _mm_mullo_epi32(_mm_xor_si128(d, _mm_loadu_si128(q + i + 3)), p2);
        a = _mm_xor_si128(a, _mm_srli_epi32(a, 15));
        b = _mm_xor_si128(b, _mm_srli_epi32(b, 13));
        c = _mm_xor_si128(c, _mm_srli_epi32(c, 16));
        d = _mm_xor_si128(d, _mm_srli_epi32(d, 14));
    }
    alignas(16) uint32_t lanes[16];
    _mm_store_si128(reinterpret_cast<__m128i*>(lanes), a);
    _mm_store_si128(reinterpret_cast<__m128i*>(lanes + 4), b);
    _mm_store_si128(reinterpret_cast<__m128i*>(lanes + 8), c);
    _mm_store_si128(reinterpret_cast<__m128i*>(lanes + 12), d);
    uint64_t x = h ^ 0xCBF29CE484222325ull;
    for (int k = 0; k < 16; k += 2)
    {
        x = (x ^ (uint64_t(lanes[k + 1]) << 32 | lanes[k])) * 0x9E3779B97F4A7C15ull;
        x ^= x >> 29;
    }
    return x;
}
// g_uploadCount + 1 at the last draw into the frame buffer that starts at each page: a texture read
// there after that, with no upload in between, reads what was drawn (the renderer's target), not
// local memory, which drawing does not fill
uint64_t g_fbDrawn[512];
// The frame buffer draw that last wrote each page (stamped as g_fbDrawn, so an upload into the
// page since makes local memory current again): its FBP in blocks and FBW
struct PageDraw { uint64_t stamp; uint32_t fbp, fbw; };
PageDraw g_pageDrawn[512];
#if GT4_SPECII
// The last draw that wrote each page's alpha bytes (for PSMT8H reads). Spec II clears its two
// 640x224 buffers at 0 and 2240 with one 24-bit 640x448 sprite into the first, so the pages of the
// second were last drawn by buffer 0 while the camera-cut snapshot's alpha bytes live in 2240's own.
PageDraw g_pageAlphaDrawn[512];
#endif
uint32_t g_pageDraws[512]; // draws into each page (ClutLoad's memo: a CLUT made of what was drawn)
uint64_t g_pageTouched[512]; // g_uploadCount of the last upload into each page, changed or not
alignas(64) uint64_t g_buildSerial = 0; // identifies the frame being built
uint64_t g_clutVersion = 0, g_fbDrawnVersion = 0; // bumped on every CLUT load / g_fbDrawn change (Kick's memo)
alignas(64) uint8_t g_mem[4u << 20];
// Nearly all a race uploads is whole pages of 32-bit words in order, bundles of textures streamed through the same
// pages again and again: what a page holds is then known by a hash of the data as it came (g_pageId), and the textures
// in it are found by that. The words wait as they came (g_lazyMem) and go into their GS places only when something
// reads the page itself: a texture decoded for the first time, a CLUT, another kind of upload (Settle).
uint64_t g_pageId[512], g_pageIdAt[512]; // a page's content, and its g_pageStamp + 1 then (0: not known)
uint8_t g_lazy[512];
alignas(64) uint8_t g_lazyMem[4u << 20];
void SettlePage(uint32_t pg)
{
    g_lazy[pg] = 0;
    const uint8_t* from = g_lazyMem + size_t(pg) * 8192;
    uint8_t* to = g_mem + size_t(pg) * 8192;
    for (uint32_t y = 0; y < 32; y++)
    {
        const uint8_t* blk = hal::gsmem::kBlock32[(y / 8) & 3];
        const uint32_t col = hal::gsmem::kColumn32[y & 7][0];
        for (uint32_t b = 0; b < 8; b++, from += 32)
        {
            // (a block row: four pairs of words 16 bytes apart, as Upload's)
            uint8_t* d = to + (blk[b] * 64 + col) * 4;
            const __m128i s0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(from)), s1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(from + 16));
            _mm_storel_epi64(reinterpret_cast<__m128i*>(d), s0);
            _mm_storel_epi64(reinterpret_cast<__m128i*>(d + 16), _mm_srli_si128(s0, 8));
            _mm_storel_epi64(reinterpret_cast<__m128i*>(d + 32), s1);
            _mm_storel_epi64(reinterpret_cast<__m128i*>(d + 48), _mm_srli_si128(s1, 8));
        }
    }
}
inline void Settle(uint32_t pg) { if (g_lazy[pg & 511]) SettlePage(pg & 511); }
void SettleAll() { for (uint32_t pg = 0; pg < 512; pg++) Settle(pg); }

// page of local memory holding pixel (x, y) of a buffer in format psm
uint32_t PageOf(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y) { return hal::gsmem::PageOf(psm, bp, bw, x, y); }

// image transfer state
uint32_t g_trxX = 0, g_trxY = 0, g_trxLeft = 0;
// what the CLUT that TEX0 names was read from: its first and last entries' pages, as their changing
// uploads and every draw into them leave them (ClutLoad skips a load of the same entries from the same bytes)
// whether a TEX0 can load the CLUT (or set CBP0/CBP1): an indexed format and CLD 1-5 (ClutLoad)
bool ClutRecordNeeded(uint64_t tex0)
{
    const uint32_t cld = uint32_t((tex0 >> 61) & 7);
    return hal::PsmIndexed(uint32_t((tex0 >> 20) & 0x3F)) && cld >= 1 && cld <= 5;
}
uint64_t ClutPagesVersion(uint64_t tex0)
{
    const uint32_t cbp = uint32_t((tex0 >> 37) & 0x3FFF), cpsm = uint32_t((tex0 >> 51) & 0xF);
    const uint32_t fmt = cpsm == 0 ? 0 : cpsm == 0xA ? 0x0A : 0x02;
    const uint32_t a = PageOf(fmt, cbp, 1, 0, 0) & 511, b = PageOf(fmt, cbp, 1, 15, 15) & 511;
    Settle(a), Settle(b); // (ClutLoad reads them next)
    uint64_t v = g_pageStamp[a] * 0x9E3779B1u ^ g_pageDraws[a] ^ uint64_t(a) << 48;
    if (b != a)
        v = (v ^ g_pageStamp[b] * 0x85EBCA77u ^ uint64_t(g_pageDraws[b]) << 20 ^ uint64_t(b) << 56) + 1;
    return v;
}

float AsFloat(uint32_t v)
{
    float f;
    memcpy(&f, &v, 4);
    return f;
}

int PrimVertices(int type)
{
    switch (type)
    {
    case 0: return 1;
    case 1: case 2: case 6: return 2;
    default: return 3;
    }
}

// A page a frame buffer draw wrote with no upload into it since: local memory does not hold
// what is there (the renderer's target does)
bool GpuPage(uint32_t page, uint32_t& fbp, uint32_t& fbw, bool alphaBytes = false)
{
#if GT4_SPECII
    const PageDraw& d = alphaBytes && g_pageAlphaDrawn[page & 511].stamp > g_pageTouched[page & 511] ? g_pageAlphaDrawn[page & 511] : g_pageDrawn[page & 511];
#else
    (void)alphaBytes;
    const PageDraw& d = g_pageDrawn[page & 511];
#endif
    if (!d.stamp || d.stamp <= g_pageTouched[page & 511])
        return false;
    fbp = d.fbp, fbw = d.fbw;
    return true;
}

// The frame and Z buffers drawn at each start page, by their FBW (0: none), for PageIntoBuffer
uint8_t g_baseFbw[512];

// A draw into a single page by that page's own FRAME with FBW 0 inside a wider buffer (the nearest
// frame or Z buffer starting at or below the page): drawn into that buffer's target at the page's
// place. GT4's camera-cut snapshot writes the old picture's R, G and B into the alpha bytes of its
// two frame buffers and its Z buffer this way, one 64x32 page at a time (210 pages); as targets of
// their own they were never read back and each cost a full-size render target (the driver ran out).
void PageIntoBuffer(hal::GsPrim& p)
{
    const uint32_t fbw = uint32_t((p.frame >> 16) & 0x3F), fpsm = uint32_t((p.frame >> 24) & 0x3F), page = uint32_t(p.frame & 0x1FF);
    if (fbw != 0 || (fpsm != 0 && fpsm != 1)) // (FBW 1 is GT4's 64-wide scratch buffers' own)
        return;
    // the widest buffer (then the nearest) whose 8 rows of pages hold this one: a small buffer
    // drawn earlier inside a frame buffer (the race's 128-wide ones) must not hide it
    uint32_t base = 0, bw = 0;
    for (uint32_t b = page + 1; b-- > 0;)
        if (g_baseFbw[b] > bw && page - b < g_baseFbw[b] * 8u)
            base = b, bw = g_baseFbw[b];
    if (bw < 2)
        return;
    const uint64_t sc = p.scissor;
    const uint32_t sx0 = uint32_t(sc & 0x7FF), sx1 = std::min<uint32_t>(63, uint32_t((sc >> 16) & 0x7FF));
    const uint32_t sy0 = uint32_t((sc >> 32) & 0x7FF), sy1 = std::min<uint32_t>(31, uint32_t((sc >> 48) & 0x7FF));
    if (sx0 > sx1 || sy0 > sy1)
        return;
    const uint32_t ox = (page - base) % bw * 64, oy = (page - base) / bw * 32;
    for (int i = 0; i < p.count; i++)
        p.v[i].x += float(ox), p.v[i].y += float(oy);
    p.scissor = uint64_t(sx0 + ox) | uint64_t(sx1 + ox) << 16 | uint64_t(sy0 + oy) << 32 | uint64_t(sy1 + oy) << 48;
    p.frame = (p.frame & ~0x3F01FFull) | base | uint64_t(bw) << 16;
}

// ceil for GS coordinates (|x| well under 2^31): std::ceil is a library call here
inline float CeilF(float x)
{
    const float t = float(int32_t(x));
    return t < x ? t + 1.0f : t;
}

// The pages a drawing primitive covers (its box within the scissor), for GpuPage. 32/24-bit frame
// buffers only.
void MarkDrawnPages(const hal::GsPrim& p)
{
    const uint32_t fpsm = uint32_t((p.frame >> 24) & 0x3F);
    if (uint32_t(p.frame >> 32) == 0xFFFFFFFFu || (fpsm != 0 && fpsm != 1) || p.count < 1)
        return;
    float x0 = p.v[0].x, x1 = x0, y0 = p.v[0].y, y1 = y0;
    for (int i = 1; i < p.count; i++)
        x0 = std::min(x0, p.v[i].x), x1 = std::max(x1, p.v[i].x), y0 = std::min(y0, p.v[i].y), y1 = std::max(y1, p.v[i].y);
    // the right and bottom edges are not drawn (pixel centres): a sprite to x 64 ends in page 0
    if (x1 > x0)
        x1 = CeilF(x1) - 1.0f;
    if (y1 > y0)
        y1 = CeilF(y1) - 1.0f;
    const uint64_t sc = p.scissor;
    const float sx0 = float(sc & 0x7FF), sx1 = float((sc >> 16) & 0x7FF), sy0 = float((sc >> 32) & 0x7FF), sy1 = float((sc >> 48) & 0x7FF);
    x0 = std::max(x0, sx0), x1 = std::min(x1, sx1), y0 = std::max(y0, sy0), y1 = std::min(y1, sy1);
    if (x0 > x1 || y0 > y1)
        return;
    const uint32_t fbp = uint32_t(p.frame & 0x1FF) * 32, fbw = uint32_t((p.frame >> 16) & 0x3F), pw = fbw ? fbw : 1;
    const uint64_t stamp = g_uploadCount + 1;
    if (fbw >= 2)
    {
        g_baseFbw[(fbp / 32) & 511] = uint8_t(fbw);
        // a Z buffer written: as wide as the frame. (Spec II clears two 640x224 buffers with one
        // 640x448 sprite, its Z buffer one page into the frame buffer: not a buffer of its own, or
        // the camera-cut snapshot's page draws took page 1 for their buffer's start)
        const uint32_t zp = uint32_t(p.zbuf & 0x1FF);
#if GT4_SPECII
        const bool zInFrame = zp > fbp / 32 && zp - fbp / 32 < fbw;
#else
        const bool zInFrame = false;
#endif
        if (!((p.zbuf >> 32) & 1) && !zInFrame)
            g_baseFbw[zp] = uint8_t(fbw);
    }
    // (run after run of shapes covers the same pages of one buffer: marked since the last upload or other buffer's draw,
    // they stay as they are)
    static struct { uint64_t stamp = ~0ull, frame = 0, version = 0; float x0 = 0, y0 = 0, x1 = -1, y1 = -1; } done;
    const bool same = done.stamp == stamp && done.frame == p.frame && done.version == g_fbDrawnVersion;
    if (same && x0 >= done.x0 && x1 <= done.x1 && y0 >= done.y0 && y1 <= done.y1)
        return;
    // (all >= 0 here, within the scissor: through int, as float to unsigned is a library call)
    const uint32_t py0 = uint32_t(int32_t(y0)) / 32, py1 = uint32_t(int32_t(y1)) / 32, px0 = uint32_t(int32_t(x0)) / 64, px1 = uint32_t(int32_t(x1)) / 64;
    for (uint32_t py = py0; py <= py1; py++)
        for (uint32_t px = px0; px <= px1 && px < pw; px++)
        {
            PageDraw& d = g_pageDrawn[(fbp / 32 + py * pw + px) & 511];
            g_pageDraws[(fbp / 32 + py * pw + px) & 511]++;
            if (d.stamp != stamp || d.fbp != fbp || d.fbw != fbw)
                d = { stamp, fbp, fbw }, g_fbDrawnVersion++;
#if GT4_SPECII
            if (fpsm == 0 && (uint32_t(p.frame >> 32) >> 24) != 0xFF)
            {
                PageDraw& a = g_pageAlphaDrawn[(fbp / 32 + py * pw + px) & 511];
                if (a.stamp != stamp || a.fbp != fbp || a.fbw != fbw)
                    a = { stamp, fbp, fbw }, g_fbDrawnVersion++;
            }
#endif
        }
    if (same && (x1 - x0) * (y1 - y0) <= (done.x1 - done.x0) * (done.y1 - done.y0))
        done.version = g_fbDrawnVersion; // (the larger box stays the one remembered)
    else
        done.stamp = stamp, done.frame = p.frame, done.version = g_fbDrawnVersion, done.x0 = x0, done.y0 = y0, done.x1 = x1, done.y1 = y1;
}

// An 8-bit indexed texture (PSMT8 or PSMT8H, CPSM 32-bit) whose indices or CLUT lie in pages a draw
// wrote: the renderer reads those from the target by GS addressing (GT4 runs its race picture
// through such a pass: pages of the frame buffer read as 8-bit, CLUTs made of what was drawn; its
// camera-cut crossfade reads the old picture back out of its buffers' alpha bytes as PSMT8H). The
// parts still in local memory go along as textures: the raw indices, the 256 CLUT colours.
bool MemTexture(hal::GsPrim& p)
{
    const uint32_t tbp = uint32_t(p.tex0 & 0x3FFF), tbw = uint32_t((p.tex0 >> 14) & 0x3F), psm = uint32_t((p.tex0 >> 20) & 0x3F);
    const uint32_t cbp = uint32_t((p.tex0 >> 37) & 0x3FFF), cpsm = uint32_t((p.tex0 >> 51) & 0xF);
    static const bool off = getenv("GT4_NO_MEMTEX") != nullptr; // GT4_NO_MEMTEX=1: not this path (to compare)
    if (off || (psm != 0x13 && psm != 0x1B) || cpsm != 0)
        return false;
    const uint32_t tw = 1u << std::min<uint32_t>(10, uint32_t((p.tex0 >> 26) & 0xF)), th = 1u << std::min<uint32_t>(10, uint32_t((p.tex0 >> 30) & 0xF));
    const uint32_t self = uint32_t(p.frame & 0x1FF) * 32;
    uint32_t ifbp = 0, ifbw = 0, cfbp = 0, cfbw = 0;
    bool idxGpu = false, clutGpu = false;
    // the texels the primitive reads (GT4's crossfade binds 1024x256 over a 640x224 buffer, the
    // rest of which is the next buffer's)
    float u0 = 1e9f, u1 = -1e9f, v0 = 1e9f, v1 = -1e9f;
    const bool fst = (p.prim >> 8) & 1;
    for (int i = 0; i < p.count; i++)
    {
        const float q = fst || p.v[i].q == 0.0f ? 1.0f : p.v[i].q;
        const float u = fst ? p.v[i].s : p.v[i].s / q * float(tw), v = fst ? p.v[i].t : p.v[i].t / q * float(th);
        u0 = std::min(u0, u), u1 = std::max(u1, u), v0 = std::min(v0, v), v1 = std::max(v1, v);
    }
    // (the far edge is not drawn: a sprite to V 224 reads rows 0..223)
    const uint32_t x0 = u0 > 0.0f ? std::min(tw - 1, uint32_t(u0)) : 0, x1 = u1 > 1.0f ? std::min(tw - 1, uint32_t(std::ceil(u1)) - 1) : tw - 1;
    const uint32_t y0 = v0 > 0.0f ? std::min(th - 1, uint32_t(v0)) : 0, y1 = v1 > 1.0f ? std::min(th - 1, uint32_t(std::ceil(v1)) - 1) : th - 1;
    for (uint32_t pg = PageOf(psm, tbp, tbw, x0, y0); !idxGpu && pg <= PageOf(psm, tbp, tbw, x1, y1); pg++)
        idxGpu = GpuPage(pg, ifbp, ifbw, psm == 0x1B);
    if (idxGpu) // the first page decides; then every block the texture reads must be in that target
        for (uint32_t y = y0 & ~15u; idxGpu && y <= y1; y += 16)
            for (uint32_t x = x0 & ~15u; idxGpu && x <= x1; x += 16)
            {
                uint32_t f, w;
                idxGpu = GpuPage(PageOf(psm, tbp, tbw, x, y), f, w, psm == 0x1B) && f == ifbp;
            }
    for (uint32_t pg = cbp / 32; !clutGpu && pg <= (cbp + 3) / 32; pg++)
        clutGpu = GpuPage(pg, cfbp, cfbw);
    // (PSMT8H indices from the target drawn into: only its alpha bytes are read, so not when it writes them)
    const bool writesAlpha = (p.frame >> 56) != 0xFF && ((p.frame >> 24) & 0xF) != 1;
    if ((!idxGpu && !clutGpu) || (idxGpu && ((ifbp == self && (psm != 0x1B || writesAlpha)) || tbp < ifbp)) || (clutGpu && (cfbp == self || cbp < cfbp)))
        return false;
    p.memIdxFbp = idxGpu ? int(ifbp) : -1, p.memIdxFbw = ifbw;
    p.memClutFbp = clutGpu ? int(cfbp) : -1, p.memClutFbw = cfbw;
    // The two textures are rebuilt only when what they are made of changed: the index pages (an
    // upload that changed one stamps it, as for g_texCache) or the CLUT. GT4's post pass reads the
    // same 1024x256 indices for every one of its primitives, and each draw into a new page missed
    // BackPrim's memo, so each primitive built and hashed them again.
    struct Cached { uint64_t key = ~0ull, stamp = 0, checked = 0, frame = ~0ull; uint64_t pages[8] = {}; std::shared_ptr<const hal::GsTexture> t; int index = -1; };
    if (!idxGpu)
    {
        static Cached idx[4];
        static uint32_t next = 0;
        const uint64_t key = uint64_t(tbp) | uint64_t(tbw) << 14 | uint64_t(psm) << 20 | uint64_t(tw) << 26 | uint64_t(th) << 40;
        Cached* e = nullptr;
        for (Cached& c : idx)
            if (c.key == key)
                e = &c;
        bool valid = e != nullptr;
        // (its pages a 32-bit half at a time: 64-bit shifts by a variable are library calls here)
        for (uint32_t w = 0; valid && e->checked != g_uploadCount + 1 && w < 16; w++)
            for (uint32_t m = w & 1 ? uint32_t(e->pages[w >> 1] >> 32) : uint32_t(e->pages[w >> 1]); m; m &= m - 1)
                if (g_pageStamp[w * 32 + uint32_t(std::countr_zero(m))] >= e->stamp) { valid = false; break; }
        if (!valid)
        {
            if (!e)
                e = &idx[next++ & 3];
            *e = {};
            e->key = key;
            e->stamp = g_uploadCount + 1; // a later upload that changes one of its pages stamps it >= this
            hal::gsmem::ForEachPage(psm, tbp, tbw, 0, 0, tw, th, [&](uint32_t pg) { e->pages[pg >> 6] |= (pg & 32) ? uint64_t(1u << (pg & 31)) << 32 : uint64_t(1u << (pg & 31)); });
            auto t = std::make_shared<hal::GsTexture>();
            t->w = tw, t->h = th;
            t->pixels.resize(size_t(tw) * th);
            SettleAll();
            for (uint32_t y = 0; y < th; y++)
                for (uint32_t x = 0; x < tw; x++)
                    t->pixels[size_t(y) * tw + x] = g_mem[psm == 0x1B ? hal::gsmem::Addr32(tbp, tbw, x, y) + 3 : hal::gsmem::Addr8(tbp, tbw, x, y)] | 0xFF000000u;
            hal::HashTexture(*t);
            e->t = std::move(t);
        }
        e->checked = g_uploadCount + 1;
        if (e->frame != g_buildSerial)
            e->frame = g_buildSerial, e->index = int(g_building.textures.size()), g_building.textures.push_back(e->t);
        p.memIdx = e->index;
    }
    if (!clutGpu)
    {
        static Cached pal;
        const bool tcc = (p.tex0 >> 34) & 1;
        // the entries ClutEntries reads (PSM, CPSM, CSA) and TCC, as the CLUT buffer is now
        const uint64_t key = (p.tex0 & ((0x3Full << 20) | (1ull << 34) | (0xFull << 51) | (0x1Full << 56))) ^ g_clutVersion * 0x9E3779B97F4A7C15ull;
        if (!pal.t || pal.key != key || pal.stamp != g_clutVersion)
        {
            uint32_t entries[256];
            hal::ClutEntries(g_clut, p.tex0, entries);
            auto t = std::make_shared<hal::GsTexture>();
            t->w = 256, t->h = 1;
            t->pixels.resize(256);
            for (uint32_t i = 0; i < 256; i++)
                t->pixels[i] = (entries[i] & 0xFFFFFF) | ((tcc ? entries[i] >> 24 : 0x80u) << 24); // as it is: the shader takes 0x80 as 1.0
            hal::HashTexture(*t);
            pal = {};
            pal.key = key, pal.stamp = g_clutVersion, pal.t = std::move(t);
        }
        if (pal.frame != g_buildSerial)
            pal.frame = g_buildSerial, pal.index = int(g_building.textures.size()), g_building.textures.push_back(pal.t);
        p.memPal = pal.index;
    }
    p.tex = -1, p.fbTex = -1;
    return true;
}

// The GS work runs on two threads. The front (the GS thread, src/hal/gif.cpp) takes the GIF data:
// register writes, the vertex queue, primitives as they complete with the register state they
// carry. The back thread takes what reads or writes local memory and the frame being built, in the
// front's order: each primitive's texture (the lookups, decodes and page bookkeeping), CLUT loads,
// uploads, and the frames' close. They go over as records in chunks (GsFlushFront).
enum : uint32_t { kBkPrim, kBkClut, kBkTrx, kBkImage, kBkClose, kBkShape, kBkTiles, kBkLamp };
bool g_quiet = false; // the front: kicks draw nothing (GsTilesQuiet)
struct ImageRec { uint64_t bitbltbuf, trxpos, trxreg; uint32_t qwc, pad; };
struct CloseRec { uint64_t priv[4]; int64_t presentAt; uint32_t why, pad, pose, pad2; };
struct BackQueue
{
    std::mutex m;
    std::condition_variable work, space, idle;
    std::deque<hal::Bytes> chunks;
    std::vector<hal::Bytes> spare;
    size_t bytes = 0;
    std::atomic<uint32_t> queued{ 0 }; // bytes, to look at without the lock (WatchFor)
    bool busy = false, started = false;
} g_bq;
constexpr size_t kChunk = 512u << 10, kBackLimit = 32u << 20;
alignas(64) hal::Bytes g_out; // the front's chunk being filled
// a record of `bytes` payload (8-byte aligned), valid until the next one
uint8_t* OutRecord(uint32_t type, uint32_t bytes)
{
    if (g_out.size() >= kChunk)
        hal::GsFlushFront();
    if (g_out.capacity() < kChunk)
        g_out.reserve(kChunk + kChunk / 2);
    const size_t at = g_out.size();
    g_out.resize(at + 8 + ((size_t(bytes) + 7) & ~size_t(7)));
    uint8_t* r = g_out.data() + at;
    memcpy(r, &type, 4);
    memcpy(r + 4, &bytes, 4);
    return r + 8;
}

uint64_t g_batch = 0;     // GsBatch: the key, made unique within the frame by its occurrence
uint32_t g_batchVtx = 0;  // vertices kicked in this batch so far (drawing or not: ADC culls keep the count)
std::unordered_map<uint64_t, uint32_t> g_batchSeen; // keys seen this frame, how often

// A copy of a fixed number of bytes (a multiple of 8) in 16-byte moves: memcpy of a primitive was a
// rep movs here, with its start-up cost on every primitive
template <size_t N>
__forceinline void CopyFixed(void* d, const void* s)
{
    static_assert(N % 8 == 0);
    char* dc = static_cast<char*>(d);
    const char* sc = static_cast<const char*>(s);
    for (size_t i = 0; i + 16 <= N; i += 16)
        _mm_storeu_si128(reinterpret_cast<__m128i*>(dc + i), _mm_loadu_si128(reinterpret_cast<const __m128i*>(sc + i)));
    if (N % 16)
        _mm_storel_epi64(reinterpret_cast<__m128i*>(dc + N - 8), _mm_loadl_epi64(reinterpret_cast<const __m128i*>(sc + N - 8)));
}

void Kick(uint32_t xyz_x, uint32_t xyz_y, uint32_t z, uint8_t fog, bool drawing)
{
    g_batchVtx++;
    const int ctx = (Attr() >> 9) & 1; // CTXT
    const uint64_t xyoffset = g_regs[0x18 + ctx];
    // The vertex built in two registers and stored whole: filled in field by field on the stack,
    // its copy into the queue read it back as 16-byte loads and stalled store forwarding. (The
    // coordinates are 16-bit and UV 14-bit: int conversions, not the unsigned helpers.)
    const float x = (float(int32_t(xyz_x)) - float(int32_t(xyoffset & 0xFFFF))) / 16.0f;
    const float y = (float(int32_t(xyz_y)) - float(int32_t((xyoffset >> 32) & 0xFFFF))) / 16.0f;
    const bool fst = (Attr() >> 8) & 1;
    const float s = fst ? float(int32_t(g_u)) / 16.0f : g_s, t = fst ? float(int32_t(g_v)) / 16.0f : g_t, q = fst ? 1.0f : g_q;
    static_assert(sizeof(hal::GsVertex) == 32 && offsetof(hal::GsVertex, s) == 16 && offsetof(hal::GsVertex, fog) == 28);
    const __m128 lo = _mm_movelh_ps(_mm_unpacklo_ps(_mm_set_ss(x), _mm_set_ss(y)),
                                    _mm_castsi128_ps(_mm_unpacklo_epi32(_mm_cvtsi32_si128(int(z)), _mm_cvtsi32_si128(int(g_rgbaq)))));
    const __m128 hi = _mm_movelh_ps(_mm_unpacklo_ps(_mm_set_ss(s), _mm_set_ss(t)),
                                    _mm_castsi128_ps(_mm_unpacklo_epi32(_mm_castps_si128(_mm_set_ss(q)), _mm_cvtsi32_si128(fog))));
    const auto put = [&](hal::GsVertex& d) {
        _mm_storeu_ps(reinterpret_cast<float*>(&d), lo);
        _mm_storeu_ps(reinterpret_cast<float*>(&d) + 4, hi);
    };
    const int type = int(g_prim & 7);
    const int need = PrimVertices(type);
    // the queue: strips and fans keep earlier vertices
    if (g_queued < need)
        put(g_queue[g_queued++]);
    else
    {
        switch (type)
        {
        case 2: case 4: g_queue[0] = g_queue[1]; if (need == 3) g_queue[1] = g_queue[2]; put(g_queue[need - 1]); break; // strips
        case 5: g_queue[1] = g_queue[2]; put(g_queue[2]); break;                                                        // fan
        default: put(g_queue[0]); g_queued = 1; break;
        }
    }
    if (!drawing || g_queued < need)
        return;
    if (g_quiet)
    {
        if (type == 0 || type == 1 || type == 3 || type == 6)
            g_queued = 0;
        return;
    }
    hal::GsPrim& p = *::new (OutRecord(kBkPrim, sizeof(hal::GsPrim))) hal::GsPrim(hal::GsPrim::Fill{}); // unzeroed (it showed in profiles)
    p.type = type;
    p.prim = uint32_t(Attr());
    p.tex0 = g_regs[0x06 + ctx];
    p.tex1 = g_regs[0x14 + ctx];
    p.clamp = g_regs[0x08 + ctx];
    p.alpha = g_regs[0x42 + ctx];
    p.test = g_regs[0x47 + ctx];
    p.frame = g_regs[0x4C + ctx];
    p.zbuf = g_regs[0x4E + ctx];
    p.scissor = g_regs[0x40 + ctx];
    p.xyoffset = g_regs[0x18 + ctx];
    p.texa = g_regs[0x3B];
    p.fogcol = g_regs[0x3D];
    p.regBits = uint32_t(g_regs[0x46] & 1) | uint32_t(g_regs[0x49] & 1) << 1 | uint32_t(g_regs[0x4A + ctx] & 1) << 2 | uint32_t(g_regs[0x45] & 1) << 3;
    p.count = need;
    p.batch = g_batch;
    p.vtx = g_batchVtx;
    CopyFixed<sizeof p.v>(p.v, g_queue); // (all three: those past count are not read)
    if (type == 0 || type == 1 || type == 3 || type == 6)
        g_queued = 0; // lists start over
}

// A native shape (src/native): one primitive of its own type with the registers of now, its box for vertices
void KickShape(const uint8_t* data)
{
    native::ShapeDraw s;
    memcpy(&s, data, sizeof s);
    hal::GsWrite(0x00, s.prim); // (as its packet's GIF tag: PRIM, the vertex queue empty)
    g_batchVtx += s.verts;
    const int ctx = (Attr() >> 9) & 1; // CTXT
    uint8_t* at = OutRecord(kBkShape, sizeof(hal::GsPrim) + sizeof s);
    hal::GsPrim& p = *::new (at) hal::GsPrim();
    p.type = native::kPrimShape;
    p.prim = uint32_t(Attr());
    p.tex0 = g_regs[0x06 + ctx];
    p.tex1 = g_regs[0x14 + ctx];
    p.clamp = g_regs[0x08 + ctx];
    p.alpha = g_regs[0x42 + ctx];
    p.test = g_regs[0x47 + ctx];
    p.frame = g_regs[0x4C + ctx];
    p.zbuf = g_regs[0x4E + ctx];
    p.scissor = g_regs[0x40 + ctx];
    p.xyoffset = g_regs[0x18 + ctx];
    p.texa = g_regs[0x3B];
    p.fogcol = g_regs[0x3D];
    p.regBits = uint32_t(g_regs[0x46] & 1) | uint32_t(g_regs[0x49] & 1) << 1 | uint32_t(g_regs[0x4A + ctx] & 1) << 2 | uint32_t(g_regs[0x45] & 1) << 3;
    p.count = 2;
    p.batch = g_batch;
    p.vtx = g_batchVtx;
    const float ox = float(int32_t(p.xyoffset & 0xFFFF)) / 16.0f, oy = float(int32_t((p.xyoffset >> 32) & 0xFFFF)) / 16.0f;
    for (int n = 0; n < 2; n++)
        p.v[n] = { s.box[n * 2] - ox, s.box[n * 2 + 1] - oy, s.z > 0.0f ? uint32_t(int64_t(s.z)) : 0u, 0x80808080u, 0.0f, 0.0f, s.q, 255 };
    p.v[2] = {};
    memcpy(at + sizeof p, &s, sizeof s);
}
// Texture decodes on other threads. A picture on a new stretch of road can need 300-470 textures it never
// had (the Nurburgring, Hong Kong: 11 ms of decoding, a 17-20 ms gap on the screen at the same spot of
// every lap). Past the first kDecodeHere of a picture a decode is handed over with copies of the local
// memory pages it reads (the game streams others through them meanwhile) and its palette; the frame waits
// for them all as it closes, the back thread taking its share. Until then only the size may be read.
// GT4_TEX_WORKERS=n: that many threads (0: none).
constexpr int kDecodeHere = 8;
constexpr uint32_t kDecodePages = 16; // (more: here, the copy would cost too much)
struct DecodeJob
{
    uint64_t tex0 = 0, texa = 0;
    bool indexed = false;
    uint32_t pal[256];
    uint32_t pages = 0;
    uint16_t page[kDecodePages];
    std::unique_ptr<uint8_t[]> bytes; // kDecodePages pages
    std::shared_ptr<hal::GsTexture> out;
    void Run()
    {
        uint32_t last = 0;
        const auto at = [&](uint32_t a) -> const uint8_t* {
            const uint32_t pg = a >> 13;
            if (page[last] != pg)
                for (last = 0; last + 1 < pages && page[last] != pg;)
                    last++;
            return bytes.get() + size_t(last) * 8192 + (a & 8191);
        };
        hal::DecodeTextureAt(at, nullptr, tex0, texa, *out, indexed ? pal : nullptr);
        out.reset();
    }
};
struct DecodePool
{
    std::mutex m;
    std::condition_variable work, idle;
    std::vector<std::unique_ptr<DecodeJob>> jobs, spare;
    int running = 0;
    unsigned waiting = 0; // workers asleep
    int thisPicture = 0;  // decodes since the last close (the back thread's)
    bool open = false;    // handed over since then
    int workers = -1;
    bool Take(std::unique_lock<std::mutex>& lock)
    {
        if (jobs.empty())
            return false;
        std::unique_ptr<DecodeJob> j = std::move(jobs.back());
        jobs.pop_back();
        running++;
        lock.unlock();
        j->Run();
        lock.lock();
        running--;
        spare.push_back(std::move(j));
        if (jobs.empty() && !running)
            idle.notify_all();
        return true;
    }
    static DWORD WINAPI Thread(void* p)
    {
        DecodePool& d = *static_cast<DecodePool*>(p);
        std::unique_lock lock(d.m);
        for (;;)
            if (!d.Take(lock))
            {
                d.waiting++;
                d.work.wait(lock);
                d.waiting--;
            }
    }
    // a decode of the pages marked in `marked`: false, it is to be done here
    bool Hand(const uint8_t* mem, const uint64_t (&marked)[8], uint64_t tex0, uint64_t texa, const uint32_t* pal, bool indexed, const std::shared_ptr<hal::GsTexture>& out)
    {
        if (++thisPicture <= kDecodeHere || (indexed && !pal) || !hal::gsmem::TransferBits(uint32_t((tex0 >> 20) & 0x3F)))
            return false;
        if (workers < 0)
        {
            const char* e = getenv("GT4_TEX_WORKERS");
            const unsigned cpus = std::thread::hardware_concurrency();
            workers = e ? std::clamp(atoi(e), 0, 8) : cpus >= 12 ? 3 : cpus >= 8 ? 2 : cpus >= 6 ? 1 : 0;
            for (int i = 0; i < workers; i++)
                CloseHandle(hal::CreateGameThread(1u << 20, Thread, this));
        }
        uint32_t n = 0;
        for (const uint64_t w : marked)
            n += uint32_t(std::popcount(uint32_t(w)) + std::popcount(uint32_t(w >> 32)));
        if (!workers || n > kDecodePages || !n)
            return false;
        std::unique_ptr<DecodeJob> j;
        {
            std::lock_guard lock(m);
            if (!spare.empty())
                j = std::move(spare.back()), spare.pop_back();
            else if (jobs.size() > 64)
                return false; // (the workers behind: this thread does its share at once)
        }
        if (!j)
            j = std::make_unique<DecodeJob>(), j->bytes = std::make_unique_for_overwrite<uint8_t[]>(kDecodePages * 8192);
        j->tex0 = tex0, j->texa = texa, j->indexed = indexed, j->pages = 0, j->out = out;
        if (indexed)
            memcpy(j->pal, pal, sizeof j->pal);
        for (uint32_t w = 0; w < 16; w++)
            for (uint32_t b = w & 1 ? uint32_t(marked[w >> 1] >> 32) : uint32_t(marked[w >> 1]); b; b &= b - 1)
            {
                const uint32_t pg = w * 32 + uint32_t(std::countr_zero(b));
                memcpy(j->bytes.get() + size_t(j->pages) * 8192, mem + size_t(pg) * 8192, 8192);
                j->page[j->pages++] = uint16_t(pg);
            }
        open = true;
        bool wake;
        {
            std::lock_guard lock(m);
            jobs.push_back(std::move(j));
            wake = waiting > 0;
        }
        if (wake)
            work.notify_one();
        return true;
    }
    void Finish()
    {
        thisPicture = 0;
        if (!open)
            return;
        open = false;
        std::unique_lock lock(m);
        while (Take(lock))
            ;
        idle.wait(lock, [this] { return jobs.empty() && !running; });
        if (spare.size() > 24)
            spare.resize(24);
    }
} g_decode;

// The back thread's part of a drawing kick: the primitive into the frame being built, its texture
// as local memory holds it now, the pages it draws into
void BackPrim(const hal::GsPrim& src);
// A local -> local transfer (TRXDIR 2): from a frame buffer the renderer drew, a copy primitive
// (hal::GsPrim::LocalCopy) between its targets in draw order; from local memory, here
void LocalCopy(uint64_t bitbltbuf, uint64_t trxpos, uint64_t trxreg);
#if GT4_SPECII
// FrameIntoDepth's depth sprites wait here while the game's colour sprites into the Z buffer's pages go on:
// Spec II clears Z buffer 2240 (and 7232) in 64x32 strips, and each strip's depth sprite on the scene's
// frame straight after it had the renderer switch targets twice a strip (some 100 switches a picture, each
// a pass change and barriers: 1.5 ms of GPU a picture at scale 6, the race 13% slower than retail's). They
// write other resources than the strips, so they go in as one run when the strips end.
std::vector<hal::GsPrim> g_zPend;
uint64_t g_zPendFrame = 0, g_zPendZbuf = 0;
bool g_zPendHook = false; // (ZInFrameWrites' own sprites, made inside a strip's BackPrim)
void FlushZPend()
{
    if (g_zPend.empty())
        return;
    static std::vector<hal::GsPrim> run;
    run.swap(g_zPend);
    for (const hal::GsPrim& q : run)
        BackPrim(q);
    run.clear();
}
// A sprite whose Z buffer starts a few pages into its own frame buffer writes its Z into the frame
// buffer's pages that far on (GS memory is one): Spec II's license Analyzer clears its 640x256 graph
// buffer (frame 6720, Z 6752) with 64-wide sprites on every other page column, and their Z24 = 0
// clears the columns between. The renderer keeps Z apart, so those writes go in as colour sprites
// (the Z value as RGB(A); Z24 leaves alpha), page by page, where the sprite's own colour is not.
void ZInFrameWrites(const hal::GsPrim& src)
{
    const uint32_t fbp = uint32_t(src.frame & 0x1FF), fbw = uint32_t((src.frame >> 16) & 0x3F), zp = uint32_t(src.zbuf & 0x1FF);
    const uint32_t zpsm = uint32_t((src.zbuf >> 24) & 0xF), fpsm = uint32_t((src.frame >> 24) & 0x3F);
    if (src.type != 6 || ((src.zbuf >> 32) & 1) || fbw < 2 || zp <= fbp || zp - fbp >= fbw || (zpsm != 0 && zpsm != 1) ||
        (fpsm != 0 && fpsm != 1) || (src.test & 0x70000) != 0x30000) // ZTE on, ZTST ALWAYS: Z written whatever was there
        return;
    const uint32_t d = zp - fbp;
    // (pixel x covers [x - 0.5, x + 0.5): GT4's sprites run from -0.5, pages from 64 n - 0.5)
    const float sx0 = float(src.scissor & 0x7FF) - 0.5f, sx1 = float((src.scissor >> 16) & 0x7FF) + 0.5f;
    const float sy0 = float((src.scissor >> 32) & 0x7FF) - 0.5f, sy1 = float((src.scissor >> 48) & 0x7FF) + 0.5f;
    const float x0 = std::max(std::min(src.v[0].x, src.v[1].x), sx0), x1 = std::min(std::max(src.v[0].x, src.v[1].x), sx1);
    const float y0 = std::max(std::min(src.v[0].y, src.v[1].y), sy0), y1 = std::min(std::max(src.v[0].y, src.v[1].y), sy1);
    if (x0 >= x1 || y0 >= y1)
        return;
    const uint32_t z = src.v[1].z;
    hal::GsPrim q;
    CopyFixed<sizeof q>(&q, &src);
    q.prim &= ~((1u << 4) | (1u << 5) | (1u << 6) | (1u << 7)); // no texture, fog, blending or antialiasing
    q.zbuf |= 1ull << 32;                                        // (the Z buffer itself: no write)
    q.test = 0x30000;
    q.scissor = 0x07FF000007FF0000ull; // (the rectangles are exact; one scissor serves a run of them)
    q.frame = (q.frame & 0xFFFFFFFFull) | (zpsm == 1 ? 0xFF000000ull << 32 : 0);
    q.tex = q.fbTex = -1, q.memIdxFbp = q.memClutFbp = -1, q.memIdx = q.memPal = -1;
    q.v[0].rgba = q.v[1].rgba = zpsm == 1 ? (z & 0xFFFFFF) | 0x80000000u : z;
    for (uint32_t py = uint32_t(int32_t(y0 + 0.5f)) / 32; float(py * 32) - 0.5f < y1; py++)
        for (uint32_t px = uint32_t(int32_t(x0 + 0.5f)) / 64; float(px * 64) - 0.5f < x1 && px < fbw; px++)
        {
            const uint32_t t = py * fbw + px + d, tx = t % fbw, ty = t / fbw;
            const float dx = float(tx * 64) - float(px * 64), dy = float(ty * 32) - float(py * 32);
            const float cx0 = std::max(x0, float(px * 64) - 0.5f) + dx, cx1 = std::min(x1, float(px * 64 + 64) - 0.5f) + dx;
            const float cy0 = std::max(y0, float(py * 32) - 0.5f) + dy, cy1 = std::min(y1, float(py * 32 + 32) - 0.5f) + dy;
            if (cx0 >= cx1 || cy0 >= cy1 || (cx0 < x1 && cx1 > x0 && cy0 < y1 && cy1 > y0)) // its own colour is there
                continue;
            q.v[0].x = cx0, q.v[0].y = cy0, q.v[1].x = cx1, q.v[1].y = cy1;
            BackPrim(q);
        }
}

// The other way round: a plain colour sprite into the pages of the Z buffer the scene last tested
// against writes those depths (the colour as Z). Spec II's races clear Z buffer 2240 after the
// backdrop that way, 64-wide sprites into frame 2240 (Z 2272, so ZInFrameWrites above gives the
// columns between): the renderer's Z buffer kept the mountains' depths, and the scenery behind
// them failed GEQUAL there (Deep Forest's bridge in B-4, the hillside showing through in strips).
void FrameIntoDepth(const hal::GsPrim& src)
{
    static uint64_t sceneFrame, sceneZbuf; // the last triangle draw that tested and wrote Z
    const uint32_t fbp = uint32_t(src.frame & 0x1FF), fpsm = uint32_t((src.frame >> 24) & 0x3F);
    if (src.type >= 3 && src.type <= 5)
    {
        if ((src.test & 0x10000) && !((src.zbuf >> 32) & 1) && uint32_t(src.zbuf & 0x1FF) != fbp)
            sceneFrame = src.frame, sceneZbuf = src.zbuf;
        return;
    }
    const uint32_t zbp = uint32_t(sceneZbuf & 0x1FF), zpsm = uint32_t((sceneZbuf >> 24) & 0xF);
    if (src.type != 6 || !sceneZbuf || fbp != zbp || uint32_t(sceneFrame & 0x1FF) == zbp || ((src.prim >> 4) & 1) || ((src.prim >> 6) & 1) ||
        (fpsm != 0 && fpsm != 1) || (zpsm != 0 && zpsm != 1) || (uint32_t(src.frame >> 32) & 0xFFFFFF) == 0xFFFFFF || src.count < 2)
        return;
    hal::GsPrim q;
    CopyFixed<sizeof q>(&q, &src);
    q.prim &= ~((1u << 3) | (1u << 4) | (1u << 5) | (1u << 6) | (1u << 7));
    q.frame = (sceneFrame & 0xFFFFFFFFull) | (0xFFFFFFFFull << 32); // (no colour)
    q.zbuf = sceneZbuf & ~(1ull << 32);
    q.test = 0x30000; // ZTE, ALWAYS
    q.tex = q.fbTex = -1, q.memIdxFbp = q.memClutFbp = -1, q.memIdx = q.memPal = -1;
    const uint32_t z = zpsm == 1 ? src.v[1].rgba & 0xFFFFFF : src.v[1].rgba;
    q.v[0].z = q.v[1].z = z;
    static const bool now = getenv("GT4_ZPEND") && atoi(getenv("GT4_ZPEND")) == 0; // GT4_ZPEND=0: each straight after its strip (as before)
    if (now)
    {
        BackPrim(q);
        return;
    }
    if (g_zPend.empty())
        g_zPendFrame = src.frame, g_zPendZbuf = src.zbuf;
    g_zPend.push_back(q);
}
#endif

void BackPrim(const hal::GsPrim& src)
{
#if GT4_SPECII
    // (another of the strips keeps the run going; anything else draws after the waiting depth sprites)
    if (!g_zPend.empty() && !g_zPendHook && !(src.type == 6 && src.frame == g_zPendFrame && src.zbuf == g_zPendZbuf && !((src.prim >> 4) & 1)))
        FlushZPend();
#endif
    hal::GsPrim& p = g_building.prims.emplace_back(hal::GsPrim::Fill{}); // unzeroed (it showed in profiles)
    CopyFixed<sizeof p>(&p, &src);
    PageIntoBuffer(p);
    const uint32_t texBp = uint32_t(p.tex0 & 0x3FFF);
    // Runs of primitives share a texture: when nothing the lookup below reads has changed since
    // the last primitive (TEX0, TEXA, TME, FRAME, uploads, the CLUT, frame buffer draws, the
    // frame being built), its result is the same, so it is reused instead of hashed again.
    struct TexMemo { uint64_t tex0, texa, frame, uploads, clut, fbDrawn, serial; uint32_t tme; int tex, fbTex, memIdxFbp, memClutFbp; uint32_t memIdxFbw, memClutFbw; int memIdx, memPal; bool ok; };
    static TexMemo memo{};
    const uint32_t tme = (p.prim >> 4) & 1;
    // (an untextured primitive keeps its texture fields as Kick left them: it neither reads nor
    // replaces the memo, so a run of one texture with untextured ones between still hits)
    const bool hit = tme && memo.ok && memo.tex0 == p.tex0 && memo.texa == p.texa && memo.frame == p.frame && memo.tme == tme && memo.uploads == g_uploadCount &&
        memo.clut == g_clutVersion && memo.fbDrawn == g_fbDrawnVersion && memo.serial == g_buildSerial;
    if (hit)
        p.tex = memo.tex, p.fbTex = memo.fbTex, p.memIdxFbp = memo.memIdxFbp, p.memClutFbp = memo.memClutFbp, p.memIdxFbw = memo.memIdxFbw,
        p.memClutFbw = memo.memClutFbw, p.memIdx = memo.memIdx, p.memPal = memo.memPal;
    else if (!tme)
        ;
    else if (hal::DialTex0(p.tex0)) // a race gauge's picture (dial_art.h)
    {
        const size_t n = g_building.prims.size();
        const int from = n >= 2 ? g_building.prims[n - 2].tex : -1;
        static uint64_t lastTex0 = 0, lastSerial = ~0ull; // (a quad is two primitives: one picture a frame build)
        static int lastIndex = -1;
        const bool capture = (p.tex0 & 7) == hal::kDialCapture;
        if (capture || lastTex0 != p.tex0 || lastSerial != g_buildSerial)
        {
            const bool before = capture && from >= 0 && !hal::DialTex0(g_building.prims[n - 2].tex0);
            if (before)
                g_decode.Finish(); // (its pixels are read)
            const auto t = hal::DialTexture(p.tex0, before ? g_building.textures[size_t(from)] : nullptr);
            lastTex0 = p.tex0, lastSerial = g_buildSerial, lastIndex = -1;
            if (t)
                lastIndex = int(g_building.textures.size()), g_building.textures.push_back(t);
        }
        p.tex = lastIndex;
        if (lastIndex < 0)
            p.prim &= ~(1u << 4); // (nothing to show: as an undecodable format)
    }
    else if (MemTexture(p))
        ;
    else if (((p.prim >> 4) & 1) && (texBp & 31) == 0 && g_fbDrawn[texBp >> 5] > g_pageTouched[texBp >> 5]) // (its own frame buffer too: SelfCopy)
        p.fbTex = int(texBp);
    else if ((p.prim >> 4) & 1) // TME: decode now, from local memory as this draw sees it
    {
        // an indexed texture's colours are the CLUT buffer's entries now: part of the key
        // (the hash once per CLUT version and palette fields: 64-bit multiplies are library calls here)
        static uint32_t pal[256];
        static uint32_t npal = 0;
        static uint64_t palHash = 0, palVersion = ~0ull, palFields = ~0ull;
        const uint64_t fields = hal::PsmIndexed(uint32_t((p.tex0 >> 20) & 0x3F)) ? (p.tex0 & ((0x3Full << 20) | (0xFull << 51) | (0x1Full << 56))) | 1 : 0;
        if (fields != palFields || (fields && palVersion != g_clutVersion))
        {
            palFields = fields, palVersion = g_clutVersion;
            npal = 0, palHash = 0;
            if (fields)
            {
                npal = hal::ClutEntries(g_clut, p.tex0, pal);
                uint32_t h1 = 0x811C9DC5u, h2 = 0x050C5D1Fu;
                for (uint32_t k = 0; k < npal; k++)
                    h1 = (h1 ^ pal[k]) * 0x01000193u, h2 = (h2 ^ pal[k]) * 0x2127599Bu, h2 ^= h2 >> 15;
                palHash = (uint64_t(h2) << 32 | h1) ^ 0xCBF29CE484222325ull;
            }
        }
        const uint64_t key = (p.tex0 & 0x1FFFFFFFFFFFFFFFull) ^ (p.texa * 0x9E3779B97F4A7C15ull) ^ (palHash * 0xC2B2AE3D27D4EB4Full);
        TexEntry& e = g_texCache[key];
        bool valid = e.stamp != 0;
        // no upload since the last check: still valid (most primitives in a row share a texture)
        // (its pages a 32-bit half at a time: 64-bit shifts by a variable are library calls here)
        for (uint32_t w = 0; valid && e.checked != g_uploadCount + 1 && w < 16; w++)
            for (uint32_t m = w & 1 ? uint32_t(e.pages[w >> 1] >> 32) : uint32_t(e.pages[w >> 1]); m; m &= m - 1)
                if (g_pageStamp[w * 32 + uint32_t(std::countr_zero(m))] >= e.stamp) { valid = false; break; }
        e.checked = g_uploadCount + 1;
        if (!valid)
        {
            e.stamp = g_uploadCount + 1; // a later upload into one of its pages stamps that page >= this
            e.frame = ~0ull;
            // The pages it reads follow from TEX0's address, size, format and CLUT fields (and
            // whether the palette comes from the CLUT buffer): walked again only when those change
            // (an entry is found by its key, so a key collision lands here with other fields)
            const uint64_t pagesFor = (p.tex0 & 0x1FFFFFFFFFFFFFFFull) ^ (npal ? 0x8000000000000000ull : 0);
            if (e.pagesFor != pagesFor)
            {
                e.pagesFor = pagesFor;
                memset(e.pages, 0, sizeof e.pages);
                // (64-bit shifts by a variable are library calls in a 32-bit build: the halves apart)
                auto mark = [&](uint32_t pg) { e.pages[(pg & 511) >> 6] |= (pg & 32) ? uint64_t(1u << (pg & 31)) << 32 : uint64_t(1u << (pg & 31)); };
                const uint32_t tbp = uint32_t(p.tex0 & 0x3FFF), tbw = uint32_t((p.tex0 >> 14) & 0x3F), psm = uint32_t((p.tex0 >> 20) & 0x3F);
                const uint32_t tw = 1u << std::min<uint32_t>(10, uint32_t((p.tex0 >> 26) & 0xF)), th = 1u << std::min<uint32_t>(10, uint32_t((p.tex0 >> 30) & 0xF));
                hal::gsmem::ForEachPage(psm, tbp, tbw, 0, 0, tw, th, mark);
                // an indexed texture's colours come from the CLUT buffer (`pal`, part of the key) and
                // DecodeTexture reads nothing at CBP then: those pages only without one
                if (hal::gsmem::TransferBits(psm) <= 8 && psm != 0x01 && !npal)
                {
                    const uint32_t cbp = uint32_t((p.tex0 >> 37) & 0x3FFF), cpsm = uint32_t((p.tex0 >> 51) & 0xF);
                    for (uint32_t y = 0; y < 16; y += 8)
                        for (uint32_t x = 0; x < 16; x += 8)
                            mark(PageOf(cpsm == 0 ? 0 : cpsm == 0xA ? 0x0A : 0x02, cbp, 1, x, y));
                }
            }
            // The game streams textures through the same pages several times a frame: one decoded
            // before from the same bytes (pages read, TEX0, TEXA) is reused, not decoded again.
            // (the marked pages in ascending order, found a 32-bit half at a time: testing all 512
            // bits with 64-bit shifts was most of this in races)
            uint64_t h = key * 0x9E3779B97F4A7C15ull;
            for (uint32_t w = 0; w < 16; w++)
                for (uint32_t m = w & 1 ? uint32_t(e.pages[w >> 1] >> 32) : uint32_t(e.pages[w >> 1]); m; m &= m - 1)
                {
                    const uint32_t pg = w * 32 + uint32_t(std::countr_zero(m));
                    // (each page's own hash, kept until an upload changes it: several textures lie in one page)
                    if (g_pageIdAt[pg] != g_pageStamp[pg] + 1)
                        Settle(pg), g_pageIdAt[pg] = g_pageStamp[pg] + 1, g_pageId[pg] = PageHash(uint64_t(pg), g_mem + size_t(pg) * 8192);
                    h = (h ^ g_pageId[pg]) * 0x9E3779B97F4A7C15ull, h ^= h >> 31;
                }
            // GT4_NO_TEXCONTENT: decode every time (to rule the content cache out)
            static const bool noContent = getenv("GT4_NO_TEXCONTENT") != nullptr;
            static ContentEntry fresh;
            if (noContent)
                fresh = {};
            auto& known = noContent ? fresh : g_texByContent[h];
            known.used = g_buildSerial;
            if (!known.second)
            {
                auto t = std::make_shared<hal::GsTexture>();
                for (uint32_t w = 0; w < 16; w++)
                    for (uint32_t m = w & 1 ? uint32_t(e.pages[w >> 1] >> 32) : uint32_t(e.pages[w >> 1]); m; m &= m - 1)
                        Settle(w * 32 + uint32_t(std::countr_zero(m)));
                // (a texture pack's name is looked up by the content hash at once: decoded here)
                if (!noContent && !hal::PackOn() && g_decode.Hand(g_mem, e.pages, p.tex0, p.texa, npal ? pal : nullptr, hal::PsmIndexed(uint32_t((p.tex0 >> 20) & 0x3F)), t))
                    known.first = std::move(t);
                else
                    known.first = hal::DecodeTexture(g_mem, p.tex0, p.texa, *t, npal ? pal : nullptr) ? std::move(t) : nullptr;
                known.second = true;
                if (known.first)
                    g_texByContentBytes += size_t(4) << (std::min<uint32_t>(10, uint32_t((p.tex0 >> 26) & 0xF)) + std::min<uint32_t>(10, uint32_t((p.tex0 >> 30) & 0xF)));
            }
            e.tex = known.first;
        }
        if (e.frame != g_buildSerial)
        {
            e.frame = g_buildSerial;
            e.index = e.tex ? int(g_building.textures.size()) : -1;
            if (e.tex)
                g_building.textures.push_back(e.tex);
        }
        p.tex = e.index;
    }
    if (!hit && tme && !hal::DialTex0(p.tex0)) // (a hit's memo holds all this already: built and copied over again it stalled store forwarding)
        memo = { p.tex0, p.texa, p.frame, g_uploadCount, g_clutVersion, g_fbDrawnVersion, g_buildSerial, tme, p.tex, p.fbTex,
                 p.memIdxFbp, p.memClutFbp, p.memIdxFbw, p.memClutFbw, p.memIdx, p.memPal, true };
    // texture packs (texpack.h): PCSX2's name for this texture, from local memory as this draw sees it
    if (tme && p.tex >= 0 && hal::PackOn() && !hal::DialTex0(p.tex0))
    {
        static uint64_t lastClamp = 0, lastSerial = ~0ull;
        static int lastTex = -1, pack = -1;
        if (p.tex != lastTex || p.clamp != lastClamp || g_buildSerial != lastSerial)
        {
            lastTex = p.tex, lastClamp = p.clamp, lastSerial = g_buildSerial;
            pack = hal::PackFind(g_mem, g_clut, p.tex0, p.clamp, g_building.textures[size_t(p.tex)]->hash);
        }
        p.pack = pack;
    }
    if (uint32_t(p.frame >> 32) != 0xFFFFFFFFu && g_fbDrawn[p.frame & 0x1FF] != g_uploadCount + 1)
        g_fbDrawn[p.frame & 0x1FF] = g_uploadCount + 1, g_fbDrawnVersion++;
    if (p.Mem())
    {
    }
    MarkDrawnPages(p);
    g_primCount++;
#if GT4_SPECII
    FrameIntoDepth(src);
    g_zPendHook = true;
    ZInFrameWrites(src);
    g_zPendHook = false;
#endif
}

// PSMCT32 local memory addressing (GS manual: page 64x32 pixels, blocks of 8x8 in a fixed order,
// columns of 2 rows in a block). Other formats are stored through this layout for now.
constexpr int kBlockTable32[4][8] = { { 0, 1, 4, 5, 16, 17, 20, 21 }, { 2, 3, 6, 7, 18, 19, 22, 23 },
                                      { 8, 9, 12, 13, 24, 25, 28, 29 }, { 10, 11, 14, 15, 26, 27, 30, 31 } };
constexpr int kColumnTable32[8][8] = { { 0, 1, 4, 5, 8, 9, 12, 13 }, { 2, 3, 6, 7, 10, 11, 14, 15 },
                                       { 16, 17, 20, 21, 24, 25, 28, 29 }, { 18, 19, 22, 23, 26, 27, 30, 31 },
                                       { 32, 33, 36, 37, 40, 41, 44, 45 }, { 34, 35, 38, 39, 42, 43, 46, 47 },
                                       { 48, 49, 52, 53, 56, 57, 60, 61 }, { 50, 51, 54, 55, 58, 59, 62, 63 } };

uint32_t Address32(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y)
{
    const uint32_t page = (y / 32) * (bw ? bw : 1) + x / 64;
    const uint32_t block = kBlockTable32[(y / 8) & 3][(x / 8) & 7];
    const uint32_t word = kColumnTable32[y & 7][x & 7];
    return ((bp * 64 + page * 2048 + block * 64 + word) * 4) & ((4u << 20) - 1);
}

void Upload(const uint8_t* data, uint32_t qwc, uint64_t bitbltbuf, uint64_t trxpos, uint64_t trxreg)
{
    if (static const bool stats = getenv("GT4_UPLOAD_STATS") != nullptr; stats)
    {
        static std::map<uint64_t, std::pair<unsigned, uint64_t>> kinds;
        static unsigned n = 0;
        auto& k = kinds[uint64_t(uint32_t(bitbltbuf >> 56) & 0x3F) << 40 | uint64_t((bitbltbuf >> 48) & 0x3F) << 32 | (trxreg & 0xFFF) << 16 | ((trxreg >> 32) & 0xFFF)];
        k.first++, k.second += qwc * 16;
        if (++n % 100000 == 0)
            for (const auto& [a, b] : kinds)
                if (b.second > 40000000)
                    Log("upload: psm %02X bw %u %ux%u: %.1f%% of uploads, %.1f%% of bytes (%u bytes each)", unsigned(a >> 40), unsigned(a >> 32) & 0x3F, unsigned(a >> 16) & 0xFFFF, unsigned(a) & 0xFFFF, 100.0 * b.first / n, 0.0, unsigned(b.second / b.first));
    }
    const uint32_t dbp = uint32_t((bitbltbuf >> 32) & 0x3FFF);
    const uint32_t dbw = uint32_t((bitbltbuf >> 48) & 0x3F);
    const uint32_t dpsm = uint32_t((bitbltbuf >> 56) & 0x3F);
    const uint32_t rrw = uint32_t(trxreg & 0xFFF);
    const uint32_t dsax = uint32_t((trxpos >> 32) & 0x7FF), dsay = uint32_t((trxpos >> 48) & 0x7FF);
    g_uploadCount++;
    if (rrw == 0)
        return;
    // every format through its swizzled layout; the stream packs pixels at 32/24/16/8/4 bits,
    // low nibble first for 4-bit
    const uint32_t bits = hal::gsmem::TransferBits(dpsm);
    if (!bits)
        return;
    const uint64_t total = uint64_t(qwc) * 128;
    // The pages this chunk writes are stamped only if it changes what they hold: the game sends
    // the same textures again every frame, and those need no new decode.
    const uint32_t firstRow = dsay + g_trxY;
    // GS coordinates are 11 bits: a corrupt transfer (garbage VIF data) can claim billions of rows,
    // which hung the GS thread here marking pages
    const uint32_t rows = uint32_t(std::min<uint64_t>(2048, (g_trxX + std::min<uint64_t>(total / bits, g_trxLeft) + rrw - 1) / rrw));
    auto stamp = [&] { hal::gsmem::ForEachPage(dpsm, dbp, dbw, dsax, firstRow, dsax + rrw, firstRow + rows, [](uint32_t pg) { g_pageStamp[pg] = g_uploadCount; }); };
    // any upload, changed or not, makes the pages local-memory textures again (not frame buffer feedback)
    hal::gsmem::ForEachPage(dpsm, dbp, dbw, dsax, firstRow, dsax + rrw, firstRow + rows, [](uint32_t pg) { g_pageTouched[pg] = g_uploadCount; });
    uint32_t changed = 0;
    static const int lazyMode = getenv("GT4_LAZY_UPLOADS") ? atoi(getenv("GT4_LAZY_UPLOADS")) : 1; // (0: never, 2: every other second)
    const bool lazy = lazyMode && (lazyMode != 2 || (int(hal::GameSeconds()) & 1));
    if (lazy && dpsm == 0 && dbw == 1 && rrw == 64 && dsax == 0 && (dbp & 31) == 0 && g_trxX == 0 && (firstRow & 31) == 0 && (qwc & 511) == 0 && uint64_t(qwc) * 4 <= g_trxLeft)
    {
        // whole pages: known by their hash, kept as they came (SettlePage)
        for (uint32_t k = 0; k < qwc / 512; k++)
        {
            const uint32_t pg = (dbp / 32 + firstRow / 32 + k) & 511;
            const uint8_t* from = data + size_t(k) * 8192;
            const uint64_t id = PageHash(uint64_t(pg) ^ 0x5851F42D4C957F2Dull, from);
            if (g_pageIdAt[pg] == g_pageStamp[pg] + 1 && g_pageId[pg] == id)
                continue;
            memcpy(g_lazyMem + size_t(pg) * 8192, from, 8192);
            g_lazy[pg] = 1;
            g_pageStamp[pg] = g_uploadCount, g_pageId[pg] = id, g_pageIdAt[pg] = g_uploadCount + 1;
        }
        g_trxLeft -= qwc * 4, g_trxY += qwc / 16;
        return;
    }
    hal::gsmem::ForEachPage(dpsm, dbp, dbw, dsax, firstRow, dsax + rrw, firstRow + rows, [](uint32_t pg) { Settle(pg); });
    if (dpsm == 0) // 32-bit: whole words, no per-pixel format switch
    {
        uint32_t n = uint32_t(std::min<uint64_t>(uint64_t(qwc) * 4, g_trxLeft));
        g_trxLeft -= n;
        const uint32_t pw = dbw ? dbw : 1;
        while (n)
        {
            const uint32_t y = dsay + g_trxY, run = std::min(n, rrw - g_trxX);
            const uint32_t rowBase = dbp * 64 + (y / 32) * pw * 2048;
            const uint8_t* blk = hal::gsmem::kBlock32[(y / 8) & 3];
            const uint8_t* col = hal::gsmem::kColumn32[y & 7];
            uint32_t x = dsax + g_trxX;
            // a block row's 8 pixels are 4 pairs of words 16 bytes apart (columns 0,1 4,5 8,9 12,13
            // on from the row's first): whole block rows at once
            __m128i diff8 = _mm_setzero_si128();
            for (uint32_t i = 0; i < run; i++, x++, data += 4)
            {
                while ((x & 7) == 0 && run - i >= 8)
                {
                    uint8_t* d = g_mem + (((rowBase + (x / 64) * 2048 + blk[(x / 8) & 7] * 64 + col[0]) * 4) & hal::gsmem::kMemMask);
                    const __m128i s0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data));
                    const __m128i s1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + 16));
                    const __m128i o0 = _mm_unpacklo_epi64(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(d)), _mm_loadl_epi64(reinterpret_cast<const __m128i*>(d + 16)));
                    const __m128i o1 = _mm_unpacklo_epi64(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(d + 32)), _mm_loadl_epi64(reinterpret_cast<const __m128i*>(d + 48)));
                    diff8 = _mm_or_si128(diff8, _mm_or_si128(_mm_xor_si128(s0, o0), _mm_xor_si128(s1, o1)));
                    _mm_storel_epi64(reinterpret_cast<__m128i*>(d), s0);
                    _mm_storel_epi64(reinterpret_cast<__m128i*>(d + 16), _mm_srli_si128(s0, 8));
                    _mm_storel_epi64(reinterpret_cast<__m128i*>(d + 32), s1);
                    _mm_storel_epi64(reinterpret_cast<__m128i*>(d + 48), _mm_srli_si128(s1, 8));
                    i += 8, x += 8, data += 32;
                }
                if (i == run)
                    break;
                uint8_t* d = g_mem + (((rowBase + (x / 64) * 2048 + blk[(x / 8) & 7] * 64 + col[x & 7]) * 4) & hal::gsmem::kMemMask);
                uint32_t nv, ov;
                memcpy(&nv, data, 4);
                memcpy(&ov, d, 4);
                changed |= nv ^ ov;
                memcpy(d, &nv, 4);
            }
            changed |= uint32_t(_mm_movemask_epi8(_mm_cmpeq_epi8(diff8, _mm_setzero_si128())) != 0xFFFF);
            n -= run;
            if ((g_trxX += run) == rrw)
            {
                g_trxX = 0;
                g_trxY++;
            }
        }
        if (changed)
            stamp();
        return;
    }
    // 16, 8 and 4-bit textures (most of the game's): the address once per pixel, the row's tables once
    // per row, as the 32-bit path (each pixel went through ReadPixel and WritePixel, both addressing)
    if (dpsm == 0x02 || dpsm == 0x0A || dpsm == 0x13 || dpsm == 0x14)
    {
        using namespace hal::gsmem;
        uint32_t n = uint32_t(std::min<uint64_t>(total / bits, g_trxLeft));
        g_trxLeft -= n;
        uint32_t i = 0; // pixels of this chunk done
        while (n)
        {
            const uint32_t y = dsay + g_trxY, run = std::min(n, rrw - g_trxX);
            uint32_t x = dsax + g_trxX;
            // (hal/gs_upload.h: a row compared with what is there a column group at a time)
            if (dpsm == 0x13)
                changed |= hal::gsupload::Row8(g_mem, dbp * 64 + (y / 64) * (dbw >= 2 ? dbw / 2 : 1) * 2048, y, x, run, data + i);
            else if (dpsm == 0x14)
                changed |= hal::gsupload::Row4(g_mem, dbp * 64 + (y / 128) * (dbw >= 2 ? dbw / 2 : 1) * 2048, y, x, run, data, i);
            else
                changed |= hal::gsupload::Row16(g_mem, dbp * 64 + (y / 64) * (dbw ? dbw : 1) * 2048, dpsm == 0x0A, y, x, run, data + size_t(i) * 2);
            i += run;
            n -= run;
            if ((g_trxX += run) == rrw)
            {
                g_trxX = 0;
                g_trxY++;
            }
        }
        if (changed)
            stamp();
        return;
    }
    const uint32_t mask = bits == 32 ? ~0u : (1u << bits) - 1;
    for (uint64_t bit = 0; bit + bits <= total && g_trxLeft; bit += bits)
    {
        uint32_t px = 0;
        if (bits >= 8)
            memcpy(&px, data + bit / 8, bits / 8);
        else
            px = (data[bit / 8] >> (bit & 7)) & 0xF;
        changed |= (hal::gsmem::ReadPixel(g_mem, dpsm, dbp, dbw, dsax + g_trxX, dsay + g_trxY) ^ px) & mask;
        hal::gsmem::WritePixel(g_mem, dpsm, dbp, dbw, dsax + g_trxX, dsay + g_trxY, px);
        if (++g_trxX == rrw)
        {
            g_trxX = 0;
            g_trxY++;
        }
        g_trxLeft--;
    }
    if (changed)
        stamp();
}
}

namespace
{
// GS local -> local transfer (TRXDIR 2). Retail GT4 and Spec II never make one, but a mod can: the
// Rygar Edition's headlights copy strips of the race picture into spare local memory and draw the
// lit road from that copy. A rectangle of a frame buffer the renderer drew is not in local memory:
// it becomes a copy primitive the renderer runs in draw order (its target's pixels into a target at
// the destination), and the destination pages are marked drawn by that target, so a texture read
// there is frame buffer feedback (GsPrim::fbTex). From local memory, the copy is made here as an
// upload of the source pixels.
void LocalCopy(uint64_t bitbltbuf, uint64_t trxpos, uint64_t trxreg)
{
    const uint32_t sbp = uint32_t(bitbltbuf & 0x3FFF), sbw = uint32_t((bitbltbuf >> 16) & 0x3F), spsm = uint32_t((bitbltbuf >> 24) & 0x3F);
    const uint32_t dbp = uint32_t((bitbltbuf >> 32) & 0x3FFF), dbw = uint32_t((bitbltbuf >> 48) & 0x3F), dpsm = uint32_t((bitbltbuf >> 56) & 0x3F);
    const uint32_t ssax = uint32_t(trxpos & 0x7FF), ssay = uint32_t((trxpos >> 16) & 0x7FF);
    const uint32_t dsax = uint32_t((trxpos >> 32) & 0x7FF), dsay = uint32_t((trxpos >> 48) & 0x7FF);
    const uint32_t w = uint32_t(trxreg & 0xFFF), h = uint32_t((trxreg >> 32) & 0xFFF);
    g_trxLeft = 0; // (no IMAGE data follows)
    if (!w || !h || spsm != dpsm || (spsm != 0 && spsm != 1))
    {
        static int told = 0;
        if (told < 8)
            told++, Log("gs: local -> local transfer %ux%u psm %X -> %X not made (32/24-bit only)", w, h, spsm, dpsm);
        return;
    }
    uint32_t fbp = 0, fbw = 0;
    const bool drawn = GpuPage(PageOf(spsm, sbp, sbw, ssax, ssay), fbp, fbw);
    const bool gpu = drawn && fbp == sbp && fbw == sbw && (dbp & 31) == 0;
    if (drawn && !gpu)
    {
        static int told = 0;
        if (told < 8)
            told++, Log("gs: local -> local transfer %ux%u from %u (width %u) to %u: the source is drawn as part of buffer %u (width %u); "
                        "copied from local memory, which holds older data", w, h, sbp, sbw, dbp, fbp, fbw);
    }
    if (gpu && sbp == dbp)
    {
        static int told = 0;
        if (told < 8)
            told++, Log("gs: local -> local transfer %ux%u within the drawn buffer %u, (%u,%u) to (%u,%u): not made", w, h, sbp, ssax, ssay, dsax, dsay);
        return;
    }
    if (gpu)
    {
        hal::GsPrim& p = g_building.prims.emplace_back();
        p.type = hal::GsPrim::kLocalCopy;
        p.count = 0;
        p.prim = 0;
        // FRAME: the destination as a frame buffer, every bit masked (draws nothing; the marker
        // bits keep it out of any run of real draws)
        p.frame = uint64_t(dbp / 32) | uint64_t(hal::GsPrim::kLocalCopyMark) << 9 | uint64_t(dbw) << 16 | uint64_t(dpsm) << 24 | 0xFFFFFFFFull << 32;
        p.tex0 = bitbltbuf, p.clamp = trxpos, p.texa = trxreg;
        p.tex = p.fbTex = -1;
        const uint64_t stamp = g_uploadCount + 1;
        if (g_fbDrawn[(dbp >> 5) & 511] != stamp)
            g_fbDrawn[(dbp >> 5) & 511] = stamp, g_fbDrawnVersion++;
        if (dbw >= 2)
            g_baseFbw[(dbp >> 5) & 511] = uint8_t(dbw);
        hal::gsmem::ForEachPage(dpsm, dbp, dbw, dsax, dsay, dsax + w, dsay + h, [&](uint32_t pg) {
            PageDraw& pd = g_pageDrawn[pg & 511];
            g_pageDraws[pg & 511]++;
            if (pd.stamp != stamp || pd.fbp != dbp || pd.fbw != dbw)
                pd = { stamp, dbp, dbw }, g_fbDrawnVersion++;
#if GT4_SPECII
            if (dpsm == 0)
                g_pageAlphaDrawn[pg & 511] = { stamp, dbp, dbw };
#endif
        });
        g_primCount++;
        return;
    }
    // from local memory: the source rectangle read out and uploaded at the destination
    std::vector<uint32_t> px(size_t(w) * h);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++)
            px[size_t(y) * w + x] = hal::gsmem::ReadPixel(g_mem, 0, sbp, sbw, ssax + x, ssay + y);
    if (spsm == 1) // 24-bit transfers pack 3 bytes a pixel
    {
        std::vector<uint8_t> b(px.size() * 3 + 16);
        for (size_t i = 0; i < px.size(); i++)
            memcpy(&b[i * 3], &px[i], 3);
        g_trxX = g_trxY = 0, g_trxLeft = w * h;
        Upload(b.data(), uint32_t((px.size() * 3 + 15) / 16), bitbltbuf, trxpos, trxreg);
    }
    else
    {
        px.resize((px.size() + 3) & ~size_t(3));
        g_trxX = g_trxY = 0, g_trxLeft = w * h;
        Upload(reinterpret_cast<const uint8_t*>(px.data()), uint32_t(px.size() / 4), bitbltbuf, trxpos, trxreg);
    }
    g_trxLeft = 0;
}
}

namespace hal
{
// GsWrite/GsPacked/GsRegisterList/GsImage run on the GS thread only (src/hal/gif.cpp queues the
// GIF paths to it), so they take no lock; g_mutex guards the finished frame the renderer takes.
bool LampFinishAtGs();
void GsWrite(int address, uint64_t value)
{
    bool raise = false;
    address &= 0xFF;
    g_regs[address] = value;
    switch (address)
    {
    case 0x00: g_prim = value; g_queued = 0; break;
    case 0x01: g_rgbaq = uint32_t(value); g_q = AsFloat(uint32_t(value >> 32)); break;
    case 0x02: g_s = AsFloat(uint32_t(value)); g_t = AsFloat(uint32_t(value >> 32)); break;
    case 0x03: g_u = uint32_t(value & 0x3FFF); g_v = uint32_t((value >> 16) & 0x3FFF); break;
    // The vertex's F: XYZF2/3 and FOG set it, XYZ2/3 keep it (one F for the vertex queue, as on the GS)
    case 0x04: g_fog = uint8_t(value >> 56); Kick(uint32_t(value & 0xFFFF), uint32_t((value >> 16) & 0xFFFF), uint32_t((value >> 32) & 0xFFFFFF), g_fog, true); break;
    case 0x05: Kick(uint32_t(value & 0xFFFF), uint32_t((value >> 16) & 0xFFFF), uint32_t(value >> 32), g_fog, true); break;
    case 0x0A: g_fog = uint8_t(value >> 56); break;
    case 0x0C: g_fog = uint8_t(value >> 56); Kick(uint32_t(value & 0xFFFF), uint32_t((value >> 16) & 0xFFFF), uint32_t((value >> 32) & 0xFFFFFF), g_fog, false); break;
    case 0x0D: Kick(uint32_t(value & 0xFFFF), uint32_t((value >> 16) & 0xFFFF), uint32_t(value >> 32), g_fog, false); break;
    case 0x06: case 0x07: // TEX0: CLUT load by CLD (the back thread's; not sent when it cannot load: ClutLoad)
        if (ClutRecordNeeded(value))
            memcpy(OutRecord(kBkClut, 8), &value, 8);
        break;
    case 0x16: case 0x17: // TEX2: TEX0's PSM and CLUT fields, then the load
    {
        const uint64_t m = (0x3Full << 20) | (0x7FFFFFFull << 37);
        uint64_t& t0 = g_regs[address - 0x10];
        t0 = (t0 & ~m) | (value & m);
        if (ClutRecordNeeded(t0))
            memcpy(OutRecord(kBkClut, 8), &t0, 8);
        break;
    }
    case 0x1A: case 0x1B: break; // PRMODECONT, PRMODE: primitive attributes come from PRIM
    case 0x60: // SIGNAL: CSR.SIGNAL and its interrupt unless IMR.SIGMSK
    case 0x61: // FINISH: drawing is synchronous here, so it is done now: CSR.FINISH, the interrupt unless IMR.FINISHMSK
    {
        volatile long* csr = reinterpret_cast<volatile long*>(uintptr_t(0x12001000)); // shared with the VBLANK timer
        const volatile uint64_t* imr = reinterpret_cast<const volatile uint64_t*>(uintptr_t(0x12001010));
        const uint64_t bit = address == 0x60 ? 1 : 2;
        _InterlockedOr(csr, long(bit));
        if (!(*imr & (bit << 8)))
            raise = address == 0x60 || LampFinishAtGs();
        break;
    }
    case 0x53: // TRXDIR: start of a transfer (the back thread's): BITBLTBUF, TRXPOS, TRXREG, TRXDIR
        memcpy(OutRecord(kBkTrx, 32), &g_regs[0x50], 32);
        break;
    default: break;
    }
    if (raise)
        hal::RaiseIntc(hal::kIntcGs);
}

void GsTiles(uint64_t hash, uint32_t count, bool first)
{
    GsTileSet t;
    t.hash = hash, t.count = count, t.first = first;
    memcpy(OutRecord(kBkTiles, sizeof t), &t, sizeof t);
}
void GsTilesQuiet(bool on) { g_quiet = on; }

void GsPacked(int reg, uint64_t lo, uint64_t hi)
{
    switch (reg)
    {
    case 0x0: GsWrite(0x00, lo & 0x7FF); break;
    case 0x1: // RGBAQ: Q from the last ST
    {
        const uint32_t rgba = uint32_t(lo & 0xFF) | uint32_t(((lo >> 32) & 0xFF) << 8) | uint32_t((hi & 0xFF) << 16) | uint32_t(((hi >> 32) & 0xFF) << 24);
        uint32_t q;
        memcpy(&q, &g_q, 4);
        GsWrite(0x01, rgba | (uint64_t(q) << 32));
        break;
    }
    case 0x2: // ST, and Q into the RGBAQ register
        GsWrite(0x02, lo);
        g_q = AsFloat(uint32_t(hi));
        break;
    case 0x3: GsWrite(0x03, (lo & 0x3FFF) | (((lo >> 32) & 0x3FFF) << 16)); break;
    case 0x4: // XYZF2/3
    {
        const uint64_t v = (lo & 0xFFFF) | (((lo >> 32) & 0xFFFF) << 16) | (((hi >> 4) & 0xFFFFFF) << 32) | (((hi >> 36) & 0xFF) << 56);
        GsWrite((hi >> 47) & 1 ? 0x0C : 0x04, v);
        break;
    }
    case 0x5: // XYZ2/3
    {
        const uint64_t v = (lo & 0xFFFF) | (((lo >> 32) & 0xFFFF) << 16) | ((hi & 0xFFFFFFFF) << 32);
        GsWrite((hi >> 47) & 1 ? 0x0D : 0x05, v);
        break;
    }
    case 0xA: GsWrite(0x0A, ((hi >> 36) & 0xFF) << 56); break; // FOG
    case 0xE: GsWrite(int(hi & 0xFF), lo); break;               // A+D
    case 0xF: break;                                             // NOP
    default: GsWrite(reg, lo); break;                            // TEX0_1 .. CLAMP_2 etc.: as is
    }
}

// A local -> host transfer (TRXDIR 1) read out over VIF1: the BITBLTBUF source rectangle, packed
// in its pixel format. Frame buffers are drawn by the renderer, not into this memory: for a
// rectangle the renderer has drawn, what it drew there last (a few frames late) is read instead
// of the bytes last uploaded (the sun's visibility test in a race, read back every frame).
bool SyncReadback(std::unique_lock<std::mutex>& lock, const hal::GsReadbackRect& rect);

// GT4's light flares: each frame every lamp (and the sun) draws a 10 x 10 test patch at its own depth
// into the scene (an untextured sprite writing alpha alone, Z test GEQUAL), its share that passed goes
// to pixel k of a small target (a 1 x 1 sprite there, straight after the patch), and the game reads
// that target back and draws each flare that bright. The patch sits right at the lamp's fixture, so
// the test drops out for single frames as the view moves (on the PS2 as well: about as often), and the
// flares blink. Here a flare comes up at once but goes down at most kFlareStep in a 60th of a second
// (an uncapped race draws four pictures and more in it): each lamp of this frame takes the previous
// frame's value of the lamp whose patch was nearest, less the step, if that is more. A one-frame
// dropout dims a flare instead of switching it off. GT4_FLARE_HOLD=0: as the game has it.
//
// What is read is some pictures old, and the lamps are numbered anew in each: as one came into view the
// rest had their neighbours' light for those pictures, and the sun a car's (a flash). So a lamp takes
// the pixel of the nearest one there was when that was drawn; one that was not there yet stays dark.
//
// The sun (the one patch at Z 0, the far end) is followed however far it went: a camera turned fast moves
// it further between two pictures than lamps are apart. The game scales its 1 x 1 sprite by how much of the
// patch is inside the picture, which needs no reading back: what was read gives the share that was not
// behind something, that share is eased towards (kSunEase seconds; it came and went from one picture to the
// next) and is taken of this picture's full light.
constexpr float kSunEase = 0.07f;
constexpr float kFlareStep = 32.0f;
constexpr float kFlareNear = 48.0f; // GS pixels
struct FlarePair { uint32_t bp; int x, y; float mx, my, full; bool sun; }; // a test patch's centre and its 1 x 1 sprite
struct FlareScan
{
    bool on = false;                  // a flare readback held lately: frame closes keep their pairs
    uint64_t at = 0;                  // g_frameNumber of the last flare readback
    float mx = -1e9f, my = -1e9f;     // the last patch not yet followed by its sprite
    bool sun = false;                 // ... at Z 0
    std::vector<FlarePair> carry;     // pairs of frames closed since the last readback
    void Scan(const std::vector<hal::GsPrim>& prims, std::vector<FlarePair>& out)
    {
        for (const hal::GsPrim& p : prims)
        {
            if (p.type != 6 || p.count < 2)
                continue;
            const float dx = std::fabs(p.v[1].x - p.v[0].x), dy = std::fabs(p.v[1].y - p.v[0].y);
            if (!((p.prim >> 4) & 1) && ((p.test >> 16) & 1) && ((p.test >> 17) & 3) == 2 && uint32_t(p.frame >> 32) == 0x00FFFFFFu && dx <= 64 && dy <= 64)
                mx = (p.v[0].x + p.v[1].x) * 0.5f, my = (p.v[0].y + p.v[1].y) * 0.5f, sun = p.v[1].z == 0;
            else if (dx <= 1.01f && dy <= 1.01f && mx > -1e8f) // (the reductions' last step is one too: FlareHold keeps the result target's)
                out.push_back({ uint32_t(p.frame & 0x1FF) * 32, int(std::floor((p.v[0].x + p.v[1].x) * 0.5f)), int(std::floor((p.v[0].y + p.v[1].y) * 0.5f)), mx, my, std::min(float(p.v[1].rgba & 0xFF) * (253.0f / 64.0f), 253.0f), sun });
        }
    }
} g_flare;
// FinishBuilding: a frame closing between the patches and the readback takes its pairs with it
void FlareKeep(const std::vector<hal::GsPrim>& prims)
{
    if (!g_flare.on)
        return;
    if (g_frameNumber - g_flare.at > 8) // (no flare readback lately: out of the race)
    {
        g_flare.on = false, g_flare.carry.clear();
        return;
    }
    if (g_flare.carry.size() < 4096)
        g_flare.Scan(prims, g_flare.carry);
}
int64_t LampNs();
// The lamp of at (kLampAt numbers a pixel: GsFrame::lampAt) nearest to x, y, within kFlareNear: its pixel, or -1. Where
// two are as near (a car's two lights far off, one lamp in two halves) the one numbered k goes first.
constexpr size_t kLampAt = 4;
int NearestLamp(const std::vector<float>& at, const float* lamp, size_t k)
{
    const float x = lamp[0], y = lamp[1], sun = lamp[3];
    int best = -1;
    float bd = sun != 0.0f ? 1e9f : kFlareNear * kFlareNear;
    for (size_t j = 0; (j + 1) * kLampAt <= at.size(); j++)
    {
        const float ox = at[j * kLampAt], oy = at[j * kLampAt + 1];
        if (ox < -1e8f || at[j * kLampAt + 3] != sun)
            continue;
        const float d = (ox - x) * (ox - x) + (oy - y) * (oy - y);
        if (d < bd || (d == bd && j == k))
            bd = d, best = int(j);
    }
    return best;
}
void FlareHold(uint8_t* out, const uint8_t* end, uint32_t sbp, uint32_t sx, uint32_t sy, uint32_t w, uint32_t h, uint32_t spsm, bool lamp, bool drawn)
{
    static const bool on = !getenv("GT4_FLARE_HOLD") || atoi(getenv("GT4_FLARE_HOLD")) != 0;
    if (!on || spsm != 0 || w * h > 64 * 8 || size_t(end - out) < size_t(w) * h * 4)
        return;
    static std::vector<float> prevXY, xy; // each pixel's lamp (GsFrame::lampAt)
    static std::vector<float> prevV, v;   // and its light (the sun's: the share of its full light)
    static int64_t prevAt = 0;
    if (g_frameNumber - g_flare.at > 8) // a new scene: nothing held from the last one
        prevXY.clear(), prevV.clear();
    const size_t n = size_t(w) * h;
    xy.assign(n * kLampAt, -1e9f);
    std::vector<FlarePair> pairs = std::move(g_flare.carry);
    g_flare.carry.clear();
    g_flare.Scan(g_building.prims, pairs);
    bool any = false;
    for (const FlarePair& f : pairs)
    {
        const int px = f.x - int(sx), py = f.y - int(sy);
        if (f.bp == sbp && px >= 0 && py >= 0 && uint32_t(px) < w && uint32_t(py) < h)
        {
            float* l = &xy[(size_t(py) * w + px) * kLampAt];
            l[0] = f.mx, l[1] = f.my, l[2] = f.full, l[3] = f.sun ? 1.0f : 0.0f, any = true;
        }
    }
    if (any || lamp)
        g_flare.on = true, g_flare.at = g_frameNumber;
    // The game reads the target with no lamp in view too, and draws a flare that comes into view by what it
    // read there before its first test: the pixels without a lamp held whatever texture lay there last (the
    // sun's rays at full strength for a few pictures, through a bridge). They read dark.
    if (lamp)
        for (size_t k = 0; k < n; k++)
            if (xy[k * kLampAt] < -1e8f)
                memset(out + k * 4, 0, 4);
    if (!any) // (nothing kept)
    {
        prevXY.clear(), prevV.clear();
        return;
    }
    g_building.lampAt = xy;
    const int64_t now = LampNs();
    const float dt = std::clamp(float(now - prevAt) * 1e-9f, 0.0f, 0.066f);
    const float step = kFlareStep * 60.0f * dt, ease = 1.0f - std::exp(-dt / kSunEase);
    prevAt = now;
    static const std::vector<float> none;
    const std::vector<float>& drawnXY = drawn && g_lampDrawnXY.size() == n * kLampAt ? g_lampDrawnXY : none; // (none: not drawn yet, the pixels are what lay there)
    uint8_t red[64 * 8]; // (the result is in red)
    for (size_t k = 0; k < n; k++)
        red[k] = out[k * 4];
    v.assign(n, 0.0f);
    for (size_t k = 0; k < n; k++)
    {
        const float* l = &xy[k * kLampAt];
        if (l[0] < -1e8f)
            continue;
        const int at = NearestLamp(drawnXY, l, k), was = NearestLamp(prevXY, l, k);
        const float before = was >= 0 && size_t(was) < prevV.size() ? prevV[was] : 0.0f;
        float r = at >= 0 ? float(red[at]) : 0.0f;
        if (l[3] != 0.0f)
        {
            const float full = at >= 0 ? drawnXY[at * kLampAt + 2] : 0.0f;
            const float share = full >= 4.0f ? std::min(r / full, 1.0f) : before; // (nearly all of it outside the picture: no telling)
            v[k] = before + (share - before) * ease;
            r = v[k] * l[2];
        }
        else
            v[k] = r = std::max(r, before - step);
        out[k * 4] = uint8_t(r);
    }
    prevXY.swap(xy), prevV.swap(v);
}

// LampTest: the light flares' visibility test without its wait. Where lamps are in view (Seattle, Hong
// Kong, stretches of the Nurburgring) the game stops every picture's VIF1 chain for it, waits for the GS
// to FINISH all it was sent, reads 64x8 pixels back and only then goes on with the list: VU1 and the GS ran
// dry once a picture and the game's thread slept until they had, 6-10 ms a picture instead of 2-3. The
// pixels are the renderer's of some frames back either way. So once the pattern holds (kLampSteady
// readbacks of that rectangle, one FINISH each) the FINISH is raised as the chain stops, the GS thread runs
// the readback in its place in the stream for the next one, and the game gets the newest done. Anything
// else (another size, a FINISH too many, a gap) waits as before. GT4_LAMP_SYNC=1: always wait.
constexpr int kLampSteady = 4;
constexpr uint32_t kLampQwc = 64 * 8 * 4 / 16;
int64_t LampNs() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
struct LampTest
{
    std::mutex m;
    int skip = 0;         // FINISHes raised ahead that the GS thread has yet to reach
    bool done = false;    // the next readback's FINISH has been raised, by the GS thread or ahead
    bool ahead = false;   // ... ahead
    int finishes = 0;     // FINISHes the GS thread has run since the last readback in the stream
    int good = 0;         // readbacks in a row that fit
    int64_t at = 0;       // when px was made
    uint8_t px[kLampQwc * 16];
} g_lamp;
bool LampRect(uint64_t bb, uint64_t reg) { return GsReadbackRect{ 0, 0, uint32_t((bb >> 24) & 0x3F), 0, 0, uint32_t(reg & 0xFFF), uint32_t((reg >> 32) & 0xFFF) }.Lamp(); }
// FINISH on the GS thread: whether it raises its interrupt
bool LampFinishAtGs()
{
    std::lock_guard lock(g_lamp.m);
    g_lamp.finishes++;
    if (g_lamp.skip > 0)
    {
        g_lamp.skip--;
        return false;
    }
    g_lamp.done = true;
    return true;
}
bool GsLampFinish()
{
    static const bool off = getenv("GT4_LAMP_SYNC") && atoi(getenv("GT4_LAMP_SYNC")) != 0;
    const volatile uint64_t* imr = reinterpret_cast<const volatile uint64_t*>(uintptr_t(0x12001010));
    {
        std::lock_guard lock(g_lamp.m);
        if (off || g_lamp.done || g_lamp.good < kLampSteady || LampNs() - g_lamp.at > 250000000 || (*imr & 0x200))
            return false;
        g_lamp.skip++;
        g_lamp.done = g_lamp.ahead = true;
        _InterlockedOr(reinterpret_cast<volatile long*>(uintptr_t(0x12001000)), 2);
    }
    hal::RaiseIntc(hal::kIntcGs);
    return true;
}
void ReadbackRect(uint8_t* dst, uint32_t qwc, uint64_t bb, uint64_t pos, uint64_t reg);
// a readback in its place in the stream: the GS thread hands its registers to the back thread
void GsLampRecord()
{
    uint64_t r[4] = { g_regs[0x50], g_regs[0x51], g_regs[0x52], 1 };
    {
        std::lock_guard lock(g_lamp.m);
        if (g_lamp.finishes != 1 || !LampRect(r[0], r[2]))
        {
            Log("gs: the flares' readback is not as it was (%d FINISH, %ux%u): waiting for the GS again", g_lamp.finishes, unsigned(r[2] & 0xFFF), unsigned((r[2] >> 32) & 0xFFF));
            g_lamp.good = 0, r[3] = 0;
        }
        g_lamp.finishes = 0;
    }
    if (r[3])
        memcpy(OutRecord(kBkLamp, sizeof r), r, sizeof r);
}
void LampBack(const uint64_t r[4])
{
    uint8_t px[sizeof g_lamp.px];
    ReadbackRect(px, kLampQwc, r[0], r[1], r[2]);
    std::lock_guard lock(g_lamp.m);
    memcpy(g_lamp.px, px, sizeof px);
    g_lamp.at = LampNs();
}
void GsReadback(uint8_t* dst, uint32_t qwc)
{
    bool ahead;
    {
        std::lock_guard lock(g_lamp.m);
        ahead = std::exchange(g_lamp.ahead, false);
        g_lamp.done = false;
        if (ahead && qwc == kLampQwc)
            memcpy(dst, g_lamp.px, sizeof g_lamp.px);
        else if (ahead)
            g_lamp.good = 0;
    }
    if (ahead && qwc == kLampQwc)
    {
        hal::GifLampRecord();
        return;
    }
    hal::GsDrain(); // the transfer setup (BITBLTBUF, TRXDIR) went through the GS queue
    ReadbackRect(dst, qwc, g_regs[0x50], g_regs[0x51], g_regs[0x52]);
    std::lock_guard lock(g_lamp.m);
    const bool fits = qwc == kLampQwc && LampRect(g_regs[0x50], g_regs[0x52]) && g_lamp.finishes == 1;
    g_lamp.finishes = 0;
    g_lamp.good = fits ? std::min(g_lamp.good + 1, kLampSteady) : 0;
    if (fits)
        memcpy(g_lamp.px, dst, sizeof g_lamp.px), g_lamp.at = LampNs();
}
void ReadbackRect(uint8_t* dst, uint32_t qwc, uint64_t bb, uint64_t pos, uint64_t reg)
{
    std::unique_lock lock(g_mutex);
    const uint32_t sbp = uint32_t(bb & 0x3FFF), sbw = uint32_t((bb >> 16) & 0x3F), spsm = uint32_t((bb >> 24) & 0x3F);
    const uint32_t sx = uint32_t(pos & 0x7FF), sy = uint32_t((pos >> 16) & 0x7FF);
    const uint32_t w = uint32_t(reg & 0xFFF), h = uint32_t((reg >> 32) & 0xFFF);
    const GsReadbackRect rect{ sbp, sbw, spsm, sx, sy, w, h };
    const uint32_t bytes = spsm == 0 ? 4 : spsm == 1 ? 3 : (spsm == 2 || spsm == 0x0A) ? 2 : 1;
    // the seeded ones and the latest 64 more (frame buffer formats only: PSMCT32, PSMCT24, PSMCT16, PSMCT16S). Hong Kong reads
    // back from some 55 places in turn (its lights' visibility): with 8 most were new each time, and each new one waited for
    // the renderer, 15 to 20 a second. GT4_RB_KEEP=n: n more (8 before)
    static const size_t keep = getenv("GT4_RB_KEEP") ? size_t(atoi(getenv("GT4_RB_KEEP"))) : 64;
    // The flares' test is in another place whenever the game's texture memory is laid out anew (several
    // times a second in Hong Kong): taken as a first readback each time, it waited 10-20 ms for the
    // renderer. Its place goes with the frame instead, and the last copy answers, from wherever it was.
    const bool lamp = rect.Lamp();
    if (lamp)
        g_building.lamp = rect;
    const bool fresh = !lamp && std::find(g_rbRects.begin(), g_rbRects.end(), rect) == g_rbRects.end();
    if ((spsm == 0 || spsm == 1 || spsm == 2 || spsm == 0x0A) && fresh)
    {
        if (g_rbRects.size() >= 4 + keep)
            g_rbRects.erase(g_rbRects.begin() + 4); // the seeded four stay
        g_rbRects.push_back(rect);
    }
    // A first readback of a rectangle the renderer drew (GT4's car thumbnails at a race's load:
    // drawn, read back at once or a frame later, shown in the split-time popups and the results):
    // the frame so far goes to the renderer now, and this waits for what it drew there. Rectangles
    // read again (the sun's test, every frame) keep the copy from a few frames back: waiting for
    // the renderer every frame halved the race's frame rate.
    if (static const bool log = getenv("GT4_RB_LOG") != nullptr; log) // (how often a readback is new, and waits)
    {
        static unsigned all = 0, news = 0;
        static std::set<uint32_t> bps;
        static ULONGLONG next = GetTickCount64() + 5000;
        all++, news += fresh, bps.insert(sbp);
        if (GetTickCount64() >= next)
            next += 5000, Log("rblog: %u readbacks in 5 s, %u new, %zu places", all, news, bps.size()), all = news = 0, bps.clear();
    }
    // GT4_RB_FAMILY (default 1; 0: every new one waits): a new rectangle of a family read back every frame (32-bit, the same size and width as four or more
    // kept ones: Hong Kong's lights, one more coming into view about six times a second) does not wait for the renderer
    // (10-20 ms, the game held): it reads what local memory has, and the renderer's copy from its next frames on, as
    // the kept ones do. Its light's glare then starts those frames later. Others (the car thumbnails: 16-bit) still wait.
    static const bool family = !(getenv("GT4_RB_FAMILY") && atoi(getenv("GT4_RB_FAMILY")) == 0);
    // (a car's picture is always a new one, the rectangle's place in memory or not)
    // (photo mode: a photo is 128 whole 640x480 pictures read from one place, summed: the copy from a few
    // frames back put other tiles of the photo, or the one before, into it: ghosts, two pictures in one)
    bool waitFor = (fresh || rect.Car() || rect.Photo()) && bytes != 1;
    if (waitFor && family && spsm == 0 && !rect.Car() && !rect.Photo())
    {
        int kin = 0;
        for (const GsReadbackRect& r : g_rbRects)
            kin += r.bw == sbw && r.psm == spsm && r.w == w && r.h == h && r.bp != sbp;
        waitFor = kin < 4;
    }
    if (static const bool log = getenv("GT4_RB_LOG") != nullptr; log && waitFor)
        if (static int told = 0; told++ < 200)
            Log("rblog: a new rectangle waits: sbp %X sbw %u psm %X pos %u,%u size %ux%u", sbp, sbw, spsm, sx, sy, w, h);
    if (waitFor && SyncReadback(lock, rect))
        if (static int told = 0; told < 20) // (every frame in a race: the sun's test)
            told++, Log("gs readback: drawn this frame, waited for the renderer");
    const RbDrawn* drawn = nullptr;
    if (lamp && !g_lampDrawn.px.empty() && g_frameNumber - g_lampDrawnAt < 16)
    {
        g_lampDrawn.r.x = sx, g_lampDrawn.r.y = sy;
        drawn = &g_lampDrawn;
    }
    for (const RbDrawn& d : g_rbDrawn)
        if (!lamp && d.r.bp == sbp && d.r.bw == sbw && d.r.psm == spsm)
            drawn = &d;
    if (static int told = 0; told < 20) // (every frame in a race)
        told++, Log("gs readback: sbp %X sbw %u spsm %X pos %u,%u size %ux%u qwc %u to %p", sbp, sbw, spsm, sx, sy, w, h, qwc, (void*)dst);
    uint8_t* end = dst + size_t(qwc) * 16;
    memset(dst, 0, size_t(qwc) * 16);
    SettleAll();
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++)
        {
            if (dst + bytes > end)
                return;
            uint32_t px = hal::gsmem::ReadPixel(g_mem, spsm, sbp, sbw, sx + x, sy + y);
            if (drawn)
                drawn->Pixel(sx + x, sy + y, px);
            memcpy(dst, &px, bytes);
            dst += bytes;
        }
    FlareHold(end - size_t(qwc) * 16, end, sbp, sx, sy, w, h, spsm, lamp, lamp && drawn);
}

bool GsReadbackDrawnOnly(const uint64_t regs[3], uint8_t* dst, uint32_t qwc)
{
    std::unique_lock lock(g_mutex);
    const uint64_t bb = regs[0], pos = regs[1], reg = regs[2];
    const uint32_t sbp = uint32_t(bb & 0x3FFF), sbw = uint32_t((bb >> 16) & 0x3F), spsm = uint32_t((bb >> 24) & 0x3F);
    const uint32_t sx = uint32_t(pos & 0x7FF), sy = uint32_t((pos >> 16) & 0x7FF);
    const uint32_t w = uint32_t(reg & 0xFFF), h = uint32_t((reg >> 32) & 0xFFF);
    const GsReadbackRect rect{ sbp, sbw, spsm, sx, sy, w, h };
    // (not the light flares' test nor a car's picture: GsReadback's own ways answer those, LampTest; nor a photo's
    // 128 pictures, each waited for there: the last copy put a half-drawn one, or another tile, into the photo)
    if (rect.Lamp() || rect.Car() || rect.Photo() || !(spsm == 0 || spsm == 1 || spsm == 2 || spsm == 0x0A) || std::find(g_rbRects.begin(), g_rbRects.end(), rect) == g_rbRects.end())
        return false;
    const RbDrawn* drawn = nullptr; // (the last of its buffer, as GsReadback)
    for (const RbDrawn& d : g_rbDrawn)
        if (d.r.bp == sbp && d.r.bw == sbw && d.r.psm == spsm)
            drawn = &d;
    if (!drawn || sx < drawn->r.x || sy < drawn->r.y || sx + w > drawn->r.x + drawn->r.w || sy + h > drawn->r.y + drawn->r.h ||
        drawn->px.size() < size_t(drawn->r.w) * drawn->r.h)
        return false;
    const uint32_t bytes = spsm == 0 ? 4 : spsm == 1 ? 3 : 2;
    uint8_t* end = dst + size_t(qwc) * 16;
    memset(dst, 0, size_t(qwc) * 16);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++)
        {
            if (dst + bytes > end)
                return true;
            uint32_t px = 0;
            drawn->Pixel(sx + x, sy + y, px);
            memcpy(dst, &px, bytes);
            dst += bytes;
        }
    return true;
}

std::vector<GsReadbackRect> GsReadbackRects()
{
    std::lock_guard lock(g_mutex);
    return g_rbRects;
}

void GsReadbackDrawn(const GsReadbackRect& r, std::vector<uint32_t>& px, std::vector<float>& lampAt)
{
    std::lock_guard lock(g_mutex);
    if (r.Lamp())
    {
        g_lampDrawn.r = r, g_lampDrawn.px.swap(px), g_lampDrawnXY.swap(lampAt), g_lampDrawnAt = g_frameNumber;
        return;
    }
    if (static const bool log = getenv("GT4_RB_LOG") != nullptr; log)
    {
        static unsigned n = 0;
        static ULONGLONG next = GetTickCount64() + 5000;
        n++;
        if (GetTickCount64() >= next)
            next += 5000, Log("rblog: the renderer handed %u drawn rectangles over in 5 s", n), n = 0;
    }
    for (RbDrawn& d : g_rbDrawn)
        if (d.r == r)
        {
            d.px.swap(px); // (the old one goes back for the next readback: no allocation, no zeroing)
            return;
        }
    g_rbDrawn.push_back({ r, std::move(px) });
    px = {};
}

void GsImage(const uint8_t* data, uint32_t qwc)
{
    const ImageRec h{ g_regs[0x50], g_regs[0x51], g_regs[0x52], qwc, 0 };
    uint8_t* r = OutRecord(kBkImage, uint32_t(sizeof h + size_t(qwc) * 16));
    memcpy(r, &h, sizeof h);
    memcpy(r + sizeof h, data, size_t(qwc) * 16);
}

alignas(64) static std::atomic<uint64_t> g_frameTicks{ 0 };
uint64_t g_lastPriv[4];
uint64_t g_syncWant = 0, g_syncGot = 0;
std::condition_variable g_syncCv;
std::chrono::steady_clock::time_point g_lastTake{}; // when the renderer last took a frame (none running: nothing to wait for)
std::chrono::steady_clock::time_point g_rendererAlive{}; // when the renderer, still starting, last said so (GsRendererAlive)
void FinishBuilding(std::unique_lock<std::mutex>& lock);
// The primitive arrays are some 12 MB a frame: allocated anew, each frame's first touch of every
// page faulted (a fresh zero page from the system), on the GS thread. They go round instead.
std::vector<std::vector<hal::GsPrim>> g_primPool;

// A readback of a frame buffer the frame being built draws into: that frame goes to the renderer
// early (shown with the last VBLANK's display registers) and this waits until it has been drawn
// and its readbacks handed over (GsSyncDone). false: nothing drawn there, or no renderer running.
bool SyncReadback(std::unique_lock<std::mutex>& lock, const hal::GsReadbackRect& rect)
{
    const uint32_t sbp = rect.bp;
    if (std::chrono::steady_clock::now() - g_lastTake > std::chrono::seconds(1))
        return false;
    // drawn in the frame being built, or in an earlier one with no upload there since (a sync
    // frame's readbacks are copied whether or not it drew them)
    bool drawn = (sbp & 31) == 0 && g_fbDrawn[(sbp >> 5) & 511] > g_pageTouched[(sbp >> 5) & 511];
    for (size_t i = 0; !drawn && i < g_building.prims.size(); i++)
        drawn = uint32_t(g_building.prims[i].frame & 0x1FF) * 32 == sbp;
    if (!drawn)
        return false;
    g_building.pmode = g_lastPriv[0];
    g_building.smode2 = g_lastPriv[1];
    g_building.displayFb = g_lastPriv[2];
    g_building.display = g_lastPriv[3];
    g_building.number = g_frameNumber++;
    const uint64_t want = g_building.sync = ++g_syncWant;
    g_building.syncRect = rect;
    hal::WaitLog waited("readback sync", true);
    FinishBuilding(lock);
    GsBusyPause();
    const bool got = g_syncCv.wait_for(lock, std::chrono::milliseconds(1000), [want] { return g_syncGot >= want; });
    GsBusyResume();
    return got;
}

void GsSyncDone(uint64_t sync)
{
    std::lock_guard lock(g_mutex);
    g_syncGot = std::max(g_syncGot, sync);
    g_syncCv.notify_all();
}
// game time counted in the game's own frames (60 per second when it keeps up), for test scripts
// that must line up with gameplay however fast the host runs it (GT4_INPUT_CLOCK=frames)
double FrameSeconds() { return double(g_frameTicks) / 59.94; }

// VBLANK, on the GS thread in order with the GIF data: PMODE, SMODE2, DISPFB2, DISPLAY2 as they
// were at the VBLANK
void GsShape(const uint8_t* shape) { KickShape(shape); }
void GsBatch(uint64_t key)
{
    g_batchVtx = 0;
    if (!key)
    {
        g_batch = 0;
        return;
    }
    const uint32_t n = g_batchSeen[key]++;
    g_batch = n ? (key ^ (uint64_t(n) * 0x9E3779B97F4A7C15ull)) | 1 : key;
}

void BackClose(const uint64_t priv[4], GsClose why, int64_t presentAt, int view, uint32_t pose);
void ViewsClosed(int view); // a view's frame closed (gt4_views_free_t)
extern "C" uint64_t gt4_free_closed(void); // a Tick/Mid picture closed (gt4_race_free_t): its number
extern "C" int GT4_GAME_ABI gt4_race_free(void);
void GsCloseFrame(const uint64_t priv[4], GsClose why, int64_t presentAt, int view, uint32_t pose)
{
    g_batchSeen.clear();
    CloseRec c{};
    memcpy(c.priv, priv, sizeof c.priv);
    c.presentAt = presentAt;
    c.why = uint32_t(why);
    c.pad = uint32_t(view + 1);
    c.pose = pose;
    memcpy(OutRecord(kBkClose, sizeof c), &c, sizeof c);
    GsFlushFront();
}

// GT4_BACK_STATS=1: what the back thread's time goes to, by record (a line every 5 s)
static const bool g_backStats = getenv("GT4_BACK_STATS") != nullptr;
struct BackTimed
{
    static inline uint64_t sum[8]{}, count[8]{}, views = 0;
    uint64_t t0 = 0;
    int kind = 0;
    BackTimed(int k) : kind(k) { if (g_backStats) t0 = __rdtsc(); }
    ~BackTimed() { if (g_backStats) sum[kind] += __rdtsc() - t0, count[kind]++; }
    static void Say()
    {
        static uint64_t was = __rdtsc();
        static ULONGLONG at = GetTickCount64();
        const ULONGLONG now = GetTickCount64();
        views++;
        if (!g_backStats || now - at < 5000)
            return;
        const double perMs = double(__rdtsc() - was) / double(now - at);
        static const char* const names[8] = { "sprites", "8-bit sprites", "shapes", "CLUTs", "transfers", "images", "closes", "other" };
        std::string t;
        for (int k = 0; k < 8; k++)
            if (count[k])
            {
                char b[96];
                snprintf(b, sizeof b, " %s %.1f us (%.0f),", names[k], double(sum[k]) / perMs * 1000.0 / double(views), double(count[k]) / double(views));
                t += b;
            }
        Log("back: a picture:%s", t.c_str());
        memset(sum, 0, sizeof sum), memset(count, 0, sizeof count), views = 0, was = __rdtsc(), at = now;
    }
};
void RunBack(const uint8_t* p, const uint8_t* end)
{
    while (p < end)
    {
        uint32_t type, bytes;
        memcpy(&type, p, 4);
        memcpy(&bytes, p + 4, 4);
        const uint8_t* d = p + 8;
        p = d + ((size_t(bytes) + 7) & ~size_t(7));
#if GT4_SPECII
        if (type != kBkPrim)
            FlushZPend(); // (uploads, CLUT loads, closes: after the waiting depth sprites)
#endif
        switch (type)
        {
        case kBkPrim:
        {
            const GsPrim& g = *reinterpret_cast<const GsPrim*>(d);
            BackTimed timed(((g.tex0 >> 20) & 0x3F) == 0x13 && ((g.prim >> 4) & 1) ? 1 : 0);
            BackPrim(g);
            break;
        }
        case kBkShape: // a primitive whose v[2].rgba is its place in the frame's shapes
        {
            BackTimed timed(2);
            GsPrim q;
            CopyFixed<sizeof q>(&q, d);
            q.v[2].rgba = uint32_t(g_building.shapes.size());
            memcpy(&g_building.shapes.emplace_back(), d + sizeof q, sizeof(native::ShapeDraw));
            BackPrim(q);
            break;
        }
        case kBkTiles:
        {
            static uint32_t begin = 0;
            GsTileSet t;
            memcpy(&t, d, sizeof t);
            if (!t.count)
                begin = uint32_t(g_building.prims.size());
            else if (begin <= g_building.prims.size())
            {
                t.begin = begin, t.end = uint32_t(g_building.prims.size());
                g_building.tileSets.push_back(t);
            }
            break;
        }
        case kBkClut:
        {
            BackTimed timed(3);
            uint64_t t0;
            memcpy(&t0, d, 8);
            g_clutVersion += hal::ClutLoad(g_mem, t0, g_clut, ClutPagesVersion); // (a version only when it changed)
            break;
        }
        case kBkTrx:
        {
            BackTimed timed(4);
            uint64_t r[4]; // BITBLTBUF, TRXPOS, TRXREG, TRXDIR
            memcpy(r, d, sizeof r);
            g_trxX = g_trxY = 0;
            g_trxLeft = uint32_t(r[2] & 0xFFF) * uint32_t((r[2] >> 32) & 0xFFF);
            if ((r[3] & 3) == 2)
                LocalCopy(r[0], r[1], r[2]);
            break;
        }
        case kBkLamp:
        {
            uint64_t r[4];
            memcpy(r, d, sizeof r);
            LampBack(r);
            break;
        }
        case kBkImage:
        {
            BackTimed timed(5);
            ImageRec h;
            memcpy(&h, d, sizeof h);
            Upload(d + sizeof h, h.qwc, h.bitbltbuf, h.trxpos, h.trxreg);
            break;
        }
        default:
        {
            BackTimed timed(6);
            BackTimed::Say();
            CloseRec c;
            memcpy(&c, d, sizeof c);
            BackClose(c.priv, GsClose(c.why), c.presentAt, int(c.pad) - 1, c.pose);
            break;
        }
        }
    }
}

DWORD WINAPI GsBackThread(void*)
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    BusyThread();
    OwnCore(1);
    GsBusyThread(2);
    Bytes chunk;
    for (;;)
    {
        if (!g_bq.queued.load(std::memory_order_relaxed))
        {
            GsBusyPause();
            {
                std::lock_guard lock(g_bq.m); // (who waits for it to be done need not wait for the watch too)
                g_bq.busy = false;
                if (g_bq.chunks.empty())
                    g_bq.idle.notify_all();
            }
            hal::WatchFor(g_bq.queued, 1);
            GsBusyResume();
        }
        {
            std::unique_lock lock(g_bq.m);
            if (chunk.capacity())
            {
                chunk.clear();
                if (g_bq.spare.size() < 64) // enough to go round a full queue: fresh ones fault their pages in
                    g_bq.spare.push_back(std::move(chunk));
                chunk = Bytes();
            }
            g_bq.busy = false;
            if (g_bq.chunks.empty())
                g_bq.idle.notify_all();
            GsBusyPause();
            g_bq.work.wait(lock, [] { return !g_bq.chunks.empty(); });
            GsBusyResume();
            chunk = std::move(g_bq.chunks.front());
            g_bq.chunks.pop_front();
            g_bq.bytes -= chunk.size();
            g_bq.queued.store(uint32_t(g_bq.bytes), std::memory_order_relaxed);
            g_bq.busy = true;
            g_bq.space.notify_all();
        }
        RunBack(chunk.data(), chunk.data() + chunk.size());
    }
}

void GsFlushFront()
{
    if (g_out.empty())
        return;
    std::unique_lock lock(g_bq.m);
    if (!g_bq.started)
    {
        g_bq.started = true;
        CloseHandle(hal::CreateGameThread(1u << 20, GsBackThread, nullptr));
    }
    if (g_bq.bytes >= kBackLimit)
    {
        GsBusyPause();
        g_bq.space.wait(lock, [] { return g_bq.bytes < kBackLimit; });
        GsBusyResume();
    }
    g_bq.bytes += g_out.size();
    g_bq.queued.store(uint32_t(g_bq.bytes), std::memory_order_release);
    g_bq.chunks.push_back(std::move(g_out));
    g_out = Bytes();
    if (!g_bq.spare.empty())
    {
        g_out = std::move(g_bq.spare.back());
        g_bq.spare.pop_back();
    }
    g_bq.work.notify_one();
}

void GsBackDrain()
{
    std::unique_lock lock(g_bq.m);
    g_bq.idle.wait(lock, [] { return g_bq.chunks.empty() && !g_bq.busy; });
}

void BackClose(const uint64_t priv[4], GsClose why, int64_t presentAt, int view, uint32_t pose)
{
    g_decode.Finish(); // (before the lock: the renderer takes its frame meanwhile)
    std::unique_lock lock(g_mutex);
    // the high frame rate loop's pictures (GsClose::Tick/Mid): while they come (within 2 VBLANKs)
    // each is a frame of its own and the VBLANK closes none; one game frame per VBLANK with a Tick
    static uint64_t vblanks = 0, lastMark = ~0ull, ticksSinceVblank = 0, mids = 0;
    if (why != GsClose::Vblank)
    {
        lastMark = vblanks;
        ticksSinceVblank += why == GsClose::Tick;
        mids += why == GsClose::Mid;
    }
    const bool marked = lastMark != ~0ull && vblanks - lastMark <= 2;
    if (why == GsClose::Vblank)
    {
        vblanks++;
        // the game-frame clock (FrameSeconds): one tick per DISPFB2 flip, or per vblank on a screen
        // that has not flipped for 8 vblanks (a static one)
        static uint64_t lastFb = 0;
        static unsigned still = 0;
        if (marked ? ticksSinceVblank != 0 : priv[2] != lastFb)
            lastFb = priv[2], still = 0, g_frameTicks++;
        else if (++still > 8)
            g_frameTicks++;
        // GT4_PROF: game frames (DISPFB2 flips, or Tick pictures) per 5 s of vblanks
        static const bool prof = getenv("GT4_PROF") != nullptr;
        static uint64_t profFb = 0, profVblanks = 0, flips = 0;
        if (prof)
        {
            profVblanks++;
            if (marked ? ticksSinceVblank != 0 : priv[2] != profFb)
                flips++, profFb = priv[2];
            if (profVblanks == 300)
            {
                Log("gameframes: %llu flips in 300 vblanks, %llu in-between pictures", flips, mids);
                profVblanks = flips = mids = 0;
            }
        }
        ticksSinceVblank = 0;
        if (marked)
            return;
    }
    g_building.pmode = priv[0];
    g_building.smode2 = priv[1];
    g_building.displayFb = priv[2];
    g_building.display = priv[3];
    g_building.number = g_frameNumber++;
    g_building.presentAt = why == GsClose::Vblank ? 0 : presentAt;
    g_building.vblankAt = why == GsClose::Vblank ? presentAt : 0;
    g_building.why = uint8_t(why);
    g_building.view = int8_t(view);
    g_building.pose = pose;
    memcpy(g_lastPriv, priv, sizeof g_lastPriv);
    if (why != GsClose::Vblank && view < 0) // (triple/VR views are not the uncapped loop's pictures)
        g_building.racePic = gt4_free_closed();
    if (view >= 0)
        ViewsClosed(view);
    FinishBuilding(lock);
}

// The frame being built goes to the renderer (g_mutex held)
void FinishBuilding(std::unique_lock<std::mutex>& lock)
{
    g_decode.Finish(); // (done already but for a readback's early close: BackClose)
    FlareKeep(g_building.prims);
    // The renderer runs at its own pace: a finished frame it has not taken yet keeps its
    // primitives (they were drawn into GS memory; dropping them loses the draw), ahead of these.
    // Four frames at most: a renderer slower than the game (a loaded machine, ~2.6M primitives a
    // second at car select) drew ever bigger merged frames ever more slowly, until a merge of
    // millions of primitives ran out of memory. Past that the GS waits, as a busy GS stalls the PS2.
    // (The high frame rate loop's two pictures a step to a 60 Hz display with vsync merge in pairs:
    // a limit of two held the GS back about every other picture, and with it the game.)
    // It waits for as long as the renderer is drawing (it took a frame in the last 10 s; none
    // running: nothing to wait for). One wait of half a second let a renderer slower than that
    // (three instances on one GPU as a race starts) fall behind for good, each merged frame
    // bigger and slower to draw, until a merge of millions of primitives ran out of memory.
    // A renderer still starting (GsRendererAlive: ~1.5 s with no shader cache) counts as drawing:
    // the boot's frames merged unheld until it took its first, 1.8M primitives in 80 frames, and
    // the doubled array ran out of the 32-bit address space (bad_alloc, 1 cold boot in 3).
    // (GT4_D3D12_DEBUG=2, GPU-based validation: one picture can take longer than that)
    static const std::chrono::seconds patience(getenv("GT4_D3D12_DEBUG") && atoi(getenv("GT4_D3D12_DEBUG")) == 2 ? 300 : 10);
    // (triple screen / VR stereo: two views' frames are never merged, or a screen would miss its
    // picture for a step: the GS waits for the renderer instead)
    static const bool mergeViews = getenv("GT4_VIEWS_MERGE") != nullptr; // (A/B)
    // (a readback's early frame merges as ever: waiting here held the readback's own wait to its 1 s
    // timeout, the game stalled; the renderer leaves that view's slot as it was: a split frame)
    const bool views = !mergeViews && g_haveDone && !g_building.sync && g_done.view != g_building.view && (g_done.view >= 0 || g_building.view >= 0);
    // The uncapped loop's extra pictures (Mid, view -1) are never merged either. Merged, a frame holds the whole
    // drawing of each, all drawn and the last one shown, and takes as many times as long to draw, so as many more
    // pile up behind it meanwhile: a race sat at three pictures in one for good (115 a second drawn, 40 shown).
    // Waiting here holds the pipeline, the loop then starts fewer (FreePipeRoom). Two steps' own pictures
    // (Tick after Tick) still merge: a PC that can't draw 60 a second keeps the race at its speed.
    static const bool mergeMids = getenv("GT4_FREE_MERGE") != nullptr; // (A/B)
    const auto mid = [](const hal::GsFrame& q) { return q.why == uint8_t(GsClose::Mid); };
    const bool mids = !mergeMids && g_haveDone && !g_building.sync && !g_done.sync && gt4_race_free() && (mid(g_done) || mid(g_building));
    // (never merged: queued, once there is room)
    // (not VR: there the headset paces the sets, and a picture's age is motion-to-photon latency)
    // (nor the one-screen loop's Mid pictures: its wait here is how it starts fewer, FreePipeRoom; queued, 870 -> 825 fps)
    if (g_readyMost && g_haveDone && views && g_doneFrames == 1 && !MultiviewVr())
    {
        if (g_ready.size() >= g_readyMost)
        {
            GsBusyPause();
            while (g_haveDone && g_ready.size() >= g_readyMost && std::chrono::steady_clock::now() - std::max(g_lastTake, g_rendererAlive) < patience)
                g_frameTaken.wait_for(lock, std::chrono::milliseconds(500), [] { return !g_haveDone || g_ready.size() < g_readyMost; });
            GsBusyResume();
        }
        if (g_haveDone && g_ready.size() < g_readyMost)
        {
            g_ready.push_back(std::move(g_done));
            g_haveDone = false;
            g_doneBehind.store(unsigned(g_ready.size()), std::memory_order_relaxed);
        }
    }
    if (g_haveDone && (g_doneFrames >= 4 || views || mids))
    {
        GsBusyPause();
        while (g_haveDone && std::chrono::steady_clock::now() - std::max(g_lastTake, g_rendererAlive) < patience)
            g_frameTaken.wait_for(lock, std::chrono::milliseconds(500), [] { return !g_haveDone; });
        GsBusyResume();
    }
    // Two pictures of an uncapped race are never merged if a short wait avoids it: the merged frame takes
    // twice as long to draw and one of the two is never seen, which was nearly every slow frame with two
    // VU1 workers (325 of 349). The renderer takes one every 4-9 ms. GT4_FREE_MERGE=1: the old way.
    static const bool mergeFree = getenv("GT4_FREE_MERGE") && atoi(getenv("GT4_FREE_MERGE")) != 0;
    if (g_haveDone && g_done.racePic && g_building.racePic && !mergeFree)
    {
        GsBusyPause();
        g_frameTaken.wait_for(lock, std::chrono::milliseconds(25), [] { return !g_haveDone; });
        GsBusyResume();
    }
    const bool merge = g_haveDone && !g_done.prims.empty();
    const unsigned frames = merge ? g_doneFrames + 1 : 1;
    // A frame the renderer has not taken hands on its readback sync, merged or not: a sync frame
    // with nothing drawn (a car thumbnail drawn the frame before its readback) was replaced here
    // unseen, its readback waited the full second, past the game's own DMA timeout, and the race
    // load hung with ch 1 and ch 2 timeouts (Speed 4 route, since 11468d2).
    if (g_haveDone && g_done.sync > g_building.sync)
        g_building.sync = g_done.sync, g_building.syncRect = g_done.syncRect;
    if (g_haveDone && g_done.lamp.w && !g_building.lamp.w)
        g_building.lamp = g_done.lamp, g_building.lampAt = std::move(g_done.lampAt);
    if (merge)
    {
        const int base = int(g_done.textures.size());
        // every GsFrame::textures index moves, the GS-addressed reads' raw indices and CLUT too
        // (missing those painted the colour-LUT tile pass from another frame's textures: black)
        for (hal::GsPrim& q : g_building.prims)
        {
            if (q.tex >= 0)
                q.tex += base;
            if (q.memIdx >= 0)
                q.memIdx += base;
            if (q.memPal >= 0)
                q.memPal += base;
            if (q.type == native::kPrimShape)
                q.v[2].rgba += uint32_t(g_done.shapes.size());
        }
        g_done.shapes.insert(g_done.shapes.end(), g_building.shapes.begin(), g_building.shapes.end());
        g_building.shapes = std::move(g_done.shapes);
        g_done.textures.insert(g_done.textures.end(), std::make_move_iterator(g_building.textures.begin()),
                               std::make_move_iterator(g_building.textures.end()));
        g_building.textures = std::move(g_done.textures);
        // (GsPrim is plain data: one copy, into room made at once; the move-iterator insert went
        // primitive by primitive, 7% of this thread in hidden races)
        std::vector<hal::GsPrim>& d = g_done.prims;
        const size_t nd = d.size(), nb = g_building.prims.size();
        if (d.capacity() < nd + nb)
            d.reserve(std::max(nd + nb, d.capacity() * 2));
        d.insert(d.end(), g_building.prims.data(), g_building.prims.data() + nb);
        for (hal::GsTileSet t : g_building.tileSets)
            t.begin += uint32_t(nd), t.end += uint32_t(nd), g_done.tileSets.push_back(t);
        g_building.tileSets = std::move(g_done.tileSets);
        g_building.prims.clear();
        if (g_primPool.size() < 3)
            g_primPool.push_back(std::move(g_building.prims));
        g_building.prims = std::move(d);
    }
    g_done = std::move(g_building);
    g_doneFrames = frames;
    g_done.merged = uint8_t(std::min(frames, 255u));
    g_haveDone = true;
    g_doneBehind.store(g_doneFrames + unsigned(g_ready.size()), std::memory_order_relaxed);
    g_frameReady.notify_one();
    const size_t prims = g_done.prims.size(), textures = g_done.textures.size(), shapes = g_done.shapes.size();
    g_building = {};
    if (!g_primPool.empty())
    {
        // the roomiest (a smaller one would be grown again, a copy of everything in it)
        size_t best = 0;
        for (size_t k = 1; k < g_primPool.size(); k++)
            if (g_primPool[k].capacity() > g_primPool[best].capacity())
                best = k;
        g_building.prims = std::move(g_primPool[best]);
        g_primPool.erase(g_primPool.begin() + ptrdiff_t(best));
    }
    if (g_building.prims.capacity() < prims + prims / 4)
        g_building.prims.reserve(prims + prims / 4); // the next frame is about as big
    g_building.textures.reserve(textures + textures / 4);
    g_building.shapes.reserve(shapes + shapes / 4);
    g_buildSerial++;
    // Over their limits the caches lose what has gone unused longest, not everything: clearing
    // them made the next frame decode and hash every texture in use again. In a race some ~2 MB
    // textures come new every frame (drawn into, then read), which filled the content cache every
    // 50 frames or so, and each clear made a late frame.
    if (g_texCache.size() > 2048)
    {
        for (auto it = g_texCache.begin(); it != g_texCache.end();)
            if (it->second.frame == ~0ull || it->second.frame + 120 < g_buildSerial)
                it = g_texCache.erase(it);
            else
                ++it;
        if (g_texCache.size() > 1536) // (all in recent use: as before)
            g_texCache.clear();
    }
    static const size_t contentMb = getenv("GT4_TEXCONTENT_MB") ? size_t(atoi(getenv("GT4_TEXCONTENT_MB"))) : 96; // (tests)
    if (g_texByContentBytes > (contentMb << 20))
    {
        const auto trimFrom = std::chrono::steady_clock::now();
        static const bool freeApart = !(getenv("GT4_TRIM_APART") && atoi(getenv("GT4_TRIM_APART")) == 0);
        std::vector<std::shared_ptr<hal::GsTexture>> gone;
        // held by nothing else (no key entry, no frame), oldest first, down to 64 MB; then the
        // oldest of the rest if that was not enough
        static std::vector<std::pair<uint64_t, uint64_t>> order; // (used, content hash)
        order.clear();
        for (const auto& [h, c] : g_texByContent)
            order.push_back({ c.used + (c.first && c.first.use_count() > 1 ? (1ull << 40) : 0), h });
        std::sort(order.begin(), order.end());
        for (const auto& [used, h] : order)
        {
            if (g_texByContentBytes <= (contentMb << 20) / 3 * 2)
                break;
            auto it = g_texByContent.find(h);
            if (it->second.first)
            {
                g_texByContentBytes -= it->second.first->pixels.size() * 4;
                if (freeApart)
                    gone.push_back(std::move(it->second.first));
            }
            g_texByContent.erase(it);
        }
        // GT4_TRIM_APART=0: freed here. The pixels (some 30 MB a trim) went back to the system under g_mutex, 2.4-3.7 ms of
        // the GS thread a trim, every second or two in a race: let go on a thread of their own (held by frames in flight,
        // they go with those instead).
        if (!gone.empty())
            std::thread([g = std::move(gone)]() mutable { g.clear(); }).detach();
        static unsigned n = 0;
        static const bool hitch = getenv("GT4_HITCH") != nullptr;
        if (++n <= 20 || (hitch && n % 50 == 0))
            Log("gs: texture content cache trimmed to %zu MB (%zu kept; %u trims, %.2f ms this one)", g_texByContentBytes >> 20, g_texByContent.size(), n,
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - trimFrom).count());
    }
}

bool GsWaitFrame(unsigned ms)
{
    std::unique_lock lock(g_mutex);
    return g_frameReady.wait_for(lock, std::chrono::milliseconds(ms), [] { return g_haveDone || !g_ready.empty(); });
}

void GsRecycle(GsFrame& done)
{
    // KeepFrame swaps in the previous frame. Its last draw and any in-between
    // pictures have been submitted, even if a newer frame is already queued.
    if (!done.shapes.empty())
        native::RetireMeshes(done.shapes.back().ticket);
    g_rendering.store(0, std::memory_order_relaxed);
    if (done.prims.capacity() == 0)
        return;
    done.prims.clear(), done.tileSets.clear();
    std::lock_guard lock(g_mutex);
    if (g_primPool.size() < 3)
        g_primPool.push_back(std::move(done.prims));
}

void GsRendererAlive()
{
    std::lock_guard lock(g_mutex);
    g_rendererAlive = std::chrono::steady_clock::now();
}

bool GsTakeFrame(GsFrame& out)
{
    std::lock_guard lock(g_mutex);
    if (!g_ready.empty()) // (older than g_done)
    {
        out = std::move(g_ready.front());
        g_ready.pop_front();
    }
    else if (g_haveDone)
    {
        out = std::move(g_done);
        g_haveDone = false;
    }
    else
        return false;
    g_doneBehind.store(unsigned(g_ready.size()) + (g_haveDone ? g_doneFrames : 0u), std::memory_order_relaxed);
    g_rendering.store(1, std::memory_order_relaxed);
    g_lastTake = std::chrono::steady_clock::now();
    g_frameTaken.notify_all();
    return true;
}

uint8_t* GsLocalMemory() { SettleAll(); return g_mem; }

uint64_t GsStats(uint64_t* prims, uint64_t* uploads)
{
    std::lock_guard lock(g_mutex);
    if (prims)
        *prims = g_primCount;
    if (uploads)
        *uploads = g_uploadCount;
    return g_frameNumber;
}
}

// GT4_TRACE_RACE=1: race probes (task 0.4), off by default. The game-side probes in
// src/game/runtime/model_render.c ask these three; nothing here changes behaviour.
extern "C" int GT4_GAME_ABI gt4_trace_race(void)
{
    static const int on = getenv("GT4_TRACE_RACE") != nullptr;
    return on;
}
// The high frame rate loop (src/game/override/startup/unit_00101400/func_001016E8.cpp):
// whether it is on (frame_interpolation in gt4.ini; GT4_HFR=0/1 for test runs), the VBLANK
// count, a picture shown, the screen's limit, the clock and the GT4_PROF stats.
extern "C" int GT4_GAME_ABI gt4_race_free(void);
extern "C" int GT4_GAME_ABI gt4_hfr_on(void)
{
    static const int forced = getenv("GT4_HFR") ? atoi(getenv("GT4_HFR")) != 0 : -1;
    return (forced >= 0 ? forced != 0 : GetSettings().frameInterpolation) && !gt4_race_free();
}
extern "C" int GT4_GAME_ABI gt4_hfr_fixed(void) // GT4_HFR_PICTURES (test runs): that many pictures every step
{
    static const int n = getenv("GT4_HFR_PICTURES") ? atoi(getenv("GT4_HFR_PICTURES")) : 0;
    return n;
}
// GT4_HFR_TEST_MISS=k (test runs): every k-th race step counts as a missed VBLANK, so the loop's
// catch-up path (a step drawn by nobody, the next one's pictures across a two-step gap) runs often
extern "C" int GT4_GAME_ABI gt4_hfr_test_miss(void)
{
    static const unsigned k = getenv("GT4_HFR_TEST_MISS") ? unsigned(atoi(getenv("GT4_HFR_TEST_MISS"))) : 0u;
    static unsigned count = 0;
    return k != 0 && ++count % k == 0;
}
// GT4_HFR_TEST_FLAT=1 (test): every picture of a race step drawn at t = 0, the same moment (a
// t-dependent glitch then goes; the step's pictures pair up as identical Mid and next Tick)
extern "C" int GT4_GAME_ABI gt4_hfr_test_flat(void)
{
    static const bool on = getenv("GT4_HFR_TEST_FLAT") != nullptr;
    return on;
}
// The renderer holds GT4_HFR_BEHIND (default 1) or more finished frames it has not taken: a later
// picture of the step would only be merged into them and drawn unseen (the GPU the limit)
extern "C" int GT4_GAME_ABI gt4_hfr_render_behind(void)
{
    static const unsigned at = getenv("GT4_HFR_BEHIND") ? unsigned(atoi(getenv("GT4_HFR_BEHIND"))) : 1u;
    return at != 0 && g_doneBehind.load(std::memory_order_relaxed) >= at;
}
// the adaptive count's limits (us a step, func_001016E8): 0-2 the render load, 3-5 the EE's time.
// 0/3 one fewer above it, 1/4 one more when the next count is predicted under it, 2/5 one more from a
// stale count under it. Render: GT4_HFR_DOWN, _UP, _UP_STALE; EE: GT4_HFR_EE_DOWN, _EE_UP, _EE_UP_STALE.
// The render limits sit above a 16.7 ms step: the render threads overlap the step, and pictures the
// renderer cannot take are dropped (gt4_hfr_render_behind); at 14.5/13/11 ms a race held 4 pictures a
// step (240 shown a second), at 18/16/14 it holds 5 (300) with no VBLANK missed.
extern "C" int GT4_GAME_ABI gt4_hfr_render_behind(void);
// before picture k of n: waits for the renderer to take the last one, up to the time k itself goes up (k/n of a
// frame past the VBLANK). 0: still not, the rest of the step's pictures are left out. (They were at once: with the
// shapes drawn natively the pictures come so fast one after another that the step ended early, 4 of 5)
extern "C" int GT4_GAME_ABI gt4_hfr_render_wait(int k, int n)
{
    const auto until = hal::LastVblankTime() + std::chrono::nanoseconds(int64_t(16683350.0 * k / (n > 0 ? n : 1)));
    while (gt4_hfr_render_behind())
    {
        if (std::chrono::steady_clock::now() >= until)
            return 0;
        YieldProcessor();
        SwitchToThread();
    }
    return 1;
}
extern "C" int GT4_GAME_ABI gt4_hfr_limit(int which)
{
    static const char* const names[6] = { "GT4_HFR_DOWN", "GT4_HFR_UP", "GT4_HFR_UP_STALE", "GT4_HFR_EE_DOWN", "GT4_HFR_EE_UP", "GT4_HFR_EE_UP_STALE" };
    static const int defaults[6] = { 18000, 16000, 14000, 14500, 13000, 11000 };
    static int limits[6] = { -1, -1, -1, -1, -1, -1 };
    if (which < 0 || which > 5)
        return 0;
    if (limits[which] < 0)
        limits[which] = getenv(names[which]) ? atoi(getenv(names[which])) : defaults[which];
    return limits[which];
}
extern "C" unsigned GT4_GAME_ABI gt4_hfr_vsyncs(void) { return unsigned(hal::VsyncCount()); }
extern "C" unsigned GT4_GAME_ABI gt4_hfr_now_us(void)
{
    return unsigned(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
// The loop's pictures a step, its VBLANK wait and the render threads' loads: every 300 steps under
// GT4_PROF (or GT4_HFR_STATS alone, without the sampler's load), else every 600 (10 s of race: a player's
// gt4.log then says what held the frame rate, the GPU or the EE and VU1)
extern "C" void gt4_hfr_load_parts(uint64_t us[5]);
extern "C" void GT4_GAME_ABI gt4_hfr_stats(int pictures, unsigned slackUs, int missed, unsigned loadUs, int steps)
{
    static const bool prof = getenv("GT4_PROF") != nullptr || getenv("GT4_HFR_STATS") != nullptr;
    static const unsigned every = prof ? 300u : 600u;
    static unsigned n = 0, n2 = 0, nMax = 0, misses = 0, low = 0, stepped = 0;
    static uint64_t slack = 0, costs = 0, fromVs = 0;
    if (n == 0)
        fromVs = hal::VsyncCount() - 1;
    n++, n2 += unsigned(pictures), nMax = std::max(nMax, unsigned(pictures)), slack += slackUs, misses += unsigned(missed), low += slackUs < 3000, costs += loadUs, stepped += unsigned(steps);
    if (n == every)
    {
        static uint64_t lastParts[5];
        uint64_t parts[5];
        gt4_hfr_load_parts(parts);
        Log("hfr: %.2f pictures a step (%.0f a second, at most %u), %u VBLANKs missed, %u simulation steps in %llu VBLANKs, VBLANK wait %.2f ms on average (%u under 3 ms), busiest render thread %.2f ms a step (VU1 %.2f, GS %.2f, GS back %.2f, GPU %.2f), %.0f shown a second",
            n2 / double(n), n2 / double(n) * 59.94, nMax, misses, stepped, (unsigned long long)(hal::VsyncCount() - fromVs), slack / double(n) / 1000.0, low, costs / double(n) / 1000.0,
            (parts[0] - lastParts[0]) / double(n) / 1000.0, (parts[1] - lastParts[1]) / double(n) / 1000.0, (parts[2] - lastParts[2]) / double(n) / 1000.0,
            (parts[3] - lastParts[3]) / double(n) / 1000.0, (parts[4] - lastParts[4]) * 59.94 / double(n));
        memcpy(lastParts, parts, sizeof parts);
        n = n2 = nMax = misses = low = stepped = 0, slack = costs = 0;
    }
}
// GT4_PROF: each change of the high frame rate loop's pictures a step, with the loads it went by
extern "C" void GT4_GAME_ABI gt4_hfr_note(int from, int to, int missed, unsigned load, float render, float ee)
{
    static const bool prof = getenv("GT4_PROF") != nullptr;
    if (prof)
        Log("hfr: %d -> %d pictures a step (%d missed, load %u us, smoothed render %.0f us, EE %.0f us)", from, to, missed, load, render, ee);
}
// the pipeline's picture timing (gt4_race_free_t)
namespace
{
std::atomic<uint64_t> g_freeQueued{0};  // Tick/Mid closes the EE has queued (EE thread)
std::atomic<uint64_t> g_freeClosed{0};  // and the GS thread has closed
std::atomic<int64_t> g_freeClosedAt{0}; // the last close's time
std::atomic<int64_t> g_freeGap{3000000};  // smoothed ns between closes, the pipeline busy
std::atomic<int64_t> g_freeIdle{3000000}; // smoothed ns from a start into an idle pipeline to its close
std::atomic<int64_t> g_freeStarts[64];  // start time by queued index (ns), negative: started idle
hal::RacePic g_racePics[64];            // by the same index (each field written once, before the next thread reads it)
double g_freePeak = 0;                  // latest close a step after its VBLANK (ns), followed
int64_t g_freePeakVb = 0, g_freeStepMax = 0;
}
// picture k of n a step: the first at the VBLANK, the others k/n of a frame (1/59.94 s) after it
static std::atomic<int64_t> g_hfrRaceAt{ 0 };
int64_t hal::HfrRaceAt() { return g_hfrRaceAt.load(std::memory_order_relaxed); }
extern "C" void GT4_GAME_ABI gt4_hfr_shown(int k, int n)
{
    g_hfrRaceAt.store(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(), std::memory_order_relaxed);
    g_freeQueued.fetch_add(1, std::memory_order_release);
    if (k == 0)
        hal::GsEndFrame(hal::GsClose::Tick);
    else
        hal::GsEndFrame(hal::GsClose::Mid, int64_t(16683350) * k / n);
}
unsigned PresenterGpuPending(); // (src/host/presenter.cpp)
extern "C" unsigned GT4_GAME_ABI gt4_hfr_display_cap(void);
// Triple screen and VR, uncapped (gt4_race_free): sets of views between the steps, as the one-screen loop's
// pictures. A set shows when its last view's frame is in: that frame closes with the next set's first pass (the
// pipeline carries a pass's world to the frame after it): when it shows is told from when the next one will start.
namespace
{
std::atomic<uint64_t> g_viewsQueued{ 0 }, g_viewsClosed{ 0 };  // views' frames
std::atomic<uint64_t> g_setsQueued{ 0 }, g_setsClosed{ 0 };    // and the ones a set is shown with
std::atomic<int64_t> g_setStarts[16];                          // when set n began (ns)
std::atomic<int64_t> g_setLate{ 4000000 };                     // set n shown after set n + 1 began, smoothed
int64_t g_setGap = 9000000, g_setFirst = 3000000;              // (the EE thread) a set's start after the one before it in the step; the first's after the VBLANK
bool g_setLast = false;                                        // this set was timed as its step's last: no other follows in it
int64_t g_setStart = 0;                                        // (the EE thread) this set's start
double g_setCost = 8e6, g_setDev = 2e6;                        // a set's EE time, smoothed, and its spread
double g_setPeak = 0;
int64_t g_setPeakVb = 0, g_setStepMax = 0;
int64_t ViewsNs() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
}
// GT4_VIEWS_LOG=1: each set's start, the moment its world is drawn at, and when it closed
static bool ViewsLog() { static const bool on = getenv("GT4_VIEWS_LOG") != nullptr; return on; }
static void ViewsQueued(int slot)
{
    g_viewsQueued.fetch_add(slot >= 0, std::memory_order_relaxed);
    g_setsQueued.fetch_add(slot >= 0 && slot == MultiviewCount() - 1, std::memory_order_relaxed);
}
void hal::ViewsClosed(int view)
{
    g_viewsClosed.fetch_add(1, std::memory_order_relaxed);
    if (view != MultiviewCount() - 1)
        return;
    const uint64_t n = g_setsClosed.fetch_add(1, std::memory_order_relaxed) + 1;
    const int64_t now = ViewsNs(), late = now - g_setStarts[(n + 1) & 15].load(std::memory_order_relaxed);
    if (ViewsLog())
        Log("viewslog: close %llu at %.3f", (unsigned long long)n, double(now) * 1e-6);
    if (late > 0 && late < 40000000)
    {
        const int64_t v = g_setLate.load(std::memory_order_relaxed);
        g_setLate.store(v + (late - v) / 16, std::memory_order_relaxed);
    }
}
extern "C" int GT4_GAME_ABI gt4_views_free(void)
{
    static const bool off = getenv("GT4_VIEWS_FREE") && atoi(getenv("GT4_VIEWS_FREE")) == 0;
    return !off && gt4_race_free() && gt4_hfr_display_cap() != 1u;
}
// a set starting now: how far back (0..1 of a step) its world is drawn (gt4_race_free_t, for sets)
extern "C" float GT4_GAME_ABI gt4_views_free_t(void)
{
    const int64_t now = ViewsNs();
    const int64_t vb = std::chrono::duration_cast<std::chrono::nanoseconds>(hal::LastVblankTime().time_since_epoch()).count();
    const int64_t next = vb + 16683350;
    const uint64_t q = g_setsQueued.load(std::memory_order_relaxed);
    if (vb != g_setPeakVb) // (the step's first)
        g_setFirst += (std::clamp<int64_t>(now - vb, 0, 12000000) - g_setFirst) / 16;
    else if (now - g_setStart < 16000000)
        g_setGap += (now - g_setStart - g_setGap) / 16;
    g_setStart = now;
    g_setStarts[(q + 2) & 15].store(now, std::memory_order_relaxed);
    // the next set's start: after this one, or where that leaves it no time before the VBLANK, after that one
    const int64_t after = now + g_setGap;
    g_setLast = after + int64_t(g_setCost + 2.0 * g_setDev) > next;
    const int64_t past = (g_setLast ? next + g_setFirst : after) + g_setLate.load(std::memory_order_relaxed) - vb;
    if (vb != g_setPeakVb)
    {
        g_setPeak = g_setStepMax > g_setPeak ? double(g_setStepMax) : g_setPeak + (double(g_setStepMax) - g_setPeak) * 0.02;
        g_setPeakVb = vb, g_setStepMax = 0;
    }
    g_setStepMax = std::max(g_setStepMax, past);
    const double shift = std::clamp(g_setPeak - 16683350.0 + 500000.0, 0.0, 33366700.0);
    const double phase = std::clamp((double(past) - shift) / 16683350.0, 0.0, 1.0);
    if (ViewsLog())
        Log("viewslog: start %llu at %.3f vb %.3f world %.3f shift %.2f gap %.2f cost %.2f dev %.2f", (unsigned long long)(q + 2), double(now) * 1e-6, double(vb) * 1e-6, (double(vb) + (phase - 1) * 16683350.0) * 1e-6,
            shift * 1e-6, double(g_setLate.load()) * 1e-6, g_setCost * 1e-6, g_setDev * 1e-6);
    return float(1.0 - phase);
}
extern "C" void GT4_GAME_ABI gt4_views_free_done(void)
{
    const double c = double(ViewsNs() - g_setStart);
    if (g_setStart && c < 5e7)
    {
        g_setDev += (std::fabs(c - g_setCost) - g_setDev) * 0.1;
        g_setCost += (c - g_setCost) * 0.1;
    }
}
// before another set: 1 when the pipeline has room for it, 0 at the next VBLANK (also when the set would not be
// done by then). VR: no more sets than the headset shows.
// (GT4_CURVE_CACHE=2, recomp_gen_7.c func_004A8CB8)
extern "C" void GT4_GAME_ABI gt4_curve_cache_said(int same) { Log("curve cache: a kept table %s", same ? "is the same" : "DIFFERS"); }
// GT4_STEP_LOG=1: how long the game's update list takes, with a race step and without (every 5 s)
extern "C" void GT4_GAME_ABI gt4_step_time(int steps, unsigned us)
{
    static const bool on = getenv("GT4_STEP_LOG") != nullptr;
    if (!on)
        return;
    static uint64_t sum[2], n[2], over[2], top[2];
    static ULONGLONG next = GetTickCount64() + 5000;
    const int k = steps != 0;
    sum[k] += us, n[k]++, over[k] += us > 3000, top[k] = std::max<uint64_t>(top[k], us);
    if (GetTickCount64() >= next)
    {
        next += 5000;
        Log("steplog: update list with a step %.2f ms on average (%llu, %llu over 3 ms, longest %.2f), without %.3f ms (%llu)", n[1] ? sum[1] / 1000.0 / n[1] : 0.0, (unsigned long long)n[1], (unsigned long long)over[1], top[1] / 1000.0,
            n[0] ? sum[0] / 1000.0 / n[0] : 0.0, (unsigned long long)n[0]);
        sum[0] = sum[1] = n[0] = n[1] = over[0] = over[1] = top[0] = top[1] = 0;
    }
}

extern "C" int GT4_GAME_ABI gt4_views_free_wait(unsigned vs)
{
    // (views on their way: two kept the old VU1 thread busy; with the shapes drawn natively it waited for work)
    static const int64_t room = getenv("GT4_VIEWS_PIPE") ? atoi(getenv("GT4_VIEWS_PIPE")) : MultiviewVr() ? 3 : 4;
    const int64_t next = std::chrono::duration_cast<std::chrono::nanoseconds>(hal::LastVblankTime().time_since_epoch()).count() + 16683350;
    const int64_t cost = int64_t(g_setCost + 2.0 * g_setDev), period = MultiviewVr() ? XrDisplayPeriodNs() * 9 / 10 : 0;
    for (;;)
    {
        if (unsigned(hal::VsyncCount()) != vs)
            return 0;
        const int64_t now = ViewsNs();
        if (g_setLast || now + cost > next)
        {
            // a set timed as followed by another, and the pipeline had no room for it in time (the GPU the limit):
            // the next ones count on that, and on a little less each step, to try again
            if (!g_setLast)
                g_setGap += (std::max(g_setGap, next - cost - g_setStart + 500000) - g_setGap) / 2;
            else
                g_setGap -= g_setGap / 64;
            while (unsigned(hal::VsyncCount()) == vs)
            {
                if (next - ViewsNs() > 2000000)
                    Sleep(1);
                else
                    SwitchToThread();
            }
            return 0;
        }
        const uint64_t q = g_viewsQueued.load(std::memory_order_relaxed), c = g_viewsClosed.load(std::memory_order_relaxed);
        const int64_t way = int64_t(q > c ? q - c : 0) + int64_t(g_doneBehind.load(std::memory_order_relaxed)) + g_rendering.load(std::memory_order_relaxed);
        // (pictures, a fence value each: a set is one a view. Less than two, as for single pictures, had the next set wait
        // until the GPU was nearly through the last: GT4_VIEWS_GPU)
        static const unsigned ahead = getenv("GT4_VIEWS_GPU") ? unsigned(atoi(getenv("GT4_VIEWS_GPU"))) : 3;
        if (way < room && PresenterGpuPending() < ahead && now - g_setStart >= period)
            return 1;
        YieldProcessor();
        SwitchToThread();
    }
}
// triple screen (src/hal/triple.h): screen `view`'s pass of the step is done. The first (after the
// VBLANK flip) closes as the step's Tick, the others as Mid pictures due at once; each frame carries
// its screen, and the renderer presents when the right screen's is in.
extern "C" void GT4_GAME_ABI gt4_triple_shown(int view, int first)
{
    g_hfrRaceAt.store(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(), std::memory_order_relaxed);
    // The 3D world a pass builds reaches the GS with the next pass (its DMA lists go out a pass
    // later), its 2D (the HUD) at once: the frame closed after pass k shows pass k - 1's world. So
    // the step's passes L, C, R close as the frames of R (the step before's, presented at the
    // VBLANK), L and C (with the HUD, drawn by the pass after the centre one). GT4_TRIPLE_LAG=0
    // tags each frame with its own pass.
    // (VR stereo likewise with two eyes; the frame carries the pose its world was drawn with)
    int slot = view;
    uint32_t pose = 0;
    MultiviewClose(view, slot, pose);
    ViewsQueued(slot);
    hal::GsEndFrame(first ? hal::GsClose::Tick : hal::GsClose::Mid, 0, slot, pose);
}
// how many pictures a step the screen can show (0: no limit, vsync off)
extern "C" unsigned GT4_GAME_ABI gt4_hfr_display_cap(void) { return PresenterPicturesPerFrame(); }

// Uncapped races (physics above 60 Hz, src/hal/phys_trace.cpp; GT4_RACE_FREE=0/1 for test runs): the
// race loop draws pictures one after another until the next VBLANK, each at the moment it will be
// shown rather than at k/n of a step, so the frame rate is whatever the PC and the screen allow, not a
// multiple of 60. frame_interpolation (gt4_hfr_on) is off then.
extern "C" int GT4_GAME_ABI gt4_phys_div_env(void);
extern "C" int GT4_GAME_ABI gt4_race_free(void)
{
    static const int forced = getenv("GT4_RACE_FREE") ? atoi(getenv("GT4_RACE_FREE")) != 0 : -1;
    return forced >= 0 ? forced : gt4_phys_div_env() > 1;
}
namespace
{
double g_freeLead = 4e6;   // ns from a picture's start to it being shown (smoothed time between pictures)
int64_t g_freeStart = 0;   // the last picture's start
double g_freeCost = 3e6, g_freeDev = 1e6; // a later picture's EE time (ns), smoothed, and its spread
bool g_freeLater = false;  // a later picture was drawn since the last step
int64_t g_freeStepAt = 0;  // when the loop last went on to its next step, and what a step takes from there to its
double g_freeStep = 5e6, g_freeStepDev = 1e6; // first picture's flip (ns), smoothed, and its spread
int64_t SteadyNs() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
}
// max_fps: no more pictures are started than the cap will show. Made at full speed, the presenter's wait let
// two or three into each shown frame, all of them drawn: a race capped at 60 was shown 8 to 31 ms apart.
// When the next may start (ns, 0: no cap); each picture, a step's first too, takes its share of the time.
// GT4_FREE_CAP=0: as before.
static int64_t g_freeCapNext = 0;
static int64_t FreeCapPeriod()
{
    static const bool off = getenv("GT4_FREE_CAP") && !atoi(getenv("GT4_FREE_CAP"));
    const unsigned cap = GetSettings().maxFps;
    return off || !cap ? 0 : 1000000000LL / int64_t(cap);
}
// a race picture starting now: how far back (t, 0..1 of a step) the world is drawn, so that when it is
// shown it is as far through the step as the screen is then past the step's VBLANK. When it is shown is
// when the GS thread closes it (the renderer takes it from there at once): the pictures ahead of it in
// the VIF/VU1/GS pipeline close one a smoothed close interval apart after the last close, and a picture
// into an idle pipeline closes its smoothed idle latency after its start. The pipeline paces the closes
// evenly however unevenly the EE starts the pictures (a race step's EE time between them), so timing
// the world by the start (the old way, GT4_FREE_START=1) moved it unevenly from picture to picture:
// Spec II's slower step left a third of a step's motion between the last picture of a step and the
// next one's first. The pictures of a step close up to most of a step after its VBLANK; the shift taken
// off (the latest of a step, past one step, followed) keeps them all inside the step's two states.
hal::RacePic hal::RacePicture(uint64_t n) { return g_racePics[n & 63]; }
extern "C" uint64_t gt4_free_closed(void)
{
    const int64_t now = SteadyNs();
    const int64_t last = g_freeClosedAt.exchange(now, std::memory_order_relaxed);
    const uint64_t n = g_freeClosed.fetch_add(1, std::memory_order_relaxed) + 1;
    static const bool flog = getenv("GT4_FREE_LOG") != nullptr;
    if (flog)
        Log("freelog: close %llu at %.3f", (unsigned long long)n, double(now) * 1e-6);
    g_racePics[n & 63].closed = now;
    const uint64_t queued = g_freeQueued.load(std::memory_order_acquire);
    if (queued < n)
        return n; // closes from before a count could match (none: both count every Tick/Mid)
    const int64_t start = g_freeStarts[n & 63].load(std::memory_order_relaxed);
    if (start < 0)
    {
        const int64_t lat = now + start;
        if (lat > 0 && lat < 30000000)
        {
            const int64_t v = g_freeIdle.load(std::memory_order_relaxed);
            g_freeIdle.store(v + (lat - v) / 16, std::memory_order_relaxed);
        }
    }
    else if (queued > n && last && now - last < 20000000) // more behind it: a busy pipeline's pace
    {
        const int64_t v = g_freeGap.load(std::memory_order_relaxed);
        g_freeGap.store(v + (now - last - v) / 16, std::memory_order_relaxed);
    }
    return n;
}
extern "C" float GT4_GAME_ABI gt4_race_free_t(void)
{
    const int64_t now = SteadyNs();
    const int64_t vb = std::chrono::duration_cast<std::chrono::nanoseconds>(hal::LastVblankTime().time_since_epoch()).count();
    if (g_freeStart && now - g_freeStart < 20000000)
        g_freeLead += (double(now - g_freeStart) - g_freeLead) * 0.1;
    g_freeStart = now;
    if (const int64_t period = FreeCapPeriod())
        g_freeCapNext = std::max(g_freeCapNext, now - period) + period; // (late ones are made up: the cap is reached)
    static const bool byStart = getenv("GT4_FREE_START") && atoi(getenv("GT4_FREE_START")) != 0;
    if (byStart)
        return float(1.0 - std::clamp((double(now - vb) + g_freeLead) / 16683350.0, 0.0, 1.0));
    const uint64_t queued = g_freeQueued.load(std::memory_order_relaxed);
    const uint64_t closed = g_freeClosed.load(std::memory_order_relaxed);
    const int64_t ahead = int64_t(std::min<uint64_t>(queued - std::min(queued, closed), 16));
    g_freeStarts[(queued + 1) & 63].store(ahead ? now : -now, std::memory_order_relaxed);
    int64_t at = now + g_freeIdle.load(std::memory_order_relaxed);
    if (ahead)
        at = std::max(at, g_freeClosedAt.load(std::memory_order_relaxed) + (ahead + 1) * g_freeGap.load(std::memory_order_relaxed));
    // the shift: a step's latest close past one step after its VBLANK, followed up at once, down slowly
    const int64_t past = at - vb;
    if (vb != g_freePeakVb)
    {
        g_freePeak = g_freeStepMax > g_freePeak ? double(g_freeStepMax) : g_freePeak + (double(g_freeStepMax) - g_freePeak) * 0.02;
        g_freePeakVb = vb, g_freeStepMax = 0;
    }
    g_freeStepMax = std::max(g_freeStepMax, past);
    const double shift = std::clamp(g_freePeak - 16683350.0 + 500000.0, 0.0, 16683350.0);
    const double phase = (double(past) - shift) / 16683350.0;
    static const bool flog = getenv("GT4_FREE_LOG") != nullptr;
    if (flog)
        Log("freelog: start %llu at %.3f vb %.3f ahead %lld close %.3f shift %.2f gap %.2f idle %.2f", (unsigned long long)(queued + 1), double(now) * 1e-6, double(vb) * 1e-6, (long long)ahead, double(at) * 1e-6, shift * 1e-6, double(g_freeGap.load()) * 1e-6, double(g_freeIdle.load()) * 1e-6);
    const double t = 1.0 - std::clamp(phase, 0.0, 1.0);
    hal::RacePic& pic = g_racePics[(queued + 1) & 63];
    pic = {}, pic.start = now, pic.world = vb - int64_t(t * 16683350.0);
    return float(t);
}
// before another picture of the step: wait while the renderer has not taken the last one (it would only
// be merged away). 0: the next VBLANK has come (the loop steps again). A picture may run on past that
// VBLANK: the next step then starts late, which nobody sees (gt4_race_free_t's shift keeps the pictures
// inside the step's two states). It must leave that step room to be done before the VBLANK after, with
// 2 ms to spare: a missed one is a catch-up step and a hitch. Else the loop waits for the VBLANK here.
// (Pictures used to have to be done by the next VBLANK: where one takes 6-8 ms, most of it waiting for the
// last one's display list, there was never room for a second, and Seattle ran at 60-70 with the EE and
// the GPU idle half the time (the light flares' test was most of that wait: LampTest above). Still worth
// 3 ms: with none the GPU stopped for 90-115 ms once in each of three New York races, why is not known,
// and in none of seven with some; 10 added 2 ms more lag and no pictures.)
// GT4_FREE_LATE=ms: at most (0: none).
static const int64_t kFreeLateMax = int64_t((getenv("GT4_FREE_LATE") ? atof(getenv("GT4_FREE_LATE")) : 3.0) * 1e6);
// pictures queued ahead of a new one in the VIF/VU1/GS pipeline: two keep VU1 busy while the EE builds
// the next; more only add latency (a race held seven, 15 ms; 16 cars 5 ms more at three) and pictures the
// renderer merges away. (Three before the EE answered VIF1 at once, kernel.cpp gt4_irq_take.)
// (GT4_FREE_AHEAD, 0: no limit)
static const int64_t kFreeAheadMax = getenv("GT4_FREE_AHEAD") ? atoi(getenv("GT4_FREE_AHEAD")) : 2;
static int64_t FreeAhead()
{
    const uint64_t q = g_freeQueued.load(std::memory_order_relaxed), c = g_freeClosed.load(std::memory_order_relaxed);
    return q > c ? int64_t(q - c) : 0;
}
// Pictures between the EE and the screen: queued in the pipeline, closed and not taken, the one the renderer
// is recording and those the GPU has not finished. With the GPU the limit (a high render scale) the
// renderer sits in its wait for a back buffer while the pipeline's pictures close into one frame: each
// shown frame then carried every picture of up to four (all drawn), and a race that held 60 fps capped
// showed 27 uncapped (scale 6). A new picture waits until fewer than GT4_FREE_PIPE (default 4) are on
// their way, or GT4_FREE_PIPE_GPU (3) while the renderer waits for the GPU: at scale 6, 77 and 95 fps; at
// scale 1 (the EE and VU1 the limit) 3 always gave up 9% (242 against 266 a second) and 4 nothing.
unsigned PresenterGpuPending(); // (src/host/presenter.cpp)
bool PresenterGpuBound();
static const int64_t kFreePipeMax = getenv("GT4_FREE_PIPE") ? atoi(getenv("GT4_FREE_PIPE")) : 4;
static const int64_t kFreePipeGpu = getenv("GT4_FREE_PIPE_GPU") ? atoi(getenv("GT4_FREE_PIPE_GPU")) : 3;
static int64_t FreeOnTheWay()
{
    return FreeAhead() + int64_t(g_doneBehind.load(std::memory_order_relaxed)) + g_rendering.load(std::memory_order_relaxed) + int64_t(PresenterGpuPending());
}
static bool FreePipeRoom()
{
    if (kFreePipeMax <= 0)
        return true;
    return FreeOnTheWay() < (PresenterGpuBound() ? std::min(kFreePipeGpu, kFreePipeMax) : kFreePipeMax);
}
extern "C" int GT4_GAME_ABI gt4_race_free_wait(unsigned vs)
{
    const auto next = hal::LastVblankTime() + std::chrono::nanoseconds(16683350);
    const auto cost = std::chrono::nanoseconds(int64_t(g_freeCost + 2.0 * g_freeDev));
    const auto late = std::chrono::nanoseconds(std::clamp(int64_t(16683350.0 - 2e6 - g_freeStep - 2.0 * g_freeStepDev), int64_t(0), kFreeLateMax));
    struct Left { int64_t& at; ~Left() { at = SteadyNs(); } } left{ g_freeStepAt };
    for (;;)
    {
        hal::KernelPoll(); // (the last picture's list stops for this thread to answer: kernel.cpp gt4_irq_take)
        if (unsigned(hal::VsyncCount()) != vs)
            return 0;
        const auto now = std::chrono::steady_clock::now();
        const int64_t period = FreeCapPeriod();
        const bool capped = period && SteadyNs() < g_freeCapNext;
        // (a cap of the step's own rate: its first picture is all there is)
        if (now + cost > next + late || period >= 16000000)
        {
            // The estimate is measured on later pictures alone: left as it is while none is drawn, one
            // hitch in such a picture (45 ms makes it over a whole step) held every race after it at one
            // picture a step. A step without one lets it back down, so the loop tries again.
            static const bool latch = getenv("GT4_FREE_TEST_LATCH") != nullptr; // (test: the old way)
            if (!g_freeLater && !latch)
                g_freeCost += (3e6 - g_freeCost) * 0.1, g_freeDev += (1e6 - g_freeDev) * 0.1;
            g_freeLater = false;
            while (unsigned(hal::VsyncCount()) == vs)
            {
                hal::KernelPoll();
                if (next - std::chrono::steady_clock::now() > std::chrono::milliseconds(2))
                    Sleep(1);
                else
                    SwitchToThread();
            }
            return 0;
        }
        const int why = gt4_hfr_render_behind() ? 0 : kFreeAheadMax > 0 && FreeAhead() >= kFreeAheadMax ? 1 : !FreePipeRoom() ? 2 : 3;
        static const bool prof = getenv("GT4_PROF") != nullptr;
        if (prof) // where the EE's time between pictures goes, every 5 s
        {
            static double wait[4] = {}, cost5 = 0;
            static int64_t from = 0;
            static unsigned n = 0;
            static double next = 5;
            const int64_t t = SteadyNs();
            static int lastWhy = 3;
            if (from && lastWhy != 3)
                wait[lastWhy] += double(t - from) * 1e-6;
            from = t, lastWhy = why;
            if (why == 3)
                n++, cost5 += g_freeCost * 1e-6;
            if (hal::GameSeconds() >= next)
            {
                next = hal::GameSeconds() + 5;
                Log("freewait: %u later pictures, EE %.2f ms each; waited for the renderer to take one %.0f ms, for the pipeline %.0f, for the GPU and screen %.0f; VIF1 stood still %.0f ms in %u stalls (over 5 s)", n, n ? cost5 / n : 0.0, wait[0], wait[1], wait[2], double(hal::g_vifStall.exchange(0)) * 1e-4, hal::g_vifStalls.exchange(0));
                n = 0, cost5 = wait[0] = wait[1] = wait[2] = 0;
            }
        }
        if (!capped && why == 3)
            return 1;
        YieldProcessor();
        SwitchToThread();
    }
}
// a race step with no high frame rate loop of ours (the Spec II build's race runs the game's own
// loop): the renderer keeps its menu in-between pictures out of the race, as for retail's loop
extern "C" void GT4_GAME_ABI gt4_race_step_mark(void) { g_hfrRaceAt.store(SteadyNs(), std::memory_order_relaxed); }
// seconds since the last race step or picture, -1 before the first (the crash log's recent events)
extern "C" double GT4_GAME_ABI gt4_race_step_ago(void)
{
    const int64_t at = g_hfrRaceAt.load(std::memory_order_relaxed);
    return at ? double(SteadyNs() - at) / 1e9 : -1;
}
// a picture done: the step's first after its flip, the others as soon as they are drawn
extern "C" void GT4_GAME_ABI gt4_race_free_shown(int first)
{
    const int64_t now = SteadyNs();
    g_hfrRaceAt.store(now, std::memory_order_relaxed);
    if (first && g_freeStepAt && now - g_freeStepAt < 50000000)
    {
        const double c = double(now - g_freeStepAt);
        g_freeStepDev += (std::fabs(c - g_freeStep) - g_freeStepDev) * 0.1;
        g_freeStep += (c - g_freeStep) * 0.1;
    }
    if (!first && g_freeStart && now - g_freeStart < 50000000)
    {
        double c = double(now - g_freeStart);
        // GT4_FREE_TEST_HITCH=n (test): the n-th later picture counts as a hitch
        static const unsigned hitchAt = getenv("GT4_FREE_TEST_HITCH") ? unsigned(atoi(getenv("GT4_FREE_TEST_HITCH"))) : 0u;
        static unsigned later = 0;
        if (hitchAt && ++later == hitchAt)
            c = 49e6;
        g_freeLater = true;
        g_freeDev += (std::fabs(c - g_freeCost) - g_freeDev) * 0.1;
        g_freeCost += (c - g_freeCost) * 0.1;
    }
    hal::RacePic& pic = g_racePics[(g_freeQueued.load(std::memory_order_relaxed) + 1) & 63];
    pic.end = now, pic.first = first != 0;
    g_freeQueued.fetch_add(1, std::memory_order_release);
    hal::GsEndFrame(first ? hal::GsClose::Tick : hal::GsClose::Mid, 0);
}
extern "C" unsigned GT4_GAME_ABI gt4_trace_frame(void)
{
    return unsigned(*reinterpret_cast<volatile uint64_t*>(&g_frameNumber));
}
extern "C" void GT4_GAME_ABI gt4_trace_logf(const char* fmt, GT4_VARARGS)
{
    char buf[512];
#if GT4_X64
    FormatPacked(buf, sizeof buf, fmt, args);
#else
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
#endif
    Log("trace: %s", buf);
}
