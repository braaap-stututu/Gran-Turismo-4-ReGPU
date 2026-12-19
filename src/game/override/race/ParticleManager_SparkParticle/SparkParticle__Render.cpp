/* GT4 port: ThickLine2 (0x003C1788) is recompiled code, which takes the eight MIPS argument registers
   (a0-a3, t0-t3) and then f12, the line's width. On the EE the width was simply in f12; called natively as
   ThickLine2(a, b, colour, width) it went into the a3 slot, which ThickLine2 never reads, and the width
   was whatever lay on the stack past the arguments. 32-bit builds drew sparks about a pixel wide; the 64-bit
   one drew them hundreds of pixels wide: one additive glow over the whole sky when cars touched (16-car
   grids, Deep Forest's first corner). The width now goes in the f12 slot as its bits. */
struct Vec3 { float x, y, z; };
struct SparkParticle {
    int m0, m4;
    unsigned short flags;
    short pad;
    Vec3 pos;
    char pad2[0x2C - 0x18];
    float width;
    char pad3[0x4C - 0x30];
    Vec3 last;
    void Render();
};
extern "C" void func_004A7AA8(Vec3 *, Vec3 *);
extern "C" void func_004A53F8(void);
extern "C" void func_004A7454(void);
extern "C" void func_004A5400(void);
extern "C" int SparkParticle__getColor(SparkParticle *);
/* the recompiled signature: a0 = from, a1 = to, a2 = colour, a3/t0-t3 unread, then f12 = width */
extern "C" void ThickLine2(Vec3 *, Vec3 *, int, int, int, int, int, int, int);

void SparkParticle::Render()
{
    Vec3 v;
    func_004A7AA8(&v, &pos);
    if (flags & 1) {
        union { float f; int i; } w;
        w.f = width;
        func_004A53F8();
        func_004A7454();
        ThickLine2(&last, &v, SparkParticle__getColor(this), 0, 0, 0, 0, 0, w.i);
        func_004A5400();
    } else {
        flags |= 1;
    }
    last.x = v.x;
    last.y = v.y;
    last.z = v.z;
}
