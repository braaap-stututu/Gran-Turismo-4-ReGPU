/* compiler: ee-gcc2.96-no-strict-aliasing */
struct Date { unsigned short year; unsigned char month, day; };
struct Time { unsigned char hour, minute, second, spare; };
struct DateTime { Date date; Time time; };
extern "C" long long func_00548918(...);
extern "C" DateTime *func_00579BD8(DateTime *, long long); /* GT4 port: the time is 64 bits (it does not fit in 32) */
struct U16 { unsigned short v; } __attribute__((packed));
static inline void put16(signed char *p, int v) { ((U16 *)p)->v = v; }
extern "C" void func_004CB490(signed char *p) {
    struct { DateTime v; char pad[64]; } dt__gt4buf; /* GT4 port: the callee fills the caller's stack buffer, which may be longer than this struct */
    DateTime &dt = dt__gt4buf.v;
    func_00579BD8(&dt, func_00548918(p));
    Date date = dt.date;
    Time time = dt.time;
    int d = (date.day & 31) | ((date.month & 15) << 5) | ((((int)date.year - 1980) & 127) << 9);
    int t = (((int)time.second >> 1) & 31) | ((time.minute & 63) << 5) | ((time.hour & 31) << 11);
    put16(p + 0x18, d);
    put16(p + 0x16, t);
}
