// The Forza-style chase camera (src/hal/chase_camera.cpp): its view, its place in the change-view
// cycle, and its in-race settings page (drawn by the renderer, src/host/boot_screen.cpp).
#pragma once
#include <cstdint>
#include <filesystem>

// Your own race cameras (cameras.ini: chase_camera.cpp has the format), after the chase views in the
// change-view cycle. Set at start-up; the file is read again whenever it changes.
void ChaseCamerasFile(const std::filesystem::path& file);

// The pad (iop_pad.cpp), while driving: Select was pressed. True when the chase camera takes the press
// (GT4's chase view on screen: the chase camera comes on instead of GT4 going on to the hood view).
// With the chase camera on, the press turns it off and goes on to the game (chase to hood).
bool ChaseSelectPressed();
// Whether the chase camera is the view (GT4's own chase view on screen under it).
bool ChaseActive();

// The settings page. Opened from the race pause menu (Select / Tab / the pad's View); while it is open
// the pad feeds it and the game sees nothing pressed.
bool ChasePageOpen();
void ChasePageShow();
// One pad report while open: the buttons held (report bits, set = pressed) and the left stick.
void ChasePageInput(uint16_t held, uint8_t lx, uint8_t ly);

// For the page's picture
struct ChasePageRow
{
    char label[40];
    char value[48];
    float fill;    // the slider's fill, 0..1; -1 for none (a switch or a button)
    bool button;
    bool check;    // a tick box: checked
    bool checked;
    int choices;   // tick boxes to pick one of (names), the one picked: choice
    int choice;
    char names[3][10];
};
// The rows, the one selected, and a number that changes whenever any of it does.
int ChasePageRows(ChasePageRow* rows, int max, int& selected, uint32_t& version);
// The chip beside the race pause menu (the page's entry): shown while the menu is up and the page shut.
bool ChaseChipShown();
