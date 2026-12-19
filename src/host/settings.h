#pragma once
// User settings, read from gt4.ini beside the executable (key = value, '#' comments).
// Unknown keys are logged and ignored; a missing file means defaults.
#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

enum class AspectMode
{
    Native, // the window's own shape: up to 16:9 the whole picture; wider (21:9, 32:9), races fill the
            // window with the HUD kept 16:9 (ultrawide), other screens are pillarboxed to 16:9
    Wide,   // 16:9, pillarboxed on wider displays (the PS2's widescreen mode)
    Classic // 4:3, the PS2's default picture
};

// The Forza-style chase camera (src/hal/chase_camera.cpp): a view of its own after GT4's chase view in
// the change-view cycle, set on its in-race page (the race pause menu: Select / Tab). gt4.ini chase_*.
struct ChaseCamSettings
{
    bool inCycle = true;        // chase_camera: offered by change view
    float fov = 54.0f;          // chase_fov: vertical field of view (degrees)
    int orbit = 0;              // chase_orbit: what the camera swings round: 0 rear axle, 1 middle, 2 front axle
    float distance = 3.3f;      // chase_distance: behind the car (m; GT4's chase view: about 5.9)
    float height = 1.9f;        // chase_height: above it (m; GT4's chase view: about 1.6)
    float tilt = -6.0f;         // chase_tilt: extra downward pitch on top of looking at the car (degrees)
    float swing = 75.0f;        // chase_swing: how far the camera swings out as the car turns (%)
    float smoothing = 10.0f;    // chase_smoothing: how slowly it follows the car's heading (%)
    float lookAhead = 3.25f;    // chase_look_ahead: aim this far in front of the orbit point (m)
    float speedFov = 12.0f;     // chase_speed_fov: wider by this at 250 km/h (degrees)
    float speedDistance = 0.9f; // chase_speed_distance: further back by this at 250 km/h (m)
    float shake = 65.0f;        // chase_shake: high-speed camera shake (%)
    float fovDistance = 100.0f; // chase_fov_distance: the camera moved along its view as fov is changed, so the car keeps
                                // the size it has at the standard 54 degrees (%; 0: it stays where distance puts it)
};

// A steering wheel, any brand, through DirectInput (src/host/wheel.cpp), handed to GT4 as a Logitech
// Driving Force Pro (src/hal/iop_lgdev.cpp). gt4.ini wheel_* / ffb_*.
struct WheelSettings
{
    std::string device = "auto"; // wheel: auto (the first wheel DirectInput lists), off, or part of its name
    float rotation = 900.0f;     // wheel_rotation: the lock your wheel's driver is set to (degrees); GT4 drives 900
    float deadzone = 0.0f;       // wheel_deadzone: % of the steering travel around the centre
    // the pedals' axes: x y z rx ry rz s0 s1; '+' or '-' in front says which way is pressed, none: the
    // way away from where the pedal rests when the game starts. Empty: the wheel maker's usual axis.
    std::string throttle, brake, clutch;
    std::string steer = "x";     // wheel_steer: the steering axis ('-' in front: turned the other way)
    float gain = 50.0f;          // ffb_gain: overall force feedback strength (%)
    float spring = 100.0f;       // ffb_spring: GT4's centring spring (%)
    float damper = 100.0f;       // ffb_damper: GT4's damping (%)
    float constant = 100.0f;     // ffb_constant: GT4's road and tyre forces (%)
    bool invert = false;         // ffb_invert: the road and tyre forces push the other way (wheels whose driver turns them round)
};

// True triple screen (src/hal/triple.h): gt4.ini triple and triple_*.
struct TripleSettings
{
    bool on = false;          // triple: three 16:9 screens side by side (the window spans them)
    bool physical = false;    // triple_mode: auto (false) or physical
    float fov = 0.0f;         // auto: triple_fov, each screen's vertical field of view (degrees; 0: the camera's own)
    float angle = 0.0f;       // auto: triple_angle, the turn to a side screen (degrees; 0: one screen's width)
    float bezel = 0.0f;       // auto: triple_bezel, degrees added to that turn
    float diag = 27.0f;       // physical: triple_diag, the screens' diagonal (inches)
    float dist = 60.0f;       // physical: triple_dist, eye to the centre screen (cm)
    float bezelMm = 0.0f;     // physical: triple_bezel_mm, one screen's bezel
    float gapMm = 0.0f;       // physical: triple_gap_mm, between two screens' frames
    float angleLeft = 0.0f;   // physical: triple_angle_left / _right, degrees turned in (0: facing the eye)
    float angleRight = 0.0f;
    // triple_car_size: the chase views moved back (or in) along their view as the screens' field of view is
    // narrower (or wider) than the camera's own, so the car keeps its size and place (%; 0: they stay put)
    float carSize = 100.0f;
};

