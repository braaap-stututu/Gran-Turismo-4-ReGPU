#include "types.h"
#define NULL 0
void *memcpy(void *, const void *, unsigned int);

extern "C" s32 func_003C75D8(void *);                                /* extern */
s32 func_003F8460(s32, f32);                    /* extern */

void func_003C7668(void *arg0, f32 fparg0) {
    func_003F8460(func_003C75D8(arg0), fparg0);
}
