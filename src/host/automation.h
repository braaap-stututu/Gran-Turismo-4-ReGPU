// Live TCP automation & test control server for GT4 ReGPU (enabled only when GT4_CONTROL_PORT is set).
// Provides closed-loop autonomous control over menus, direct race launching, live pad/mouse/wheel input,
// per-car physics control, custom spline following, car teleportation, track spline sampling, deterministic
// stepping, DynamicsConductor state snapshots, free camera, screenshots, and guest memory inspection.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "hal/game_abi.h"

namespace host
{

// Starts the localhost TCP control server if GT4_CONTROL_PORT is set in the environment.
// No-op (zero runtime overhead) when GT4_CONTROL_PORT is unset.
void AutomationStart();
bool AutomationActive();
uint16_t AutomationPort();

// --- Live input overrides (host/HAL threads) ---
// Returns true if automation is overriding the DualShock 2 pad report.
bool AutomationPadOverride(uint16_t& buttons, uint8_t sticks[4], uint8_t& l2, uint8_t& r2, bool& replace);
// Returns next typed character for USB keyboard text input, or 0 if none.
int AutomationTakeChar();
// Returns true if automation is overriding the virtual PC mouse (works even when hidden/headless).
bool AutomationMouseOverride(bool& active, float& u, float& v, uint32_t& moveSeq, unsigned& buttons);
// Returns true if automation wants the virtual Driving Force Pro wheel reported present.
bool AutomationWheelPresent();
// Returns true if automation is overriding the virtual Driving Force Pro wheel axes/buttons.
bool AutomationWheelOverride(float& steer, float& throttle, float& brake, float& handbrake,
                             int& gear, uint32_t& buttons, uint8_t& hat);

// --- Runtime clock speed override (hal/kernel.cpp) ---
double AutomationSpeedOverride(double fallback);

// --- On-demand screenshot capture (host/gs_renderer.cpp) ---
struct AutoShotReq
{
    uint64_t id = 0;
    bool window = false;
    bool alpha = false;
    std::string path;
};
bool AutomationTakeShotReq(AutoShotReq& out);
void AutomationFinishShot(uint64_t id, bool ok, uint32_t width, uint32_t height,
                          const std::vector<uint8_t>& rgba, const std::string& path);

// --- Free camera override & live camera readback (hal/look_camera.cpp, hal/chase_camera.cpp) ---
bool AutomationCameraActive();
bool AutomationCameraView(float m[16]);
bool AutomationCameraProj(float p[16]);
void AutomationNoteCameraView(const float m[16], int kind);
void AutomationNoteCameraProj(const float p[16]);

// --- Race status & project/page notifications ---
void AutomationNoteRaceStepMode(int mode, bool driving);
void AutomationNoteProject(const char* name);
void AutomationNotePage(const char* page);
void AutomationNoteMode(const char* mode);
void AutomationNoteRenderFrame(uint32_t prims, uint32_t merged);

// --- Generalized Direct Race spec (hal/game.cpp + func_0010B290.c) ---
struct DirectRaceSpec
{
    std::string course = "nurburgring";
    std::string car = "ka_01";
    std::string race = "sample_entry_6";
    std::string mode = "single_race";
    int camera = 2;
    int gridCars = 0;       // 0 = default (kBlock/kDirtBlock or GT4_GRID_CARS)
    int laps = 0;           // 0 = default
    int startType = -1;     // -1 = default, 0 = game, 1 = rolling, 2 = standing
    bool skipCountdown = false; // immediately end 3-2-1 start hold on first race frame
    std::vector<std::string> opponents; // optional custom opponent car codes
};
// Pops the next dynamic direct-race spec queued via GT4_DIRECT_RACE_SPEC or IPC launch_race.
bool AutomationPopDirectRace(DirectRaceSpec& out);
// Returns active overrides from the current direct race (-1 / 0 if unset).
int AutomationDirectRaceLaps();
int AutomationDirectRaceStartType();
int AutomationDirectRaceGridCars();
bool AutomationHasQueuedDirectRace();

} // namespace host

