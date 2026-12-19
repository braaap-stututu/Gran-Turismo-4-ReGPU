// The controller service (dbcman/ds2u on the IOP, libdbc on the EE), natively. For now it only
// lets the EE library start: 0x80001300 function 0x80001363 reports the module version the
// library checks for ((version >> 4) == 0x31); every other call answers success and is logged
// once. A controller in port 0 is fed from the keyboard (KeyboardButtons has the key map) and an
// XInput controller (XInputPad: Xbox-style pads, the PS2 layout position for position) or a
// PlayStation one (host/ps_pad.h).
#include "hal/game_abi.h"
#include <windows.h>
#include <xinput.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "hal/iop.h"
#include "hal/gs.h"
#include "hal/kernel.h"
#include "hal/memory.h"
#include "chase_camera.h"
#include "cockpit_seat.h"
#include "triple.h"
#include "host/automation.h"
#include "host/livery.h"
#include "host/log.h"
#include "host/presenter.h"
#include "host/ps_pad.h"
#include "host/settings.h"

namespace
{
std::mutex g_mutex;
std::set<uint64_t> g_seen;

void Answer(uint32_t sid, uint32_t fno, void* recv, uint32_t rsize, uint32_t value)
{
    {
        std::lock_guard lock(g_mutex);
        if (g_seen.insert((uint64_t(sid) << 32) | fno).second)
            Log("pad: server %08X function %08X (recv %u): answering %u", sid, fno, rsize, value);
    }
    if (recv && rsize)
    {
        memset(recv, 0, rsize);
        if (rsize >= 4)
            memcpy(recv, &value, 4);
    }
}

// sockets handed out by 0x80001301, and the EE connection table registered by 0x80001304 (one int
// per socket, 1 = a controller is there; the IOP keeps it current by DMA)
uint32_t g_nextSocket = 0;
uint32_t g_connTable = 0;
uint32_t g_socketBuf[16] = {};
uint32_t g_stamp = 0;

// The keyboard as a DualShock 2: buttons active-low in the classic order (byte 0: Select, L3, R3,
// Start, Up, Right, Down, Left; byte 1: L2, R2, L1, R1, Triangle, Circle, Cross, Square), sticks
// centred. Only while one of this process's windows has focus.
// GT4_INPUT=time:button,...: presses each button for a quarter second at that many seconds after
// the pad starts, inside the process (a test aid; buttons: select l3 r3 start up right down left
// l2 r2 l1 r1 triangle circle cross square; rx- rx+ ry- ry+ lx- lx+ ly- ly+ push a stick fully that
// way). time:button*secs holds it that long instead. GT4_INPUT_CLOCK=frames counts the times in the
// game's own frames instead of vsyncs, so a host that runs the game below 60 fps (or stalls for a
// screenshot) still lands each press at the same point of play.
double ScriptNow()
{
    static const bool frames = [] { const char* c = getenv("GT4_INPUT_CLOCK"); return c && !strcmp(c, "frames"); }();
    return frames ? hal::FrameSeconds() : hal::GameSeconds(); // game frames (hal/gs.h) or vsyncs (hal/kernel.h)
}

uint32_t Scripted() // bits 0-15 buttons, 16-23 stick pushes
{
    struct Press { double at; int bit; double len; };
    static const std::vector<Press> presses = [] {
        static const char* const names[24] = { "select", "l3", "r3", "start", "up", "right", "down", "left",
                                               "l2", "r2", "l1", "r1", "triangle", "circle", "cross", "square",
                                               "rx-", "rx+", "ry-", "ry+", "lx-", "lx+", "ly-", "ly+" };
        std::vector<Press> v;
        const char* e = getenv("GT4_INPUT");
        for (const char* c = e ? e : ""; *c;)
        {
            const double at = atof(c);
            const char* colon = strchr(c, ':');
            if (!colon)
                break;
            const char* end = strchr(colon, ',');
            std::string name(colon + 1, end ? end : colon + strlen(colon));
            double len = 0.25;
            if (const size_t star = name.find('*'); star != std::string::npos)
            {
                len = atof(name.c_str() + star + 1);
                name.resize(star);
            }
            for (int b = 0; b < 24; b++)
                if (name == names[b])
                    v.push_back({ at, b, len });
            c = end ? end + 1 : "";
        }
        return v;
    }();
    const double now = ScriptNow();
    uint32_t bits = 0;
    for (const Press& p : presses)
        if (now >= p.at && now < p.at + p.len)
        {
            bits |= 1u << p.bit;
            static double logged = -1;
            if (logged != p.at)
            {
                logged = p.at;
                Log("pad: scripted press bit %d at %.2f s", p.bit, now);
            }
        }
    return bits;
}

// GT4_INPUT also takes time:#KEY (a PC key through the key maps below, held like a button): a
// letter or digit, or SPACE ENTER ESC BACK TAB SHIFT CTRL UP DOWN LEFT RIGHT. True if it is held now.
bool ScriptedKey(int vk)
{
    struct Press { double at; int vk; double len; };
    static const std::vector<Press> presses = [] {
        static const struct { const char* name; int vk; } names[] = {
            { "SPACE", VK_SPACE }, { "ENTER", VK_RETURN }, { "ESC", VK_ESCAPE }, { "BACK", VK_BACK }, { "TAB", VK_TAB },
            { "SHIFT", VK_SHIFT }, { "CTRL", VK_CONTROL }, { "UP", VK_UP }, { "DOWN", VK_DOWN }, { "LEFT", VK_LEFT },
            { "RIGHT", VK_RIGHT }, { "F7", VK_F7 }, { "F4", VK_F4 },
        };
        std::vector<Press> v;
        const char* e = getenv("GT4_INPUT");
        for (const char* c = e ? e : ""; *c;)
        {
            const double at = atof(c);
            const char* colon = strchr(c, ':');
            if (!colon)
                break;
            const char* end = strchr(colon, ',');
            std::string name(colon + 1, end ? end : colon + strlen(colon));
            c = end ? end + 1 : "";
            if (name.empty() || name[0] != '#')
                continue;
            double len = 0.25;
            if (const size_t star = name.find('*'); star != std::string::npos)
            {
                len = atof(name.c_str() + star + 1);
                name.resize(star);
            }
            name.erase(0, 1);
            int vk = 0;
            if (name.size() == 1 && ((name[0] >= 'A' && name[0] <= 'Z') || (name[0] >= '0' && name[0] <= '9')))
                vk = name[0];
            for (const auto& n : names)
                if (name == n.name)
                    vk = n.vk;
            if (vk)
                v.push_back({ at, vk, len });
        }
        return v;
    }();
    if (presses.empty())
        return false;
    const double now = ScriptNow();
    for (const Press& p : presses)
        if (p.vk == vk && now >= p.at && now < p.at + p.len)
            return true;
    return false;
}

// GT4_INPUT also takes time:@X/Y (the mouse moves to X, Y: fractions of the window's client area) and
// time:@click / time:@rclick (a left / right click of 0.1 s there), time:@down / time:@up (the left button, for drags), posted to the game window as its
// Windows mouse messages, so scripted runs drive the mouse as a real one does (hidden windows too).
void ScriptedMouse()
{
    struct Event { double at; UINT msg; float x, y; };
    static std::vector<Event> events = [] {
        std::vector<Event> v;
        const char* e = getenv("GT4_INPUT");
        for (const char* c = e ? e : ""; *c;)
        {
            const double at = atof(c);
            const char* colon = strchr(c, ':');
            if (!colon)
                break;
            const char* end = strchr(colon, ',');
            const std::string item(colon + 1, end ? end : colon + strlen(colon));
            c = end ? end + 1 : "";
            if (item.empty() || item[0] != '@')
                continue;
            if (item == "@down" || item == "@up") // (the left button pressed or let go, for drags)
                v.push_back({ at, UINT(item == "@down" ? WM_LBUTTONDOWN : WM_LBUTTONUP), -1, -1 });
            else if (item == "@click" || item == "@rclick")
            {
                const bool left = item == "@click";
                v.push_back({ at, UINT(left ? WM_LBUTTONDOWN : WM_RBUTTONDOWN), -1, -1 });
                v.push_back({ at + 0.1, UINT(left ? WM_LBUTTONUP : WM_RBUTTONUP), -1, -1 });
            }
            else if (const size_t slash = item.find('/'); slash != std::string::npos)
                v.push_back({ at, UINT(WM_MOUSEMOVE), float(atof(item.c_str() + 1)), float(atof(item.c_str() + slash + 1)) });
        }
        std::stable_sort(v.begin(), v.end(), [](const Event& a, const Event& b) { return a.at < b.at; });
        return v;
    }();
    static size_t next = 0;
    static LPARAM at = 0;
    const HWND window = HWND(PresenterWindow());
    for (; next < events.size() && window && ScriptNow() >= events[next].at; next++)
    {
        const Event& ev = events[next];
        if (ev.msg == WM_MOUSEMOVE)
        {
            RECT r{};
            GetClientRect(window, &r);
            at = MAKELPARAM(int(ev.x * float(r.right) + 0.5f), int(ev.y * float(r.bottom) + 0.5f));
        }
        const WPARAM held = ev.msg == WM_LBUTTONDOWN ? MK_LBUTTON : ev.msg == WM_RBUTTONDOWN ? MK_RBUTTON : 0;
        PostMessageW(window, ev.msg, held, at);
        Log("pad: scripted mouse %s at %.2f s", ev.msg == WM_MOUSEMOVE ? "move" : (held ? "press" : "release"), ScriptNow());
    }
}

// GT4_INPUT also takes time:text=CHARS: types the characters one per 0.15 s from that time, as
// key events with the character as the key id (as a USB keyboard's would be)
extern "C" int GT4_GAME_ABI gt4_scripted_char()
{
    if (const int autoCh = host::AutomationTakeChar())
        return autoCh;
    struct Typed { double at; int ch; };
    static std::vector<Typed> typed = [] {
        std::vector<Typed> v;
        const char* e = getenv("GT4_INPUT");
        for (const char* c = e ? e : ""; *c;)
        {
            const double at = atof(c);
            const char* colon = strchr(c, ':');
            if (!colon)
                break;
            const char* end = strchr(colon, ',');
            const std::string item(colon + 1, end ? end : colon + strlen(colon));
            if (item.rfind("text=", 0) == 0)
                for (size_t i = 5; i < item.size(); i++)
                    v.push_back({ at + 0.15 * double(i - 5), (unsigned char)item[i] });
            c = end ? end + 1 : "";
        }
        return v;
    }();
    static size_t next = 0;
    if (next >= typed.size())
        return 0;
    if (ScriptNow() < typed[next].at)
        return 0;
    Log("pad: scripted char '%c'", typed[next].ch);
    return typed[next++].ch;
}

// The mouse wheel as d-pad taps: each notch presses Up/Down (Left/Right for a horizontal wheel or
// Shift+wheel) for 3 frames and releases it for 3, so the game's menus see one step per notch.
// The menu shows a horizontal list with the focus (src/game/runtime/ui_natives.c reports it every
// frame it draws one): the wheel then steps it left/right. Lapses when no such list is drawn.
std::atomic<double> g_wheelHorizontalAt{ -1.0 };
extern "C" void GT4_GAME_ABI gt4_mouse_wheel_horizontal(int on)
{
    g_wheelHorizontalAt = on ? ScriptNow() : -1.0;
}

// The Extended Grid entry list (src/game/runtime/grid_list.c) polls each frame it is shown: the wheel's
// notches scroll it then, not the pointer.
std::atomic<double> g_listAt{ -1.0 };
std::atomic<int> g_listWheel{ 0 };
std::atomic<uint16_t> g_lastPressed{ 0 };
std::atomic<uint8_t> g_lastRightY{ 0x80 }; // the right stick's vertical (0 up, 0xFF down)
std::atomic<double> g_resultsAt{ -1.0 };
bool ListShown() { const double at = g_listAt; return at >= 0 && ScriptNow() < at + 0.25; }

uint16_t WheelButtons()
{
    static int pending[2] = {};   // [0] vertical (+ up), [1] horizontal (+ right)
    static int tapBit = -1;
    static double phaseEnd = 0;   // the press, then the release, end here
    static bool pressing = false;
    if (livery::EditorOpen()) // (the wheel sizes and turns the livery's decal then: LiveryInput)
        return 0;
    for (int axis = 0; axis < 2; axis++)
        pending[axis] = std::clamp(pending[axis] + PresenterTakeWheel(axis == 1), -8, 8); // a fast spin is not a long scroll
    const double now = ScriptNow();
    if (tapBit >= 0 && now >= phaseEnd)
    {
        if (pressing)
            pressing = false, phaseEnd = now + 3 / 59.94;
        else
            tapBit = -1;
    }
    if (tapBit < 0)
        for (int axis = 0; axis < 2; axis++)
            if (pending[axis])
            {
                const bool positive = pending[axis] > 0;
                pending[axis] += positive ? -1 : 1;
                if (axis == 0 && ListShown())
                {
                    g_listWheel += positive ? -1 : 1; // wheel up: the list up
                    continue;
                }
                const double at = g_wheelHorizontalAt;
                if (axis == 0 && at >= 0 && now < at + 0.25)
                    tapBit = positive ? 7 : 5; // a horizontal list: wheel up = left, down = right
                else
                    tapBit = axis == 0 ? (positive ? 4 : 6) : (positive ? 5 : 7); // up/down, right/left
                pressing = true, phaseEnd = now + 3 / 59.94;
                break;
            }
    return tapBit >= 0 && pressing ? uint16_t(1u << tapBit) : 0;
}

// The entry list's step this frame: -1 up, +1 down, 0 none. L1 / R1 and the right stick up / down
// (each press or push, then every 0.1 s after 0.4 s held) and the wheel's notches.
extern "C" int GT4_GAME_ABI gt4_pad_list_scroll(void)
{
    const double now = ScriptNow();
    g_listAt = now;
    static uint16_t prev = 0;
    static double nextRepeat = 0;
    uint16_t cur = g_lastPressed & ((1u << 10) | (1u << 11));
    const int ry = g_lastRightY;
    if (ry < 0x40)
        cur |= 1u << 10; // (as L1: up)
    else if (ry > 0xC0)
        cur |= 1u << 11; // (as R1: down)
    int step = 0;
    if (cur != prev)
    {
        if (cur & ~prev)
            step = (cur & ~prev & (1u << 10)) ? -1 : 1, nextRepeat = now + 0.4;
        prev = cur;
    }
    else if (cur && now >= nextRepeat)
        step = (cur & (1u << 10)) ? -1 : 1, nextRepeat = now + 0.1;
    if (!step)
    {
        const int w = g_listWheel.exchange(0);
        step = w < 0 ? -1 : w > 0 ? 1 : 0;
        if (w < -1 || w > 1)
            g_listWheel += w < 0 ? w + 1 : w - 1; // (one row a frame)
    }
    return step;
}

// The same for the Extended Grid's results table after the finish line (src/game/runtime/results_list.c),
// with the car still on the track: the game sees none of those buttons then.
extern "C" int GT4_GAME_ABI gt4_pad_results_scroll(void)
{
    g_resultsAt = ScriptNow();
    return gt4_pad_list_scroll();
}

// A Cross tap from the menu pointer's click (src/game/runtime/input_natives.c), held 3 frames.
std::atomic<double> g_crossTapFrom{ -1.0 };

// The race tells each simulation step (RaceBase__updateRace): its mode (0x0CC8: below 2 a race
// being driven, 2-3 a replay), or -1 while it stands still. The driving keys apply while steps of
// a driven race keep coming (one within the last 8 game frames); its pause menu and everything
// else get the menu keys.
std::atomic<double> g_drivenAt{ -1.0 };
extern "C" void GT4_GAME_ABI gt4_pad_race_step(int mode)
{
    static int last = -2;
    if (mode != last)
    {
        Log("pad: race step mode %d (%s keys)", mode, mode >= 0 && mode < 2 ? "driving" : "menu");
        last = mode;
    }
    if (mode >= 0 && mode < 2)
        g_drivenAt = hal::FrameSeconds();
    host::AutomationNoteRaceStepMode(mode, mode >= 0 && mode < 2);
}
bool Driving()
{
    // by game frames, not VBLANKs: a slow frame (a high render scale) is no gap in the race
    const double at = g_drivenAt;
    const bool driving = at >= 0 && hal::FrameSeconds() < at + 8 / 59.94;
    static bool was = false;
    if (driving != was)
        Log("pad: %s keys at %.2f s", driving ? "driving" : "menu", ScriptNow()), was = driving;
    return driving;
}

// GT4_BOOT_RACE=1 (or --race on the command line): straight into a race for testing. Cross every
// 3 s from 20 s, the Arcade route of the scripted test runs (title -> Arcade -> World Circuits ->
// Nurburgring and the first car: driving at 50 s), until the race's first driven step; then hands the
// pad back untouched. A card saved in GT Mode skips the title, and the same presses end in a GT Mode
// race instead (port_mc_pc: a City Courses practice at 38 s). tools/race_check.ps1 uses it.
uint16_t BootRaceButtons()
{
    static const bool on = [] {
        const char* e = getenv("GT4_BOOT_RACE");
        const bool b = (e && atoi(e) != 0) || wcsstr(GetCommandLineW(), L" --race") != nullptr;
        if (b)
            Log("pad: boot into a race (GT4_BOOT_RACE / --race)");
        return b;
    }();
    static bool done = false;
    if (!on || done)
        return 0;
    if (g_drivenAt >= 0)
    {
        done = true;
        Log("pad: boot into a race: driving at %.2f s, the pad is yours", ScriptNow());
        return 0;
    }
    const double now = ScriptNow();
    if (now < 20.0)
        return 0;
    const double phase = std::fmod(now - 20.0, 3.0);
    if (phase < 0.25)
        return uint16_t(1u << 14); // Cross
    // Up taps between the first presses: the title's Arcade Mode, the upper of its two entries (a memory
    // card can leave it on GT Mode); several, as the title takes input a moment after it shows
    return now < 30.0 && phase >= 0.6 && std::fmod(phase - 0.6, 0.6) < 0.15 ? uint16_t(1u << 4) : 0;
}

// PC controls, WASD the way PC driving games have it (the keyboard counts only while this
// process's window has focus):
// - Menus: WASD/arrows move, Enter/Space/left click confirm (Cross; where GT4 shows its menu
//   pointer the mouse moves it and left click is its own click), Esc/Backspace/right click go back
//   (Triangle: GT4's menus take Circle as a second confirm), X Circle, F Square, Q/E L1/R1, 1/2
//   L2/R2, P/Pause/middle click Start, Tab Select; the wheel steps through lists.
// - Driving (a race running, not paused): W/Up accelerate (Cross), S/Down brake (Square), A/D and
//   Left/Right steer (the left stick, full lock), Space handbrake (Circle), E/Shift shift up (R2),
//   Q/Ctrl shift down (L2), R reverse (Triangle), C look back (L1), V/Tab change view (Select),
//   Esc/P/Pause pause (Start).
// The mouse comes from the window's own messages (Windows scrolls the window under the cursor even
// when it is not focused).
struct Key { int vk; int bit; }; // bit 16: steer left, 17: steer right
const Key kMenuKeys[] = {
    { VK_TAB, 0 }, { 'P', 3 }, { VK_PAUSE, 3 },
    { VK_UP, 4 }, { 'W', 4 }, { VK_RIGHT, 5 }, { 'D', 5 }, { VK_DOWN, 6 }, { 'S', 6 }, { VK_LEFT, 7 }, { 'A', 7 },
    { '1', 8 }, { '2', 9 }, { 'Q', 10 }, { 'E', 11 }, { VK_ESCAPE, 12 }, { VK_BACK, 12 },
    { 'X', 13 }, { VK_SPACE, 14 }, { VK_RETURN, 14 }, { 'F', 15 },
};
const Key kDrivingKeys[] = {
    { 'V', 0 }, { VK_TAB, 0 }, { VK_ESCAPE, 3 }, { 'P', 3 }, { VK_PAUSE, 3 },
    { 'Q', 8 }, { VK_CONTROL, 8 }, { 'E', 9 }, { VK_SHIFT, 9 }, { 'C', 10 }, { 'R', 12 },
    { VK_SPACE, 13 }, { 'W', 14 }, { VK_UP, 14 }, { 'S', 15 }, { VK_DOWN, 15 },
    { 'A', 16 }, { VK_LEFT, 16 }, { 'D', 17 }, { VK_RIGHT, 17 },
};

// Whether one of this process's windows has focus (the keyboard and the controller count only then)
bool Focused()
{
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

// The buttons pressed (bits as the report's, set = pressed) and the keyboard's steering (-1, 0, 1).
uint16_t KeyboardButtons(int& steer)
{
    ScriptedMouse();
    uint16_t pressed = uint16_t(Scripted() | WheelButtons() | BootRaceButtons());
    const bool driving = Driving();
    const Key* map = driving ? kDrivingKeys : kMenuKeys;
    const size_t count = driving ? std::size(kDrivingKeys) : std::size(kMenuKeys);
    uint32_t keys = 0;
    const bool focused = Focused();
    for (size_t k = 0; k < count; k++)
        if ((focused && (GetAsyncKeyState(map[k].vk) & 0x8000)) || ScriptedKey(map[k].vk))
            keys |= 1u << map[k].bit;
    static uint32_t lastKeys = 0;
    if (keys & ~lastKeys)
        PresenterKeyInput(); // keyboard navigation: the menu pointer follows the focus again
    lastKeys = keys;
    steer = ((keys >> 17) & 1) - ((keys >> 16) & 1);
    pressed |= uint16_t(keys);
    if (const double from = g_crossTapFrom; from >= 0 && ScriptNow() < from + 3 / 59.94)
        pressed |= 1u << 14;
    const unsigned mouse = PresenterMouseButtons();
    if ((mouse & 1) && !PresenterGamePointerShown() && PresenterRaceMenuClick())
        pressed |= 1u << 14; // left: Cross (with the menu pointer shown it clicks what is under it)
    if (mouse & 2)
        pressed |= 1u << 12; // right: Triangle (back)
    if (mouse & 4)
        pressed |= 1u << 3;  // middle: Start
    return pressed;
}

// An XInput controller (Xbox and alike) as the DualShock 2, each button where the PS2 pad has it:
// A Cross, B Circle, X Square, Y Triangle (the face buttons by position), LB L1, RB R1, LT L2,
// RT R2 (analog: their pressure as the DualShock 2's pressure-sensitive L2/R2, the button itself
// pressed past a small deadzone), View/Back Select, Menu/Start Start, the stick
// clicks L3/R3, the d-pad, both sticks (analog, a round deadzone: gt4.ini's stick_deadzone_*, else XInput's
// recommended sizes).
// GT4's own controller options then work as on the PS2 (the right stick for throttle/brake, say).
// The first connected controller, while the game window has focus; never in hidden runs, and
// GT4_XINPUT=0 turns it off. xinput1_4.dll (Windows 8 and later) or xinput9_1_0.dll, loaded when
// first needed: no import, so a PC without either still starts.
struct XPad
{
    uint16_t buttons = 0;                           // report bits, set = pressed
    uint8_t sticks[4] = { 0x80, 0x80, 0x80, 0x80 }; // right x, right y, left x, left y (0 left/up)
    uint8_t l2 = 0, r2 = 0;                         // the triggers' pressure (0 released, 255 full)
};

// A trigger's pressure: none in a small deadzone at rest (the button is released there), past it
// the rest of the travel over 1-255, full a little before the stop. The game takes the pressures
// linearly (func_0043CF90's override), so the trigger's travel is the throttle's or the brake's.
constexpr int kTriggerRest = 8, kTriggerFull = 250;
uint8_t TriggerPressure(BYTE t)
{
    if (t <= kTriggerRest)
        return 0;
    const int span = kTriggerFull - kTriggerRest;
    return uint8_t(std::clamp(((t - kTriggerRest) * 255 + span / 2) / span, 1, 255));
}

// One stick to the DualShock's bytes: inside a round deadzone centred, past it the rest of the
// travel over the whole range. XInput's y is up-positive, the DualShock's down-positive.
void StickBytes(SHORT x, SHORT y, int deadzone, uint8_t& bx, uint8_t& by)
{
    const double fx = x, fy = -double(y), mag = std::sqrt(fx * fx + fy * fy);
    if (mag <= deadzone)
    {
        bx = by = 0x80;
        return;
    }
    const double scale = std::min((mag - deadzone) / (32767.0 - deadzone), 1.0) / mag;
    const auto byte = [](double v) { return uint8_t(std::clamp(int(std::lround(127.5 + v * 127.5)), 0, 255)); };
    bx = byte(std::clamp(fx * scale, -1.0, 1.0)), by = byte(std::clamp(fy * scale, -1.0, 1.0));
}

// A stick's deadzone: gt4.ini's (% of the travel), or with auto the controller's usual one
int StickDeadzone(float percent, int usual)
{
    return percent < 0.0f ? usual : int(std::lround(percent * 327.67f));
}

XPad FromXInput(const XINPUT_GAMEPAD& g)
{
    static const struct { WORD x; int bit; } kButtons[] = {
        { XINPUT_GAMEPAD_BACK, 0 }, { XINPUT_GAMEPAD_LEFT_THUMB, 1 }, { XINPUT_GAMEPAD_RIGHT_THUMB, 2 }, { XINPUT_GAMEPAD_START, 3 },
        { XINPUT_GAMEPAD_DPAD_UP, 4 }, { XINPUT_GAMEPAD_DPAD_RIGHT, 5 }, { XINPUT_GAMEPAD_DPAD_DOWN, 6 }, { XINPUT_GAMEPAD_DPAD_LEFT, 7 },
        { XINPUT_GAMEPAD_LEFT_SHOULDER, 10 }, { XINPUT_GAMEPAD_RIGHT_SHOULDER, 11 },
        { XINPUT_GAMEPAD_Y, 12 }, { XINPUT_GAMEPAD_B, 13 }, { XINPUT_GAMEPAD_A, 14 }, { XINPUT_GAMEPAD_X, 15 },
    };
    XPad p;
    for (const auto& b : kButtons)
        if (g.wButtons & b.x)
            p.buttons |= uint16_t(1u << b.bit);
    p.l2 = TriggerPressure(g.bLeftTrigger), p.r2 = TriggerPressure(g.bRightTrigger);
    if (p.l2)
        p.buttons |= 1u << 8; // L2
    if (p.r2)
        p.buttons |= 1u << 9; // R2
    StickBytes(g.sThumbRX, g.sThumbRY, StickDeadzone(GetSettings().stickDeadzoneRight, XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE), p.sticks[0], p.sticks[1]);
    StickBytes(g.sThumbLX, g.sThumbLY, StickDeadzone(GetSettings().stickDeadzoneLeft, XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE), p.sticks[2], p.sticks[3]);
    return p;
}

// XInput's function name (null: no library, or controllers are off: GT4_XINPUT=0, hidden test runs)
FARPROC XInputProc(const char* name)
{
    static const HMODULE lib = []() -> HMODULE {
        const char* e = getenv("GT4_XINPUT");
        if ((e && e[0] == '0') || getenv("GT4_HIDDEN"))
            return nullptr;
        for (const wchar_t* dll : { L"xinput1_4.dll", L"xinput9_1_0.dll" })
            if (HMODULE m = LoadLibraryW(dll))
                return m;
        Log("pad: no XInput library; controllers are not read");
        return nullptr;
    }();
    return lib ? GetProcAddress(lib, name) : nullptr;
}

int g_xuser = -1; // the controller slot in use (XInputPad)

// The controller's state now; false when there is none (or it does not count: see above)
bool XInputPad(XPad& out)
{
    using GetState = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
    static const GetState get = [] { return reinterpret_cast<GetState>(XInputProc("XInputGetState")); }();
    if (!get)
        return false;
    // the slot in use is read every poll; empty slots are slow to ask, so they are looked
    // through every 2 s until a controller turns up
    int& user = g_xuser;
    static ULONGLONG nextScan = 0;
    XINPUT_STATE st{};
    if (user >= 0 && get(DWORD(user), &st) != ERROR_SUCCESS)
    {
        Log("pad: XInput controller %d disconnected", user);
        user = -1;
    }
    if (user < 0)
    {
        const ULONGLONG now = GetTickCount64();
        if (now < nextScan)
            return false;
        nextScan = now + 2000;
        for (DWORD i = 0; i < XUSER_MAX_COUNT && user < 0; i++)
            if (get(i, &st) == ERROR_SUCCESS)
            {
                user = int(i);
                Log("pad: XInput controller %d connected", user);
            }
        if (user < 0)
            return false;
    }
    out = FromXInput(st.Gamepad);
    return true;
}

// A DualShock 4 or DualSense (host/ps_pad.h), each button where the PS2 pad has it, with the triggers as
// above. Its sticks rest closer to their middle than XInput's deadzones allow for: a tenth of the travel.
constexpr int kPsDeadzone = 3277;
bool PsPad(XPad& out)
{
    PsPadInput in;
    if (!PsPadRead(in))
        return false;
    XPad p;
    p.buttons = uint16_t(in.buttons & ~0x300);
    p.l2 = TriggerPressure(in.l2), p.r2 = TriggerPressure(in.r2);
    if (p.l2)
        p.buttons |= 1u << 8;
    if (p.r2)
        p.buttons |= 1u << 9;
    const auto axis = [](uint8_t b) { return SHORT((int(b) - 128) * 32767 / (b < 128 ? 128 : 127)); };
    StickBytes(axis(in.rx), SHORT(-axis(in.ry)), StickDeadzone(GetSettings().stickDeadzoneRight, kPsDeadzone), p.sticks[0], p.sticks[1]);
    StickBytes(axis(in.lx), SHORT(-axis(in.ly)), StickDeadzone(GetSettings().stickDeadzoneLeft, kPsDeadzone), p.sticks[2], p.sticks[3]);
    static const bool logged = getenv("GT4_PSPAD_LOG") != nullptr; // test runs
    static uint8_t last[4] = {};
    if (logged && memcmp(last, p.sticks, 4))
    {
        memcpy(last, p.sticks, 4);
        Log("pad: sticks left %d,%d -> %d,%d, right %d,%d -> %d,%d", in.lx, in.ly, p.sticks[2], p.sticks[3], in.rx, in.ry, p.sticks[0], p.sticks[1]);
    }
    out = p;
    return true;
}

// The controller that counts: the only one there is, else the one last used (the other takes over while
// this one is let go). Never both at once: a program such as Steam or DS4Windows gives a PlayStation
// controller as an XInput one as well.
enum class Source { None, X, Ps };
Source g_source = Source::None;
bool AnyPad(XPad& out)
{
    XPad x, ps;
    const bool hasX = XInputPad(x), hasPs = PsPad(ps);
    const auto used = [](const XPad& p) {
        return p.buttons || std::any_of(std::begin(p.sticks), std::end(p.sticks), [](uint8_t s) { return s < 0x60 || s > 0xA0; });
    };
    if (!hasX || !hasPs)
        g_source = hasX ? Source::X : hasPs ? Source::Ps : Source::None;
    else if (g_source == Source::None)
        g_source = Source::X;
    else if (g_source == Source::X ? !used(x) && used(ps) : !used(ps) && used(x))
        g_source = g_source == Source::X ? Source::Ps : Source::X;
    if (g_source == Source::None)
        return false;
    out = g_source == Source::X ? x : ps;
    return true;
}

// Rumble: the DualShock 2's motors as GT4 sets them (func_0043D520's override, which leaves them off when
// the Options' Vibration is): the small one on or off, the big one 0-255. On the controller the big one
// is the left (low) motor, the small one the right; the big one's values are mostly low (11-37 on grass,
// a DualShock 2 motor barely turns below about 64), so they go through a square root. They stop when
// the game stops setting them (menus that never do), the window loses focus, or the game ends.
std::atomic<uint32_t> g_rumble{ 0 };   // Vibration on << 16 | small << 8 | big
std::atomic<ULONGLONG> g_rumbleAt{ 0 }; // when it was set
void Rumble(int user, WORD left, WORD right)
{
    using SetState = DWORD(WINAPI*)(DWORD, XINPUT_VIBRATION*);
    static const SetState set = [] { return reinterpret_cast<SetState>(XInputProc("XInputSetState")); }();
    static int lastUser = -1;
    static WORD lastLeft = 0, lastRight = 0;
    if (!set || user < 0 || (user == lastUser && left == lastLeft && right == lastRight))
        return;
    XINPUT_VIBRATION v{ left, right };
    if (set(DWORD(user), &v) == ERROR_SUCCESS)
        lastUser = user, lastLeft = left, lastRight = right;
}

// A DualSense's triggers in a race (gt4_pad_feel): on the triggers GT4's controller set-up gives the brake
// and the throttle, while the car is driven, with GT4's Vibration on and trigger_effects not off.
std::atomic<uint32_t> g_triggerUse{ 0 };                                   // what L2 and R2 do (GT4's function ids): L2 << 8 | R2
std::atomic<float> g_feelSpeed{ 0 }, g_feelAbs{ 0 }, g_feelTraction{ 0 };
std::atomic<ULONGLONG> g_feelAt{ 0 };
void UpdateTriggers(bool on)
{
    if (!on || !GetSettings().triggerEffects || GetTickCount64() - g_feelAt.load() >= 200)
        return PsPadDriveStop();
    const uint32_t use = g_triggerUse;
    const int l2 = int(use >> 8 & 0xFF), r2 = int(use & 0xFF);
    const auto side = [&](int id) { return l2 == id ? 0 : r2 == id ? 1 : -1; };
    PsPadDrive({ g_feelSpeed, g_feelAbs, g_feelTraction }, side(5), side(4)); // (ids: func_0043CF90's override)
}
void UpdateRumble(bool padIn)
{
    const uint32_t m = g_rumble.load();
    const bool live = padIn && GetTickCount64() - g_rumbleAt.load() < 200;
    const int big = live ? int(m & 0xFF) : 0, small = live ? int(m >> 8 & 0xFF) : 0;
    const double left = big ? std::sqrt(big / 255.0) : 0.0;
    const bool ps = g_source == Source::Ps;
    Rumble(g_xuser, WORD(ps ? 0 : std::lround(65535.0 * left)), WORD(small && !ps ? 0xC000 : 0));
    PsPadRumble(uint8_t(ps ? std::lround(255.0 * left) : 0), small && ps ? 0xC0 : 0);
    UpdateTriggers(live && ps && (m >> 16 & 1));
}
struct RumbleOff
{
    ~RumbleOff() { Rumble(g_xuser, 0, 0); }
} g_rumbleOff;

// func_0043CF90's override: whether pressures count linearly over their whole range (1, the
// default: PC triggers) or as on the PS2, full at a fifth to a third of it (GT4_PS2_PRESSURE=1)
extern "C" int GT4_GAME_ABI gt4_pad_pressure_linear(void)
{
    static const int linear = [] {
        const char* e = getenv("GT4_PS2_PRESSURE");
        return e && e[0] == '1' ? 0 : 1;
    }();
    return linear;
}

// The race camera's look (the race override of func_0033EAB8 turns the view with it, as GT3 and
// Forza do): port 0's right stick as the report has it (the controller's, or a scripted push), or
// while driving the keys J/L (left/right) and I/K (ahead/behind). While driving, the right stick
// is then taken off the report, so GT4's right-stick throttle/brake option does not brake when
// you look back; look_camera = false in gt4.ini gives it back to the game.
extern "C" int gt4_look_camera(void); // host/settings.cpp
std::atomic<uint32_t> g_look{ 0 }; // x and y in 1/32767 (int16 each), y towards the player
std::atomic<unsigned> g_lookClicks{ 0 }; // port 0's right stick, clicked in (R3) this many times
extern "C" unsigned gt4_pad_look_clicks(void)
{
    return g_lookClicks.load(std::memory_order_relaxed);
}
void NoteLook(uint8_t rx, uint8_t ry)
{
    const auto axis = [](uint8_t b) { return b == 0x80 ? 0.0 : std::clamp((double(b) - 127.5) / 127.5, -1.0, 1.0); };
    double x = axis(rx), y = axis(ry);
    if (Driving())
    {
        const bool focused = Focused();
        const auto down = [&](int vk) { return (focused && (GetAsyncKeyState(vk) & 0x8000)) || ScriptedKey(vk); };
        const int kx = int(down('L')) - int(down('J')), ky = int(down('K')) - int(down('I'));
        if (kx || ky)
            x = kx, y = ky;
    }
    const auto q = [](double v) { return uint32_t(uint16_t(int16_t(std::lround(v * 32767.0)))); };
    g_look.store(q(x) | (q(y) << 16), std::memory_order_relaxed);
}

// The look as NoteLook last saw it, -1..1 each (x right, y towards the player)
extern "C" void gt4_pad_look(float* x, float* y)
{
    const uint32_t v = g_look.load(std::memory_order_relaxed);
    *x = float(int16_t(uint16_t(v))) / 32767.0f;
    *y = float(int16_t(uint16_t(v >> 16))) / 32767.0f;
}

// The chase camera (chase_camera.cpp): Select while driving with GT4's chase view up turns it on (the
// game does not see that press); Select in the race pause menu opens its settings page, which then
// takes the pad (the game sees nothing pressed until every button is let go after it shuts).
// True while the report is emptied.
bool ChaseInput(uint16_t& pressed, uint8_t sticks[4])
{
    static bool selectHeld = false, swallowSelect = false, swallowAll = false;
    const bool select = pressed & 1;
    bool empty = false;
    if (ChasePageOpen())
    {
        ChasePageInput(pressed, sticks[2], sticks[3]);
        swallowAll = true, empty = true;
    }
    else if (SeatPageOpen()) // (the cockpit view's: cockpit_seat.h)
    {
        SeatPageInput(pressed, sticks[2], sticks[3]);
        swallowAll = true, empty = true;
    }
    else if (swallowAll)
    {
        if (pressed)
            empty = true;
        else
            swallowAll = false;
    }
    else
    {
        if (select && !selectHeld)
        {
            if (Driving())
                swallowSelect = ChaseSelectPressed();
            else if (PresenterRaceMenuUp())
                SeatViewShown() ? SeatPageShow() : ChasePageShow(), swallowAll = true, empty = true;
        }
        if (swallowSelect)
            pressed &= uint16_t(~1u);
    }
    selectHeld = select;
    if (!select)
        swallowSelect = false;
    if (empty)
        pressed = 0, sticks[0] = sticks[1] = sticks[2] = sticks[3] = 0x80;
    return empty;
}

// The triple screen layout's page (triple.h): F7 while triple screen is on opens and shuts it; open, it
// takes the keyboard (arrows / WASD move, Enter / Space pick, F undoes a row, Esc / Backspace shut) and the
// controller, and the game sees nothing pressed (nor after it shuts, until every button is let go).
// True while the report is emptied.
bool TripleInput(uint16_t& pressed, uint8_t sticks[4], uint16_t padButtons)
{
    static bool f7Held = false, swallow = false;
    const bool focused = Focused();
    const auto key = [&](int vk) { return (focused && (GetAsyncKeyState(vk) & 0x8000)) || ScriptedKey(vk); };
    const bool f7 = key(VK_F7);
    if (f7 && !f7Held && TripleOn())
        TriplePageToggle();
    else if (f7 && !f7Held && (MultiviewVr() || VrHudAdjustOpen()))
        VrHudAdjustToggle();
    f7Held = f7;
    bool empty = false;
    if (TriplePageOpen() || VrHudAdjustOpen())
    {
        uint16_t held = padButtons;
        if (key(VK_UP) || key('W'))
            held |= 1u << 4;
        if (key(VK_DOWN) || key('S'))
            held |= 1u << 6;
        if (key(VK_LEFT) || key('A'))
            held |= 1u << 7;
        if (key(VK_RIGHT) || key('D'))
            held |= 1u << 5;
        if (key(VK_RETURN) || key(VK_SPACE))
            held |= 1u << 14;
        if (key('F'))
            held |= 1u << 15;
        if (key(VK_ESCAPE) || key(VK_BACK))
            held |= 1u << 13;
        if (VrHudAdjustOpen())
            VrHudAdjustInput(held, sticks[2], sticks[3]);
        else
            TriplePageInput(held, sticks[2], sticks[3]);
        swallow = empty = true;
    }
    else if (swallow)
    {
        if (pressed)
            empty = true;
        else
            swallow = false;
    }
    if (empty)
        pressed = 0, sticks[0] = sticks[1] = sticks[2] = sticks[3] = 0x80;
    return empty;
}

// The livery editor (host/livery.h): F4 opens and shuts it; open, it takes the keyboard (arrows / WASD, Enter / Space
// pick, Esc shuts), the controller and the mouse (a click puts the decal there, the wheel sizes it, Shift+wheel turns
// it), and the game sees nothing pressed (nor after it shuts, until every button is let go). True while the report
// is emptied.
bool LiveryInput(uint16_t& pressed, uint8_t sticks[4], uint16_t padButtons)
{
    static bool f4Held = false, swallow = false;
    const bool focused = Focused();
    const auto key = [&](int vk) { return (focused && (GetAsyncKeyState(vk) & 0x8000)) || ScriptedKey(vk); };
    const bool f4 = key(VK_F4) && !key(VK_MENU);
    if (f4 && !f4Held)
        livery::EditorToggle();
    f4Held = f4;
    bool empty = false;
    if (livery::EditorOpen())
    {
        uint16_t held = padButtons;
        if (key(VK_UP) || key('W'))
            held |= 1u << 4;
        if (key(VK_DOWN) || key('S'))
            held |= 1u << 6;
        if (key(VK_LEFT) || key('A'))
            held |= 1u << 7;
        if (key(VK_RIGHT) || key('D'))
            held |= 1u << 5;
        if (key(VK_RETURN) || key(VK_SPACE))
            held |= 1u << 14;
        if (key(VK_ESCAPE) || (padButtons & (1u << 13)))
            livery::EditorToggle();
        float u = -1, v = -1; // (the mouse's messages come only to the window it is over: scripted ones, hidden, too)
        if (!PresenterMousePicture(u, v))
            u = v = -1;
        const int wheel = PresenterTakeWheel(false), turn = -PresenterTakeWheel(true);
        livery::EditorInput(held, u, v, PresenterMouseRaw(), turn ? turn : wheel, turn != 0);
        swallow = empty = true;
    }
    else if (swallow)
    {
        if (pressed)
            empty = true;
        else
            swallow = false;
    }
    if (empty)
        pressed = 0, sticks[0] = sticks[1] = sticks[2] = sticks[3] = 0x80;
    return empty;
}

// Write a fresh report into the socket's newer DMA slot: 2 button bytes and 4 stick bytes, then
// the 5-byte field map (fields 0-15 buttons, 16-19 sticks), and a new stamp.
void WriteReport(uint32_t socket)
{
    if (socket >= 16 || !g_socketBuf[socket])
        return;
    uint8_t* slot = hal::Ptr(g_socketBuf[socket]) + ((g_stamp & 1) ? 0x80 : 0);
    int steer = 0;
    uint16_t pressed = KeyboardButtons(steer);
    uint8_t sticks[4] = { 0x80, 0x80, 0x80, 0x80 }; // right x, right y, left x, left y
    // the controller (read while focused, as the keyboard): its buttons with the keyboard's, its
    // sticks unless a key or a scripted push says otherwise
    XPad pad;
    const bool padIn = (Focused() || PsPadTest()) && AnyPad(pad);
    if (socket == 0)
        UpdateRumble(padIn);
    if (padIn)
    {
        static uint16_t lastPad = 0;
        if (pad.buttons & ~lastPad)
            PresenterKeyInput(); // (as a key press: the menu pointer follows the focus again)
        lastPad = pad.buttons;
        pressed |= pad.buttons;
        memcpy(sticks, pad.sticks, sizeof sticks);
    }
    if (steer)
        sticks[2] = steer < 0 ? 0x00 : 0xFF;
    const uint32_t pushes = Scripted() >> 16;
    for (int axis = 0; axis < 4; axis++)
        if (pushes & (1u << (axis * 2)))
            sticks[axis] = 0x00;
        else if (pushes & (2u << (axis * 2)))
            sticks[axis] = 0xFF;
    // Live automation pad override (host/automation.h): works unfocused, hidden, or headless.
    uint16_t autoButtons = 0;
    uint8_t autoSticks[4] = { 0x80, 0x80, 0x80, 0x80 };
    uint8_t autoL2 = 0, autoR2 = 0;
    bool autoReplace = false;
    const bool hasAutoPad = (socket == 0) && host::AutomationPadOverride(autoButtons, autoSticks, autoL2, autoR2, autoReplace);
    if (hasAutoPad)
    {
        if (autoReplace)
        {
            pressed = autoButtons;
            memcpy(sticks, autoSticks, 4);
            pad.l2 = autoL2;
            pad.r2 = autoR2;
        }
        else
        {
            pressed |= autoButtons;
            for (int axis = 0; axis < 4; axis++)
                if (autoSticks[axis] != 0x80)
                    sticks[axis] = autoSticks[axis];
            if (autoL2) pad.l2 = autoL2;
            if (autoR2) pad.r2 = autoR2;
        }
    }
    if (socket == 0 && LiveryInput(pressed, sticks, padIn ? pad.buttons : 0))
        pad.l2 = pad.r2 = 0;
    else if (socket == 0 && TripleInput(pressed, sticks, padIn ? pad.buttons : 0))
        pad.l2 = pad.r2 = 0;
    else if (socket == 0 && ChaseInput(pressed, sticks))
        pad.l2 = pad.r2 = 0;
    if (socket == 0)
    {
        g_lastPressed = pressed, g_lastRightY = sticks[1];
        // the results table scrolls by these: not GT4's look back nor the look camera as well
        if (g_resultsAt >= 0 && ScriptNow() < g_resultsAt + 0.25)
            pressed &= uint16_t(~((1u << 10) | (1u << 11))), sticks[0] = sticks[1] = 0x80;
    }
    const uint16_t buttons = uint16_t(~pressed); // (the report's bits are set when released)
    if (socket == 0)
    {
        static bool r3 = false;
        const bool r3Now = (pressed >> 2) & 1;
        if (r3Now && !r3)
            g_lookClicks.fetch_add(1, std::memory_order_relaxed);
        r3 = r3Now;
        NoteLook(sticks[0], sticks[1]);
        if (gt4_look_camera() && Driving())
            sticks[0] = sticks[1] = 0x80; // the look's alone (not GT4's right-stick throttle as well)
    }
    // The DualShock 2's pressure bytes, in its order: Right, Left, Up, Down, Triangle, Circle,
    // Cross, Square, L1, R1, L2, R2 (as the report's bits). A pressed key or button is pressed
    // fully; the controller's triggers give their own pressure unless a key presses them too.
    static const uint8_t kPressureBits[12] = { 5, 7, 4, 6, 12, 13, 14, 15, 10, 11, 8, 9 };
    uint8_t payload[18] = { uint8_t(buttons), uint8_t(buttons >> 8), sticks[0], sticks[1], sticks[2], sticks[3] };
    const uint16_t others = padIn ? uint16_t(pressed & ~pad.buttons) : pressed; // (pressed by something else as well)
    for (int k = 0; k < 12; k++)
    {
        const int bit = kPressureBits[k];
        uint8_t v = (pressed >> bit) & 1 ? 0xFF : 0x00;
        if (hasAutoPad && (bit == 8 || bit == 9) && (bit == 8 ? autoL2 : autoR2))
            v = bit == 8 ? autoL2 : autoR2;
        else if (padIn && !((others >> bit) & 1) && (bit == 8 || bit == 9))
            v = bit == 8 ? pad.l2 : pad.r2;
        payload[6 + k] = v;
    }
    // fields 0-15 buttons, 16-19 the analog sticks, 20-31 the pressures: mask 0xFFFFFFFF, which the
    // game's input bridge (0x551ED0) identifies as a DualShock 2 (pad type 5, the PS2 pad's own
    // pressure mode; 0xFFFFF, a DualShock without pressures, is type 2)
    const uint8_t fields[5] = { 0xFF, 0xFF, 0xFF, 0xFF, 0x00 };
    memset(slot, 0, 0x80);
    slot[0] = 1;                  // connected
    slot[2] = sizeof payload;
    slot[3] = sizeof fields;
    const uint32_t status = 1;
    memcpy(slot + 4, &status, 4);
    memcpy(slot + 0x1C, payload, sizeof payload);
    memcpy(slot + 0x1C + sizeof payload, fields, sizeof fields);
    const uint32_t stamp = ++g_stamp;
    memcpy(slot + 0x7C, &stamp, 4);
}

int Main(uint32_t fno, void* send, uint32_t ssize, void* recv, uint32_t rsize)
{
    // send and receive share the RPC buffer: copy the request before the reply clears it
    uint32_t req[0x90 / 4] = {};
    if (send)
        memcpy(req, send, ssize < sizeof req ? ssize : sizeof req);
    const uint32_t* in = send ? req : nullptr;
#if GT4_SPECII
    constexpr uint32_t kPadVersion = 0x320u; // the Online beta's library (Spec II) wants (version >> 4) == 0x32
#else
    constexpr uint32_t kPadVersion = 0x310u;
#endif
    Answer(0x80001300, fno, recv, rsize, fno == 0x80001363 ? kPadVersion : 1u);
    if (fno == 0x80001304 && in && ssize >= 8)
    {
        g_connTable = in[1];
        Log("pad: connection table at %08X", g_connTable);
    }
    if (fno == 0x80001301 && recv && rsize >= 0x28)
    {
        // CreateSocket: the socket id comes back at +0x24; ports 0 and 1 get sockets 0 and 1
        const uint32_t socket = g_nextSocket++;
        memcpy(static_cast<uint8_t*>(recv) + 0x24, &socket, 4);
        Log("pad: socket %u (buffer %08X)", socket, in && ssize >= 0x2C ? in[0x28 / 4] : 0);
        if (socket < 16 && in)
            g_socketBuf[socket] = in[0x28 / 4];
        if (g_connTable && socket < 16 && socket < 1) // one controller, in port 0
            reinterpret_cast<uint32_t*>(hal::Ptr(g_connTable))[socket] = 1;
        if (socket < 1)
            WriteReport(socket);
    }
    if (fno == 0x8000131A && recv && rsize >= 0x90 && in)
    {
        // ReceiveData {socket, request, count}: answers the connected byte (buf[0] = 1, count 1,
        // result 0) and refreshes the DMA slot the poll reads next
        const uint32_t socket = in[0];
        uint8_t* r = static_cast<uint8_t*>(recv);
        memset(r, 0, 0x90);
        const uint32_t count = 1;
        memcpy(r + 8, &count, 4);
        r[0x0C] = socket < 1 ? 1 : 0;
        WriteReport(socket);
    }
    return 0;
}
int Ctrl(uint32_t fno, void*, uint32_t, void* recv, uint32_t rsize)
{
    Answer(0x8000131C, fno, recv, rsize, 1);
    return 0;
}
int Port0(uint32_t fno, void*, uint32_t, void* recv, uint32_t rsize)
{
    Answer(0x8000131E, fno, recv, rsize, 1);
    return 0;
}
int Port1(uint32_t fno, void*, uint32_t, void* recv, uint32_t rsize)
{
    Answer(0x8000131F, fno, recv, rsize, 1);
    return 0;
}
}

// Driving(), for other threads (the presenter), and quietly
bool DrivingNow()
{
    const double at = g_drivenAt;
    return at >= 0 && hal::FrameSeconds() < at + 8 / 59.94;
}

// the wheel's keyboard bindings in scripted runs (src/host/wheel.cpp)
bool gt4_scripted_key(int vk) { return ScriptedKey(vk); }

namespace hal
{
void PadInit()
{
    RegisterRpcServer(0x80001300, Main);
    RegisterRpcServer(0x8000131C, Ctrl);
    RegisterRpcServer(0x8000131E, Port0);
    RegisterRpcServer(0x8000131F, Port1);
}

void PadStop()
{
    Rumble(g_xuser, 0, 0);
    PsPadStop();
}
}

// What a pad's L2 and R2 do in GT4's controller set-up (func_0043CF90's override): 4 accelerate, 5 brake
extern "C" void GT4_GAME_ABI gt4_pad_trigger_use(int l2, int r2) { g_triggerUse = uint32_t((l2 & 0xFF) << 8 | (r2 & 0xFF)); }

// The player's car this simulation step (src/game/runtime/pad_feel.c): m/s, and 0..1 the ABS at work and
// the driven wheels' slip. Both flicker from step to step at the limit, and every start of an effect moves
// the trigger, so the finger gets them eased: the ABS at once, gone in 0.15 s; the slip in over 0.1 s, out
// over 0.25 s, held for 0.3 s once begun.
extern "C" void GT4_GAME_ABI gt4_pad_feel(float speed, float abs, float traction)
{
    constexpr float dt = 1 / 60.0f, kFloor = 0.125f;
    static float a = 0, t = 0, hold = 0;
    if (GetTickCount64() - g_feelAt.load() > 500)
        a = t = hold = 0; // another race, or back from the pause
    a = std::max(std::clamp(abs, 0.0f, 1.0f), a - dt / 0.15f);
    traction = std::clamp(traction, 0.0f, 1.0f);
    t = traction > t ? std::min(traction, t + dt / 0.1f) : std::max(traction, t - dt / 0.25f);
    hold = traction > 0 ? 0.3f : std::max(hold - dt, 0.0f);
    g_feelSpeed = speed, g_feelAbs = std::max(a, 0.0f);
    g_feelTraction = hold > 0 && t >= kFloor / 2 ? std::max(t, kFloor) : t < kFloor ? 0.0f : t;
    g_feelAt = GetTickCount64();
    static const bool logged = getenv("GT4_PSPAD_LOG") != nullptr; // test runs: four times a second
    static unsigned n = 0;
    if (logged && ++n % 15 == 0)
        Log("pad: feel %.0f km/h, abs %.2f (%.2f), slip %.2f (%.2f), L2 %d R2 %d", speed * 3.6f, abs, g_feelAbs.load(), traction, g_feelTraction.load(),
            int(g_triggerUse >> 8 & 0xFF), int(g_triggerUse & 0xFF));
}

// GT4's DualShock 2 motors (func_0043D520): on: the Options' Vibration; small on/off, big 0-255
extern "C" void GT4_GAME_ABI gt4_pad_rumble(int on, int small, int big)
{
    const uint32_t m = uint32_t((on ? 1 : 0) << 16 | (small ? 1 : 0) << 8 | (big & 0xFF));
    static const bool logged = getenv("GT4_RUMBLE_LOG") != nullptr; // test runs: each change
    if (logged && m != g_rumble.load())
        Log("pad: rumble small %d big %d", small ? 1 : 0, big & 0xFF);
    g_rumble = m;
    g_rumbleAt = GetTickCount64();
}

extern "C" void GT4_GAME_ABI gt4_pad_tap_cross()
{
    g_crossTapFrom = ScriptNow();
}
