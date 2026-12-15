/* compiler: ee-gcc2.96-no-strict-aliasing */
struct E2 { short delta,pad;int (*fn)(void*,void*); };
struct EV { short delta, pad; void (*fn)(void*,int); };
struct E { short delta, pad; int (*fn)(void*); };
struct Info { char pad[0xB0]; char body[0x60]; char tail[0x1C]; E *vt; };
struct Obj { int x; char pad4[0x5C]; char *p60; char pad64[0x1C]; void *p80; char pad84[0x40]; int c4; char padc8[8]; int d0; };
extern "C" void *exception__structor_0(int, int);
extern "C" void RaceCourse__structor_0(void*), func_00446F90(void*), func_003BFB90(void*);
extern "C" void func_003BFDD8(void*,int),func_003BFF00(void*,int),func_003BFF80(void*,void*),func_003BFD58(void*,long long),func_003C0C20(void*,long long),RaceCourse__setSectionNumber(void*,int),func_003C0700(void*);
inline int call(Info *p,int i) { E *e=p->vt+i; return e->fn((char*)p+e->delta); }
/* GT4 port: the race and course codes (slots 2, 3) come back in one 64-bit register on the EE */
inline long long call64(Info *p,int i) { E *e=p->vt+i; return ((long long (*)(void*))e->fn)((char*)p+e->delta); }
inline void call2(Info *p,int i,void *a) { EV *e=(EV*)p->vt+i; e->fn((char*)p+e->delta,(int)a); }
/* GT4 port: the race's course and event go in the crash log's recent events, and its cars once it starts
   (RaceBase__setRunMode: Arcade picks the opponents after this). The names by the database's own lookups: the
   spec (+0x70) has the event's and the course's, an entry's +0x20 is its car's code. */
struct Gt4List { int count,pad; char **items; };
extern "C" char *SPEC_DATABASE__RaceSpec__getRaceLabel(void*);
extern "C" char *func_004472A0(void*);
extern "C" char *func_00445350(void*);
extern "C" void gt4_event_race(const char*,const char*,int);
extern "C" void gt4_event_cars(int mode,int cars,const char*);
static void gt4_note_race(Obj *obj) {
 void *spec=*(void**)(obj->pad4+0x6C);
 gt4_event_race(spec?func_004472A0(spec):0,spec?SPEC_DATABASE__RaceSpec__getRaceLabel(spec):0,((Gt4List*)obj->p60)->count);
}
extern "C" void gt4_note_cars(Obj *obj,int mode) {
 Gt4List *l=obj?(Gt4List*)obj->p60:0;
 char codes[180]; int at=0;
 for(int i=0;l&&i<l->count&&at<(int)sizeof codes-34;i++) {
  const char *one=l->items[i]?func_00445350(l->items[i]+0x20):0;
  if(!one||!*one) one="?";
  for(int k=0;k<32&&one[k];k++) codes[at++]=one[k];
  codes[at++]=' ';
 }
 codes[at]=0;
 gt4_event_cars(mode,l?l->count:0,codes);
}
extern "C" Obj *func_003B7850(Info *self, int gt4_p1 = 0) {
 void *course=exception__structor_0(0xBC, gt4_p1);RaceCourse__structor_0(course);
 void *other=exception__structor_0(0xB0, gt4_p1);func_00446F90(other);
 char *src=(char*)call(self,5);
 Obj *obj=(Obj*)exception__structor_0(0x978, gt4_p1);func_003BFB90(obj);func_003BFDD8(obj,(int)other);
 __builtin_memcpy(obj,self->body,0x60);
 func_003BFF00(obj,(int)src);func_003BFF80(obj,course);
 func_003BFD58(obj,call64(self,2));func_003C0C20(obj,call64(self,3));
 obj->x=call(self,7);obj->c4=call(self,8);obj->d0=call(self,9);
 RaceCourse__setSectionNumber(obj->p80,call(self,18));
 int count=call(self,11);
 if(count>0) { int n=count; do {
  E *e=*(E**)(src+0x20)+2;
  char *car=(char*)e->fn(src+e->delta);
  char *p=obj->p60;E2 *v=*(E2**)(p+0x20)+5;
  if(v->fn(p+v->delta,car)!=-1)call2(self,13,car);
  else if(car){EV *v=*(EV**)(car+0x35CC)+1;v->fn(car+v->delta,3);}
  --n;
 }while(n); }
 call2(self,14,obj);func_003C0700(obj);gt4_note_race(obj);return obj;
}
