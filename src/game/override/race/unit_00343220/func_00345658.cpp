/* compiler: ee-gcc2.96-no-strict-aliasing */
#include "grid_ext.h"
/* The chase view's lag: a spring pulls the camera's heading (x, at speed v) after the car's, its stiffness k and
   damping D_0069F4C8 and D_0069F4D0, GT4's 120 and 15. The result (outX) is read by the chase view alone.
   GT4 port: gt3_camera uses the 30 and 10 of the GT4 First Preview, which follow more slowly, so the car turns in
   front of the camera as in GT3. The values are from Silent's GT3 Chase Camera cheat (third_party/silent-cheats). */
extern "C" int gt4_gt3_camera(void); /* src/host/settings.cpp */
struct State { float x,v,a,y,w; char pad[0x1c]; };
struct World { char pad[0xCAB8]; State s[16]; };
struct Params { char pad[0x440]; unsigned char index; char q[0x127]; float targetY; char r[4]; float targetX; char t[0x88]; float outX,outY; };
struct Obj { char p[4]; World *world; };
extern "C" float D_0069F4C8,D_0069F4D0;
extern "C" float func_0036CB90(float);
extern "C" float func_0036CC40(float,float);
extern "C" void func_00345658(Obj *self) {
 Params *p=(Params *)((char *)self+0x104);
 float k=D_0069F4C8;
 float damping=D_0069F4D0;
 if(gt4_gt3_camera()) k=30.0f,damping=10.0f;
 float dt=0x1.11111p-6f;
 float k2=20.0f;
 float d2=10.0f;
 State *s=(State *)gt4_grid_slot(self->world,0xCAB8,0x30,p->index); /* GT4 port: grid > 6 cars */
 float force=func_0036CC40(p->targetX,s->x)*k-s->v*damping;
 float sum=s->a+force;
 s->a=force;
 s->v=s->v+sum*0.5f*dt;
 s->x=s->x+s->v*dt;
 s->x=func_0036CB90(s->x);
 p->outX=func_0036CC40(p->targetX,s->x);
 force=func_0036CC40(p->targetY,s->y)*k2-s->w*d2;
 s->w=s->w+force*dt;
 s->y=s->y+s->w*dt;
 s->y=func_0036CB90(s->y);
 p->outY=func_0036CC40(p->targetY,s->y);
}
