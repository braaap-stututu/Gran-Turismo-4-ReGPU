// The race HUD's pictures redrawn as shapes (gt4.ini sharp_hud_preview, off until the whole HUD is done): the same art, sharp at the renderer's resolution.
// The game draws its HUD as it always has, so places, colours, fades and timing are its own; the renderer asks here
// for each small picture and, for one that is known, gets it drawn kScale times larger. A picture is known by a hash
// of its texels, so any other art (another language's, a modded disc's) is simply drawn as it is.
// Each element is redrawn by hand: the chase view's digital gauge (numerals, speed panels, gear box, rev bar, shift
// lamp), the position and lap (labels, the position's box, the italic numerals other counts use too), and the timer and
// lap times (stopwatch, labels), the small lettering (hud_letters.h: five fonts of one family, for times, messages, points and
// the results), the course map (the cars' markers; every
// course has a map of its own, so the course itself is traced from the game's picture the first time it is drawn), the cockpit
// view's dials (the panel, thirteen faces, the boost dial, the odometer, the unit; their needles are the game's triangles),
// the G meter (strip, ball), the pedals (the cockpit view's arc, the chase view's frame), both views' fuel gauges (track,
// bars; the nitrous gauge is the cockpit's mirrored), the three warning lamps, the tyres (the car they are on), the
// hybrid's panel (the Prius: its bar, lamps and the monitor, whose colours the game moves), and the
// banners' lettering (FINISH, START, the count before it: one font, with the letters of every language's).
#pragma once
#include <cstdint>

#include "hal/gs_tex.h"

namespace hal
{
constexpr uint32_t kHudArtScale = 8;
constexpr uint32_t kHudLaneLong = 40; // (HudArt's `live`)
// The picture `tx` (drawn with this CLAMP) redrawn, kHudArtScale times its size (a tall one may end where the part drawn
// does), or null if it is not one of ours.
// `sprites`: whether it is drawn with sprites (text is redrawn only then). `room`: how many texels more of it to draw round each sprite. `some`: not 0: not all of it is redrawn, so use it only for text
// whose every sprite HudArtHas (which takes this number). `live`: if set, the picture holds
// no colours but where to find them in this other, small one: its red is how much of the colour (the rest is black), its green
// the column (1.0: kHudLaneLong), its blue the row (in steps of 32 / 255). For one thread (the renderer's).
const GsTexture* HudArt(const GsTexture& tx, uint64_t clamp, bool sprites, float& room, int& some, const GsTexture*& live);
// Whether the part of that lettering between these corners, in texels, is a character that is redrawn.
bool HudArtHas(int some, float u0, float v0, float u1, float v1);
}
