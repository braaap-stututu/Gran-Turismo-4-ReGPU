#include "hal/game_abi.h"
#include "settings.h"
#include "settings_profile.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <windows.h>

#include "hal/cockpit_seat.h"
#include "cockpit_dash.h"
#include "cockpit_wheel.h"
#include "log.h"

namespace
{
Settings g_settings;
std::filesystem::path g_iniPath; // the gt4.ini LoadSettings read (or would have)

float ParseFloat(const std::string& v, float lo, float hi, float def)
{
    char* end = nullptr;
    const double d = std::strtod(v.c_str(), &end);
    return end == v.c_str() ? def : std::clamp(float(d), lo, hi);
}

// the chase camera's keys: name, field, range (as the in-race page has them)
struct ChaseKey
{
    const char* name;
    float ChaseCamSettings::*field;
    float lo, hi;
};
const ChaseKey kChaseKeys[] = {
    { "chase_fov", &ChaseCamSettings::fov, 35.0f, 95.0f },
    { "chase_distance", &ChaseCamSettings::distance, 3.0f, 14.0f },
    { "chase_height", &ChaseCamSettings::height, 0.5f, 6.0f },
    { "chase_tilt", &ChaseCamSettings::tilt, -10.0f, 25.0f },
    { "chase_swing", &ChaseCamSettings::swing, 0.0f, 100.0f },
    { "chase_smoothing", &ChaseCamSettings::smoothing, 0.0f, 100.0f },
    { "chase_look_ahead", &ChaseCamSettings::lookAhead, 0.0f, 10.0f },
    { "chase_speed_fov", &ChaseCamSettings::speedFov, 0.0f, 25.0f },
    { "chase_speed_distance", &ChaseCamSettings::speedDistance, -2.0f, 4.0f },
    { "chase_shake", &ChaseCamSettings::shake, 0.0f, 100.0f },
    { "chase_fov_distance", &ChaseCamSettings::fovDistance, 0.0f, 100.0f },
};

// a float as gt4.ini has it: up to 2 decimals, no trailing zeros
std::string FloatText(float v)
{
    long long c = std::llround(double(v) * 100.0);
    std::string s = c < 0 ? "-" : "";
    c = c < 0 ? -c : c;
    s += std::to_string(c / 100);
    if (c % 100)
    {
        s += '.';
        s += char('0' + (c % 100) / 10);
        if (c % 10)
            s += char('0' + c % 10);
    }
    return s;
}

std::string Trim(std::string s)
{
    auto notSpace = [](unsigned char c) { return !std::isspace(c); };
    s.erase(s.begin(), std::find_if(s.begin(), s.end(), notSpace));
    s.erase(std::find_if(s.rbegin(), s.rend(), notSpace).base(), s.end());
    return s;
}

bool ParseBool(const std::string& v) { return v == "1" || v == "true" || v == "yes" || v == "on"; }

float AspectOf(AspectMode mode, float native)
{
    switch (mode)
    {
    case AspectMode::Wide: return 16.0f / 9.0f;
    case AspectMode::Classic: return 4.0f / 3.0f;
    // Native fills the window up to 16:9: the HUD and menus are laid out for 16:9 at most, so this is
    // their rectangle on a wider window too (races fill the rest: src/hal/ultrawide.cpp).
    default: return std::min(native, 16.0f / 9.0f);
    }
}
}

Settings& GetSettings() { return g_settings; }

// gt4.ini's keys for Settings::hud, in hud_show.h's order
const char* const kHudKeys[] = { "hud_map", "hud_position", "hud_lap", "hud_clock", "hud_lap_times", "hud_speed", "hud_revs", "hud_gear",
                                 "hud_g_meter", "hud_tyres", "hud_fuel", "hud_aids", "hud_pedals", nullptr };

