#include "hal/gs.h"
#include "host/settings.h"
#include <cassert>
#include <map>
#include <utility>

// Exercise the production pass optimizer without a device.
namespace hal
{
double GameSeconds() { return 0; }
void TilesLearned(uint64_t) {}
}
struct { uint64_t number = 1; } g_r;
Settings& GetSettings() { static Settings s; return s; }
void Log(const char*, ...) {}
bool SameGrids(uint32_t, uint32_t) { return true; }
constexpr int kDeadPrim = hal::GsPrim::kDeadPrim, kCurvePass = hal::GsPrim::kCurvePass;
#include "host/renderer/passes.inl"

int main()
{
    GetSettings().profile = Profile::Enhanced;
    GetSettings().deflicker = false;
    hal::GsPrim z{};
    z.type = 6;
    z.prim = 1 << 4;
    z.frame = (0x30 << 24) | 2;
    z.tex0 = 0x30 << 20;
    z.zbuf = 1ull << 32;
    hal::GsPrim copy{};
    copy.type = hal::GsPrim::kLocalCopy;
    copy.tex0 = 64;
    copy.frame = 3;
    hal::GsFrame f;
    f.prims = {z, copy};
    DropDead(f);
    assert(f.prims[0].type == 6);
    f.prims[1].tex0 = 32;
    DropDead(f);
    assert(f.prims[0].type == kDeadPrim);
    z.memClutFbp = 64;
    assert(z.ReadsTarget(64, false));
    z.memClutFbp = -1;
    z.fbTex = 64;
    assert(z.ReadsTarget(64) && !z.ReadsTarget(64, false));

    hal::GsPrim glare{};
    glare.type = 6;
    glare.prim = 0x50;
    glare.fbTex = 96;
    glare.alpha = 0x58;
    glare.zbuf = 1ull << 32;
    glare.v[0].x = glare.v[0].y = -0.5f;
    glare.v[1].x = 639.5f;
    glare.v[1].y = 447.5f;
    auto dark = glare;
    dark.prim = 0x40;
    dark.fbTex = -1;
    dark.alpha = (127ull << 32) | 0xA9;
    dark.v[1].rgba = 0x80000000;
    auto display = glare;
    display.frame = (1 << 24) | 1;
    display.prim = 0x110;
    display.fbTex = 0;
    display.memPal = 1;
    display.v[1].y = 223.5f;
    display.v[1].s = 640;
    display.v[1].t = 448;
    f.prims = {glare, dark, copy, display};
    FoldDarken(f);
    assert(f.prims.size() == 3 && f.prims[0].composite.fix == 127);
    FoldScene(f);
    assert(f.prims[0].type == 6); // source overwritten before display
    f.prims[1].frame = 4;
    FoldScene(f);
    assert(f.prims[0].type == kDeadPrim && f.prims[2].composite.scene == 0);
    assert(f.prims[2].ReadsTarget(0) && f.prims[2].ReadsTarget(96));
}
