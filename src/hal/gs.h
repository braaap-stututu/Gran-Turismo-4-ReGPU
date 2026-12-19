// The GS back end (src/hal/gs.cpp): GS register state, vertex kicks, local-memory uploads; the
// primitives of each frame go to the D3D12 renderer (src/host/gs_renderer.cpp).
#pragma once
#include <memory>
#include "hal/gs_tex.h"
#include "native/shape.h"
#include <cstdint>
#include <vector>

namespace hal
{
void GsPacked(int reg, uint64_t lo, uint64_t hi); // a PACKED-mode GIF quadword
void GsWrite(int address, uint64_t value);        // an A+D register write (or REGLIST)
inline void GsRegisterList(int reg, uint64_t value) { GsWrite(reg, value); }
void GsReadback(uint8_t* dst, uint32_t qwc);        // local -> host (waits for the GS threads itself)
// the same from what the renderer drew there only, with these BITBLTBUF, TRXPOS, TRXREG: false if it has not all of it, or the rectangle is new
bool GsReadbackDrawnOnly(const uint64_t regs[3], uint8_t* dst, uint32_t qwc);
// The light flares' test without its wait (src/hal/gs.cpp, "LampTest"): the DMA side raises the FINISH a
// stopped VIF1 chain waits for, and the GS thread runs the readback in its place in the stream.
bool GsLampFinish();
void GsLampRecord();
double FrameSeconds();                              // game frames shown / 59.94 (see gs.cpp) transfer data (VIF1, FDR)
void GsImage(const uint8_t* data, uint32_t qwc);   // IMAGE-mode data (HWREG)

// Local -> host readbacks of rectangles the renderer draws: the renderer copies what it drew in
// each rectangle the game has read back, and later readbacks see that instead of local memory.
struct GsReadbackRect
{
    uint32_t bp, bw, psm, x, y, w, h;
    // one of GT4's small pictures of a car (results, split times, entry lists): drawn, read back once and used as a texture
    bool Car() const { return psm == 2 && ((w == 96 && h == 64) || (w == 64 && h == 32)); }
    bool Photo() const { return psm == 1 && w == 640 && h == 480; } // photo mode's captures
    // the light flares' visibility test (src/hal/gs.cpp, LampTest): read back every picture, from wherever the game's texture memory had room
    bool Lamp() const { return psm == 0 && w == 64 && h == 8; }
    bool operator==(const GsReadbackRect& o) const { return bp == o.bp && bw == o.bw && psm == o.psm && x == o.x && y == o.y && w == o.w && h == o.h; }
};
std::vector<GsReadbackRect> GsReadbackRects();                      // the rectangles read back (PSMCT32/24/16), GT4's capture ones first
void GsReadbackDrawn(const GsReadbackRect& r, std::vector<uint32_t>& px, std::vector<float>& lampAt); // w*h pixels in GS PSMCT32 form; px gets the rectangle's last buffer back (or none); lampAt: GsFrame's
void GsSyncDone(uint64_t sync); // the renderer drew GsFrame::sync's frame and handed its readbacks over

struct GsVertex
{
    float x, y;     // pixels in the frame buffer (XYOFFSET removed)
    uint32_t z;
    uint32_t rgba;
    float s, t, q;  // STQ, or UV/texture size when FST
    uint8_t fog;
};
struct GsPrim
{
    int type;          // PRIM.PRIM: 0 point, 1 line, 2 strip line, 3 triangle, 4 strip, 5 fan, 6 sprite
    uint32_t prim;     // the full PRIM register
    uint64_t tex0, tex1, clamp, alpha, test, frame, zbuf, scissor, texa;
    uint64_t fogcol;   // GS reg 0x3D
    uint64_t xyoffset; // XYOFFSET of the drawing context (the vertices already have it removed)
    GsVertex v[3];
    int count;         // vertices used: 1 point, 2 line/sprite, 3 triangle
    // for GT4_PRIMLOG, bit 0 of each: COLCLAMP (0x46) in bit 0, PABE (0x49) bit 1, FBA (0x4A+ctx) bit 2,
    // DTHE (0x45) bit 3 (whole registers made every primitive 32 bytes bigger, and it is copied twice)
    uint8_t regBits = 0;
    bool darken = false;
    uint16_t tilePage = 0; // BatchTiles, in GS pages
    // the VU1 batch that drew it (hal::GsBatch, 0: not VU1: PATH2/3) and the index of its completing
    // vertex within the batch: the same object's primitive in the next frame has the same pair
    uint64_t batch = 0;
    uint32_t vtx = 0;
    int tex = -1;      // GsFrame::textures index: the texture as local memory held it at this draw
    int fbTex = -1;    // or: the texture is a frame buffer drawn earlier, this FBP in blocks (feedback)
    // or: an 8-bit indexed texture whose indices or CLUT are in pages a frame buffer draw wrote
    // (local memory does not have them): the renderer reads those bytes from the target by GS
    // addressing. memIdxFbp/memClutFbp: the target (FBP in blocks) or -1 for local memory, then
    // memIdx/memPal: GsFrame::textures with the raw indices (in red) / the 256 CLUT colours.
    int memIdxFbp = -1, memClutFbp = -1;
    uint32_t memIdxFbw = 0, memClutFbw = 0;
    int memIdx = -1, memPal = -1;
    int pack = -1; // a texture pack's picture drawn in the texture's place (texpack.h): its number * 4 + the axes CLAMP cuts; -1 none
    bool Mem() const { return memIdxFbp >= 0 || memClutFbp >= 0; }
    uint32_t shapeIndex = 0; // only for native::kPrimShape
    struct Composite
    {
        int16_t scene = -1; // source FBP in blocks, or the destination itself
        uint8_t fix = 0, alpha = 0;
        uint32_t rgb = 0;
        bool operator==(const Composite&) const = default;
    } composite; // FoldDarken and FoldScene

