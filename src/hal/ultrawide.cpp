// Ultrawide windows: the race's 3D view widened to the window (see ultrawide.h).
//
// GT4 draws a 640-pixel-wide frame. In its widescreen mode that frame is shown 16:9 (the 3D
// projection is squeezed 0.75 for it, and the HUD laid out for it); the port stretches the frame to
// the window. For a wider window the race draw (src/game/override/race/RaceBGMPS2_RacePS2Base/
// func_0033EAB8.cpp) hands each picture's projection here, after the camera and the chase camera
// have set it: its horizontal focal length is scaled by 16:9 over the window's shape, so the same
// 640 pixels hold the wider view (Hor+: the vertical field of view stays the game's). The projection
// is also the clip and culling frustum, so the sides are drawn and not culled.
//
// The renderer then shows such frames across the whole window and squeezes back what is drawn over
// the world (the HUD, the pause menu) by the same factor, into the middle 16:9.
#include "hal/game_abi.h"
#include "ultrawide.h"
#include "triple.h"
#include "host/sslight.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>

#include "host/log.h"
#include "host/presenter.h"
#include "host/settings.h"

namespace
{
std::atomic<int64_t> g_at{ 0 };      // when the race draw last widened a projection (steady_clock ns)
std::atomic<float> g_squeeze{ 1.0f }; // and by how much
std::atomic<int> g_gameWide{ 1 };     // GT4's widescreen option (D_006184F0), as the race draw last saw it

int64_t Now() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
}

float UltrawideSqueeze(uint32_t outW, uint32_t outH)
{
    const Settings& s = GetSettings();
    // (triple screen: each screen is a 16:9 picture of its own, src/hal/triple.h)
    if (!s.ultrawide || s.triple.on || s.aspect != AspectMode::Native || !outW || !outH)
        return 1.0f;
    const float window = float(outW) / float(outH);
    if (window <= 16.0f / 9.0f + 0.01f)
        return 1.0f;
    const float game = g_gameWide.load(std::memory_order_relaxed) ? 16.0f / 9.0f : 4.0f / 3.0f;
    return std::min(1.0f, game / window);
}

bool UltrawideFrame(float& squeeze)
{
    // a picture's frame is drawn within a few frames of its projection (the high frame rate loop
    // draws up to 4 a step); 100 ms covers a slow frame without holding a menu wide for long
    squeeze = g_squeeze.load(std::memory_order_relaxed);
    return squeeze < 1.0f && Now() - g_at.load(std::memory_order_relaxed) < 100'000'000;
}

// The renderer's question, once a shown picture. A hitch can hold a race picture back longer than the time
// above, and it was then shown 16:9 for a moment: it also counts as a race picture while no more than a few
// have been shown since the last race draw, however long that took.
bool UltrawidePicture(float& squeeze)
{
    static int64_t last = 0;
    static int pictures = 0;
    const int64_t at = g_at.load(std::memory_order_relaxed);
    pictures = at == last ? std::min(pictures + 1, 1000) : 0;
    last = at;
    return UltrawideFrame(squeeze) || (squeeze < 1.0f && at && pictures <= 6);
}

// GT4's widescreen option (gt4_wide_apply in func_004365B8's override): by the shape of the picture, not
// the memory card. GT4 starts with it off, and its 4:3 view was then stretched over a 16:9 window. On
// unless the picture is 4:3 (gt4.ini's aspect, or the window itself). GT4_GAME_WIDE=0/1: a test hook.
extern "C" int GT4_GAME_ABI gt4_game_wide(void)
{
    static const char* force = getenv("GT4_GAME_WIDE");
    if (force)
        return atoi(force) != 0;
    uint32_t ow = 0, oh = 0, x, y, w, h;
    PresenterOutputSize(ow, oh);
    const Settings& s = GetSettings();
    if (!ow || !oh)
        ow = s.width, oh = s.height; // (no window yet)
    s.PictureRect(ow, oh, x, y, w, h);
    return float(w) / float(h) >= 1.5f; // (where GT4 itself tells the two apart: func_004390D0)
}

// The race draw, once a picture: p the projection (the matrix stack's top; PS2 row vectors, so x on
// the screen is the first column: p[0], p[4], p[8], p[12]). gameWide: GT4's widescreen option
// (D_006184F0).
extern "C" void GT4_GAME_ABI gt4_wide_projection(float* p, int gameWide)
{
    MultiviewMonoPass(); // (a race pass outside the triple screen / VR views' steps)
    if (g_gameWide.exchange(gameWide ? 1 : 0, std::memory_order_relaxed) != (gameWide ? 1 : 0))
        Log("ultrawide: GT4's widescreen option %s", gameWide ? "on (16:9)" : "off (4:3)");
    uint32_t ow, oh;
    PresenterOutputSize(ow, oh);
    const float k = UltrawideSqueeze(ow, oh);
    static bool told = false;
    if (!told && k < 1.0f)
        told = true, Log("ultrawide: window %ux%u: the race's view widened, its horizontal focal length times %.4f", ow, oh, k);
    g_squeeze.store(k, std::memory_order_relaxed);
    if (k < 1.0f)
        p[0] *= k, p[4] *= k;
    SsLightCameraFromMatrix(-1, p); // (screen-space lighting: the race camera)
    if (k >= 1.0f)
        return;
    g_at.store(Now(), std::memory_order_relaxed);
}

// A width drawn into the world's own picture that the window must not widen (the bumper view's
// rear-view mirror: its rectangle and its view), by the factor of the picture being drawn. Nothing
// changes in a picture that was not widened (a split screen race after a widened one).
extern "C" void GT4_GAME_ABI gt4_wide_squeeze(float* v)
{
    float k;
    if (UltrawideFrame(k))
        *v *= k;
}
