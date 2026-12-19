#include "types.h"
#include "grid_ext.h"
/* GT-mode event race information set-up (func_00113B48): base set-up from the set-up block's race code,
 * the course key, the car count from the course's row (byte +0x11, through vtable +0x50, the entry-car
 * setter), then the player's car record.
 * GT4 port: the decomp passed the 64-bit course id as an int: natively the row lookup then took the row
 * pointer as the id's high word and wrote the row to a stray address, and the count was a leftover stack
 * byte (94 at the Sunday Cup), so a GT-mode event built 94 entries and crashed picking their rivals. */
struct R { char pad[62]; u8 count; };
struct V { short delta, index; void *fn; };
struct S { char pad[0x12C]; V *table; };
extern "C" {
void func_003BB440(s32, char *);
void func_003EDD80(void *, void *);
long *func_00441248(void *);
s32 func_004471E0(void *, char *);
int func_00447F48(unsigned long long, void *); /* GT4 port: the course id is 64-bit (two stack words natively) */
s32 func_0057F260(char *);
}
extern char *D_00622F4C;
extern "C" void gt4_grid_extra_reset(void);
static inline V *slot(S *self, int off) { return (V *)((char *)self->table + off); }
static inline void *self_at(S *self, V *e) { return (char *)self + e->delta; }
extern "C" void func_001140C0(S *self) {
    char sp[0x20];
    char **gp = &D_00622F4C;
    /* GT4 port: grid > 6 cars: an event that picks its own rivals (the race's list) forgets the last Arcade race's
       extra picks. One whose menu already picked them (the Family Cup's rivals, in the set-up block at +0xD4 and
       copied in by func_00110938, from MCarData.PickUpEnemyCars) keeps the extra picks made with them: clearing
       those left every car past the sixth the event's default car */
    if (*(s32 *)(*gp + 0xD4) <= 0)
        gt4_grid_extra_reset();
    func_003BB440((s32)self, *gp + 0x44);
    char *s0 = *gp + 4;
    if (func_0057F260(s0)) {
        V *e = slot(self, 0x98);
        func_004471E0(((void *(*)(void *))e->fn)(self_at(self, e)), s0);
    }
    V *e2 = slot(self, 0x18);
    func_00447F48(((long long (*)(void *))e2->fn)(self_at(self, e2)), sp); /* getCourseCode: a 64-bit id */
    s32 n = *(u8 *)(sp + 0x11);
    /* GT4 port: grid > 6 cars: a full 6-car event (course and race rows allow 6) gets the grid option's
       count, as an Arcade race does (func_0010ED60) */
    if (gt4_grid_on() && n >= GT4_GRID_GAME) {
        V *r = slot(self, 0x98);
        if (((R *(*)(void *))r->fn)(self_at(self, r))->count >= GT4_GRID_GAME)
            n = gt4_grid_cars();
    }
    V *e9 = slot(self, 0x50);
    ((void (*)(void *, s32))e9->fn)(self_at(self, e9), n);
    char *t = *gp + 0x13938;
    s32 eq = (~*func_00441248(t)) == 0;
    if (!eq) {
        func_003EDD80(self, func_00441248(t));
    }
}
