typedef int s32;

struct Id {
    s32 a;
    s32 b;
    s32 c;
};

extern "C" void func_0045B5C8(Id *id, void *);

extern "C" Id *func_0045B620(Id *ret, void *stream) {
    struct { Id v; char pad[32]; } t__gt4buf; /* GT4 port: the callee fills the caller's stack buffer, which may be longer than this struct */
    Id &t = t__gt4buf.v;
    t.b = -1;
    t.c = 0;
    t.a = 0;
    func_0045B5C8(&t, stream);
    *ret = t;
    return ret;
}