// VR (src/host/xr.h): gt4.ini vr and vr_*.
struct VrSettings
{
    int mode = 0;                // vr: 0 off, 1 screen (a virtual screen), 2 stereo (head-tracked stereo races)
    float screenWidth = 2.2f;    // vr_screen_width: the virtual screen's width (m)
    float screenDistance = 2.5f; // vr_screen_distance: how far in front of you it is (m)
    float ipdMm = 0.0f;          // vr_ipd: eye distance (mm; 0: the headset's)
    float eyeScale = 1.0f;       // vr_eye_scale: each eye's image size over the headset's recommendation (0.5 to 2)
    // the race HUD in stereo: a flat panel locked to your head, this far in front (m) and this wide (degrees)
    float hudDistance = 1.5f;    // vr_hud_distance
    float hudFov = 50.0f;        // vr_hud_size
};

enum class Profile { Original, OriginalHD, Enhanced };

struct Settings
{
    Profile profile = Profile::Enhanced;
    uint32_t width = 1920;   // windowed client size; fullscreen uses the display's size
    uint32_t height = 1080;
    bool fullscreen = false; // borderless window over the current monitor
    bool vsync = true;
    // 0: no cap. The window shows each game frame as it is finished: GT4 simulates one step per
    // frame at the PS2's 59.94 Hz (the VBLANK clock, src/hal/kernel.cpp), so the game's speed does
    // not depend on this. A cap below 60 drops game frames from the display.
    uint32_t maxFps = 0;
    // Races at twice the game's rate: each step the world is drawn twice, half a step back (the
    // game's own render time parameter, as GT3 Revisited does) and at the step, half a frame apart. The simulation still steps 60 times a second; a missed
    // VBLANK gets a catch-up step, so race time keeps to real time.
    // Off by default: races run uncapped with physics above 60 Hz (the default), which leaves it unused.
    bool frameInterpolation = false;
    // physics_hz = 60 | 120 | 180 | 240 | 360 ...: how often the car physics steps in a race, as ticks of
    // each 60 Hz game frame (func_0034DB30; 360 is 6 ticks, as Forza runs). 60 is the PS2's own. Replays
    // and demos recorded at 60 Hz drift apart at other rates. GT4_PHYS_DIV (ticks) overrides it. Above 60,
    // races also run uncapped (gt4_race_free, src/hal/gs.cpp) and frame_interpolation is not used.
    uint32_t physicsHz = 360;
    // grid_cars = 6..32: the most cars a race holds (the launcher's Fun stuff option; GT4_GRID_CARS overrides it).
    // 6 is GT4's own grid; more needs the port's grid extension (src/game/include/grid_ext.h).
    uint32_t gridCars = 6;
    // lap_multiplier = 1..10 (Extended Grid): GT Mode events and championships run this many times their laps, to the
    // nearest lap (gt4_career_laps, src/game/include/grid_ext.h); GT4_LAP_MULTIPLIER overrides it. 1 is GT4's own.
    float lapMultiplier = 1.0f;
    // The race options (src/game/include/race_options.h), each GT4's own way unless chosen:
    // start_type = original | rolling | standing: how ordinary races against other cars start
    uint32_t startType = 0;
    // skip_mission_wait: the missions that hold the player's car while the others drive off run that wait at speed
    bool skipMissionWait = false;
    // driving_aids = original | tcs | off: ASM and TCS in GT Mode, whatever each car is set to
    uint32_t drivingAids = 0;
    // race_gauge = original | console | sweep | heritage: the chase view's revs, gear and speed, the game's own digital
    // readout or one of the analogue gauges (src/game/runtime/dial_hud.c); GT4_RACE_GAUGE overrides it
    uint32_t raceGauge = 0;
    // Enhancements, Sharp UI (sharp_ui = true | false): the race HUD's own pictures and all lettering redrawn by hand as shapes, sharp at any
    // render scale (src/hal/hud_art.h), not upscaled; GT4_SHARP_HUD overrides it. (0.4.7's sharp_hud and 0.4.8's
    // sharp_hud_preview, from before it was finished, are no longer read.)
    bool sharpHud = true;
    AspectMode aspect = AspectMode::Native;
    // ultrawide: on a window wider than 16:9 (aspect native), races widen the 3D view to the window and keep
    // the HUD in the middle 16:9 (src/hal/ultrawide.cpp); off: pillarboxed to 16:9 like the other screens
    bool ultrawide = true;
    // Texture packs made for PCSX2, from the textures folder beside the exe (src/hal/texpack.h)
    bool texturePacks = true;
    // car_detail = original | high | ultra: how far away race cars keep their detailed models, GT4's own distances,
    // three times them (the default: no measurable cost), or ten (src/game/runtime/car_detail.c); GT4_CAR_DETAIL overrides it
    uint32_t carDetail = 1;
    // render_scale: native (0), each screen or eye drawn with the pixels it is shown with; or a number: 640 times that
    // across, whatever the window
    float renderScale = 0.0f;
    // Clarity: GT4's full-screen passes (the field copy, the colour curves) read every sample of the
    // upscaled targets instead of one per GS pixel, and the picture reaches the window filtered
    // (sharp bilinear up, averaged down) instead of point sampled. Off: the PS2's own result.
    bool clarity = true;
    // GT4's flicker filter (the field buffer blended with itself a line lower): softens the picture
    // for an interlaced TV; off on a progressive screen.
    bool deflicker = false;
    // sound_filter = ps2 | clear: how the sound chip's voices are smoothed (src/hal/spu2_filter.h). ps2:
    // the SPU2's own soft filter. clear: a sharper one, with more of the highs than a PS2 plays.
    bool clearSound = true;
    // a DualSense's adaptive triggers in races: the brake's resistance and ABS, the throttle's wheelspin
    // (src/hal/iop_pad.cpp); GT4's own Vibration option turns them off too
    bool triggerEffects = true;
    // stick_deadzone_left / _right = auto | 0..50: a controller stick's round deadzone, % of its travel. auto (-1):
    // the controller's usual one (src/hal/iop_pad.cpp, StickDeadzone)
    float stickDeadzoneLeft = -1.0f, stickDeadzoneRight = -1.0f;
    // the right stick (or J/L/I/K) turns the race camera: in-car about the eye, the chase views
    // round the car (src/game/override/race/RaceBGMPS2_RacePS2Base/func_0033EAB8.cpp); off for GT4's
    // right-stick throttle option
    bool lookCamera = true;
    // showroom_rotate: the right stick turns the car on GT4's showroom turntable, which starts turning by
    // itself again two seconds after the stick is let go; clicking the stick zooms (src/hal/look_camera.cpp)
    bool showroomRotate = true;
    // roofs_down: convertibles race with their roofs down, where GT4 has such a body (77 cars); false: as GT4, with two
    // cars on the track at most
    bool roofsDown = true;
    // The older upscaler, in no menu (ui_upscale = off | 1080p | 1440p): the menus', fonts' and HUD's 2D art
    // redrawn this many times larger on the GPU when first drawn (gs_renderer.cpp, UpscaledFor), from
    // the textures the game reads off the disc: 1 off, 3 for 1080p, 4 for 1440p
    uint32_t uiUpscale = 1;
    // Its PC font (ui_font = a font family, bundled in fonts beside the exe or installed, or a
    // .ttf/.otf file): with ui_upscale on, the game's text drawn from this font in place of the
    // upscaled glyphs (ui_font.cpp). Empty: off. TeX Gyre Adventor comes with the port.
    std::string uiFont = "TeX Gyre Adventor";
    // GT7 tone mapping (src/host/tonemap.h): tonemap = true, the SDR look; hdr = true, HDR10 out on a display
    // in Windows' HDR mode (hdr_peak: its peak in nits, 0 as Windows reports it). The picture's highlights
    // are pushed up this many times paper white first (tonemap_highlights in SDR, hdr_highlights in HDR);
    // tonemap_exposure: SDR white in the scene, in GT7's units (2.5: its 250-nit paper white).
    bool tonemap = false;
    bool hdr = false;
    float hdrPeak = 0;
    float hdrHighlights = 4.0f;
    // hdr_paper_white: HDR only, the picture's white (GT4's full white before highlights) in nits
    float hdrPaperWhite = 250.0f;
    float tonemapHighlights = 1.0f;
    float tonemapExposure = 2.5f;
    // Colour, with tone mapping or HDR on (defaults: the GT7 look): vibrance, muted colours made richer
    // (0..1); wide_gamut, HDR only: strong colours spread out towards Display P3 (0..1).
    float vibrance = 0.3f;
    float wideGamut = 0.6f;
    // Screen-space lighting (src/host/sslight.h): ambient occlusion from the race world's Z buffer
    // (ss_lighting; ss_lighting_strength 0..2; ss_lighting_radius in world units, GT4's metres)
    bool ssLighting = false;
    float ssLightingStrength = 1.5f;
    float ssLightingRadius = 1.5f;
    bool ssShadows = true; // ss_shadows: contact shadows (what overhangs a surface darkens it)
    // paint_coat: car paint's reflections drawn as a GT7-like clear coat (Fresnel, lacquer contrast), 0..1
    // (0: GT4's own). src/host/gs_renderer.cpp, PaintCoat.
    float paintCoat = 0.0f;
    // rt_shadows: the cars' sun shadows ray traced against their own triangles (DXR tier 1.1; else GT4's own)
    bool rtShadows = false;
    // sharp_textures: the 3D world's textures with mipmaps and 16x anisotropic filtering, cut-outs at half their
    // alpha, instead of the GS's bilinear filter (src/host/gs_renderer.cpp, SharpOn)
    bool sharpTextures = false;
    // scene_lines: lines a race's scene is drawn with for each column of render_scale (1 to 2; src/host/gs_renderer.cpp,
    // SceneSy): 2 the smoothest edges, 1 about half the GPU's work
    float sceneLines = 1.0f;
    // msaa: 2, 4 or 8 samples a pixel for the targets GT4 draws its 3D shapes into (src/host/gs_renderer.cpp, MsaaSamples);
    // 0 or 1: none. Resolved wherever the game reads those targets back
    uint32_t msaa = 0;
    // native_lines: the 3D scene and the shown picture drawn with exactly the lines render_scale's width goes with on the
    // screen (4: 2560x1440), no resizing in between (gs_renderer.cpp, NativeLines)
    bool nativeLines = true;
    // telemetry: the player's car over UDP in Forza's "Data Out" layout, for SimHub (src/hal/telemetry.cpp);
    // telemetry_target: ipv4:port; telemetry_format = fm7 | horizon
    bool telemetry = false;
    std::string telemetryTarget = "127.0.0.1:5300";
    bool telemetryHorizon = false;
    // discord_status: what the player is doing shown in Discord (src/host/discord.cpp); discord_app_id: the Discord
    // application it shows as (its name and pictures are set on Discord's developer site). Empty: off
    bool discordStatus = true;
    std::string discordAppId = "1583192548493500458"; // the project's own application ("Gran Turismo 4: ReGPU")
    // hud_<name> = true | false: each race HUD element shown or hidden (the Race HUD pages of the game's own
    // Options; src/game/include/hud_show.h names them, kHudKeys the keys)
    bool hud[16] = { true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true };
    // gt3_camera: GT4's own chase view follows the car's heading as loosely as GT3's did
    // (src/game/override/race/unit_00343220/func_00345658.cpp); GT4_GT3_CAMERA overrides it
    bool gt3Camera = false;
    ChaseCamSettings chase;
    WheelSettings wheel;
    TripleSettings triple;
    VrSettings vr;
    std::filesystem::path disc; // the user's own GT4 disc image (SCUS-97328)
    // The memory card in port 1: a folder in memcard beside the exe (memory_card = its name, picked on
    // the launcher's Saves page). Empty: port0. GT4_MEMCARD (a whole path) wins over it.
    std::string memoryCard;

