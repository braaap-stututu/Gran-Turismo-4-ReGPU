// True triple screen (gt4.ini triple = true): three 16:9 screens side by side, each drawn with the
// view of its own plane from the driver's eye, not one picture stretched across them.
//
// GT4 has no culling frustum of its own: the EE culls with the composite screen matrix the race draw
// builds from the camera's projection (src/game/runtime/model_render.c, Visible). So each screen is a
// pass of its own through the game's render list (the frame loop, src/game/override/startup/
// unit_00101400/func_001016E8.cpp, as its high frame rate pictures are), with the race projection
// mapped to that screen's (gt4_triple_projection): the screen's culling, level of detail and clipping
// are its own. Each pass closes a GS frame tagged with its screen; the renderer puts each into its
// third of the window and presents once the right screen is in (src/host/gs_renderer.cpp).
// The HUD and the mirror are drawn on the centre screen only.
//
// Screen layouts (after the FM3 and PGR3 ports' triple screen):
//  - auto (triple_mode = auto): every screen alike, the vertical field of view the camera's own (or
//    triple_fov), each side screen turned by one screen's width (or triple_angle) plus triple_bezel
//    degrees.
//  - physical (triple_mode = physical): the real rig. triple_diag (inches, 16:9 screens), triple_dist
//    (eye to the centre screen, cm), triple_bezel_mm (one screen's bezel), triple_gap_mm (between two
//    frames), triple_angle_left / _right (degrees each side screen is turned in; 0: facing the eye).
#pragma once
#include <cstdint>
#include "hal/game_abi.h"

// VR stereo (src/host/xr.h) runs the same way with two views, the eyes (0 left, 1 right): each pass
// gets its eye's pose on the view (gt4_view_adjust) and its eye's field of view on the projection.

// The renderer's side
bool TripleOn();                 // gt4.ini triple
bool TripleSideScreen(int view); // a frame of the left or right screen (no HUD)
constexpr int kTripleViews = 3;  // 0 left, 1 centre, 2 right; the right one is presented
int MultiviewCount();            // the views of the newest step: 3 triple screen, 2 VR stereo, 0 none
bool MultiviewVr();              // they are VR eyes
// How much larger the pass being drawn shows things than the camera's own field of view would (the screens'
// against the camera's, vertically; 1 outside triple screen). The projection's: set before the view is.
float TripleFovRatio();
bool MultiviewGameWide();        // GT4's own widescreen option (its 2D laid out 16:9 in the 4:3 buffer)
// a pass's frame is closing (the EE thread, gt4_triple_shown): the slot its picture fills (the 3D
// world a pass builds reaches the GS with the next pass: the frame after pass k shows pass k - 1's
// world) and the pose snapshot that world was drawn with
void MultiviewClose(int view, int& slot, uint32_t& pose);
// a race pass drew the one ordinary view (a step between the views' steps, as after a stall): the frame
// that carries its world is no view's
void MultiviewMonoPass();

// The layout's in-game page (F7 while triple screen is on): open, the keyboard and controller drive it
// (the pad's bits, as ChasePageInput takes them) and the game sees nothing pressed; its changes show at
// once and are saved to gt4.ini when it shuts. Drawn by the renderer as the chase camera's page.
struct ChasePageRow;
bool TriplePageOpen();
void TriplePageToggle();
void TriplePageInput(uint16_t held, uint8_t lx, uint8_t ly);
int TriplePageRows(ChasePageRow* rows, int max, int& selected, uint32_t& version);
// The page's calibration grid (on while the page is open, unless its row turns it off): a wall ahead and
// a floor drawn through each screen's geometry, so its lines run straight across the bezels exactly
// when the layout matches the real screens.
bool TripleGridOn();
// VR stereo's F7: the race HUD adjust mode (no page: the headset shows the HUD itself moving). Up / down
// bring it nearer / push it away, left / right make it smaller / bigger, Square (F) puts both back,
// F7 / Circle / Esc saves to gt4.ini and leaves. The game sees nothing pressed meanwhile.
bool VrHudAdjustOpen();
void VrHudAdjustToggle();
void VrHudAdjustInput(uint16_t held, uint8_t lx, uint8_t ly);
// The geometry the last race pass used for each window third (0 left, 1 centre, 2 right): yaw, the
// plane's distance, the picture's left and right across it and its half height (metres, eye space x
// right, z forward). False before a race has drawn.
bool TripleSlotScreens(float out[3][5]);

extern "C" {
int gt4_triple_on(void);
// the frame loop, once a step: how many passes the race is drawn in (0: one, as the PS2)
int GT4_GAME_ABI gt4_views(void);
// the view (the matrix stack's top after the camera and look) for pass `view`: VR's eye pose on it
void GT4_GAME_ABI gt4_view_adjust(float* m, int view);
int GT4_GAME_ABI gt4_view_mirror(int view); // whether pass `view` draws the rear-view mirror
// the race projection (the matrix stack's top before the screen matrix; PS2 row vectors) mapped to
// screen `view`'s. gameWide: GT4's widescreen option (its projection is 16:9, else 4:3).
void GT4_GAME_ABI gt4_triple_projection(float* p, int view, int gameWide);
// the frame loop: screen `view`'s pass is done; first: the pass the VBLANK flipped
void GT4_GAME_ABI gt4_triple_shown(int view, int first);
}
