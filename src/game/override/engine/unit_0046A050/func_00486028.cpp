/* GT4 port: a text the disc doesn't have may be a mod's (src/hal/mod_cars.cpp). */
struct Obj {
    void *data;
};

extern "C" int func_00485F48(Obj *o, void *key);
extern "C" int func_00485FF0(Obj *o, int index, void *value);
extern "C" const char *gt4_mod_text(const char *table, const char *key);

extern "C" int func_00486028(Obj *o, void *key, void *value) {
    int text = 0;
    if (o->data != 0)
        text = func_00485FF0(o, func_00485F48(o, key), value);
    if (!text)
        text = (int)gt4_mod_text((const char *)key, (const char *)value);
    return text;
}
