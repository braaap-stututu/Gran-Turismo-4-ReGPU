#pragma once
// VR through OpenXR (gt4.ini vr = off | screen | stereo), after the FM3 and PGR3 ports' design.
//
//  - screen: the game's picture on a virtual screen in front of you (a quad layer).
//  - stereo: races in true stereo, head-tracked. The frame loop draws the race once per eye
//    (src/hal/triple.h's passes, two views); each eye's pass gets the headset's eye pose on GT4's view
//    matrix and the eye's own off-axis field of view on its projection (gt4_triple_projection /
//    gt4_view_adjust). The renderer draws the two eyes side by side into an image at the headset's
//    size and hands it here with the poses it was drawn at; a thread of its own submits the newest one
//    each headset frame (the runtime reprojects between the game's 60 Hz and the headset's rate).
//    Menus and replays from cameras other than the player's go on the virtual screen.
// F8 recentres. openxr_loader.dll (32-bit) beside gt4pc.exe; without it or a runtime VR stays off.
//
// GT4_VR_FAKE="yaw pitch roll x y z" (degrees, metres; test runs): stereo without a headset, eyes at
// that head pose with a 90-degree field of view, shown side by side in the window.
#include <cstdint>

struct ID3D12Resource;

void XrStart(); // after the presenter's device exists; starts the headset thread when VR is on

// A pose snapshot both eyes of a step's passes are drawn with.
struct XrEyePoses
{
    float orientation[2][4]; // x y z w, in the recentred LOCAL space (metres)
    float position[2][3];
    float fov[2][4];         // angle left, right, up, down (radians)
};

bool XrStereoActive(); // stereo frames wanted now (a session running, or GT4_VR_FAKE)
// A new snapshot for the next step's passes: its id (0 if none)
uint32_t XrTakePoses();
bool XrPoses(uint32_t id, XrEyePoses& out);
// The size each eye is drawn at (the headset's recommendation)
void XrEyeSize(uint32_t& w, uint32_t& h);

// The renderer's hand-over: the side by side pair image (2w x h, kept in RENDER_TARGET), drawn with pose
// snapshot `id`. Its drawing is only recorded by then: the headset thread sees it from XrPublish on.
void XrSubmitPair(ID3D12Resource* pair, uint32_t id);
// The flat picture for the virtual screen (16:9, RENDER_TARGET)
void XrSubmitFlat(ID3D12Resource* flat);
// The presenter, once the command list that draws them is on the queue: the images submitted since the last
// call go to the headset thread, whose copies (on the same queue) then run after that drawing.
void XrPublish();
int64_t XrDisplayPeriodNs(); // the time between the headset's pictures (0: not known, no headset)
bool XrWantsFlat(); // a session is running: the renderer copies its picture for the virtual screen