// ui_upscale: the display it is for (1080p: 3x the PS2's art, 1440p: 4x), or the factor itself (2-4)
uint32_t ParseUiUpscale(std::string v)
{
    std::transform(v.begin(), v.end(), v.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    if (v == "1080p" || v == "1080")
        return 3;
    if (v == "1440p" || v == "1440")
        return 4;
    const unsigned long n = std::strtoul(v.c_str(), nullptr, 10);
    return n >= 2 && n <= 4 ? uint32_t(n) : 1;
}

uint32_t ParseCarDetail(std::string v)
{
    std::transform(v.begin(), v.end(), v.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return v == "original" ? 0 : v == "ultra" ? 2 : 1;
}

uint32_t ParseRaceGauge(std::string v)
{
    std::transform(v.begin(), v.end(), v.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return v == "console" ? 1 : v == "sweep" ? 2 : v == "heritage" ? 3 : 0;
}

void Settings::PictureRect(uint32_t outW, uint32_t outH, uint32_t& x, uint32_t& y, uint32_t& w, uint32_t& h) const
{
    const float native = outH ? float(outW) / float(outH) : 1.0f;
    const float want = std::min(AspectOf(aspect, native), native); // never wider than the output
    if (want >= native - 1e-4f)
    {
        x = 0, y = 0, w = outW, h = outH;
        return;
    }
    // Narrower than the output: pillarbox. (A wider-than-output aspect is never letterboxed:
    // the picture always fills the height.)
    w = std::max<uint32_t>(1, uint32_t(float(outH) * want + 0.5f));
    h = outH;
    x = (outW - w) / 2;
    y = 0;
}

float Settings::ProjectionAspect(uint32_t outW, uint32_t outH) const
{
    uint32_t x, y, w, h;
    PictureRect(outW, outH, x, y, w, h);
    return h ? float(w) / float(h) : 4.0f / 3.0f;
}

static SettingsProfile ReadProfile(std::istream& in, SettingsProfile::Keys* entries = nullptr)
{
    SettingsProfile profile;
    std::string line;
    while (std::getline(in, line))
    {
        if (auto hash = line.find('#'); hash != std::string::npos)
            line.resize(hash);
        const auto eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        std::string key = Trim(line.substr(0, eq)), value = Trim(line.substr(eq + 1));
        std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        profile.Note(key, value);
        if (entries)
            entries->emplace_back(std::move(key), std::move(value));
    }
    return profile;
}

void LoadSettings(const std::filesystem::path& ini)
{
    g_iniPath = ini;
    std::ifstream in(ini);
    if (!in)
        Log("settings: %s not found, using defaults", ini.string().c_str());
    SettingsProfile::Keys entries;
    const auto profile = ReadProfile(in, &entries);
    Settings& s = g_settings;
    s = profile.Defaults();
    Log("settings: profile %s%s", ProfileName(s.profile), profile.Legacy() ? " (legacy settings)" : "");
    for (const auto& [key, value] : entries)
    {
        if (key == "width") s.width = uint32_t(std::strtoul(value.c_str(), nullptr, 10));
        else if (key == "height") s.height = uint32_t(std::strtoul(value.c_str(), nullptr, 10));
        else if (key == "fullscreen") s.fullscreen = ParseBool(value);
        else if (key == "vsync") s.vsync = ParseBool(value);
        else if (key == "max_fps") s.maxFps = uint32_t(std::strtoul(value.c_str(), nullptr, 10));
        else if (key == "frame_interpolation") s.frameInterpolation = ParseBool(value);
        else if (key == "settings_version" || key == "profile") {} // already applied
        else if (key == "physics_hz") s.physicsHz = std::clamp(uint32_t(std::strtoul(value.c_str(), nullptr, 10) + 30) / 60, 1u, 16u) * 60;
        else if (key == "grid_cars") s.gridCars = std::clamp(uint32_t(std::strtoul(value.c_str(), nullptr, 10)), 6u, 64u);
        else if (key == "lap_multiplier") s.lapMultiplier = std::clamp(float(std::atof(value.c_str())), 1.0f, 10.0f);
        else if (key == "start_type") s.startType = value == "rolling" ? 1 : value == "standing" ? 2 : 0;
        else if (key == "skip_mission_wait") s.skipMissionWait = ParseBool(value);
        else if (key == "driving_aids") s.drivingAids = value == "tcs" ? 1 : value == "off" ? 2 : 0;
        else if (key == "sharp_ui") s.sharpHud = ParseBool(value);
        else if (key == "race_gauge") s.raceGauge = ParseRaceGauge(value);
        else if (key == "render_scale") s.renderScale = value == "native" || value == "auto" || std::atof(value.c_str()) <= 0.0 ? 0.0f : std::clamp(float(std::atof(value.c_str())), 0.25f, 8.0f);
        else if (key == "car_detail") s.carDetail = ParseCarDetail(value);
        else if (key == "texture_packs") s.texturePacks = ParseBool(value);
        else if (key == "clarity") s.clarity = ParseBool(value);
        else if (key == "deflicker") s.deflicker = ParseBool(value);
        else if (key == "sound_filter") s.clearSound = value == "clear";
        else if (key == "stick_deadzone_left") s.stickDeadzoneLeft = value == "auto" ? -1.0f : ParseFloat(value, 0.0f, 50.0f, -1.0f);
        else if (key == "stick_deadzone_right") s.stickDeadzoneRight = value == "auto" ? -1.0f : ParseFloat(value, 0.0f, 50.0f, -1.0f);
        else if (key == "trigger_effects") s.triggerEffects = ParseBool(value);
        else if (key == "look_camera") s.lookCamera = ParseBool(value);
        else if (key == "showroom_rotate") s.showroomRotate = ParseBool(value);
        else if (key == "roofs_down") s.roofsDown = ParseBool(value);
        else if (key == "ui_upscale") s.uiUpscale = ParseUiUpscale(value);
        else if (key == "ui_font") s.uiFont = value;
        else if (key == "disc") s.disc = value;
        else if (key == "old_renderer") {} // read before the renderer starts (old_renderer.cpp)
        else if (key == "game_32bit") {} // the launcher's: which build it starts (gt4pc-x86.exe, the 32-bit fallback)
        else if (key == "telemetry") s.telemetry = ParseBool(value);
        else if (key == "telemetry_target") s.telemetryTarget = value;
        else if (key == "discord_status") s.discordStatus = ParseBool(value);
        else if (key == "discord_app_id") s.discordAppId = value;
        else if (key == "telemetry_format") s.telemetryHorizon = value == "horizon" || value == "fh" || value == "fh4" || value == "fh5";
        else if (key == "memory_card") s.memoryCard = value;
        else if (key == "gt3_camera") s.gt3Camera = ParseBool(value);
        else if (key == "chase_camera") s.chase.inCycle = ParseBool(value);
        else if (key == "chase_orbit")
        {
            std::string v = value;
            std::transform(v.begin(), v.end(), v.begin(), [](unsigned char ch) { return char(std::tolower(ch)); });
            s.chase.orbit = v == "rear" || v == "0" ? 0 : v == "front" || v == "2" ? 2 : 1;
        }
        else if (key.rfind("chase_", 0) == 0)
        {
            bool known = false;
            for (const ChaseKey& k : kChaseKeys)
                if (key == k.name)
                    s.chase.*k.field = ParseFloat(value, k.lo, k.hi, s.chase.*k.field), known = true;
            if (!known)
                Log("settings: unknown key '%s'", key.c_str());
        }
        else if (key.rfind("cockpit_", 0) == 0)
        {
            if (!SeatKey(key, value) && !dash::SettingsKey(key, value) && !ownwheel::SettingsKey(key, value))
                Log("settings: unknown key '%s'", key.c_str());
        }
        else if (key.rfind("hud_", 0) == 0)
        {
            bool known = false;
            for (int i = 0; kHudKeys[i]; i++)
                if (key == kHudKeys[i])
                    s.hud[i] = ParseBool(value), known = true;
            if (!known)
                Log("settings: unknown key '%s'", key.c_str());
        }
        else if (key == "wheel") s.wheel.device = value;
        else if (key == "wheel_rotation") s.wheel.rotation = ParseFloat(value, 90.0f, 2520.0f, s.wheel.rotation);
        else if (key == "wheel_deadzone") s.wheel.deadzone = ParseFloat(value, 0.0f, 20.0f, s.wheel.deadzone);
        else if (key == "wheel_steer") s.wheel.steer = value;
        else if (key == "wheel_throttle") s.wheel.throttle = value;
        else if (key == "wheel_brake") s.wheel.brake = value;
        else if (key == "wheel_clutch") s.wheel.clutch = value;
        else if (key == "ffb_gain") s.wheel.gain = ParseFloat(value, 0.0f, 100.0f, s.wheel.gain);
        else if (key == "ffb_spring") s.wheel.spring = ParseFloat(value, 0.0f, 200.0f, s.wheel.spring);
        else if (key == "ffb_damper") s.wheel.damper = ParseFloat(value, 0.0f, 200.0f, s.wheel.damper);
        else if (key == "ffb_constant") s.wheel.constant = ParseFloat(value, 0.0f, 200.0f, s.wheel.constant);
        else if (key == "ffb_invert") s.wheel.invert = ParseBool(value);
        else if (key == "ultrawide")
            s.ultrawide = ParseBool(value);
        else if (key == "triple") s.triple.on = ParseBool(value);
        else if (key == "tonemap") s.tonemap = ParseBool(value);
        else if (key == "hdr") s.hdr = ParseBool(value);
        else if (key == "hdr_peak") s.hdrPeak = ParseFloat(value, 0.0f, 10000.0f, s.hdrPeak);
        else if (key == "hdr_highlights") s.hdrHighlights = ParseFloat(value, 0.0f, 20.0f, s.hdrHighlights);
        else if (key == "hdr_paper_white") s.hdrPaperWhite = ParseFloat(value, 80.0f, 1000.0f, s.hdrPaperWhite);
        else if (key == "tonemap_highlights") s.tonemapHighlights = ParseFloat(value, 0.0f, 5.0f, s.tonemapHighlights);
        else if (key == "ss_lighting") s.ssLighting = ParseBool(value);
        else if (key == "ss_lighting_strength") s.ssLightingStrength = ParseFloat(value, 0.0f, 2.0f, s.ssLightingStrength);
        else if (key == "rt_shadows") s.rtShadows = ParseBool(value);
        else if (key == "paint_coat") s.paintCoat = ParseFloat(value, 0.0f, 1.0f, s.paintCoat);
        else if (key == "native_lines") s.nativeLines = ParseBool(value);
        else if (key == "scene_lines") s.sceneLines = ParseFloat(value, 1.0f, 2.0f, s.sceneLines);
        else if (key == "msaa") s.msaa = uint32_t(std::clamp(std::atoi(value.c_str()), 0, 8));
        else if (key == "sharp_textures") s.sharpTextures = ParseBool(value);
        else if (key == "ss_shadows") s.ssShadows = ParseBool(value);
        else if (key == "ss_lighting_radius") s.ssLightingRadius = ParseFloat(value, 0.2f, 6.0f, s.ssLightingRadius);
        else if (key == "vibrance") s.vibrance = ParseFloat(value, 0.0f, 1.0f, s.vibrance);
        else if (key == "wide_gamut") s.wideGamut = ParseFloat(value, 0.0f, 1.0f, s.wideGamut);
        else if (key == "tonemap_exposure") s.tonemapExposure = ParseFloat(value, 0.5f, 10.0f, s.tonemapExposure);
        else if (key == "vr") s.vr.mode = value == "stereo" ? 2 : value == "screen" ? 1 : 0;
        else if (key == "vr_screen_width") s.vr.screenWidth = ParseFloat(value, 0.5f, 10.0f, s.vr.screenWidth);
        else if (key == "vr_screen_distance") s.vr.screenDistance = ParseFloat(value, 0.5f, 20.0f, s.vr.screenDistance);
        else if (key == "vr_hud_distance") s.vr.hudDistance = ParseFloat(value, 0.3f, 20.0f, s.vr.hudDistance);
        else if (key == "vr_hud_size") s.vr.hudFov = ParseFloat(value, 15.0f, 100.0f, s.vr.hudFov);
        else if (key == "vr_ipd") s.vr.ipdMm = ParseFloat(value, 0.0f, 80.0f, s.vr.ipdMm);
        else if (key == "vr_eye_scale") s.vr.eyeScale = ParseFloat(value, 0.5f, 2.0f, s.vr.eyeScale);
        else if (key == "triple_mode") s.triple.physical = value == "physical";
        else if (key == "triple_fov") s.triple.fov = ParseFloat(value, 0.0f, 150.0f, s.triple.fov);
        else if (key == "triple_angle") s.triple.angle = ParseFloat(value, 0.0f, 89.0f, s.triple.angle);
        else if (key == "triple_bezel") s.triple.bezel = ParseFloat(value, -20.0f, 30.0f, s.triple.bezel);
        else if (key == "triple_diag") s.triple.diag = ParseFloat(value, 5.0f, 100.0f, s.triple.diag);
        else if (key == "triple_dist") s.triple.dist = ParseFloat(value, 20.0f, 500.0f, s.triple.dist);
        else if (key == "triple_bezel_mm") s.triple.bezelMm = ParseFloat(value, 0.0f, 200.0f, s.triple.bezelMm);
        else if (key == "triple_car_size") s.triple.carSize = ParseFloat(value, 0.0f, 100.0f, s.triple.carSize);
        else if (key == "triple_gap_mm") s.triple.gapMm = ParseFloat(value, 0.0f, 500.0f, s.triple.gapMm);
        else if (key == "triple_angle_left") s.triple.angleLeft = ParseFloat(value, 0.0f, 89.0f, s.triple.angleLeft);
        else if (key == "triple_angle_right") s.triple.angleRight = ParseFloat(value, 0.0f, 89.0f, s.triple.angleRight);
        else if (key == "triple_resolution" || key == "triple_fullscreen" || key == "vr_resolution" || key == "vr_mode") {} // the launcher's (a Triple screens / VR run's window: GT4_RESOLUTION, GT4_FULLSCREEN)
        else if (key == "aspect")
            s.aspect = value == "16:9" ? AspectMode::Wide : value == "4:3" ? AspectMode::Classic : AspectMode::Native;
        else
            Log("settings: unknown key '%s'", key.c_str());
    }
    // A run the launcher's Triple screens or VR tab started: that mode, and its window, for this run only (gt4.ini keeps
    // triple = false and vr = off, so the Play tab's runs are on one screen). GT4_TRIPLE=1, GT4_VR=stereo|screen,
    // GT4_RESOLUTION=WIDTHxHEIGHT, GT4_FULLSCREEN=0|1.
    if (const char* e = getenv("GT4_TRIPLE"); e && *e)
        s.triple.on = ParseBool(e);
    if (const char* e = getenv("GT4_VR"); e && *e)
        s.vr.mode = std::string(e) == "stereo" ? 2 : std::string(e) == "screen" ? 1 : 0;
    if (const char* e = getenv("GT4_RESOLUTION"); e && *e)
    {
        unsigned w = 0, h = 0;
        if (sscanf(e, "%ux%u", &w, &h) == 2 && w && h)
            s.width = w, s.height = h;
    }
    if (const char* e = getenv("GT4_FULLSCREEN"); e && *e)
        s.fullscreen = ParseBool(e);
    profile.Migrate(s);
    if (OldRenderer())
    {
        s.nativeLines = s.sharpTextures = s.ssLighting = s.rtShadows = false, s.paintCoat = 0.0f, s.msaa = 0, s.sceneLines = 2.0f;
        Log("settings: the old renderer (old_renderer = true): the native renderer and its effects are off");
    }
    Log("settings: chase camera %s, orbit %d (0 rear, 1 middle, 2 front), fov %.0f, distance %.1f m, height %.1f m, tilt %.1f, swing %.0f %%, smoothing %.0f %%, look ahead %.2f m, speed fov %.0f, speed pull-back %.1f m, shake %.0f %%",
        s.chase.inCycle ? "in the view cycle" : "off", s.chase.orbit, s.chase.fov, s.chase.distance, s.chase.height, s.chase.tilt, s.chase.swing, s.chase.smoothing, s.chase.lookAhead, s.chase.speedFov,
        s.chase.speedDistance, s.chase.shake);
    if (s.vr.mode)
    {
        if (s.triple.on)
            Log("settings: VR is on: triple screen off"), s.triple.on = false;
        Log("settings: VR %s (virtual screen %.1f m wide at %.1f m, ipd %.0f mm (0: the headset's), eye scale %.2f)", s.vr.mode == 2 ? "stereo" : "screen", s.vr.screenWidth, s.vr.screenDistance,
            s.vr.ipdMm, s.vr.eyeScale);
    }
    if (s.triple.on)
        Log("settings: triple screen, %s layout (fov %.1f, angle %.1f, bezel %.1f deg; diag %.1f in, dist %.0f cm, bezel %.0f mm, gap %.0f mm, angles %.1f / %.1f)", s.triple.physical ? "physical" : "auto",
            s.triple.fov, s.triple.angle, s.triple.bezel, s.triple.diag, s.triple.dist, s.triple.bezelMm, s.triple.gapMm, s.triple.angleLeft, s.triple.angleRight);
    s.width = std::max<uint32_t>(s.width, 320);
    s.height = std::max<uint32_t>(s.height, 240);
    Log("settings: %ux%u%s, aspect %s, vsync %d, max fps %u (0: none), frame interpolation %d, physics %u Hz, scale %.2f (0: native), sharp ui %d, clear sound %d, ui upscale %ux, ui font '%s'", s.width, s.height, s.fullscreen ? " fullscreen" : "",
        s.aspect == AspectMode::Native ? "native" : s.aspect == AspectMode::Wide ? "16:9" : "4:3", s.vsync, s.maxFps, s.frameInterpolation, s.physicsHz, s.renderScale, s.sharpHud, s.clearSound, s.uiUpscale, s.uiFont.c_str());
}

// whether a race HUD element is shown (src/game/include/hud_show.h's ids)
extern "C" int GT4_GAME_ABI gt4_hud_show(int id)
{
    return id < 0 || id >= 16 || GetSettings().hud[id] ? 1 : 0;
}

// the race camera override asks (game code cannot include the host headers)
extern "C" int gt4_look_camera(void)
{
    return GetSettings().lookCamera ? 1 : 0;
}

// GT4's chase view with GT3's slower follow (game code asks each step, so a change shows at once)
extern "C" int GT4_GAME_ABI gt4_gt3_camera(void)
{
    static const int forced = [] { const char* e = std::getenv("GT4_GT3_CAMERA"); return e ? (ParseBool(e) ? 1 : 0) : -1; }();
    return forced >= 0 ? forced : GetSettings().gt3Camera ? 1 : 0;
}

// Keys written into gt4.ini in place (each where it stands; ones not there yet at the end, under
// header), the rest of the file as it was (Win32 file I/O: no CRT stdio in host code); what: for the log
static bool SaveKeys(std::vector<std::pair<std::string, std::string>> want, const char* header, const char* what)
{
    if (g_iniPath.empty())
        return false;
    std::string text;
    if (HANDLE f = CreateFileW(g_iniPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr); f != INVALID_HANDLE_VALUE)
    {
        LARGE_INTEGER size{};
        if (GetFileSizeEx(f, &size) && size.QuadPart < (1 << 20))
        {
            text.resize(size_t(size.QuadPart));
            DWORD got = 0;
            if (!ReadFile(f, text.data(), DWORD(text.size()), &got, nullptr))
                got = 0;
            text.resize(got);
        }
        CloseHandle(f);
    }
    // Respect launcher changes made since the game started.
    std::istringstream current(text);
    ReadProfile(current).PrepareSave(want, g_settings);
    std::vector<bool> done(want.size(), false);
    std::string out;
    const bool crlf = text.find("\r\n") != std::string::npos || text.empty();
    const char* nl = crlf ? "\r\n" : "\n";
    size_t at = 0;
    while (at < text.size())
    {
        size_t end = text.find('\n', at);
        std::string line = text.substr(at, end == std::string::npos ? std::string::npos : end - at);
        at = end == std::string::npos ? text.size() : end + 1;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        std::string body = line;
        if (auto hash = body.find('#'); hash != std::string::npos)
            body.resize(hash);
        if (const auto eq = body.find('='); eq != std::string::npos)
        {
            std::string key = Trim(body.substr(0, eq));
            std::transform(key.begin(), key.end(), key.begin(), [](unsigned char ch) { return char(std::tolower(ch)); });
            for (size_t i = 0; i < want.size(); i++)
                if (key == want[i].first)
                {
                    line = done[i] ? std::string() : want[i].first + " = " + want[i].second;
                    done[i] = true;
                    break;
                }
        }
        out += line;
        out += nl;
    }
    bool wroteHeader = false;
    for (size_t i = 0; i < want.size(); i++)
        if (!done[i])
        {
            if (!wroteHeader)
                out += header ? header : "", out += nl, wroteHeader = true;
            out += want[i].first + " = " + want[i].second + nl;
        }
    // through a temporary file, so a failed write leaves the old gt4.ini
    std::filesystem::path tmp = g_iniPath;
    tmp += L".tmp";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE)
    {
        Log("settings: could not write %s (error %lu)", tmp.string().c_str(), GetLastError());
        return false;
    }
    DWORD put = 0;
    const bool ok = WriteFile(f, out.data(), DWORD(out.size()), &put, nullptr) && put == out.size();
    CloseHandle(f);
    if (!ok || !MoveFileExW(tmp.c_str(), g_iniPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        // a replace can be refused (error 5) while something else has gt4.ini open: written in place then
        const DWORD err = GetLastError();
        DeleteFileW(tmp.c_str());
        bool inPlace = false;
        if (ok)
        {
            HANDLE g = CreateFileW(g_iniPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (g != INVALID_HANDLE_VALUE)
            {
                DWORD n = 0;
                inPlace = WriteFile(g, out.data(), DWORD(out.size()), &n, nullptr) && n == out.size();
                CloseHandle(g);
            }
        }
        if (!inPlace)
        {
            Log("settings: could not write %s (error %lu, then %lu)", g_iniPath.string().c_str(), err, GetLastError());
            return false;
        }
        Log("settings: %s rewritten in place (its replace was refused: error %lu)", g_iniPath.string().c_str(), err);
    }
    Log("settings: %s saved to %s", what, g_iniPath.string().c_str());
    return true;
}

// Keys into gt4.ini (SaveKeys), for the game's own pages
bool SaveSettings(const std::vector<std::pair<std::string, std::string>>& want, const char* header)
{
    return SaveKeys(want, header, "settings");
}

// the chase camera's keys
bool SaveChaseSettings()
{
    const ChaseCamSettings& c = g_settings.chase;
    static const char* const kOrbit[3] = { "rear", "middle", "front" };
    std::vector<std::pair<std::string, std::string>> want{ { "chase_camera", c.inCycle ? "true" : "false" },
                                                           { "chase_orbit", kOrbit[std::clamp(c.orbit, 0, 2)] } };
    for (const ChaseKey& k : kChaseKeys)
        want.emplace_back(k.name, FloatText(c.*k.field));
    return SaveKeys(want, "# the chase camera (its page: the race pause menu, Select / Tab)", "chase camera");
}

// The triple screen layout as its in-game page (F7, hal/triple.cpp) left it (not triple itself: the
// launcher turns that on per run)
bool SaveTripleSettings()
{
    const TripleSettings& t = g_settings.triple;
    const std::vector<std::pair<std::string, std::string>> want{
        { "triple_mode", t.physical ? "physical" : "auto" }, { "triple_fov", FloatText(t.fov) },          { "triple_angle", FloatText(t.angle) },
        { "triple_bezel", FloatText(t.bezel) },              { "triple_diag", FloatText(t.diag) },        { "triple_dist", FloatText(t.dist) },
        { "triple_bezel_mm", FloatText(t.bezelMm) },         { "triple_gap_mm", FloatText(t.gapMm) },     { "triple_angle_left", FloatText(t.angleLeft) },
        { "triple_angle_right", FloatText(t.angleRight) },
        { "triple_car_size", FloatText(t.carSize) },
    };
    return SaveKeys(want, "# triple screen layout (its in-game page: F7)", "triple screen layout");
}

bool SaveSharpTextures()
{
    return SaveKeys({ { "sharp_textures", g_settings.sharpTextures ? "true" : "false" } }, "# sharper textures in the 3D world (F6 in the game)", "sharp textures");
}

bool SaveSceneLines()
{
    return SaveKeys({ { "scene_lines", FloatText(g_settings.sceneLines) } }, "# lines the 3D scene is drawn with: 2 smoothest, 1.5, 1 fastest (F5 in the game)", "scene lines");
}

bool SaveVrHudSettings()
{
    const VrSettings& v = g_settings.vr;
    const std::vector<std::pair<std::string, std::string>> want{ { "vr_hud_distance", FloatText(v.hudDistance) }, { "vr_hud_size", FloatText(v.hudFov) } };
    return SaveKeys(want, "# VR race HUD (its in-game adjust mode: F7)", "VR HUD");
}

// the game side asks (it cannot include the host headers): the chase camera's settings, read each picture
extern "C" const ChaseCamSettings* gt4_chase_settings(void)
{
    return &GetSettings().chase;
}
extern "C" int GT4_GAME_ABI gt4_roofs_down() { return GetSettings().roofsDown; }
