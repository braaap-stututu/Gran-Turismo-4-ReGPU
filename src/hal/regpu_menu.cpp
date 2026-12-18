// GT4's own Options screen, the ReGPU section: the port's settings on pages in the game's own widgets.
//
// The option screen is a project file, /projects/option/option.mproject: text, the pages' widgets as a
// tree, which the game reads through hFileIO.read. As it is read (gt4_regpu_read, from hFileIO__read's
// override) the port's pages are written into it, in the same words the game's own setting pages are.
// The tiles that open them, and what their buttons do, are src/game/runtime/regpu_options.c.
//
// The words are English: the game's own come from its text files by page, and these pages have none. (A
// help line is a key, and one the game has no text for shows as it is. No % signs: the text code eats them.)

#include "hal/game_abi.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "host/events.h"
#include "host/log.h"
#include "host/presenter.h"
#include "host/settings.h"
#include "host/wheel.h"
#include "game/include/hud_show.h"

namespace
{
struct Choice
{
    const char* text; // as the page shows it
    double value;
    const char* ini;  // as gt4.ini has it
};
struct Row
{
    const char* label;
    const char* tip; // the help line at the bottom of the screen
    const char* key; // gt4.ini's
    double (*get)();
    void (*set)(double); // null: from the next start (gt4.ini only)
    std::vector<Choice> choices;
};
struct Page
{
    const char* name;  // the page's, in the project
    const char* title; // the tile's words (and the help line's key while it is focused)
    const char* tip;
    const char* tile;  // the tile's picture, one of the game's own: image/option/<tile>.png
    std::vector<Row> rows;
};

Settings& S() { return GetSettings(); }
// rows that take effect at the next start show what was chosen, not what runs
double g_scale = -1, g_grid = -1;

const std::vector<Choice> kOnOff{ { "On", 1, "true" }, { "Off", 0, "false" } };
const std::vector<Choice> kShowHide{ { "Show", 1, "true" }, { "Hide", 0, "false" } };
// a race HUD element's row (src/game/include/hud_show.h's ids; gt4.ini kHudKeys)
template <int I> Row HudRow(const char* label, const char* tip)
{
    return { label, tip, kHudKeys[I], [] { return double(S().hud[I]); }, [](double v) { S().hud[I] = v != 0; }, kShowHide };
}

const std::vector<Page>& Pages()
{
    static const std::vector<Page> pages{
        { "RegpuGraphics", "Graphics", "The picture: resolution, shape, sharpness and frame rate.", "Color",
          {
              { "Display mode", "A window, or the whole screen.", "fullscreen", [] { return double(PresenterIsFullscreen()); },
                [](double v) { S().fullscreen = v != 0; PresenterSetFullscreen(v != 0); },
                { { "Fullscreen", 1, "true" }, { "Windowed", 0, "false" } } },
              { "Resolution", "Drawing resolution. The game must be restarted to apply it.", "render_scale",
                [] { return g_scale >= 0 ? g_scale : S().renderScale > 0 ? std::max(1.0, double(S().renderScale)) : 0.0; }, nullptr, // (a hand-set 0.25-0.5 shows 1x, not Native)
                { { "Native", 0, "native" }, { "1x (PS2)", 1, "1" }, { "2x (896p)", 2, "2" }, { "3x (1344p)", 3, "3" }, { "4x (1792p)", 4, "4" }, { "5x (2240p)", 5, "5" }, { "6x (2688p)", 6, "6" } } },
              { "Aspect ratio", "The shape of the picture.", "aspect", [] { return double(S().aspect); }, [](double v) { S().aspect = AspectMode(int(v)); },
                { { "Fill the screen", double(AspectMode::Native), "native" }, { "16:9", double(AspectMode::Wide), "16:9" }, { "4:3", double(AspectMode::Classic), "4:3" } } },
              { "Ultrawide races", "On a display wider than 16:9, races fill the whole screen.", "ultrawide", [] { return double(S().ultrawide); },
                [](double v) { S().ultrawide = v != 0; }, kOnOff },
              { "Clarity", "Sharper effects and scaling.", "clarity", [] { return double(S().clarity); }, [](double v) { S().clarity = v != 0; }, kOnOff },
              { "Deflicker", "The PS2's soft filter for interlaced TVs.", "deflicker", [] { return double(S().deflicker); }, [](double v) { S().deflicker = v != 0; }, kOnOff },
              { "Car detail", "How far away cars keep their detailed models in races.", "car_detail", [] { return double(S().carDetail); },
                [](double v) { S().carDetail = uint32_t(v); }, { { "Original", 0, "original" }, { "High", 1, "high" }, { "Ultra", 2, "ultra" } } },
              { "Texture packs", "Pictures from PCSX2 packs in the textures folder.", "texture_packs", [] { return double(S().texturePacks); },
                [](double v) { S().texturePacks = v != 0; }, kOnOff },
              { "VSync", "Waits for the display's refresh: no tearing, a little more input lag.", "vsync", [] { return double(S().vsync); }, [](double v) { S().vsync = v != 0; }, kOnOff },
              { "Max FPS", "A cap on pictures a second.", "max_fps", [] { return double(S().maxFps); }, [](double v) { S().maxFps = uint32_t(v); },
                { { "No limit", 0, "0" }, { "60", 60, "60" }, { "120", 120, "120" }, { "144", 144, "144" }, { "165", 165, "165" }, { "240", 240, "240" } } },
          } },
        { "RegpuEnhance", "Enhancements", "Sharp UI, race gauges, bigger grids, race starts and laps.", "Race",
          {
              { "Sharp UI", "The race HUD and text redrawn by hand, always sharp.", "sharp_ui", [] { return double(S().sharpHud); }, [](double v) { S().sharpHud = v != 0; }, kOnOff },
              { "Race gauge", "The chase view's revs, gear and speed.", "race_gauge", [] { return double(S().raceGauge); }, [](double v) { S().raceGauge = uint32_t(v); },
                { { "Original", 0, "original" }, { "Console", 1, "console" }, { "Sweep", 2, "sweep" }, { "Heritage", 3, "heritage" } } },
              { "Trigger effects", "A DualSense's triggers: brake resistance, ABS and wheelspin.", "trigger_effects", [] { return double(S().triggerEffects); },
                [](double v) { S().triggerEffects = v != 0; }, kOnOff },
              { "Cars on grid", "Cars in every race. The game must be restarted to apply it.", "grid_cars", [] { return g_grid > 0 ? g_grid : double(S().gridCars); }, nullptr,
                { { "6 (PS2)", 6, "6" }, { "7", 7, "7" }, { "8", 8, "8" }, { "9", 9, "9" }, { "10", 10, "10" }, { "11", 11, "11" }, { "12", 12, "12" },
                  { "13", 13, "13" }, { "14", 14, "14" }, { "15", 15, "15" }, { "16", 16, "16" }, { "18", 18, "18" },
                  { "20", 20, "20" }, { "24", 24, "24" }, { "28", 28, "28" }, { "32", 32, "32" },
                  { "40", 40, "40" }, { "48", 48, "48" }, { "56", 56, "56" }, { "64", 64, "64" } } },
              { "Career laps", "More laps in GT Mode events and championships, from the next race.", "lap_multiplier", [] { return double(S().lapMultiplier); },
                [](double v) { S().lapMultiplier = float(v); },
                { { "1x (PS2)", 1, "1" }, { "1.25x", 1.25, "1.25" }, { "1.5x", 1.5, "1.5" }, { "2x", 2, "2" }, { "2.5x", 2.5, "2.5" }, { "3x", 3, "3" }, { "4x", 4, "4" },
                  { "5x", 5, "5" }, { "10x", 10, "10" } } },
              { "Race start", "How races start: as the course has it, rolling, or from the grid.", "start_type", [] { return double(S().startType); },
                [](double v) { S().startType = uint32_t(v); }, { { "Original", 0, "original" }, { "Rolling", 1, "rolling" }, { "Standing", 2, "standing" } } },
              { "Mission waits", "Missions that hold your car while the others drive off.", "skip_mission_wait", [] { return double(S().skipMissionWait); },
                [](double v) { S().skipMissionWait = v != 0; }, { { "Original", 0, "false" }, { "Skip", 1, "true" } } },
              { "Driving aids", "ASM and TCS in GT Mode. Original leaves it to each car's settings.", "driving_aids", [] { return double(S().drivingAids); },
                [](double v) { S().drivingAids = uint32_t(v); }, { { "Original", 0, "original" }, { "TCS only", 1, "tcs" }, { "Off", 2, "off" } } },
              { "Physics rate", "How often a race steps its cars. 60 Hz is the PS2's own.", "physics_hz", [] { return double(S().physicsHz); }, [](double v) { S().physicsHz = uint32_t(v); },
                { { "60 Hz", 60, "60" }, { "120 Hz", 120, "120" }, { "180 Hz", 180, "180" }, { "240 Hz", 240, "240" }, { "360 Hz", 360, "360" } } },
              { "Sound filter", "The PS2's own soft sound, or a clearer one.", "sound_filter", [] { return double(S().clearSound); }, [](double v) { S().clearSound = v != 0; },
                { { "PS2", 0, "ps2" }, { "Clear", 1, "clear" } } },
          } },
        { "RegpuWheel", "Wheel", "A steering wheel's force feedback and rotation.", "Steering",
          {
              { "Rotation", "The rotation your wheel's own software is set to.", "wheel_rotation", [] { return double(S().wheel.rotation); },
                [](double v) { S().wheel.rotation = float(v); },
                { { "270 deg", 270, "270" }, { "360 deg", 360, "360" }, { "450 deg", 450, "450" }, { "540 deg", 540, "540" }, { "720 deg", 720, "720" }, { "900 deg", 900, "900" },
                  { "1080 deg", 1080, "1080" } } },
              { "Strength", "Overall force feedback strength, in percent.", "ffb_gain", [] { return double(S().wheel.gain); }, [](double v) { S().wheel.gain = float(v); },
                { { "Off", 0, "0" }, { "10", 10, "10" }, { "20", 20, "20" }, { "30", 30, "30" }, { "40", 40, "40" }, { "50", 50, "50" }, { "60", 60, "60" }, { "70", 70, "70" },
                  { "80", 80, "80" }, { "90", 90, "90" }, { "100", 100, "100" } } },
              { "Road forces", "The weight of the steering, grip, bumps and kerbs.", "ffb_constant", [] { return double(S().wheel.constant); },
                [](double v) { S().wheel.constant = float(v); },
                { { "Off", 0, "0" }, { "25", 25, "25" }, { "50", 50, "50" }, { "75", 75, "75" }, { "100", 100, "100" }, { "125", 125, "125" }, { "150", 150, "150" }, { "200", 200, "200" } } },
              { "Damping", "Makes the wheel heavier to turn quickly.", "ffb_damper", [] { return double(S().wheel.damper); }, [](double v) { S().wheel.damper = float(v); },
                { { "Off", 0, "0" }, { "25", 25, "25" }, { "50", 50, "50" }, { "75", 75, "75" }, { "100", 100, "100" }, { "125", 125, "125" }, { "150", 150, "150" }, { "200", 200, "200" } } },
              { "Centring spring", "The spring that centres the wheel in the menus.", "ffb_spring", [] { return double(S().wheel.spring); }, [](double v) { S().wheel.spring = float(v); },
                { { "Off", 0, "0" }, { "25", 25, "25" }, { "50", 50, "50" }, { "75", 75, "75" }, { "100", 100, "100" }, { "125", 125, "125" }, { "150", 150, "150" }, { "200", 200, "200" } } },
              { "Reverse forces", "For a wheel whose forces push the wrong way.", "ffb_invert", [] { return double(S().wheel.invert); }, [](double v) { S().wheel.invert = v != 0; }, kOnOff },
          } },
        { "RegpuHud", "Race HUD", "What a race shows round the edges: the map, position and times.", "Screen",
          {
              HudRow<HUD_MAP>("Course map", "The map of the course, with the cars on it."),
              HudRow<HUD_POSITION>("Position", "Your place in the race."),
              HudRow<HUD_LAP>("Lap counter", "The lap you are on, of how many."),
              HudRow<HUD_CLOCK>("Lap timer", "This lap's time, at the top."),
              HudRow<HUD_LAP_TIMES>("Best and last lap", "Your best and last lap times, and the laps so far."),
          } },
        { "RegpuMeters", "Race meters", "The car's own meters: speed, revs, gear, G, tyres and fuel.", "Unit",
          {
              HudRow<HUD_SPEED>("Speedometer", "The speed, and the cockpit view's odometer."),
              HudRow<HUD_REVS>("Rev counter", "The revs and shift light, and the Race gauge if one is chosen."),
              HudRow<HUD_GEAR>("Gear", "The gear you are in, and the suggested gear."),
              HudRow<HUD_G_METER>("G meter", "The bar showing the sideways G."),
              HudRow<HUD_TYRES>("Tyre wear", "How worn the tyres are, in races where they wear."),
              HudRow<HUD_FUEL>("Fuel gauge", "The fuel left, and nitrous where the car has it."),
              HudRow<HUD_AIDS>("Warning lights", "The driving aid, brake and oil lights."),
              HudRow<HUD_PEDALS>("Throttle and brake", "Bars showing how hard the pedals are pressed."),
          } },
        { "RegpuCamera", "Cameras", "The race views: GT3 camera, Ultracam and looking around.", "Replay",
          {
              { "GT3 camera", "The chase view follows the car loosely in corners, as GT3's did.", "gt3_camera", [] { return double(S().gt3Camera); },
                [](double v) { S().gt3Camera = v != 0; }, kOnOff },
              { "Ultracam", "A close chase view, after GT4's own when you change view.", "chase_camera", [] { return double(S().chase.inCycle); },
                [](double v) { S().chase.inCycle = v != 0; }, kOnOff },
              { "Look around", "Turns the race camera with the right stick.", "look_camera", [] { return double(S().lookCamera); }, [](double v) { S().lookCamera = v != 0; }, kOnOff },
              { "Showroom cars", "The right stick turns showroom and garage cars; click it to zoom.", "showroom_rotate", [] { return double(S().showroomRotate); },
                [](double v) { S().showroomRotate = v != 0; }, kOnOff },
          } },
    };
    return pages;
}

// ---- the pages as the project file has them

std::string Rect(double x, double y, double w, double h)
{
    const auto n = [](double v) { return std::to_string(int(std::lround(v))); };
    return " geometry rectangle {" + n(x) + " " + n(y) + " " + n(w) + " " + n(h) + "}\n";
}
std::string Name(const std::string& s) { return " name string {\"" + s + "\"}\n"; }
std::string Words(const std::string& s) { return " text string {\"" + s + "\"}\n"; }
std::string Children(const std::vector<std::string>& c)
{
    std::string t = " children [" + std::to_string(c.size()) + "] {\n";
    for (const std::string& s : c)
        t += s;
    return t + " }\n";
}
std::string Node(const char* type, const std::string& body) { return std::string(type) + " {\n" + body + "}\n"; }
std::string Color(std::initializer_list<const char*> c)
{
    std::string t = " color [" + std::to_string(c.size()) + "] {\n";
    for (const char* s : c)
        t += std::string("  RGBA {") + s + "}\n";
    return t + " }\n";
}
std::string ColorFace(const char* name, const std::string& rect, std::initializer_list<const char*> c) { return Node("ColorFace", Name(name) + rect + Color(c)); }
std::string Packed(double w, double h) // a row of the pane's column
{
    return " minimum_width digit {" + std::to_string(int(w)) + "}\n minimum_height digit {" + std::to_string(int(h)) + "}\n";
}
// a nine-piece frame: middle, top, bottom, left, right, then its corners (image/<dir><name>.png; null: the game's default)
std::string Frame(const std::string& head, std::initializer_list<const char*> images, int fw, int fh)
{
    static const char* const part[] = { "", "t_", "b_", "l_", "r_", "tl_", "tr_", "bl_", "br_" };
    std::string t = head;
    int i = 0;
    for (const char* s : images)
    {
        if (s)
            t += std::string(" ") + part[i] + "image_path string {\"image/" + s + ".png\"}\n";
        i++;
    }
    if (fw)
        t += " frame_width digit {" + std::to_string(fw) + "}\n frame_height digit {" + std::to_string(fh) + "}\n";
    return Node("FrameImageFace", t);
}
#define DW "DesignWork/"

std::string Item(int i, const char* text) // a pull-down's line
{
    return Node("Composite",
                Name("I" + std::to_string(i)) + Rect(0, 24 * i, 160, 24) +
                    Children({ Node("ColorFace", Name("bgf") + " visible_condition digit {2}\n visible_compare digit {2}\n" + Rect(-1, 0, 161, 24) + Color({ "184 132 46 222" })),
                               Node("ImageFace", Name("dot") + " visible_condition digit {1}\n visible_compare digit {1}\n" + Rect(4, 10, 4, 4) + Color({ "71 71 80 255" }) +
                                                     " image_path string {\"image/system/dot.png\"}\n"),
                               Node("TextFace", Name("label") + Rect(10, 1, 128, 24) + " text_color RGBA {0 0 0 255}\n font string {\"hm_16\"}\n align digit {3}\n" + Words(text)) }));
}

std::string RowText(const Row& r, int i, int y)
{
    std::vector<std::string> items{ ColorFace("bg", "", { "191 191 191 210" }) };
    for (size_t k = 0; k < r.choices.size(); k++)
        items.push_back(Item(int(k), r.choices[k].text));
    const std::string popup = Node("Composite", Name("popup") + Rect(0, 0, 160, 24) +
                                                    Children({ ColorFace("shadow", Rect(2, 2, 160, 24), { "0 0 0 120" }), Node("VBox", Name("vbox") + Rect(0, 0, 160, 24) + Children(items)) }));
    const std::string menu =
        Node("OptionMenu",
             Name("OptionMenu") + " tooltip digit {1}\n" + Rect(150, 4, 160, 24) + " cursor_align digit {3}\n tooltip_key string {\"" + r.tip + "\"}\n" +
                 Children({ Frame(Name("bg") + " visible_compare digit {10}\n",
                                  { "arcade/common/popup_item_button", DW "txtarea_3", DW "txtarea_4", nullptr, nullptr, DW "txtarea_1", DW "popup_pulldown1", DW "txtarea_2", DW "popup_pulldown2" }, 21, 12),
                            Frame(Name("bga") + " visible_condition digit {2}\n visible_compare digit {10}\n",
                                  { "arcade/common/popup_item_button_o", DW "txtarea_3", DW "txtarea_4", nullptr, nullptr, DW "txtarea_1", DW "popup_pulldown_o1", DW "txtarea_2", DW "popup_pulldown_o2" }, 21, 12),
                            popup }));
    return Node("Composite", Name("R" + std::to_string(i)) + " packing digit {1}\n" + Rect(0, y, 320, 32) + Packed(320, 32) +
                                 Children({ ColorFace("bg", "", { i & 1 ? "144 144 150 183" : "154 154 161 183" }),
                                            Node("TextFace", Name("label") + Rect(9, 0, 139, 32) + " text_color RGBA {0 0 0 255}\n align digit {3}\n" + Words(r.label)), menu }));
}

std::string ButtonText(const char* name, const char* tip, int x)
{
    return Node("Composite",
                Name(name) + " can_focus digit {1}\n tooltip digit {1}\n" + Rect(x, 1, 120, 33) + " tooltip_key string {\"" + tip + "\"}\n" +
                    Children({ Frame(Name("bg") + Rect(0, 0, 120, 32), { nullptr, DW "bt_3", DW "bt_4", nullptr, nullptr, DW "bt_1", DW "bt_5", DW "bt_2", DW "bt_6" }, 0, 0),
                               Frame(Name("bgf") + " visible_condition digit {2}\n visible_compare digit {2}\n" + Rect(0, 0, 120, 32),
                                     { nullptr, DW "bt_o3", DW "bt_o4", nullptr, nullptr, DW "bt_o1", DW "bt_o5", DW "bt_o2", DW "bt_o6" }, 0, 0),
                               Node("TextFace", Name("label") + Rect(0, 1, 120, 32) + " text_color RGBA {0 0 0 255}\n font string {\"hm_16\"}\n" + Words(name)) }));
}

std::string PageText(const Page& p)
{
    const int n = int(p.rows.size()), h = 20 + 32 * n + 34, y = std::max(50, 218 - h / 2);
    std::vector<std::string> pane{
        Frame(Name("bg") + " packing digit {1}\n" + Rect(2, 2, 320, h) + Packed(320, h) + Color({ "0 0 0 127" }),
              { DW "4R_A", DW "4R_A", DW "4R_A", DW "4R_A", DW "4R_A", DW "4R_L1", DW "4R_R1", DW "4R_L2", DW "4R_R2" }, 4, 4),
        Node("Composite", Name("Title") + " packing digit {1}\n" + Rect(0, 0, 320, 20) + Packed(320, 20) +
                              Children({ Frame(Name("bg") + Color({ "41 34 29 255" }) + " round digit {8}\n",
                                               { DW "4R_A", DW "4R_A", DW "4R_A", DW "4R_A", DW "4R_A", DW "4R_L1", DW "4R_R1", DW "4R_A", DW "4R_A" }, 4, 4),
                                         Node("TextFace", Name("title") + Rect(0, 2, 320, 18) + " text_color RGBA {121 121 127 255}\n font string {\"hm_16\"}\n scale_x digit {0.875}\n scale_y digit {0.875}\n" +
                                                              Words(std::string("ReGPU ") + p.title)) }))
    };
    for (int i = 0; i < n; i++)
        pane.push_back(RowText(p.rows[i], i, 20 + 32 * i));
    pane.push_back(Node("Composite", Name("Buttons") + " packing digit {1}\n" + Rect(0, 20 + 32 * n, 320, 34) + Packed(320, 34) +
                                         Children({ Frame(Name("bg") + Color({ "171 171 178 205" }),
                                                          { DW "4R_A", DW "4R_A", DW "4R_A", DW "4R_A", DW "4R_A", DW "4R_A", DW "4R_A", DW "4R_L2", DW "4R_R2" }, 4, 4),
                                                    ButtonText("Cancel", "Go back without changing anything.", 40), ButtonText("OK", "Use these settings, and keep them.", 160) })));
    return Node("RootWindow",
                Name(p.name) +
                    Children({ Node("ImageFace", Name("bg0") + Color({ "235 235 235 255" }) + " image_path string {\"image/option/opt_bg_4.png\"}\n"),
                               ColorFace("ColorFace2", Rect(0, 400, 640, 42), { "0 0 0 0", "0 0 0 0", "0 0 0 38", "0 0 0 38" }),
                               ColorFace("ColorFace", Rect(0, 0, 640, 70), { "0 0 0 50", "0 0 0 50", "0 0 0 0", "0 0 0 0" }),
                               ColorFace("ColorFace3", "", { "0 0 0 101", "0 0 0 0", "212 212 212 76", "255 255 255 76" }),
                               Node("VBox", Name("Pane") + " packing digit {1}\n" + Rect(160, y, 320, h) + Packed(320, h) + " clip digit {0}\n" + Children(pane)),
                               Node("Composite", Name("ToolTip") + Rect(0, 438, 640, 42) +
                                                     Children({ ColorFace("bg", "", { "0 0 0 255" }),
                                                                Node("ToolTipFace", Name("tip") + Rect(0, 8, 640, 34) + " text_color RGBA {165 165 167 255}\n scale_x digit {1.15}\n scale_y digit {1.15}\n") })) }));
}

// where the project's closing brace is (npos: not all there yet), and its children's
size_t ProjectEnd(const std::string& t, size_t& childrenEnd)
{
    int depth = 0;
    bool quote = false;
    for (size_t i = 0; i < t.size(); i++)
    {
        const char c = t[i];
        if (c == '"')
            quote = !quote;
        else if (quote)
            continue;
        else if (c == '{')
            depth++;
        else if (c == '}')
        {
            if (--depth == 1)
                childrenEnd = i;
            else if (depth == 0)
                return i;
        }
    }
    return std::string::npos;
}

// the project with the port's pages after its own
bool AddPages(std::string& t)
{
    size_t close = 0;
    const size_t end = ProjectEnd(t, close);
    const size_t at = t.find("children [");
    if (end == std::string::npos || at == std::string::npos || close <= at)
        return false;
    t.resize(end + 1);
    std::string pages;
    for (const Page& p : Pages())
        pages += PageText(p);
    t.insert(close, pages);
    const size_t num = at + 10, numEnd = t.find(']', num);
    t.replace(num, numEnd - num, std::to_string(std::strtol(t.c_str() + num, nullptr, 10) + long(Pages().size())));
    return true;
}

const void* g_reading = nullptr; // the hFileIO being served
std::string g_text;
size_t g_at = 0;
const Page* PageAt(int p) { return p >= 0 && p < int(Pages().size()) ? &Pages()[p] : nullptr; }
const Row* RowAt(int p, int r)
{
    const Page* pg = PageAt(p);
    return pg && r >= 0 && r < int(pg->rows.size()) ? &pg->rows[r] : nullptr;
}
}

