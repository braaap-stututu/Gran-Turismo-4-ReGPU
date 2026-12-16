#include "types.h"
void *memcpy(void *, const void *, unsigned int);

long long func_00447CF8(s32, s32);                    /* extern */

s64 func_00440B18(s32 arg0) { /* GT4 port: the whole 64-bit id, the table in its top half */
    s64 var_v1;

    var_v1 = -1;
    if (arg0 != 0) {
        var_v1 = func_00447CF8(0x1E, arg0);
    }
    return var_v1;
}
