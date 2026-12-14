/* port: the race HUD's elements, each shown or hidden on the Options' Race HUD pages (gt4.ini hud_*,
 * src/host/settings.cpp kHudKeys in this order). gt4_hud_show(id): 1 shown, 0 hidden. */
#ifndef GT4_HUD_SHOW_H
#define GT4_HUD_SHOW_H
enum {
    HUD_MAP,       /* the course map */
    HUD_POSITION,  /* race position */
    HUD_LAP,       /* lap counter */
    HUD_CLOCK,     /* the race clock */
    HUD_LAP_TIMES, /* best and last lap */
    HUD_SPEED,     /* speedometer */
    HUD_REVS,      /* rev counter (and the analogue race gauges) */
    HUD_GEAR,      /* gear, suggested gear */
    HUD_G_METER,   /* sideways G */
    HUD_TYRES,     /* tyre wear */
    HUD_FUEL,      /* fuel (and nitrous) gauges, a hybrid's fuel economy */
    HUD_AIDS,      /* the driving aids' lights */
    HUD_PEDALS     /* throttle and brake bars */
};
#ifdef __cplusplus
extern "C" int gt4_hud_show(int id);
#else
int gt4_hud_show(int id);
#endif
#endif
