/* compiler: ee-gcc2.96-no-strict-aliasing */
struct V { short delta,index; void (*fn)(void *,...); };
struct VF { short delta,index; void (*fn)(void *,float); };
struct R { short delta,index; char *(*fn)(void *,int); };
#define F(p,t,o) (*(t *)((char *)(p)+(o)))
extern "C" void func_0034DB30(void *,int);
extern "C" int func_00373DA0(char *,int);
extern "C" int func_00387E88(void *) throw();
extern "C" void RaceCarSound__setDive(int);
extern "C" void RaceCourse__update(int);
extern "C" void func_00394D80(void *,float);
extern "C" void DynamicsConductor__Update(void *,void *);
extern "C" void RaceOrganization__racePreUpdate(void *);
extern "C" void RaceDisplayLapDiffEvent__structor_2(void *);
extern "C" void func_003C0F40(void *,float,float);
extern "C" int RaceBase__updateReplayEndingFrames(void *);
extern "C" int gt4port_hfr_steps; /* startup func_001016E8 */
extern "C" unsigned gt4port_hfr_serial;
extern "C" int gt4port_hfr_between; /* startup func_001016E8: a later picture of the step is being drawn */
extern "C" void gt4_pad_race_step(int mode); /* port: hal/iop_pad.cpp (the PC driving keys) */
extern "C" void gt4_phys_trace(const void *conductor,unsigned frame); /* port: hal/phys_trace.cpp (GT4_PHYS_TRACE) */
extern "C" void gt4_telemetry_step(char *conductor,unsigned step,int runMode); /* port: runtime/telemetry.c (SimHub) */
extern "C" void gt4_livery_step(char *conductor); /* port: the same (the player's car's livery) */
extern "C" void gt4_dash_step(char *conductor); /* port: the same (the cockpit view's dials) */
extern "C" void gt4_presence_step(char *conductor,char *race,unsigned step,int runMode); /* port: the same (Discord's status) */
extern "C" void gt4_pad_feel_step(void *conductor); /* port: runtime/pad_feel.c (a DualSense's triggers) */
extern "C" void gt4_phys_time(int end); /* port: the same (the step's cost) */
extern "C" int gt4_phys_probe_begin(const void *conductor,unsigned frame); /* port: the same (GT4_PHYS_PROBE) */
extern "C" void gt4_phys_probe_mid(void *conductor);
extern "C" void gt4_phys_probe_end(const void *conductor,unsigned frame);
extern "C" void gt4_auto_race_pre_step(char *raceBase,char *conductor,char *race,unsigned step,int runMode);
extern "C" void gt4_auto_race_post_step(char *raceBase,char *conductor,char *race,unsigned step,int runMode);
static inline char *get(char *s,int off,int a) { R *e=(R *)(F(s,char *,0x64)+off); return e->fn(s+e->delta,a); }
static inline bool exceeds(int n,int limit) { return n>limit; }
extern "C" void RaceBase__updateRace(char *s) {
 if(gt4port_hfr_between) return; /* port: one step a frame, however many pictures (a replay behind a menu steps from its drawing) */
 char *race=F(s,char *,0x6c);
 char *input=get(s,0xd0,0);
 gt4_pad_race_step(F(s,int,0xd48)==0 ? F(s,int,0xcc8) : -1); /* port: the race runs (its mode), or -1 */
 if((unsigned)F(s,int,0xcc8)>=2) RaceCarSound__setDive(func_00373DA0(input,0));
 if(F(s,int,0xd48)==0) {
  char *p=F(s,char *,0x74);
  RaceOrganization__racePreUpdate(race);
  V *e=(V *)(F(p,char *,4)+0x10); e->fn(p+e->delta);
  if(F(s,int,0xcd0)==0) RaceCourse__update((unsigned)F(s,int,0xcc8)>=2);
  float dt=0x1.11111p-6f;
  gt4port_hfr_steps++; /* port: a simulation step this frame (the high frame rate loop interpolates only then) */
  gt4port_hfr_serial++; /* port: and its number (race func_0033EAB8's camera) */
  gt4_auto_race_pre_step(s,F(s,char *,0x70),race,gt4port_hfr_serial,F(s,int,0xcc8));
  func_00394D80(F(F(s,char *,0x6c),void *,0x80),dt);
  char *a=F(F(F(s,char *,0x6c),char *,0x80),char *,4);
  DynamicsConductor__Update(F(a,void *,0x80),a);
  if(gt4_phys_probe_begin(F(s,void *,0x70),gt4port_hfr_serial)) { /* port: GT4_PHYS_PROBE (the step at n ticks, then again at 1) */
   func_0034DB30(F(s,void *,0x70),0);
   gt4_phys_probe_mid(F(s,void *,0x70));
   func_0034DB30(F(s,void *,0x70),0);
   gt4_phys_probe_end(F(s,void *,0x70),gt4port_hfr_serial);
  } else {
  gt4_phys_time(0);
  func_0034DB30(F(s,void *,0x70),0);
  gt4_phys_time(1);
  }
  gt4_phys_trace(F(s,void *,0x70),gt4port_hfr_serial);
  gt4_auto_race_post_step(s,F(s,char *,0x70),race,gt4port_hfr_serial,F(s,int,0xcc8));
  gt4_telemetry_step(F(s,char *,0x70),gt4port_hfr_serial,F(s,int,0xcc8));
  gt4_livery_step(F(s,char *,0x70)); /* port: replays too */
  gt4_dash_step(F(s,char *,0x70));
  gt4_presence_step(F(s,char *,0x70),F(s,char *,0x6C),gt4port_hfr_serial,F(s,int,0xcc8));
  if((unsigned)F(s,int,0xcc8)<2) gt4_pad_feel_step(F(s,void *,0x70)); /* port: driven, not a replay */
  VF *ef=(VF *)(F(s,char *,0x64)+0x158); ef->fn(s+ef->delta,dt);
  RaceDisplayLapDiffEvent__structor_2(race);
  char *replay=get(s,0x240,0x100);
  if((unsigned)(F(s,int,0xcc8)-2)<2) {
   int frame=F(replay,int,0x11c); F(s,int,0xd28)=frame;
   int flag=1; if(!(F(race,float,0xd4)>=0.0f)) flag=0;
   if(flag==0 && F(race,int,0xe0)==0) {
    if(F(s,int,0xd54)==0) {
     int left=F(s,int,0xd2c)-frame;
     if(exceeds(left,60)) { } else func_003C0F40(race,(float)left,1.0f); /* MIPS: f12 = (float)left (no *dt), f13 = 1.0 */
    } else func_00387E88(s);
   }
  }
  if(RaceBase__updateReplayEndingFrames(replay)==0) F(s,int,0xd30)=0;
 }
 V *e=(V *)(F(input,char *,0)+0xb0); e->fn(input+e->delta,race,F(s,void *,0x70),F(s,int,0xd44)==0);
}
