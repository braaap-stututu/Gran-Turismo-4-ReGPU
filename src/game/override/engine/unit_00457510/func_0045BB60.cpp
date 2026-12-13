/* port: see g_impact (physics ticks, race func_0034DB30) */
/* compiler: ee-gcc2.96-no-strict-aliasing */
#include "grid_ext.h"
struct Item { char pad[0x3f0]; int hit; int special; char pad2[4]; float time; char rest[0xf0]; };
struct Obj { int x, count, y; Item items[1]; };
struct Car { char pad[0x54c]; float value; };
extern "C" {
Car *func_0045B8A8(Obj *, int) throw();
int func_00343BF0(void *);
void func_0045C488(void *,float);
void func_0045C530(void *,int);
void func_0045C578(void *);
void func_0045C5A8(void *);
void func_0045C648(void *);
void func_0045C668(void *,float);
void func_0045C9F8(void *);
void func_0045CA60(void *,float);
void func_0045CC60(void *,void *);
int func_0045D8E0(void *);
void func_0045DB78(void *,float);
void func_0045DF80(void *);
void func_0045E028(void *);
void func_0045E570(void *);
void func_0045ECB0(void *,int);
void func_0045F340(void *);
void func_0045FAD0(void *,int);
extern int gt4port_phys_tick, gt4port_phys_last, gt4port_phys_div; /* func_0034DB30 */
extern int gt4port_phys_ai_div; /* func_0034DB30: the computer cars' ticks this frame (grid > 6 cars: fewer) */
static float g_impact[GT4_GRID_MAX]; /* the frame's impact so far, per item */
static int g_contact[GT4_GRID_MAX][2]; /* the frame's last car and wall contact (item+0x43C/+0x440), per item */
/* GT4 port: grid > 6 cars: item i >= 6 lives in overflow storage (keyed by its conductor offset 0xDA78) */
static inline Item *gt4_item(Obj *p, int i)
{
    if (i < GT4_GRID_GAME)
        return &p->items[i];
    return (Item *)gt4_grid_slot((char *)p->items - 0xDA78, 0xDA78, 0x4F0, i);
}
void func_0045BB60(Obj *p) {
 int count=p->count;
 if(gt4_grid_on() && count>GT4_GRID_MAX) count=GT4_GRID_MAX;
 float finalTime=1.0f;
 int i,j;
 for(i=0;i<count;i++) {
  /* port: this pass moves every car, and runs on every tick of the frame, so each car moves a tick's
     share. A computer car with fewer ticks of its own has a longer step (+0x54C): its full step here moved
     it that many times too far (three times, at 360 Hz) */
  float step=func_0045B8A8(p,i)->value;
  if(i!=0 && gt4port_phys_ai_div!=gt4port_phys_div) step=step*(float)gt4port_phys_ai_div/(float)gt4port_phys_div;
  func_0045C488(gt4_item(p,i),step);
  func_0045C530(gt4_item(p,i),func_00343BF0(func_0045B8A8(p,i))==0);
 }
 for(int pass=0;pass<2;pass++) {
  for(i=0;i<count;i++) for(j=0;j<count;j++) if(i!=j) func_0045FAD0(gt4_item(p,i),j);
  for(i=0;i<count;i++) func_0045C578(gt4_item(p,i));
  for(i=0;i<count;i++) func_0045C5A8(gt4_item(p,i));
  int selected=-1; float time=2.0f;
  for(i=0;i<count;i++) {
   func_0045C648(gt4_item(p,i));
   if(func_0045D8E0(gt4_item(p,i))) {
    float t=gt4_item(p,i)->time;
    if(t<time) {time=t;selected=i+0x200;}
   }
   for(j=0;j<count;j++) if(i!=j) func_0045ECB0(gt4_item(p,i),j);
   if(gt4_item(p,i)->hit) {
    float t=gt4_item(p,i)->time;
    if(t<time) {time=t;selected=i;}
   }
  }
  for(i=0;i<count;i++) func_0045DB78(gt4_item(p,i),time);
  if(selected<0) break;
  finalTime=time;
  for(i=0;i<count;i++) func_0045C668(gt4_item(p,i),time);
  if(selected&0x200) {
   if(gt4_item(p,selected&~0x200)->special) func_0045E028(gt4_item(p,selected&~0x200));
   else func_0045E570(gt4_item(p,selected&~0x200));
  } else func_0045F340(gt4_item(p,selected));
 }
 for(i=0;i<count;i++) {
  func_0045CA60(gt4_item(p,i),finalTime);
  func_0045DF80(gt4_item(p,i));
  func_0045C9F8(gt4_item(p,i));
  if(gt4port_phys_div>1 && i<GT4_GRID_MAX) {
   float *imp=(float *)((char *)gt4_item(p,i)+0x448);
   if(gt4port_phys_tick==0) g_impact[i]=0.0f;
   g_impact[i]+=*imp;
   /* the contact flags are cleared each call (func_0045C488): keep a contact from any tick, for
      the once-a-frame readers (func_0045CC08 / func_0045CC30: driver messages, pit gating) */
   int *hit=(int *)((char *)gt4_item(p,i)+0x43C);
   if(gt4port_phys_tick==0) g_contact[i][0]=g_contact[i][1]=0;
   if(hit[0]) g_contact[i][0]=hit[0];
   if(hit[1]) g_contact[i][1]=hit[1];
   if(!gt4port_phys_last) continue;
   *imp=g_impact[i];
   if(!hit[0]) hit[0]=g_contact[i][0];
   if(!hit[1]) hit[1]=g_contact[i][1];
  }
  func_0045CC60(gt4_item(p,i),func_0045B8A8(p,i));
 }
}
}
