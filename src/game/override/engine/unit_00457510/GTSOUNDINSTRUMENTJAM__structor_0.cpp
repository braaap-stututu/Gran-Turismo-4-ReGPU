/* Use the original shared strings so this routine can be linked from source. */
extern const char musicPathFormat[] __asm__("_D_006AB4B0");
extern const char musicRootPath[] __asm__("_D_006AB4C0");
extern const char musicSuffixFormat[] __asm__("_D_006AB4D0");
extern const char sequenceSuffix[] __asm__("_D_006AB4D8");
extern const char instrumentSuffix[] __asm__("_D_006AB4E0");
struct Big { int w[8]; };
struct Jam { int f0, f4, f8, fC, f10, f14, f18; const void *vt; int f20; };
struct G { int f0, f4, f8, fC, f10; };
struct Tab { char *name; int b, c; };
extern G D_008468D0;
extern Tab D_006239A8[];
extern char GTSOUNDINSTRUMENTJAM__vtable[];
extern "C" void func_00461068(int);
extern "C" void func_004611B0(...);
extern "C" char *func_004624F0(...);
extern "C" void GTSOUNDINSTRUMENT__structor_1(Jam *, int);
extern "C" void func_00462738(Jam *, char *, int);
extern "C" void func_00462670(Jam *, void *, int);
extern "C" void *func_00578CB0(int);
/* GT4 port: extra songs from the music and midi folders (src/hal/music_pack.cpp) */
extern "C" int gt4_music_extra(const char *page, void *sqt);
extern "C" int gt4_music_extra_bank(const char *page, void *dst, unsigned spuAddr);
extern "C" int func_00462798(int);
extern "C" void func_004627B0(int, int);
extern "C" void GTSOUNDINSTRUMENTJAM__structor_1(Jam *);
extern "C" int func_00462900(Jam *);
extern "C" int GTSOUNDINSTRUMENTJAM__getJam(Jam *);
extern "C" void func_00460ED8(...);
extern "C" void func_004AE268(Big *, char *, int, int, int);
extern "C" void func_004AE6B0(Big *, char *);
extern "C" int func_005A5A30(char *, unsigned, const char *, ...);
extern "C" void GTSOUNDINSTRUMENTJAM__structor_0(int idx)
{
    char buf[0x70];
    char buf2[0x70];
    struct { Big v; char pad[384]; } r__gt4buf; /* GT4 port: the callee fills the caller's stack buffer, which may be longer than this struct */
    Big &r = r__gt4buf.v;
    struct { Big v; char pad[384]; } r2__gt4buf; /* GT4 port: the callee fills the caller's stack buffer, which may be longer than this struct */
    Big &r2 = r2__gt4buf.v;
    struct { Jam v; char pad[384]; } jam__gt4buf; /* GT4 port: the callee fills the caller's stack buffer, which may be longer than this struct */
    Jam &jam = jam__gt4buf.v;
    Tab *t = &D_006239A8[idx];
    func_00461068(1);
    func_004611B0(idx);
    func_005A5A30(buf, 0x70, musicPathFormat, musicRootPath, func_004624F0(idx), t->name);
    func_005A5A30(buf2, 0x70, musicSuffixFormat, buf, sequenceSuffix);
    func_004AE6B0(&r, buf2);
    func_004AE268(&r2, buf2, D_008468D0.f10, r.w[2], 1);
    /* GT4 port: with extra songs for this page, some openings play one of those. t->c is the page's
       next song, stepped on by whatever played last: the game's list, the extra one and the MIDI
       files each keep their own place in it. */
    static int place[10][3], played[10];
    int extra = gt4_music_extra(t->name, (void *)D_008468D0.f10);
    place[idx][played[idx]] = t->c;
    t->c = place[idx][extra];
    played[idx] = extra;
    func_004627B0(D_008468D0.fC, 0x2800);
    func_00462798(0xAC000);
    GTSOUNDINSTRUMENTJAM__structor_1(&jam);
    func_005A5A30(buf2, 0x70, musicSuffixFormat, buf, instrumentSuffix);
    if (extra) {
        void *bank = func_00578CB0(gt4_music_extra_bank(t->name, 0, 0));
        gt4_music_extra_bank(t->name, bank, 0xAC000);
        func_00462670(&jam, bank, 0); /* frees bank, as it does the game's */
    } else
        func_00462738(&jam, buf2, 0);
    func_00462900(&jam);
    D_008468D0.f8 = GTSOUNDINSTRUMENTJAM__getJam(&jam);
    func_00460ED8(idx);
    D_008468D0.f0 = idx;
    jam.vt = GTSOUNDINSTRUMENTJAM__vtable;
    GTSOUNDINSTRUMENT__structor_1(&jam, 0);
}
