/* GT4 port: returns what func_00486028 does (the upstream source drops it), and has the mods' makers' names. */
#include "types.h"

extern "C" int func_005A5A30(void *arg0, s32 arg1, const char *arg2, void *arg3, void *arg4);
extern "C" char *hModule__getName(...);
extern "C" const char *func_00486028(void *arg0, void *arg1, char *arg2);
extern "C" const char *gt4_mod_text(const char *table, const char *key); /* src/hal/mod_cars.cpp */
extern char D_00698450[];
extern char D_00698458[];

struct S2 {
    char *p;
    char *c_str() {
        s32 n = *(s32 *)(p - 0x10);
        if (n != 0) {
            p[n] = 0;
            return p;
        }
        return D_00698458;
    }
};

extern "C" const char *func_00229D40(void *arg0, void *arg1, S2 *arg2) {
    char buf[0x80];
    func_005A5A30(buf, 0x80, D_00698450, hModule__getName(arg0, arg1, arg2), arg1);
    const char *text = func_00486028((char *)arg0 + 0xB0, buf, arg2->c_str());
    if (!text)
        text = gt4_mod_text((const char *)arg1, arg2->c_str());
    return text;
}
