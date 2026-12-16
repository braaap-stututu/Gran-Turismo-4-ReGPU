/* Calls func_001CBDC8 with the address of the member at +0xD and the constant 7. The unused volatile 16-byte buffer gives the function the stack frame the original has (inferred: it has no other effect). */
#include "types.h"

extern "C" u64 func_001CBDC8(void *self, s32 arg1);

/* GT4 port: returns the save's 64-bit code; as void, the recompiled caller cut it to 32 bits and lost the running number */
extern "C" u64 func_001CBEB0(void *self) {
    volatile char pad[16];
    (void)pad;
    return func_001CBDC8((char *)self + 0xD, 7);
}
