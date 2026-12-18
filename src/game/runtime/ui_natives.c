/* UI helpers with no decomp source (asm-only), from the R5900 disassembly. */
#include <emmintrin.h>

/* 0x0026EE28: the context mRootWindow's focus/rebuild propagation walks with (func_00234810):
 * +0 mode, +4/+8 direction (x, y) normalised, or (1, 0) when zero, +0x14 = 1, +0x18/+0x28 two
 * zero float quads, and an empty vector at +0x40 (begin/end/capacity +0x44..+0x4C). */
void game_26EE28(char *c, int mode, float x, float y) __asm__("_func_0026EE28");
void game_26EE28(char *c, int mode, float x, float y)
{
    float len;
    int i;
    *(int *)(c + 0x0) = mode;
    *(float *)(c + 0x4) = x;
    *(float *)(c + 0x8) = y;
    *(int *)(c + 0xC) = 0;
    *(int *)(c + 0x10) = 0;
    *(int *)(c + 0x14) = 1;
    for (i = 0; i < 8; i++)
        ((float *)(c + 0x18))[i] = 0.0f;
    *(int *)(c + 0x38) = 0;
    *(int *)(c + 0x3C) = 0;
    *(int *)(c + 0x44) = 0;
    *(int *)(c + 0x48) = 0;
    *(int *)(c + 0x4C) = 0;
    *(int *)(c + 0x50) = 0;
    len = _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(x * x + y * y)));
    if (0.0f < len)
    {
        *(float *)(c + 0x8) = y / len;
        *(float *)(c + 0x4) = x / len;
    }
    else
    {
        *(float *)(c + 0x8) = 0.0f;
        *(float *)(c + 0x4) = 1.0f;
    }
}

/* 0x00231508: push a child window's draw state onto the root's frame stack (depth +0x1D00,
 * 0x38-byte entries; the new one e = self + depth*0x38 + 0x720, its parent p = e - 0x38):
 * e+0..+0xC position and size, e+0x10 a 3x3 transform (translation at [6],[7]), e+0x34 alpha.
 * Kind 3 windows are placed absolutely; others relative to the parent's transform. Then an
 * optional own transform, alpha = parent * the window's, a state hook, and the per-child
 * handlers func_002311D0 (while scrolling) and func_002318C0. */
int func_00267698(void *w);
void func_0025BAA0(void *w, float *x, float *y, float *wd, float *ht);
void func_0025B500(void *w, float *x, float *y, float *wd, float *ht);
int func_002677C0(void *w);
void func_00267808(void *h, void *w);
void func_004896D0(void *dst, void *src);
void func_0024B248(void *h, int f);
float func_00267DB0(void *w);
int func_00265D98(void *w);
int func_0025C2A0(void *w);
int func_00266590(int v);
void func_002665A0(void *w, int v);
void func_002311D0(char *self, void *w);
void func_002318C0(char *self, void *w);
int gt4_mouse_pointer_wanted(void);
int func_00265EA8(void *w);                     /* takes part in the pointer's hit test */
int func_002661C8(void *w);                     /* insensitive (greyed out) */
int func_00235C00(void *window);               /* the focused widget of a window */
void *mWidget__getRootWindow(void *w);
void func_0022F3A8(char *self, void *w);       /* the widget under the pointer (prelight) */
void func_00230EC0(void *win, float *x, float *y);
void gt4_mouse_wheel_horizontal(int on);       /* host: the wheel steps left/right */
extern int gt4_auto_active(void);
extern void gt4_auto_ui_widget(unsigned widget, unsigned parent, unsigned vtable,
                               float x, float y, float w, float h,
                               int visible, int enabled, int focused, const char *text);
extern const char *gt4_sym_name(int id) __asm__("_HSymID__GetName");
extern char selectBox_onKeyPress[] __asm__("_mSelectBox__onKeyPress");

/* Port, for the PC mouse: a select box (the dealers' car strip, lists) only lets its current row
 * into the pointer's hit test (func_00265EA8), as its keys move the row. Its other rows count too,
 * where the pointer is inside them and every window around them, so hovering picks them (the hover
 * moves the box's row, src/game/runtime/input_natives.c). A horizontal box holding the focus makes
 * the wheel step it with left/right. */
static void *KeyHandler(char *w)
{
    return *(void **)(*(char **)(w + 4) + 0x240 + 4); /* onKeyPress, vtable entry {delta, index, fn} */
}

