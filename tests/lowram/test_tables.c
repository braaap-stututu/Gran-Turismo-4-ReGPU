/* gt4s_fnrange as the test fills it: ee_ctx.h declares it const */
#include <stdint.h>
struct range { uint32_t start, lo, hi, hash, flags; } gt4s_fnrange[36482];
struct range *test_ranges(void) { return gt4s_fnrange; }
