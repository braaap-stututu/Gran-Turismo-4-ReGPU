/* GT4 port: the upstream source drops the path the original passes through in $a2. */
/* compiler: ee-gcc2.96-no-strict-aliasing */
struct Result { int status, spare, offset; char padC[0xC]; int a,b; unsigned char flags; };
struct Ctx { int spare; unsigned char *data; };
struct Obj { char pad[0xB8]; int base; char padBC[8]; Ctx ctx; };
struct Out { int status, flag, b,a,spare,offset; };
extern "C" void func_004B3350(Result *, Ctx *, const char *);
extern "C" int gt4_mod_file(const char *path, unsigned *page, unsigned *size); /* GT4 port: the mods' new files (src/hal/disc_volume.cpp) */
extern "C" int func_004B1F90(Obj *o, Out *out, const char *path) {
 Ctx *ctx = &o->ctx;
 Result r;
 unsigned gt4_page, gt4_size;
 if (gt4_mod_file(path, &gt4_page, &gt4_size)) {
  unsigned char *q = ctx->data + 0xC;
  out->status = 0;
  out->flag = 0;
  out->b = gt4_size;
  out->a = gt4_size;
  out->offset = o->base + (q[0] | (q[1] << 8) | (q[2] << 16) | (q[3] << 24)) + gt4_page;
  return 1;
 }
 func_004B3350(&r, ctx, path);
 if (r.status < 0) return 0;
 out->status = 0;
 out->flag = (r.flags >> 1) & 1;
 out->b = r.b;
 out->a = r.a;
 unsigned char *p = ctx->data + 0xC;
 out->offset = o->base + (p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24)) + r.offset;
 return 1;
}
