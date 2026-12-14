// Ultrawide windows (wider than 16:9): races fill the whole window. The race's 3D view is widened
// (src/hal/ultrawide.cpp: the projection's horizontal focal length scaled down, so the 640-pixel frame
// holds a wider view), the frame is shown across the whole window, and the renderer squeezes the HUD
// back into the middle 16:9 (src/host/gs_renderer.cpp). Menus and every other screen keep the 16:9
// pillarbox.
#pragma once
#include <cstdint>

// The horizontal squeeze for the window's shape: the game's own picture shape (16:9 in GT4's
// widescreen mode, 4:3 without it) over the window's, below 1 when the window is wider than 16:9
// and ultrawide is on; 1 otherwise.
float UltrawideSqueeze(uint32_t outW, uint32_t outH);
// Whether a frame the renderer is about to draw is a widened race picture: the race draw widened its
// projection in the last few pictures. squeeze: the factor it used.
bool UltrawideFrame(float& squeeze);
// The same for the picture the renderer is about to show (call it once a picture): a hitch does not end it.
bool UltrawidePicture(float& squeeze);
