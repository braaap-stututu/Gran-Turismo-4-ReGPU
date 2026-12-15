/* compiler: ee-gcc2.96-no-strict-aliasing */
/* port: on the EE (0x3DFBC8) the race entry arrives in a2 and stays there for the virtual call
   (slot 10: ResultArcade__setCarName_2 / ResultLinkBattle__virtual_09, which copy the name from
   the entry's +0x350C). The decomp took only (self, index), so natively the setter read a stray
   pointer and the results screen's car column had no names. The entry is passed on. */
#include "results_list.h"
struct Entry { short delta; short index; void (*fn)(void *, char *, void *); };
struct Result { char pad[0xC]; Entry *vtbl; char pad10[0x50]; };
extern "C" void ResultArcade__setCarName(Result *self, int index, void *entry) {
    char *row = gt4_res_row(self, index); /* GT4 port: grid > 6 cars: results_list.h */
    Entry *e = self->vtbl + 10;
    e->fn((char *)self + e->delta, row + 0x34, entry);
    *(int *)(row + 0xB4) = 1;
}
