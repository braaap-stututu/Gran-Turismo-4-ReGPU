// The cockpit view's dashboard, for the closed cars (GT4 has nothing inside them): a steering wheel where GT4's own data
// put the car's, as large and as tilted, turning with the steering, and behind it a rev counter and a speedometer marked as
// the race's own panel marks them for the car, their needles live. Meshes and pictures are made here once a car; the
// renderer (src/host/renderer/dash.inl) draws them among GT4's own shapes, so triple screens, VR and anti-aliasing take
// them as they do the car. The wheel may be the player's own (cockpit_wheel.h). gt4.ini cockpit_dash = full, dials, wheel, off.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "hal/gs_tex.h"

namespace dash
{
struct Part
{
    uint32_t mesh = 0, index = 0; // bytes into the meshes
    uint32_t verts = 0, indices = 0;
    int picture = -1;             // Picture()'s, -1 none
    bool blend = false, cut = false, repeat = false; // its picture: see-through, cut out at half, repeated
    float at[3][4] = {};          // its space to the car's (metres; x right, y up, front at -z): a row each
    float own = 0;                // above 0: shown at this much of its own brightness, not lit
    float dark[3] = {}, key[3] = {}, fill[3] = {}, shine[3] = {}; // lit: GT4's units (255 the brightest)
};
constexpr uint32_t kBytes = 24u << 20; // room for the meshes

// The meshes (positions, texture places and normals as native::kVertexBytes has them) when they are other than `seen`
bool Meshes(std::vector<uint8_t>& out, uint32_t& seen);
std::shared_ptr<const hal::GsTexture> Picture(int n); // (null: there are no more)
// Whether this place in the car (metres) is its own steering wheel's, one of ours being drawn in its stead
bool Replacing();
bool Replaced(const float at[3]);
// What to draw this picture, for an eye at this place of the car (metres); light: 0 night .. 1 a sunny day. None: not for
// this car, or the eye is too near the wheel. turned: that space is the car's turned half round
void Parts(std::vector<Part>& out, const float eye[3], float light, bool& turned);
bool OwnFigure(); // the car the cockpit view is in is open, its driver modelled
bool Shown(); // it was, the last time it was asked for
// What of it is drawn (cockpit_dash = full, dials, off)
enum { kOff, kDials, kFull, kWheelOnly };
extern const char* const kModes[4];
int Mode();
void SetMode(int mode);
bool SettingsKey(const std::string& key, const std::string& value); // gt4.ini: true when it is ours
}
