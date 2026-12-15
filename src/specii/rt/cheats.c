/* The per-card cheats (src/hal/cheats.cpp: cheats.ini on the memory card) on Spec II's own functions; retail GT4's are
 * overrides of the functions named here. Spec II addresses, the retail ones in []. */
#include "../ee_ctx.h"

extern int gt4_cheat_money_host(void);
extern int gt4_cheat_arcade_host(void);
extern void gt4_cheat_licence_record(const char *name, unsigned *rec);

#define CHEAT_CREDITS 99999999

/* the credits in the game data a0 points at [func_004359B0, func_004359E0] */
static uint64_t *Credits(EeCtx *c) { return (uint64_t *)E_PTR(G32(4) + 608 + 0x10000 - 32208); }
#define CREDITS_KEY 0x7A726F706C6C525Eull

/* 0x00317120 [0043AF68]: the credits; with infinite money they never read as less than CHEAT_CREDITS */
void f_00317120_t(EeCtx *c);
void f_00317120(EeCtx *c)
{
    f_00317120_t(c);
    if ((int64_t)GP(2) < CHEAT_CREDITS && gt4_cheat_money_host())
        GP(2) = CHEAT_CREDITS;
}

/* 0x00317138 [0043AF88]: sets the credits. A script's sum started from the credits it was shown: what it added goes to
   the real ones, what it took is free. A plain amount (a new game's) is set. */
void f_00317138_t(EeCtx *c);
void f_00317138(EeCtx *c)
{
    const int64_t want = (int64_t)GP(5), real = (int64_t)(*Credits(c) ^ CREDITS_KEY);
    if (want > CHEAT_CREDITS / 2 && gt4_cheat_money_host())
    {
        const int64_t added = want - (real < CHEAT_CREDITS ? CHEAT_CREDITS : real);
        if (added <= 0)
            return;
        GP(5) = (uint64_t)(real + added);
    }
    f_00317138_t(c);
}

/* 0x00317158 [0043AFB0]: adds to the credits; with infinite money to the real ones, and spending is free */
void f_00317158_t(EeCtx *c);
void f_00317158(EeCtx *c)
{
    if (!gt4_cheat_money_host())
        f_00317158_t(c);
    else if ((int64_t)GP(5) > 0)
        *Credits(c) = ((*Credits(c) ^ CREDITS_KEY) + GP(5)) ^ CREDITS_KEY;
}

/* 0x0030BC68 [0042EA80]: is this car or course open in Arcade */
void f_0030BC68_t(EeCtx *c);
void f_0030BC68(EeCtx *c)
{
    if (gt4_cheat_arcade_host())
        GP(2) = 1;
    else
        f_0030BC68_t(c);
}

/* 0x0030DEE0 [00430D20], 0x0030E018 [00430E58]: an event's record by its name */
void f_0030DEE0_t(EeCtx *c);
void f_0030DEE0(EeCtx *c)
{
    const uint32_t name = G32(5);
    f_0030DEE0_t(c);
    if (G32(2))
        gt4_cheat_licence_record((const char *)E_PTR(name), (unsigned *)E_PTR(G32(2)));
}
void f_0030E018_t(EeCtx *c);
void f_0030E018(EeCtx *c)
{
    const uint32_t name = G32(5);
    f_0030E018_t(c);
    if (G32(2))
        gt4_cheat_licence_record((const char *)E_PTR(name), (unsigned *)E_PTR(G32(2)));
}
