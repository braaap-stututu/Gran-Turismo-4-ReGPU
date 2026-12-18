extern "C" void *func_003ED7C0(void *holder);
extern "C" void func_003ED768(void *holder, void *obj);
extern "C" int gt4_model_unit(void);
extern "C" char D_00621F78[];

/* GT4 port: room for a driver's model; 0 when there is none (func_003ED9F0.cpp) */
extern "C" void *func_003EDA38(void)
{
    void *p = func_003ED7C0(D_00621F78);
    if (!p) {
        void *unit = (void *)gt4_model_unit();
        if (!unit)
            return 0;
        func_003ED768(D_00621F78, unit);
        p = func_003ED7C0(D_00621F78);
    }
    return p;
}
