#include "types.h"

/* port: where a view is in the change-view cycle (func_0037AD10) */
extern "C" s32 func_0037ACD0(s32 x) {
    switch (x) {
    case 0: return 0;
    case 1: return 1;
    case 6: return 2;
    case 21: return 3;
    }
    return -1;
}
