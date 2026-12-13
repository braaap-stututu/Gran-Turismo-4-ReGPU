/* GT4 port: the race display mode (Options > Screen, 480p / 1080i: the option at +0x16B0) is run as normal.
   On a PC the render scale already gives far more lines than the window; 1080i only lowered sharpness and
   drew the garage car black. The page is left out (src/game/runtime/regpu_options.c), so a save made on a
   PS2 or PCSX2 with it set is read as normal here; the save keeps its value. GT4_VIDEO_NATIVE=1 runs it. */
struct S{char pad[0x20];int mode;char data[0x168c];int state;};struct G{char pad[0x20];int val;};extern "C" G D_006184D0;
extern "C" void func_001074D0(G*,int,int,int,int),func_004AB040(int),func_004A1638(int);extern "C" int func_004390D0(void*);
extern "C" int gt4_envflag(const char *name);
extern "C" int func_00436640(S*self){static const int native=gt4_envflag("GT4_VIDEO_NATIVE");const int state=native?self->state:0;switch(state){case 1:func_001074D0(&D_006184D0,2,6,640,448);func_004AB040(23);break;case 2:func_001074D0(&D_006184D0,2,7,576,960);D_006184D0.val=func_004390D0((char*)self+0x24);if(self->mode==1)func_004A1638(23);else func_004AB040(23);break;case 0:default:func_001074D0(&D_006184D0,1,0,640,448);func_004AB040(23);break;}return state!=0;}