// hFileIO__read is about to fill its buffer (2 KB) from the file at path: 1 if it is served from here
extern "C" int GT4_GAME_ABI gt4_regpu_file(const void* io, const char* path, int start)
{
    if (!start)
        return g_reading && io == g_reading;
    // a menu project's file opened ("/projects/us/arcade/arcade.mproject"): its name, for the crash log's recent events
    if (const char* name = path ? strrchr(path, '/') : nullptr; name && strstr(name, ".mproject") && strcmp(name, "/cursor.mproject"))
        Event("project", "%.*s", int(strlen(name) - sizeof "/.mproject" + 1), name + 1);
    static const char want[] = "/option/option.mproject";
    const size_t n = path ? strlen(path) : 0, w = sizeof want - 1;
    if (n >= w && !strcmp(path + n - w, want))
        return 1;
    if (io == g_reading)
        g_reading = nullptr;
    return 0;
}
// fill buf (2 KB): read reads the next 2 KB of the real file into it (whole sectors: past the end of the
// file the last one holds what was there before)
extern "C" int GT4_GAME_ABI gt4_regpu_read(const void* io, int start, char* buf, int(GT4_GAME_ABI* read)(const void* io))
{
    if (start)
    {
        g_reading = io;
        g_text.clear();
        g_at = 0;
        size_t close = 0;
        for (int sectors = 0; sectors < 2048; sectors++)
        {
            const int n = read(io);
            if (n <= 0)
                break;
            g_text.append(buf, size_t(n));
            // (the brace count from the start again each time would be slow: only where one can end it)
            if (n < 0x800 || g_text.find("\n}", g_text.size() - std::min(g_text.size(), size_t(n) + 1)) != std::string::npos)
                if (ProjectEnd(g_text, close) != std::string::npos)
                    break;
        }
        const size_t had = g_text.size();
        const bool ok = AddPages(g_text);
        Log("regpu options: the option screen's project (%u bytes) %s", unsigned(had), ok ? "with the ReGPU pages" : "not as expected: left as it is");
        g_text.resize((g_text.size() + 0x7FF) & ~size_t(0x7FF), '\n');
    }
    const size_t n = std::min<size_t>(0x800, g_text.size() - g_at);
    memcpy(buf, g_text.data() + g_at, n);
    g_at += n;
    if (g_at >= g_text.size())
        std::string().swap(g_text), g_at = 0;
    return int(n);
}

