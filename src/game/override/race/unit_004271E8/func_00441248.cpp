#include "types.h"

/* A car record's set-up in use (one of three, 0x178 bytes each from +8; which one at +0x490).
   GT4 port: builds up to 0.7.0 cut the ids of six kinds of parts (and of wheels) to 32 bits as the shop fitted them, which left
   the row right and the table (the id's top half) 0, the settings read from a wrong row, and such cars are in
   people's saves. Every look at a car comes through here, so here they get their table and default settings back. */
struct Obj { char pad[8]; s64 slots[3][47]; s64 wheels[4]; s32 cur; };

extern char D_006235A8[];
extern "C" char *func_00441228(Obj *arg0, s32 arg1);
extern "C" int SPEC_DATABASE__DatabaseStorage__IsExistID(int, long long);
extern "C" void func_004468F8(s64 *slot, s64 id);
extern "C" void gt4_dbg(const char *, ...);

static inline bool cut(s64 id) { return (id >> 32) == 0 && id != 0; }

static bool whole(s64 *id, int table) {
    const s64 full = ((s64)table << 32) | *id;
    if (!SPEC_DATABASE__DatabaseStorage__IsExistID((int)D_006235A8, full)) return false;
    *id = full;
    return true;
}

extern "C" char *func_00441248(Obj *arg0) {
    static const signed char parts[7][2] = {{5, 2}, {28, 4}, {9, 11}, {22, 14}, {11, 24}, {31, 27}, {30, 29}}; /* place, table */
    s64 *slot = (s64 *)func_00441228(arg0, arg0->cur);
    if ((slot[0] >> 32) == 0 && (slot[4] >> 32) == 1) { /* (a car, with its brakes) */
        int i;
        for (i = 0; i < 7; i++) {
            s64 id = slot[parts[i][0]];
            if (cut(id) && whole(&id, parts[i][1])) {
                gt4_dbg("car %d: part %d:%d mended", (int)slot[0], parts[i][1], (int)id);
                func_004468F8(slot, id);
            }
        }
        for (i = 0; i < 4; i++)
            if (cut(arg0->wheels[i])) whole(&arg0->wheels[i], 29);
    }
    return (char *)slot;
}
