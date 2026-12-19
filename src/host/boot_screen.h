// The shader precompile screen and the in-game shader compile panel (src/host/boot_screen.cpp).
// Both are drawn on the CPU into RGBA8 pictures the renderer copies onto the window, so the screen
// shows before any shader exists. The art is GT4's own loading screen pieces (the GT mark and the
// slanted loading blocks, advertise/gtloading.img in GT4.VOL), read off the disc: nothing is bundled.
#pragma once
#include <cstdint>
#include <vector>

#include "hal/chase_camera.h"

// The full-window picture, w x h: title ("COMPILING SHADERS"), done of total, the time in seconds
// since the screen came up (the leading block pulses). False when w or h is 0.
bool BootScreenCompose(uint32_t w, uint32_t h, const char* title, uint32_t done, uint32_t total, const char* detail, double t, std::vector<uint8_t>& rgba);

// The panel shown over the game while pipelines are being made: its own size at this scale.
struct ShaderPanelInfo
{
    uint32_t aheadDone = 0, aheadTotal = 0; // pipelines made ahead at boot
    uint32_t drawMade = 0;                  // made while drawing (each a possible hitch)
    double drawMs = 0;                      // their time, all told
    uint32_t lastKey = 0;                   // the last one made
    double lastMs = 0;
    bool building = false;                  // still making some now
};
void ShaderPanelCompose(float scale, const ShaderPanelInfo& info, uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba);

// The toast asking for a click before the mouse takes over the menus (it was moved while the controller
// or keyboard drives them): its own size at this scale.
void MouseToastCompose(float scale, uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba);

// Reads the art off the disc (once; any thread): the first compose does it otherwise
void BootArtLoad();

// GT4_BOOT_SCREEN_PREVIEW=dir: the art and a few composed pictures as PNGs (then the game goes on)
void BootScreenPreview(const char* dir);

// The chase camera's settings page (hal/chase_camera.cpp) and the chip beside the race pause menu
// that opens it: their own sizes at this scale. The camera icon is drawn as a vector shape.
void ChaseChipCompose(float scale, uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba);
void ChasePageCompose(float scale, const ChasePageRow* rows, int n, int selected, bool active, uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba);
// the cockpit view's seat's, and its chip (hal/cockpit_seat.h)
void SeatChipCompose(float scale, uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba);
void SeatPageCompose(float scale, const ChasePageRow* rows, int n, int selected, uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba);
// the triple screen layout's page (hal/triple.h), as the chase camera's
void VrHudPageCompose(float scale, const ChasePageRow* rows, int n, int selected, uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba);
void TriplePageCompose(float scale, const ChasePageRow* rows, int n, int selected, uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba);
// the livery editor's page (host/livery.h), as the chase camera's
void LiveryPageCompose(float scale, const ChasePageRow* rows, int n, int selected, uint32_t& w, uint32_t& h, std::vector<uint8_t>& rgba);