static void MouseSelectRow(char *self, void *w, int depth, const float *e, int pointer)
{
    char *parent = *(char **)((char *)w + 0x54);
    float px, py;
    int d;
    if (KeyHandler((char *)w) == (void *)selectBox_onKeyPress)
    {
        void *root = mWidget__getRootWindow(w);
        char *f = root ? (char *)func_00235C00(root) : 0;
        if (f && *(char **)(f + 0x54) == (char *)w)
            gt4_mouse_wheel_horizontal(*(int *)((char *)w + 0xB0) == 0);
        return;
    }
    if (!pointer || !parent || KeyHandler(parent) != (void *)selectBox_onKeyPress || func_00265EA8(w) || func_00265D98(w) || func_002661C8(w))
        return; /* also not a hidden or greyed-out row */
    func_00230EC0(self, &px, &py);
    if (!(e[0] <= px && px < e[0] + e[2] && e[1] <= py && py < e[1] + e[3]))
        return;
    for (d = 1; d < depth; d++)
    {
        const float *a = (const float *)(self + d * 0x38 + 0x720);
        if (!(a[0] <= px && px < a[0] + a[2] && a[1] <= py && py < a[1] + a[3]))
            return;
    }
    func_0022F3A8(self, w);
}

void game_231508(char *self, void *w) __asm__("_func_00231508");
void game_231508(char *self, void *w)
{
    /* The x87 register stack is empty on entry to any function (cdecl), but calls elsewhere that
     * drop a float return value leave it full; the float return below would then read as NaN and
     * every child window's alpha with it. Reset it to the state the ABI guarantees. */
    __asm__ volatile("emms");
    const int depth = ++*(int *)(self + 0x1D00);
    char *s0 = self + depth * 0x38;
    float *p = (float *)(s0 + 0x6E8), *e = (float *)(s0 + 0x720), *m = e + 4;
    float a, b, c, d;
    int i;
    if (func_00267698(w) == 3)
    {
        func_0025BAA0(w, &a, &b, &c, &d);
        e[0] = a; e[1] = b; e[2] = c; e[3] = d;
        m[0] = 1; m[1] = 0; m[2] = 0;
        m[3] = 0; m[4] = 1; m[5] = 0;
        m[6] = a; m[7] = b; m[8] = 1;
    }
    else
    {
        float x, y, wd, ht;
        func_0025B500(w, &x, &y, &wd, &ht);
        e[0] = x + p[0];
        e[1] = y + p[1];
        e[2] = wd;
        e[3] = ht;
        for (i = 0; i < 9; i++)
            m[i] = p[4 + i];
        m[6] = m[0] * x + m[3] * y + m[6];
        m[7] = m[1] * x + m[4] * y + m[7];
    }
    if (func_002677C0(w))
    {
        int h[4];
        func_00267808(h, w);
        func_004896D0(m, (char *)h[0] + 0x10);
        func_0024B248(h, 2);
    }
    e[13] = p[13] * func_00267DB0(w); /* +0x34 alpha */
    if (func_00265D98(w))
        func_002665A0(w, func_00266590(func_0025C2A0(w)));
    {
        const int pointer = (*(int *)(self + 0x1D48) || gt4_mouse_pointer_wanted()) && !*(int *)(self + 0x1D40);
        if (pointer) /* port: also the PC mouse's pointer */
            func_002311D0(self, w);
        MouseSelectRow(self, w, depth, e, pointer);
    }
    if (gt4_auto_active())
    {
        char *cw = (char *)w;
        int sym = *(int *)(cw + 0x10);
        const char *name = sym ? gt4_sym_name(sym) : 0;
        unsigned focus = (unsigned)func_00235C00(self);
        gt4_auto_ui_widget((unsigned)(unsigned long)cw,
                           *(unsigned *)(cw + 0x54),
                           *(unsigned *)(cw + 4),
                           e[0], e[1], e[2], e[3],
                           !func_00265D98(w),
                           !func_002661C8(w),
                           focus == (unsigned)(unsigned long)cw,
                           name);
    }
    func_002318C0(self, w);
}

/* 0x0025B2E0 mWidget__setWindowX: as mWidget__setWindowY, with the x slot of the geometry call. */
void mWidget__setWindowGeometry(void *, int *, float *, float *, int, int);
void native_mWidget__setWindowX(char *c, float x) __asm__("_mWidget__setWindowX");
void native_mWidget__setWindowX(char *c, float x)
{
    mWidget__setWindowGeometry(c, (int *)(c + 0x34), &x, 0, 0, 0);
}

