#include "types.h"
extern "C" {
s64 func_005B8450(...);
s64 __udivdi3(s64 a, s64 b);
}
extern "C" s64 func_00578560(int gt4_a0, int gt4_a1, int gt4_a2, int gt4_a3) {
    return __udivdi3(func_005B8450(gt4_a0, gt4_a1, gt4_a2, gt4_a3) * 0x7D, 0x4800);
}
