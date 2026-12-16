#include "types.h"
#include "grid_ext.h"
struct Q { char pad[0x3E]; u8 b3e; };
struct G { char pad[4]; char x4[0xC0]; s32 c4; };
struct Base {
public:
    char pad[0x12C];
    void *gt4_vptr; /* GT4 port: gcc 2.9 virtual table pointer */
};
struct Obj : public Base {
    char pad2[0x1000];
};
extern "C" {
void func_003BB440(s32, s32);
s64 *func_00441248(void *);
void func_004452F8(void *, void *);
long long func_00447C78(void *);
}
extern char D_0068D898[];
extern G *D_00622F4C;
extern "C" void func_00118540(Obj *self) {
    char *m = (char *)self + 0x130;
    func_003BB440((s32)self, (s32)D_0068D898);
    *(s32 *)((char *)self + 0xB0) = 0;
    s32 n = D_00622F4C->c4;
    s32 gt4_row = !gt4_grid_on() ? 0 : ((Q * (*)(void *))(*(void *const *)(((const char *)(self)->gt4_vptr + 152) + 4)))((char *)(self) + *(const short *)((const char *)(self)->gt4_vptr + 152))->b3e;
    if (gt4_grid_on() && n >= GT4_GRID_GAME && gt4_row >= GT4_GRID_GAME) { /* GT4 port: grid > 6 cars: a full 6-car race gets the grid option's count, no row clamp */
        n = gt4_grid_cars();
    } else
    if (((Q * (*)(void *))(*(void *const *)(((const char *)(self)->gt4_vptr + 152) + 4)))((char *)(self) + *(const short *)((const char *)(self)->gt4_vptr + 152))->b3e < n) {
        n = ((Q * (*)(void *))(*(void *const *)(((const char *)(self)->gt4_vptr + 152) + 4)))((char *)(self) + *(const short *)((const char *)(self)->gt4_vptr + 152))->b3e;
    }
    ((void (*)(void *, s32))(*(void *const *)(((const char *)(self)->gt4_vptr + 80) + 4)))((char *)(self) + *(const short *)((const char *)(self)->gt4_vptr + 80), n);
    /* GT4 port: setCourseCode takes the 64-bit id (its table in the high word): cut to 32 bits every Track Meet ran on the race's own track, Tsukuba */
    ((s32 (*)(void *, long long))(*(void *const *)(((const char *)(self)->gt4_vptr + 32) + 4)))((char *)(self) + *(const short *)((const char *)(self)->gt4_vptr + 32), func_00447C78(D_00622F4C->x4));
    char *t = (char *)D_00622F4C + 0x13938;
    s32 eq = (~*func_00441248(t)) == 0;
    if (!eq) {
        func_004452F8(m, func_00441248(t));
    }
}
