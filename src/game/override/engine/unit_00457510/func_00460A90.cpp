#include "types.h"
/* GT4 port: f12 (the fade time from func_002C3C70) passes through to the player's stop */
extern "C" void func_00460188(f32);
extern "C" void func_00460780();
extern "C" void func_00461AF8(f32);
extern "C" void func_00460A90(s32 arg0, f32 seconds) {
    switch (arg0) {
        case 1:
            func_00461AF8(seconds);
            return;
        case 2:
            func_00460188(seconds);
            return;
        case 3:
            func_00460780();
            return;
    }
}
