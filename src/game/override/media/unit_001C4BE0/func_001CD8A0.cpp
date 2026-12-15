#include "types.h"

extern "C" const char *func_001CC958(s32 id);
extern "C" char *func_005A609C(char *dst, const char *src);
extern "C" void func_001CBE60(char *dst, long long, s32 n);

/* GT4 port: a 64-bit id; cut to 32, the running number never reached the file name */
extern "C" void func_001CD8A0(s64 id, s32 kind, char *out) {
    func_005A609C(out, func_001CC958((s32)id));
    out += 0xC;
    *out++ = kind;
    func_001CBE60(out, id, 7);
}
