extern "C" char D_00846398[];
extern "C" char D_008463A0[];
extern "C" char D_008463A8[];
extern "C" char D_006A7310[];
extern "C" char D_006A7658[];
extern "C" char D_006A79C0[];
extern "C" void func_0057B168(void *self, void *data);
extern "C" void *gt4_mod_makers(int which, int *count); /* GT4 port: the lists with the mods' makers (src/hal/mod_cars.cpp), or 0 */

extern "C" void func_00448E70(int init, int prio) {
    void *gt4_makers = gt4_mod_makers(0, 0), *gt4_tuners = gt4_mod_makers(1, 0);
    if (prio == 0xFFFF && init == 1)
        func_0057B168(D_00846398, gt4_makers ? gt4_makers : D_006A7310);
    if (prio == 0xFFFF && init == 1)
        func_0057B168(D_008463A0, gt4_tuners ? gt4_tuners : D_006A7658);
    if (prio == 0xFFFF && init == 1)
        func_0057B168(D_008463A8, D_006A79C0);
}
