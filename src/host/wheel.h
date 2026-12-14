#pragma once
// A steering wheel on the PC, any brand, through DirectInput (src/host/wheel.cpp): read on a thread of
// its own and handed to GT4 as a Logitech Driving Force Pro (src/hal/iop_lgdev.cpp), whose force
// effects come back here as DirectInput effects. Separate pedals, shifters, handbrakes, button boxes
// and keyboard keys join it through wheel_bindings.ini (the launcher's Wheel tab writes it).
// GT4_WHEEL_FAKE scripts a wheel for tests.
#include <cstdint>
#include <string>
#include <vector>

struct WheelInput
{
    int16_t steer = 0;       // -32767 full left .. 32767 full right, after wheel_rotation
    uint16_t throttle = 0;   // 0 released .. 65535 floored
    uint16_t brake = 0;
    uint16_t clutch = 0;
    uint8_t hat = 8;         // the Driving Force Pro's d-pad: 0 up, 1 up-right ... 7 up-left, 8 centred
    uint32_t buttons = 0;    // lgdev's buttons word as GT4 reads a DFP's: bits 16..29 (see kDfpBit in wheel.cpp)
    float handbrake = 0.0f;  // 0..1, a bound handbrake (GT4's SIDEBRAKE function, given in the race input)
    int8_t gear = 0;         // an H-shifter's lever: 0 no gear held, -1 reverse, 1..7
};

// Opens the configured wheel (gt4.ini wheel = auto | off | part of its name) and the devices
// wheel_bindings.ini names on first use; false if there is no wheel.
bool WheelPresent();
// The latest sample (the thread polls the devices at about 500 Hz).
bool WheelRead(WheelInput& in);

// GT4's force effects, as liblgdev's 0x3C-byte descriptors (see docs/WHEELS.md): created or updated,
// started and stopped, destroyed. Applied on the wheel's thread.
void WheelEffectSet(int id, const uint8_t* desc);
void WheelEffectRun(int id, bool on);
void WheelEffectDestroy(int id);
// The settings' ffb_* changed while running: the effects are sent again
void WheelSettingsChanged();

// The wheels DirectInput lists (name, and whether it has force feedback), for the log and the launcher.
struct WheelDeviceInfo
{
    std::string name;
    std::string id; // as wheel_bindings.ini names it: vid and pid in hex, "#n" for the n-th of the same kind
    uint16_t vid = 0, pid = 0;
    bool driving = false, forceFeedback = false;
};
std::vector<WheelDeviceInfo> WheelList();

// gt4pc --wheel-probe <file> [seconds]: writes {"devices":[...]} and, given seconds, opens the wheel
// gt4.ini names and adds "axis": the one moved furthest in that time, signed the way it moved
// ("+y", "-rz"; "" if none moved a quarter of its travel). Returns 0.
int WheelProbe(const wchar_t* file, double seconds);

// gt4pc --wheel-watch: the launcher's Wheel tab. Writes JSON lines to stdout about 30 times a second
// ({"state":{...}}: every device's axes, buttons and hats) and the device list every couple of seconds
// ({"devices":[...]}), until stdout is closed. Returns 0.
int WheelWatch();
