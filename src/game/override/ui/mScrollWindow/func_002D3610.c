#define GT4_DECLS
#include "gt4/mWidget.h"
#include "types.h"
void *memcpy(void *, const void *, unsigned int);

s32 func_00235C00(s32);                             /* extern */
long long func_00266088(s32);                             /* extern */
s32 func_002D3430(void *, s32, s32, s32);       /* extern */
void func_00230EC0(s32, f32 *, f32 *);
void func_0025B430(s32, f32 *, f32 *);
void func_0025B500(s32, f32 *, f32 *, f32 *, f32 *);
void func_0025BAA0(s32, f32 *, f32 *, f32 *, f32 *);
const f32 *func_002314A8(void *); /* the root window's rect */
extern void *gt4_ui_pointer_window; /* runtime/input_natives.c: the window the PC mouse points on */
extern int gt4_mouse_mode(void); /* host: the mouse moved since the last key or pad button */

struct func_002D3610_arg0 {
    char pad0[0xBC];
    s32 unkBC;
    s32 unkC0;
};

/* The content's scale (mWidget__setScale: +0x6C, flag 0x200000 at +0x94). */
static void SetContentScale(s32 content, f32 k) {
    f32 v[2];
    if (*(f32 *)(content + 0x6C) == k && *(f32 *)(content + 0x70) == k)
        return;
    v[0] = k;
    v[1] = k;
    mWidget__setScale((struct mWidget *)content, v);
}

/* Port: with the PC mouse, hovering focuses the widget under the pointer, and following that focus
 * would scroll the content (the GT Mode map) out from under it. In mouse mode the content scrolls
 * only while the pointer is near the screen's edges instead, like a PC map. The map sits in a nested
 * root window whose own pointer never moves, so the pointer comes from the mouse's window. A pane
 * whose focus is elsewhere (the pointer over its empty space, as at the edge of the car settings' parts
 * page, whose right half is off screen) scrolls only while the pointer is over it (needInside). */
static s32 MouseEdgeScroll(struct func_002D3610_arg0 *arg0, s32 root, f32 *outX, f32 *outY, s32 needInside) {
    f32 px, py, rx, ry, rw, rh, cx, cy, cw, ch, curX, curY;
    f32 edgeX, edgeY, dx = 0.0f, dy = 0.0f, tx, ty;
    s32 win;

    if (arg0->unkC0 == 0)
        return 0;
    win = gt4_ui_pointer_window ? (s32)gt4_ui_pointer_window : root;
    func_00230EC0(win, &px, &py);
    if (win != root) {
        const f32 *b = func_002314A8((void *)root); /* the nested root's rect, in the pointer's window */
        px -= b[0];
        py -= b[1];
    }
    func_0025BAA0(arg0->unkBC, &rx, &ry, &rw, &rh);
    func_0025B500(arg0->unkC0, &cx, &cy, &cw, &ch);
    func_0025B430(arg0->unkC0, &curX, &curY);
    if (needInside && (px < rx || px > rx + rw || py < ry || py > ry + rh))
        return 0;
    SetContentScale(arg0->unkC0, 1.0f);
    /* the screen's edges count too: the help bar below the map is outside its view */
    if (px < rx)
        px = rx;
    if (px > rx + rw)
        px = rx + rw;
    if (py < ry)
        py = ry;
    if (py > ry + rh)
        py = ry + rh;
    edgeX = rw * 0.12f;
    edgeY = rh * 0.12f;
    if (px < rx + edgeX)
        dx = px - (rx + edgeX);
    else if (px > rx + rw - edgeX)
        dx = px - (rx + rw - edgeX);
    if (py < ry + edgeY)
        dy = py - (ry + edgeY);
    else if (py > ry + rh - edgeY)
        dy = py - (ry + rh - edgeY);
    tx = curX - dx * 2.0f;
    ty = curY - dy * 2.0f;
    if (tx < rw - cw)
        tx = rw - cw;
    if (tx > 0.0f)
        tx = 0.0f;
    if (ty < rh - ch)
        ty = rh - ch;
    if (ty > 0.0f)
        ty = 0.0f;
    *outX = tx;
    *outY = ty;
    return 1;
}

s32 func_002D3610(struct func_002D3610_arg0 *arg0, s32 arg1, s32 arg2) {
    s32 temp_v0;
    s32 temp_v0_2;

    if (gt4_mouse_mode()) {
        const s32 focusIn = func_00266088(arg0->unkBC) != 0;
        temp_v0 = mWidget__getRootWindow(arg0);
        return temp_v0 != 0 ? MouseEdgeScroll(arg0, temp_v0, (f32 *)arg1, (f32 *)arg2, !focusIn) : 0;
    }
    if (func_00266088(arg0->unkBC) != 0) {
        temp_v0 = mWidget__getRootWindow(arg0);
        if (temp_v0 != 0) {
            if (arg0->unkC0 != 0)
                SetContentScale(arg0->unkC0, 1.0f); /* keys again: the map back at its size */
            temp_v0_2 = func_00235C00(temp_v0);
            if (temp_v0_2 != 0) {
                func_002D3430(arg0, temp_v0_2, arg1, arg2);
                return 1;
            }
        }
    }
    return 0;
}