/* 0x0026F630: rotates a rectangle's four edge midpoints into a direction's frame and returns the
 * bounds there (focus navigation). dir = {int axisAligned; float c; float s}: when the flag is 0 the
 * frame is (c, -s), otherwise the identity. Rect in/out: x0,y0,x1,y1. Translated from the asm. */
void native_26F630(const int *dir, float *x0, float *y0, float *x1, float *y1) __asm__("_func_0026F630");
void native_26F630(const int *dir, float *x0, float *y0, float *x1, float *y1)
{
    float c = 1.0f, s = 0.0f, px[4], py[4];
    int i;
    if (dir[0] == 0)
    {
        c = ((const float *)dir)[1];
        s = -((const float *)dir)[2];
    }
    {
        const float cx = (*x0 + *x1) * 0.5f, cy = (*y0 + *y1) * 0.5f;
        px[0] = cx;  py[0] = *y0;
        px[1] = *x1; py[1] = cy;
        px[2] = cx;  py[2] = *y1;
        px[3] = *x0; py[3] = cy;
    }
    *x0 = 1000000.0f; *x1 = -1000000.0f; *y0 = 1000000.0f; *y1 = -1000000.0f;
    for (i = 0; i < 4; i++)
    {
        const float u = px[i] * c - py[i] * s, v = px[i] * s + py[i] * c;
        if (u < *x0) *x0 = u;
        if (*x1 < u) *x1 = u;
        if (v < *y0) *y0 = v;
        if (*y1 < v) *y1 = v;
    }
}

/* 0x0026F0A8: focus navigation hit test, in the direction frame (func_0026F630). o = the walk
 * context (+0xC angle limit in degrees, +0x10 edge choice, +0x18 the focused widget's rect
 * x0,y0,x1,y1), r = a candidate's rect, q = its frame rect. A candidate counts only ahead of the
 * focus (centre x beyond). *dist gets the distance, *angle the bearing off the axis in degrees
 * (0 for a candidate level with the focus); returns 1 when it lies within the limit. Translated
 * from the asm (the R5900's sqrt.s reads its source from ft). */
float func_0057D118(float y, float x);
int native_26F0A8(const char *o, const float *r, const float *q, float *dist, float *angle) __asm__("_func_0026F0A8");
int native_26F0A8(const char *o, const float *r, const float *q, float *dist, float *angle)
{
    const float *f = (const float *)(o + 0x18);
    float lead, trail, near, gap;
    *(int *)angle = 0;
    *dist = 10000.0f;
    if (!((f[0] + f[2]) * 0.5f < (r[0] + r[2]) * 0.5f))
        return 0;
    if (*(const int *)(o + 0x10))
    {
        lead = q[0] - f[2] + 1.0f;
        trail = q[2] - f[2] + 1.0f;
    }
    else
    {
        lead = q[0] - f[0] + 1.0f;
        trail = q[2] - f[0] + 1.0f;
    }
    if (q[3] <= f[1])
        gap = f[1] - q[3]; /* wholly above */
    else if (f[3] <= q[1])
        gap = q[1] - f[3]; /* wholly below */
    else
    {
        /* level with the focus: the nearer edge ahead */
        if (0.0f <= lead)
            *dist = (0.0f <= trail && !(lead < trail)) ? trail : lead;
        else if (0.0f <= trail)
            *dist = trail;
        else
            return 0;
        return 1;
    }
    {
        const float al = lead < 0.0f ? -lead : lead, at = trail < 0.0f ? -trail : trail;
        float deg;
        near = al < at ? lead : trail;
        deg = func_0057D118(gap, near) / 3.14159274f * 180.0f;
        *dist = _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(near * near + gap * gap)));
        *angle = deg;
        return deg < *(const float *)(o + 0xC);
    }
}

/* 0x0025B340 mWidget__setWindowY: the y slot of the geometry call (see setWindowX). */
void native_mWidget__setWindowY(char *c, float y) __asm__("_mWidget__setWindowY");
void native_mWidget__setWindowY(char *c, float y)
{
    mWidget__setWindowGeometry(c, (int *)(c + 0x34), 0, &y, 0, 0);
}
