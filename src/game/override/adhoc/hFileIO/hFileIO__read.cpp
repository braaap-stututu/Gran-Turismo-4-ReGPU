/* compiler: ee-gcc2.96-no-strict-aliasing */
typedef unsigned int u32;

struct Req { u32 buf; u32 len; };
struct FIO {
    char pad0[0x18];
    char sub[0xD0];
    u32 f_E8;
    u32 buf;
    u32 avail;
    u32 pos;
};

extern "C" u32 func_004AF8B8(void *sub, Req *r);
extern "C" int func_005A4724(void *dst, const void *src, u32 n);

/* GT4 port: the option screen's project gets the ReGPU pages as it is read (src/hal/regpu_menu.cpp) */
extern "C" int gt4_regpu_file(const void *io, const char *path, int start);
extern "C" int gt4_regpu_read(const void *io, int start, char *buf, int (*read)(const void *io));
static int gt4_real_read(const void *io) {
    FIO *self = (FIO *)io;
    Req r;
    r.buf = self->buf;
    r.len = 0x800;
    return (int)func_004AF8B8(self->sub, &r);
}

extern "C" int hFileIO__read(FIO *self, char *dst, u32 n) {
    int total = 0;
    while (n != 0) {
        u32 pos = self->pos;
        u32 avail = self->avail;
        if (pos >= avail) {
            Req r;
            r.buf = self->buf;
            r.len = 0x800;
            int gt4_start = avail == 0 && self->f_E8 == 0; /* (the file's first read) */
            u32 t = gt4_regpu_file(self, *(char **)((char *)self + 0x14), gt4_start)
                        ? (u32)gt4_regpu_read(self, gt4_start, (char *)self->buf, gt4_real_read)
                        : func_004AF8B8(self->sub, &r);
            self->avail = t;
            avail = t;
            self->pos = 0;
            pos = 0;
        }
        u32 cnt = (avail < pos + n) ? avail - pos : n;
        if (cnt != 0) {
            char *d = dst;
            n -= cnt;
            dst += cnt;
            func_005A4724(d, (char *)self->buf + pos, cnt);
            self->pos += cnt;
            total += cnt;
        } else {
            if (avail < 0x800) {
                self->f_E8 = 1;
                break;
            }
        }
    }
    return total;
}
