#include "types.h"
char *func_0034C190(void *a, s32 b);
void DynamicsConductorLicense__ProcessLap0ControlLine(void *a, s32 b, s32 c); /* GT4 port: the time is a2 */
void DynamicsConductorMission__ProcessLap0ControlLine(void *arg0, s32 arg1, s32 arg2, s32 arg3, f32 fparg0) {
    char *temp_s2;
    temp_s2 = func_0034C190(arg0, arg1) + 0x104;
    DynamicsConductorLicense__ProcessLap0ControlLine(arg0, arg1, arg2);
    *(s32 *)(temp_s2 + 0x614) = 0;
}
