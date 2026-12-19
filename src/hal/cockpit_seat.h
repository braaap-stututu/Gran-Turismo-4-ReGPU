// The cockpit view's seat (docs/COCKPIT.md): the eye moved from where the car's driver has theirs, the view tilted and its
// field of view changed, for every car and on top of that for one car; set on a page of its own in the race pause menu
// (drawn by the renderer as the chase camera's is). gt4.ini cockpit_*.
#pragma once
#include <cstdint>
#include <string>

// All from the car's own seat (0: GT4's data as it is)
struct SeatSettings
{
    float up = 0, ahead = 0, right = 0; // metres
    float tilt = 0;                     // degrees, up +
    float fov = 0;                      // degrees wider, vertically
};
struct ChasePageRow;

// Whether the cockpit is the view on screen (paused too)
bool SeatViewShown();
// The page: opened from the race pause menu (Select / Tab) while the cockpit is the view
bool SeatPageOpen();
bool SeatLooksBack(); // the cockpit view turned round (L1)
bool SeatWheelPage(); // and it shows the steering wheel's rows (host/cockpit_wheel.h)
void SeatMoved(float moved[3]); // right, up, ahead: how the pictures' eye is from the car's own seat, metres
void SeatPageShow();
void SeatPageInput(uint16_t held, uint8_t lx, uint8_t ly); // as ChasePageInput
int SeatPageRows(ChasePageRow* rows, int max, int& selected, uint32_t& version);

// Triple screens with their real sizes (triple_mode = physical): where in the car they stand (cockpit_screens), the seat
// moved forward or back for it. The renderer measures the windscreen: asked for (moved: right, up, ahead, how the picture's
// eye is from the car's own seat), and its answer, metres ahead of the seat's eye at eye level and at its foot (0: none)
bool SeatWantsWindscreen(float moved[3]);
void SeatWindscreen(float level, float foot);

// gt4.ini: a key's value taken (false: not one of these); the keys written (host/settings.cpp)
bool SeatKey(const std::string& key, const std::string& value);