extern "C" int GT4_GAME_ABI gt4_regpu_rows(int p) { return PageAt(p) ? int(PageAt(p)->rows.size()) : -1; } // -1: no such page
extern "C" const char* GT4_GAME_ABI gt4_regpu_page(int p) { return PageAt(p) ? PageAt(p)->name : ""; }
extern "C" const char* GT4_GAME_ABI gt4_regpu_title(int p) { return PageAt(p) ? PageAt(p)->title : ""; }
extern "C" const char* GT4_GAME_ABI gt4_regpu_tile(int p) { return PageAt(p) ? PageAt(p)->tile : ""; }
// the help line for a tile's words, if they are one of ours (null: not)
extern "C" const char* GT4_GAME_ABI gt4_regpu_tip(const char* key)
{
    for (const Page& p : Pages())
        if (!strcmp(key, p.title))
            return p.tip;
    return nullptr;
}
// a row's setting, as the index of its choice (the nearest, for a value set by hand)
extern "C" int GT4_GAME_ABI gt4_regpu_get(int p, int r)
{
    const Row* row = RowAt(p, r);
    if (!row)
        return 0;
    const double v = row->get();
    size_t best = 0;
    for (size_t i = 1; i < row->choices.size(); i++)
        if (std::fabs(row->choices[i].value - v) < std::fabs(row->choices[best].value - v))
            best = i;
    return int(best);
}
// OK: the rows' choices, applied and written to gt4.ini (rows left alone keep a value set by hand)
extern "C" void GT4_GAME_ABI gt4_regpu_apply(int p, const int* index, int n)
{
    std::vector<std::pair<std::string, std::string>> want;
    for (int r = 0; r < n; r++)
    {
        const Row* row = RowAt(p, r);
        if (!row || index[r] < 0 || index[r] >= int(row->choices.size()) || index[r] == gt4_regpu_get(p, r))
            continue;
        const Choice& c = row->choices[index[r]];
        if (row->set)
            row->set(c.value);
        else
            (strcmp(row->key, "grid_cars") ? g_scale : g_grid) = c.value;
        want.emplace_back(row->key, c.ini);
        Event("option", "%s = %s%s", row->key, c.ini, row->set ? "" : " (from the next start)");
    }
    if (want.empty())
        return;
    // (a gt4.ini from before settings_version 3 runs with newer defaults than it says: settled together)
    const auto has = [&](const char* key) { return std::any_of(want.begin(), want.end(), [&](const auto& w) { return w.first == key; }); };
    if (has("physics_hz") || has("sound_filter"))
    {
        const auto settle = [&](const char* key, std::string value) { if (!has(key)) want.emplace_back(key, std::move(value)); };
        settle("physics_hz", std::to_string(S().physicsHz));
        settle("frame_interpolation", S().frameInterpolation ? "true" : "false");
        settle("sound_filter", S().clearSound ? "clear" : "ps2");
        settle("settings_version", "3");
    }
    if (!strcmp(PageAt(p)->name, "RegpuWheel"))
        WheelSettingsChanged();
    SaveSettings(want, "# set on the game's own Options screen (ReGPU)");
}
