#pragma once
/* The per-card cheats the launcher's Saves page sets (src/hal/cheats.cpp). 0 without them. */
#ifdef __cplusplus
extern "C" {
#endif
int gt4_cheat_money_host(void);  /* GT Mode: infinite money */
int gt4_cheat_arcade_host(void); /* Arcade: every car and course open */
void gt4_cheat_licence_record(const char *name, unsigned *rec); /* GT Mode: every licence passed */
#ifdef __cplusplus
}
#endif
/* Infinite money: what the credits read as. The save keeps the real balance, which winnings still go into. */
#define GT4_CHEAT_CREDITS 99999999
