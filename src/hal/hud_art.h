// The race HUD's pictures redrawn as shapes (gt4.ini sharp_hud): the same art, sharp at the renderer's resolution.
// The game draws its HUD as it always has, so places, colours, fades and timing are its own; the renderer asks here
// for each small picture and, for one that is known, gets it drawn kScale times larger. A picture is known by a hash
// of its texels, so any other art (another language's, a modded disc's) is simply drawn as it is.
// Each element is redrawn by hand: the chase view's digital gauge (numerals, speed panels, gear box, rev bar, shift
// lamp), and the position and lap (labels, the position's box, the italic numerals other counts use too).
#pragma once
#include <cstdint>

#include "hal/gs_tex.h"

namespace hal
{
constexpr uint32_t kHudArtScale = 8;
// The picture `tx` (drawn with this CLAMP) redrawn, kHudArtScale times its size, or null if it is not one of ours.
// `room`: how many texels more of it to draw round each sprite. For one thread (the renderer's).
const GsTexture* HudArt(const GsTexture& tx, uint64_t clamp, float& room);
}
