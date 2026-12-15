/* The race options (gt4.ini, the launcher's Racing panel, the game's own Options screen): how a race starts, the
 * waits in the driving missions and the driving aids. The game's own ways unless chosen. src/hal/game.cpp reads
 * the settings; GT4_START_TYPE, GT4_SKIP_MISSION_WAIT and GT4_DRIVING_AIDS override them in test runs. */
#ifndef GT4_RACE_OPTIONS_H
#define GT4_RACE_OPTIONS_H
#ifdef __cplusplus
#define GT4_RO_C extern "C"
#else
#define GT4_RO_C extern
#endif
/* start_type: 0 the course's own, 1 rolling, 2 standing */
#define GT4_START_GAME 0
#define GT4_START_ROLLING 1
#define GT4_START_STANDING 2
GT4_RO_C int gt4_start_type(void);
/* skip_mission_wait: 1 runs the seconds a mission holds the player's car at speed */
GT4_RO_C int gt4_skip_mission_wait(void);
/* driving_aids in GT Mode: 0 each car's own settings, 1 TCS only, 2 none */
GT4_RO_C int gt4_driving_aids(void);
GT4_RO_C void gt4_dbg(const char *, ...);
#endif