    // A local copy holds BITBLTBUF, TRXPOS and TRXREG in tex0, clamp and texa.
    // FRAME identifies the destination. Keep the marker to break ordinary runs.
    enum : int { kLocalCopy = 8, kLocalCopyMark = 0x7F, kCurvePass = -3, kDeadPrim = -1 };
    enum class Op { Draw, Shape, Copy, Curves, Composite, Discard };
    bool IsLocalCopy() const { return type == kLocalCopy; }
    Op Operation() const
    {
        switch (type)
        {
        case kDeadPrim: return Op::Discard;
        case kCurvePass: return Op::Curves;
        case kLocalCopy: return Op::Copy;
        case native::kPrimShape: return Op::Shape;
        default: return darken ? Op::Composite : Op::Draw;
        }
    }
    uint32_t Destination() const { return uint32_t(frame & 0x1FF) * 32; }
    // Explicit texture inputs, including transfers with PRIM.TME clear.
    // The host can keep a depth and a colour target at the same GS address.
    bool ReadsTarget(uint32_t blocks, bool includeDepth = true) const
    {
        if (type == kDeadPrim) return false;
        if (IsLocalCopy()) return (tex0 & 0x3FFF) == blocks;
        if (memIdxFbp == int(blocks) || memClutFbp == int(blocks) ||
            (darken && composite.scene == int(blocks)))
            return true;
        return fbTex == int(blocks) && (includeDepth || ((tex0 >> 20) & 0x30) != 0x30);
    }
    void Remap(int textureBase, uint32_t shapeBase)
    {
        if (tex >= 0) tex += textureBase;
        if (memIdx >= 0) memIdx += textureBase;
        if (memPal >= 0) memPal += textureBase;
        if (type == native::kPrimShape) shapeIndex += shapeBase;
    }
    // Kick sets every field: Fill skips the zeroing value-initialisation does first
    struct Fill {};
    GsPrim() = default;
    __forceinline explicit GsPrim(Fill) {} // (a call when not inlined, its empty argument a stalled store)
};
// GT4's colour curves, tiles of one VU1 program (src/hal/gif.cpp, TilesBegin): primitives [begin, end) are all `count`
// tiles, or with `first` the first alone, the others being those seen before under the same hash
struct GsTileSet
{
    uint64_t hash = 0;
    uint32_t begin = 0, end = 0, count = 0;
    bool first = false;
};
struct GsFrame
{
    std::vector<GsPrim> prims;
    std::vector<GsTileSet> tileSets;
    std::vector<std::shared_ptr<const GsTexture>> textures;
    std::vector<native::ShapeDraw> shapes; // the native shapes among prims (type native::kPrimShape)
    uint64_t displayFb = 0;  // DISPFB2 (or DISPFB1) at the frame's end
    uint64_t display = 0;    // DISPLAY2
    uint64_t pmode = 0;
    uint64_t smode2 = 0;     // SMODE2: INT (bit 0), FFMD (bit 1)
    uint64_t number = 0;
    uint64_t sync = 0;       // not 0: closed early for a readback of what it drew (GsSyncDone once copied out)
    GsReadbackRect syncRect{}; // (that readback's)
    GsReadbackRect lamp{};     // the picture's light flare test (w 0: none): copied out for the next ones
    std::vector<float> lampAt; // and where each of its pixels' lamp was: x, y (-1e9: no lamp), its full light, 1 for the sun
    int64_t presentAt = 0;   // not 0: show it no earlier than this (steady_clock ns; the high frame rate loop's half-frame picture)
    int64_t vblankAt = 0;    // closed by a VBLANK: when that VBLANK was due (steady_clock ns)
    uint8_t why = 0;         // what closed it (GsClose)
    uint8_t merged = 1;      // game frames in it: more than one when the renderer fell behind
    int8_t view = -1;        // triple screen / VR stereo (src/hal/triple.h): the screen or eye whose race picture this is; -1 none
    uint32_t pose = 0;       // VR stereo: the eye pose snapshot it was drawn with (src/host/xr.h)
    uint64_t racePic = 0;    // an uncapped race's picture: its number (RacePicture), else 0
};

// The last complete frame (the GS back end closes a frame at each VBLANK).
void GsTiles(uint64_t hash, uint32_t count, bool first); // the front thread: count 0 before a set, then what it was
void GsTilesQuiet(bool on);                              // (registers only, no primitives)
void TilesLearned(uint64_t hash);                        // the renderer: a set it can do with the first tile alone
bool GsTakeFrame(GsFrame& out);
void GsRendererAlive(); // the renderer is starting (no frame taken yet): the GS is held back for it as for a running one
void GsRecycle(GsFrame& done); // its primitive array goes back for a later frame (capacity kept)
bool GsWaitFrame(unsigned ms); // waits until a finished frame is there to take; false on timeout
// Why a frame closes: the VBLANK (src/hal/kernel.cpp), or the high frame rate loop showing a
// picture (func_001016E8 override): Tick right after the VBLANK flip, Mid ones later in the frame
// (at afterVblankNs past the VBLANK: the presenter waits for it).
// While those come, the VBLANK closes no frame: the game says when each picture is shown.
enum class GsClose { Vblank, Tick, Mid };
void GsEndFrame(GsClose why = GsClose::Vblank, int64_t afterVblankNs = 0, int view = -1, uint32_t pose = 0); // queued to the GS thread (src/hal/gif.cpp); view: GsFrame::view
struct RacePic { int64_t start = 0, end = 0, world = 0, closed = 0; bool first = false; }; // (steady_clock ns)
RacePic RacePicture(uint64_t n); // an uncapped race's picture n: the EE's start and end, the race's moment in it (VBLANK time), its close
int64_t HfrRaceAt(); // when the race's high frame rate loop last showed a picture (steady_clock ns; 0: never)
void GsCloseFrame(const uint64_t priv[4], GsClose why, int64_t presentAt = 0, int view = -1, uint32_t pose = 0); // the GS thread's end of frame
void GifLampRecord(); // queues GsLampRecord behind what VIF1 has sent so far (src/hal/gif.cpp)
void GsDrain(); // waits until the GS thread has processed everything queued
void GsBusyPause(); // the calling render thread waits (src/hal/gif.cpp: its busy time stops)
void GsBusyResume();
void GsBusyThread(int which); // the calling thread's busy clock: 2 the GS back thread
void GsFlushFront(); // the GS thread's records so far go to the back thread (src/hal/gs.cpp)
void GsBackDrain();  // waits until the back thread has processed everything flushed
void GsShape(const uint8_t* shape); // GS thread: a native::ShapeDraw, drawn with the registers as they are
void GsBatch(uint64_t key); // GS thread: the packets that follow come from this VU1 batch (0: none)
uint8_t* GsLocalMemory(); // 4 MB, in the GS's own (swizzled) layout
uint64_t GsStats(uint64_t* prims, uint64_t* uploads);
}
