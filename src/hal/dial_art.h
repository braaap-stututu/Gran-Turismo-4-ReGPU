// The optional analogue gauges of the chase view (gt4.ini race_gauge, src/game/runtime/dial_hud.c): their pictures,
// drawn here at the renderer's resolution. The game draws them as it draws its own HUD, with a TEX0 whose PSM (0x3F)
// no GS format has: gs.cpp gives such a primitive one of these textures instead of one decoded from local memory.
// The lettering is the game's own, read from its textures as it draws them: the race HUD's numerals, the bumper
// view's dials and unit label (no game art is in this source).
#pragma once
#include <cstdint>
#include <memory>

#include "hal/gs_tex.h"

namespace hal
{
inline bool DialTex0(uint64_t tex0) { return ((uint32_t(tex0) >> 20) & 0x3F) == 0x3F; }
// What a dial TEX0 asks for: TBP0 = what | style << 3 | scale << 5, CBP = the red zone in 50 rpm
enum DialWhat { kDialFace, kDialLit, kDialSprites, kDialCapture };
// The picture for tex0, or null. A kDialCapture one takes `before`, the texture of the primitive drawn just before it,
// as lettering source (the style field: 0 the HUD's numerals, 1 and 2 the dials to 7000 and 9000, 3 the unit label).
std::shared_ptr<const GsTexture> DialTexture(uint64_t tex0, const std::shared_ptr<const GsTexture>& before);
}
