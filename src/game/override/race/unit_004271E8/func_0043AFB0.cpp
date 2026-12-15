#include "types.h"
#include "cheats.h"

extern "C" {
void func_004359B0(char *a, s64 b);
s64 func_004359E0(char *a);
}

/* GT4 port: adds to the real credits (func_0043AF68 may read higher with infinite money, which also makes
   spending free). */
extern "C" void func_0043AFB0(char *arg0, s64 arg1) {
    char *p = arg0 + 0xB8E8;
    if (arg1 < 0 && gt4_cheat_money_host())
        return;
    func_004359B0(p, arg1 + (s32)func_004359E0(p));
}
