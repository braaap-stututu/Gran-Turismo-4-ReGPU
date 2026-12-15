#include "types.h"

struct Buf00109C40 {
    s32 unk0;
    char pad4[0xC];
};

extern "C" void func_002C28D0(struct Buf00109C40 *arg0, void *arg1);
extern "C" void func_002C3DB8(s32 arg0);
extern "C" void func_002C2878(struct Buf00109C40 *arg0, s32 arg1);

extern "C" void MMusic__play_002C3660(void *, void *arg1) {
    struct { struct Buf00109C40 v; char pad[64]; } buf__gt4buf; /* GT4 port: the callee fills the caller's stack buffer, which may be longer than this struct */
    struct Buf00109C40 &buf = buf__gt4buf.v;

    func_002C28D0(&buf, arg1);
    func_002C3DB8(buf.unk0);
    func_002C2878(&buf, 2);
}
