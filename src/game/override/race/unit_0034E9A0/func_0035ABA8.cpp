/* compiler: ee-gcc2.96-no-strict-aliasing */
/* Applies a stored lap record to a car (func_003F58B0, a time trial's ghost at its line): the car
 * block from record+0x54 (func_003F85F0) keeping the car's own two bytes at state+0x440/+0x441,
 * func_003455F0, state+0x614 from func_003584A0(0x32 - record byte 2), and the record's 0x400 data
 * bytes at +0x10F4 into the car's 0x4F0-byte slot (+0xC) of the table at +0xDA6C when not all zero.
 * port: the physics ticks' state outside the car block goes with it (func_0035AB08). */
#include "grid_ext.h"
struct E7 { char p[0x440]; unsigned char m440, m441; char q[0x614 - 0x442]; unsigned m614; };
struct E { char p[0x104]; E7 e7; };
struct Rec { char p[2]; unsigned char m2; char q[0x10F4 - 3]; unsigned char data[0x400]; };
extern "C" E *func_0034C190(void *, int);
extern "C" void func_003F85F0(E *, void *);
extern "C" void func_003455F0(E *);
extern "C" unsigned func_003584A0(void *, int) throw();
extern "C" void func_0045B948(void *, int);
extern "C" void func_0045CF18(void *, void *, int);
extern "C" void gt4port_ghost_give(const void *record, void *car) throw();

extern "C" void func_0035ABA8(char *self, int carIndex, Rec *record) {
    E *car = func_0034C190(self, carIndex);
    E7 *state = &car->e7;
    unsigned char saved441 = state->m441;
    unsigned char saved440 = state->m440;
    func_003F85F0(car, (char *)record + 0x54);
    gt4port_ghost_give(record, car);
    state->m441 = saved441;
    char *table = self + 0xDA6C;
    state->m440 = saved440;
    func_003455F0(car);
    state->m614 = func_003584A0(self, 0x32 - record->m2);
    func_0045B948(table, carIndex);
    int total = 0;
    for (unsigned i = 0; i < 0x400; i++) total += record->data[i];
    if (total != 0) func_0045CF18(gt4_grid_slot(self, 0xDA78, 0x4F0, carIndex), record->data, total);
}