// --- C ABI bridges for game-side C/C++ code (src/game/runtime/auto_race.c, ui_natives.c, etc.) ---
#ifdef __cplusplus
extern "C" {
#endif

typedef struct Gt4AutoWheelState
{
    float press;
    float slip_along;
    float grip;
    int ground;
    int surface;
    float spin_speed;
    float steer_angle;
    float load;
    float fx;
    float fy;
} Gt4AutoWheelState;

typedef struct Gt4AutoCarState
{
    int index;
    int driver_kind; // 0=human, 1=bspec, 2=ai
    int rank;
    int lap;
    int sector;
    int gear;
    uint32_t addr;
    char car_name[64];
    int drivetrain;     // 0=FR, 1=FF, 2=4WD/other
    int layout_raw;     // data[0x234]
    int hold_timer;     // car+0x5BE (state->m4BA)
    int active_hold;    // car+0x5C0 (state->m4BC)
    int auto_mode;      // car+0x56B (state->m467)
    int car_countdown;  // COUNTDOWN(conductor, i)
    int shift_state;    // car+0x626 (state->m522)
    int tcs_state;      // car+0x6FD (state->m5F9)
    unsigned lap_start_ms;
    unsigned current_lap_ms;
    float pos[3];
    float vel[3];
    float speed;
    float pitch, roll, yaw;
    float yaw_rate, pitch_rate, roll_rate;
    float rpm, rpm_max, rpm_idle;
    float throttle, throttle_effective, brake, handbrake, steer;
    float abs_level, tcs_level;
    float v_long, v_lat, a_long, a_lat;
    float course_v;
    float fuel, fuel_max, boost;
    Gt4AutoWheelState wheel[4];
} Gt4AutoCarState;

typedef struct Gt4AutoRaceMeta
{
    unsigned step_serial;
    unsigned race_clock_ms;
    int run_mode;
    int countdown;
    float course_length;
    int car_count;
    int total_laps;
    int start_type_used;
    int phys_div;
    int phys_ai_div;
    uint32_t race_base_addr;
    uint32_t race_org_addr;
    uint32_t conductor_addr;
    char course_code[64];
    char race_label[64];
} Gt4AutoRaceMeta;

typedef struct Gt4AutoTeleportCmd
{
    int car;
    int by_track;       // 0 = world (x,y,z,heading), 1 = track (distance, lane, lateral)
    float x, y, z;
    float heading;
    float distance;
    int lane;
    float lateral;
    int set_speed;
    float speed;        // m/s
    int set_lap;
    int lap;
    int sync_sector;
    int skip_countdown; // 1 = clear start countdown / grid hold when teleporting
} Gt4AutoTeleportCmd;

typedef struct Gt4AutoAiCmd
{
    int car;
    int set_mode;       // 0=no change, 1=set driver_mode (0=human,1=bspec,2=ai)
    int driver_mode;
    int set_lane;       // 0=no change, 1=call func_004639E0(pilot, lane)
    int lane;
    int send_bspec;     // 0=no, 1=call DynamicsConductor__BSpecCommand
    int bspec_cmd;
    int bspec_arg;
} Gt4AutoAiCmd;

typedef struct Gt4AutoCourseSampleReq
{
    uint64_t id;
    int lane;
    float step_m;
} Gt4AutoCourseSampleReq;

typedef struct Gt4AutoCoursePoint
{
    float d;
    float x, y, z;
    float heading;
    int point_id;
} Gt4AutoCoursePoint;

typedef struct Gt4AutoSnapshotCmd
{
    uint64_t id;
    int save; // 1 = save, 0 = load
    char slot[64];
} Gt4AutoSnapshotCmd;

typedef struct Gt4AutoCarControl
{
    int active;
    float steer;     // -1 (left) .. +1 (right)
    float throttle;  // 0 .. 1
    float brake;     // 0 .. 1
    float handbrake; // 0 .. 1
    int boost;       // 0 or 1
    int set_gear;    // 0 = no override, 1 = force gear
    int gear;
} Gt4AutoCarControl;

// Race-step gate (deterministic pause / step(N)) and state publication.
// gt4_auto_race_gate_wait returns 1 to proceed with the physics step, or 0 if woken while paused
// only to service queued commands (teleport/ai/sample/snapshot) without advancing physics.
int GT4_GAME_ABI gt4_auto_active(void);
int GT4_GAME_ABI gt4_auto_race_gate_wait(unsigned step_serial);
void GT4_GAME_ABI gt4_auto_race_gate_end(unsigned step_serial);
void GT4_GAME_ABI gt4_auto_publish_race(const Gt4AutoRaceMeta* meta, const Gt4AutoCarState* cars);
int GT4_GAME_ABI gt4_auto_take_skip_countdown(void);
void GT4_GAME_ABI gt4_auto_finish_skip_countdown(int ok);

// Queued game-thread race commands (drained in auto_race.c at start of RaceBase__updateRace).
int GT4_GAME_ABI gt4_auto_take_teleport(Gt4AutoTeleportCmd* out);
void GT4_GAME_ABI gt4_auto_finish_teleport(int ok, const char* msg);
int GT4_GAME_ABI gt4_auto_take_ai(Gt4AutoAiCmd* out);
void GT4_GAME_ABI gt4_auto_finish_ai(int ok, const char* msg);
int GT4_GAME_ABI gt4_auto_take_course_sample(Gt4AutoCourseSampleReq* out);
void GT4_GAME_ABI gt4_auto_finish_course_sample(uint64_t id, int ok, float course_length,
                                                int count, const Gt4AutoCoursePoint* pts);
int GT4_GAME_ABI gt4_auto_take_snapshot(Gt4AutoSnapshotCmd* out);
void GT4_GAME_ABI gt4_auto_save_snapshot_data(uint64_t id, const char* slot,
                                              const void* cond, unsigned cond_size,
                                              const void* ext, unsigned ext_size);
int GT4_GAME_ABI gt4_auto_load_snapshot_data(uint64_t id, const char* slot,
                                             void* cond, unsigned cond_size,
                                             void* ext, unsigned ext_size);
int GT4_GAME_ABI gt4_auto_take_race_exit(void);

// Per-car control query (called from func_00349FD0 override once per 60 Hz step per car).
int GT4_GAME_ABI gt4_auto_car_control(int car_index, float x, float y, float z,
                                      float vx, float vy, float vz, float yaw, float speed,
                                      Gt4AutoCarControl* out);

// UI tree introspection (called from ui_natives.c / input_natives.c / func_003EBF40.cpp).
void GT4_GAME_ABI gt4_auto_ui_begin_frame(uint32_t root_win, uint32_t focus_widget, uint32_t hover_widget,
                                          float cursor_x, float cursor_y, int pointer_shown);
void GT4_GAME_ABI gt4_auto_ui_widget(uint32_t widget, uint32_t parent, uint32_t vtable,
                                     float x, float y, float w, float h,
                                     int visible, int enabled, int focused, const char* text);
void GT4_GAME_ABI gt4_auto_race_menu_begin(uint32_t item);
void GT4_GAME_ABI gt4_auto_race_menu_node(uint32_t node, float x, float y, int current);
int GT4_GAME_ABI gt4_auto_ui_take_focus(uint32_t* out_widget);

// Direct race extended C bridges (called from func_0010B290.c).
int GT4_GAME_ABI gt4_auto_direct_race_next(char* course, int cn, char* car, int carn,
                                           char* race, int rn, char* mode, int mn,
                                           int* camera, int* grid_cars, int* opp_count);
int GT4_GAME_ABI gt4_auto_direct_race_opponent(int index, char* out, int n);
int GT4_GAME_ABI gt4_auto_direct_race_laps(void);
int GT4_GAME_ABI gt4_auto_direct_race_start_type(void);
int GT4_GAME_ABI gt4_auto_direct_race_grid_cars(void);

#ifdef __cplusplus
}
#endif
