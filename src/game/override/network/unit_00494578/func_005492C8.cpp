struct Tmp { int w[4]; };
struct Id { unsigned char b[8]; };
extern "C" long long func_005488A8(void *);
extern "C" void func_00579BD8(Tmp *, long long); /* GT4 port: the time is 64 bits (it does not fit in 32) */
extern "C" Id func_00549398(Tmp *);

extern "C" int func_005492C8(Id *out)
{
    struct { Tmp v; char pad[48]; } t__gt4buf; /* GT4 port: the callee fills the caller's stack buffer, which may be longer than this struct */
    Tmp &t = t__gt4buf.v;
    func_00579BD8(&t, func_005488A8(out));
    Id r = func_00549398(&t);
    *out = r;
    return 0;
}
