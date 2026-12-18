#include "types.h"
void *memcpy(void *, const void *, unsigned int);
#include "m2c_macros.h"

M2C_UNK func_003B18F8(void *, s32, s32, s32);       /* extern */
M2C_UNK func_003B1C98(void *, void *);              /* extern */
s32 func_003EDA38();                                /* extern */
s32 func_003EDAD8();                                /* extern */
M2C_UNK func_0044F4A8();                            /* extern */

/* An open car's driver (and a second figure): their models loaded. GT4 port: with no room for one (func_003ED9F0.cpp),
   the car has none, where the game would have loaded it to address 0 */
void RaceCarModel__virtual_12(void *arg0, s32 arg1, s32 arg2) {
    s32 room;
    void *driver = (s8 *)arg0 + 0x5E0;

    if (M2C_FIELD(arg0, s32 *, 0x1670) == 0 || M2C_FIELD(arg0, s32 *, 0x5E0) != 0)
        return;
    room = func_003EDA38(arg0, arg1, arg2);
    if (room == 0) {
        M2C_FIELD(arg0, s32 *, 0x1670) = 0;
        M2C_FIELD(arg0, s32 *, 0x1674) = 0;
        return;
    }
    func_0044F4A8(arg0, arg1, arg2);
    M2C_FIELD(arg0, s32 *, 0xC) = room;
    func_003B18F8(driver, room, func_003EDAD8(arg0, arg1, arg2), arg1);
    if (M2C_FIELD(arg0, s32 *, 0x1674) == 0)
        return;
    if (arg2 == 0) {
        func_003B1C98((s8 *)arg0 + 0xE20, driver);
        return;
    }
    room = func_003EDA38(arg0, arg1, arg2);
    M2C_FIELD(arg0, s32 *, 0x10) = room;
    if (room == 0) {
        M2C_FIELD(arg0, s32 *, 0x1674) = 0;
        return;
    }
    func_003B18F8((s8 *)arg0 + 0xE20, room, func_003EDAD8(arg0, arg1, arg2), arg2);
}
