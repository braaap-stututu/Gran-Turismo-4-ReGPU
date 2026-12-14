#include "cheats.h"

extern "C" void func_004359B0(int, long long);
extern "C" int func_0043AF68(int);
extern "C" unsigned long long func_004359E0(char *);

/* GT4 port: sets the credits. With infinite money a script's sum started from the credits it was shown
   (func_0043AF68): what it added goes to the real ones, what it took is free. A plain amount (a new game's) is set. */
extern "C" void func_0043AF88(int a, int b) {
    if (b > GT4_CHEAT_CREDITS / 2 && gt4_cheat_money_host()) {
        int added = b - func_0043AF68(a);
        if (added <= 0)
            return;
        b = (int)func_004359E0((char *)(a + 0xB8E8)) + added;
    }
    func_004359B0(a + 0xB8E8, b);
}
