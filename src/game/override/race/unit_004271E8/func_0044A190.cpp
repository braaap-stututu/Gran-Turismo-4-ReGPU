#include "types.h"
// the key is 64 bits, as in func_0044A048
extern "C" long long func_0044A048(int, long long, int);

extern "C" s32 func_0044A190(int a0, long long key, int a2) {
    return ~func_0044A048(a0, key, a2) != 0;
}
