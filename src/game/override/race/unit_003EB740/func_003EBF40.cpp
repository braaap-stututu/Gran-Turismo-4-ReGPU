/* compiler: ee-gcc2.96-no-strict-aliasing */
typedef int s32;

struct Self {
    char pad[0x14];
    s32 f14;
    s32 f18;
};

extern "C" s32 func_003EBEB0(void *o, void *pad, unsigned int mask, int c) throw();
extern "C" s32 func_004269A0(void *pad, s32 mask);
extern "C" s32 func_004269D0(void *pad, s32 mask);
extern "C" int func_00476500(void *item);
extern "C" s32 func_00476558(void *item);
extern "C" void func_00475870(void *item, void *node);
extern "C" int gt4_race_menu_mouse(float *x, float *y); /* host: the pointer in 640x480 menu space, when the mouse is in use */
extern "C" void gt4_race_menu_over(int over);           /* host: the pointer is over a button (a left click is Cross) */
extern "C" int gt4_auto_active(void);
extern "C" void gt4_auto_race_menu_begin(unsigned item);
extern "C" void gt4_auto_race_menu_node(unsigned node, float x, float y, int current);

extern "C" s32 func_003EBF40(Self *self, void *item, void *pad) {
    s32 res = 0;
    if (item != 0) {
        /* PC mouse: the button under the pointer takes the focus (each node's pos, +0x90, is its centre in
           640x480 menu space; buttons are 30 apart, so +-14 rows). */
        {
            float mx, my;
            char *hit = 0;
            if (gt4_race_menu_mouse(&mx, &my)) {
                float best = 14.0f;
                for (char *n = *(char **)((char *)item + 0x24); n != 0; n = *(char **)(n + 0x8C)) {
                    const float dx = mx - *(float *)(n + 0x90), dy = my - *(float *)(n + 0x94);
                    const float ady = dy < 0 ? -dy : dy;
                    if ((dx < 0 ? -dx : dx) < 160.0f && ady < best) {
                        best = ady;
                        hit = n;
                    }
                }
                if (hit != 0)
                    func_00475870(item, hit);
            }
            gt4_race_menu_over(hit != 0);
            if (gt4_auto_active()) {
                char *cur = *(char **)((char *)item + 0x28);
                gt4_auto_race_menu_begin((unsigned)(unsigned long)item);
                for (char *n = *(char **)((char *)item + 0x24); n != 0; n = *(char **)(n + 0x8C))
                    gt4_auto_race_menu_node((unsigned)(unsigned long)n, *(float *)(n + 0x90), *(float *)(n + 0x94), n == cur ? 1 : 0);
            }
        }
        s32 a = func_004269A0(pad, 0x10);
        s32 b = func_004269A0(pad, 0x20);
        self->f18 = !a && b;
        self->f14 = a;
        res = (a != 0) | (b != 0);
        if (a != 0) {
            func_00476500(item);
        } else if (func_004269D0(pad, 0x10) != 0) {
            func_00476558(item);
        }
        res |= (func_003EBEB0(item, pad, 1, 0x26) != 0);
        res = (res != 0) | (func_003EBEB0(item, pad, 2, 0x28) != 0);
        res |= (func_003EBEB0(item, pad, 8, 0x27) != 0);
        res |= (func_003EBEB0(item, pad, 4, 0x25) != 0);
        res |= (func_003EBEB0(item, pad, 0x10, 0x20) != 0);
        res |= (func_003EBEB0(item, pad, 0x20, 0x1B) != 0);
    }
    return res;
}
