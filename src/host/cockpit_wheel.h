// The cockpit view's steering wheel, when it is the player's own: a picture (.png, .jpg) or a 3D model (.glb, .obj) from the
// folder steering_wheels beside the game, as large and where the player has theirs, turning with it one to one. Made for VR,
// where the real wheel and its buttons are out of sight. docs/COCKPIT.md, "Your own wheel". gt4.ini cockpit_wheel*.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "hal/gs_tex.h"

struct ChasePageRow;

namespace ownwheel
{
struct Settings
{
    std::string file;                   // in the folder; empty: the built-in one
    float size = 0;                     // across, metres; 0: as its .ini or model says, or the car's
    float ahead = 0, up = 0, right = 0; // metres from where it would be
    float tilt = 0;                     // degrees, its top towards the driver +
    bool fixed = false;                 // the same place before the driver's eyes in every car; false: where the car has its own
    bool withCar = false;               // turns as the car's front wheels do; false: as the player's wheel, if there is one
    bool open = true;                   // in open cars too, in place of their own wheel and their driver
};
Settings Get();

// The model, facing +z, its top +y, its axis through 0, its rim's radius 1
struct Vertex { float p[3], uv[2], n[3]; };
struct Piece
{
    std::vector<Vertex> vertices;
    std::vector<uint16_t> indices;
    int picture = -1;       // Model::pictures
    float color[3] = { 1, 1, 1 };
    bool blend = false, cut = false, repeat = false;
    bool flat = false;      // a picture's: shown as bright as it is
};
struct Model
{
    std::string file;
    std::vector<Piece> pieces;
    std::vector<std::shared_ptr<const hal::GsTexture>> pictures;
    float size = 0; // across, metres, where it is known
};
// The chosen one, once read (on a thread of its own); null: the built-in one
std::shared_ptr<const Model> Chosen();

// The place of a fixed one from the driver's eyes: metres ahead and below
constexpr float kAhead = 0.52f, kBelow = 0.27f;

// Its page, part of the seat's (hal/cockpit_seat.h): rows, one changed (dir -1 or 1; 0: Enter), one put back
int PageRows(ChasePageRow* rows, int max);
enum class Did { Nothing, Changed, Leave };
Did PageAdjust(int row, int dir);
bool PageRepeats(int row); // held, it goes on
Did PageReset(int row);
void PageOpens(); // the folder made and looked through

bool SettingsKey(const std::string& key, const std::string& value);
void SettingsWanted(std::vector<std::pair<std::string, std::string>>& want);
}