    // The game picture inside an output of outW x outH: the largest rectangle of the chosen
    // aspect, centred (x, y, w, h).
    void PictureRect(uint32_t outW, uint32_t outH, uint32_t& x, uint32_t& y, uint32_t& w, uint32_t& h) const;
    // Aspect ratio the game should project for at this output size (fed to the camera code).
    float ProjectionAspect(uint32_t outW, uint32_t outH) const;
};

Settings& GetSettings();
bool OldRenderer(); // old_renderer = true: races drawn as before the native renderer (src/host/old_renderer.cpp)
void LoadSettings(const std::filesystem::path& ini);
// Writes the chase camera's keys into the gt4.ini LoadSettings read (other lines kept as they are)
bool SaveChaseSettings();
bool SaveTripleSettings(); // the triple screen layout keys (its in-game page)
bool SaveSharpTextures();
bool SaveSceneLines();
bool SaveVrHudSettings();  // vr_hud_distance and vr_hud_size (VR's F7 adjust mode)
// Writes keys into it: lines with those keys rewritten, missing ones added at the end after the comment header
extern const char* const kHudKeys[]; // gt4.ini's keys for Settings::hud (null-terminated)
bool SaveSettings(const std::vector<std::pair<std::string, std::string>>& want, const char* header);
// ui_upscale's value (off, 1080p, 1440p, or 2-4) as the factor: 1 off
uint32_t ParseUiUpscale(std::string v);
// car_detail's value: 0 original, 1 high, 2 ultra
uint32_t ParseCarDetail(std::string v);

// race_gauge's value: 0 original, 1 console, 2 sweep, 3 heritage
uint32_t ParseRaceGauge(std::string v);
