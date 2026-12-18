/* 0x0022FFD0: root window per-frame update (asm-only; the map's mEnterEvent__structor_0 name is wrong).
 * Called by mUpdateContextPS2 for each root window. Resets the transform stack and seeds its top with
 * identity, lets the owner (+0x6D8) pre-update, updates every child (vector at +0x28/+0x2C) and the
 * overlay window (+0x1D10), posts focus-changed events when the focus window changed, then (when
 * scrolling is enabled) eases the scroll position toward its target, steps the cursor, and draws the
 * scroll pane (+0x1D0C). Finally the owner gets its post-update call. */

typedef void (*vfn_t)();

extern void *func_002314A8(void *self);
extern int func_0024D1B0(void *);
extern void func_0022F3A8(char *, int);
extern void func_00231508(void *, void *);
extern void func_00231798(void *, void *);
extern void func_00265E50(void *, int);
extern void func_00266830(void *, int);
extern void func_00231A50(void *, void *);
extern void func_00231C48(void *);
extern void func_00266900(void *, int);
extern void *func_0022F350(void *);
extern void *func_0022F2A0(void *);
extern void *func_00326750(int size, int align, const char *name);
extern void func_0028E8E8(void *, void *, void *);
extern void func_0028B180(void *, void *);
extern void func_00250CE0(void *, void *);
extern void func_002ADEE0(void *, int);
extern void func_0022F2F8(char *, int);
extern void func_0028D8F0(void *, int);
extern void func_00232210(void *);
extern void *func_0022F0F8(void *);
extern void func_00230B68(void *, void *);
extern void func_00230CF8(void *);
extern void *func_0057B0F8(void *, float, float);
extern void func_002A3A18(void *, int *, int *);
extern void func_002A3A30(void *, int, int);
extern int func_00266590(void *);
extern void func_002665A0(void *, unsigned int);
extern void *func_00267808(void *out, void *self);
extern void func_0025B498(void *, float *, float *);
extern void func_0024C060(void *);
extern void func_0024BEF8(void *, float);
extern void func_0024BEB0(void *, float, float);
extern void func_00267930(void *, void *);
extern void func_0025BA68(void *, float, float);
extern void func_0024B248(void *, int);
extern int gt4_mouse_mode(void); /* host: the mouse moved since the last key or pad button */
extern int gt4_dialog_pointer(void *window); /* input_natives.c: the mouse points at a dialog's buttons */
extern int gt4_mouse_pointer_wanted(void); /* host: mouse mode, and the mouse moved in the last seconds */
extern int gt4_auto_active(void);
extern void gt4_auto_ui_begin_frame(unsigned root_win, unsigned focus_widget, unsigned hover_widget,
                                    float cursor_x, float cursor_y, int pointer_shown);
extern int gt4_auto_ui_take_focus(unsigned *out_widget);
extern void func_00235C80(void *window, void *widget);

#define I32(p, o) (*(int *)((char *)(p) + (o)))
#define F32(p, o) (*(float *)((char *)(p) + (o)))
#define PTR(p, o) (*(char **)((char *)(p) + (o)))

/* vtable entry {short delta, short idx, fn} at vtbl+off, vtbl at obj+4 */
static vfn_t vt(char *obj, int off, char **adj)
{
    char *e = PTR(obj, 4) + off;
    *adj = obj + *(short *)e;
    return *(vfn_t *)(e + 4);
}

static void update_child(char *self, char *c)
{
    char *a;
    vfn_t fn;
    func_00231508(self, c);
    fn = vt(c, 0x2E8, &a);
    fn(a, self);
    func_00231798(self, c);
}

/* allocate + post a focus event object (0x20 bytes, vtable vtbl) to the context at self+0x10 */
static void post_focus_event(char *self, unsigned int vtbl, void **slot, int which)
{
    char hold[16] __attribute__((aligned(16)));
    char *ctx = PTR(self, 0x10);
    void *win = func_0022F2A0(self);
    char *o = (char *)func_00326750(0x20, 4, (const char *)0x006984C0);
    func_0028E8E8(o, self, win);
    *(unsigned int *)(o + 4) = vtbl;
    *slot = o;
    func_0028B180(hold, slot);
    func_00250CE0(ctx, hold);
    if (which == 0)
        func_002ADEE0(hold, 2);
    else
        func_0028D8F0(hold, 2);
}

void game_22FFD0(char *self) __asm__("_func_0022FFD0");
void game_22FFD0(char *self)
{
    union { unsigned int u; float f; } k15 = { 0x3E199999u };
    char local[16] __attribute__((aligned(16))); /* draw-transform handle (sp+0) */
    void *ev0, *ev1;
    int ix, iy;
    float hw, hh;
    float *r, *top;
    char *owner_slot = self + 0x6D8;
    char *sx = self + 0x6EC, *sy = self + 0x6F8, *sz = self + 0x704; /* scroll state, value at +8 */
    char **it, **end;
    char *a, *o;
    vfn_t fn;

    I32(self, 0x1D00) = 0;              /* transform stack depth */
    I32(self, 0x1D54) += 1;             /* frame counter */
    if (gt4_auto_active())
    {
        unsigned wantFocus = 0;
        void *curFocus = func_0022F350(self);
        if (!curFocus) curFocus = func_0022F2A0(self);
        if (gt4_auto_ui_take_focus(&wantFocus) && wantFocus)
            func_00235C80(self, (void *)(unsigned long)wantFocus);
        gt4_auto_ui_begin_frame((unsigned)(unsigned long)self,
                                (unsigned)(unsigned long)curFocus,
                                (unsigned)(unsigned long)func_0022F0F8(self),
                                F32(sx, 8), F32(sy, 8),
                                I32(self, 0x1D48) != 0 ? 1 : 0);
    }
    r = (float *)func_002314A8(self);
    if ((char *)r != self + 0x720)
    {
        F32(self, 0x720) = r[0];
        F32(self, 0x724) = r[1];
        F32(self, 0x728) = r[2];
        F32(self, 0x72C) = r[3];
    }
    top = (float *)(self + 0x730 + I32(self, 0x1D00) * 56); /* 3x3 identity */
    top[5] = 0.0f; top[8] = 1.0f; top[0] = 1.0f; top[3] = 0.0f; top[6] = 0.0f;
    top[1] = 0.0f; top[4] = 1.0f; top[7] = 0.0f; top[2] = 0.0f;
    F32(self, I32(self, 0x1D00) * 56 + 0x754) = 1.0f; /* alpha */

    o = PTR(owner_slot, 0);
    if (o && func_0024D1B0(o))
    {
        fn = vt(o, 0x1C0, &a);
        fn(a, self, self + 0x24);
    }

    end = (char **)PTR(self, 0x2C);
    for (it = (char **)PTR(self, 0x28); it != end; it++)
    {
        if ((I32(self, 0x1D48) != 0 || gt4_dialog_pointer(self)) && I32(self, 0x1D40) == 0)
            func_0022F3A8(self, 0);
        update_child(self, *it);
    }

    if (PTR(self, 0x1D10))              /* overlay window */
    {
        func_00265E50(PTR(self, 0x1D10), 1);
        func_00266830(PTR(self, 0x1D10), 0);
        func_00231A50(self, func_002314A8(self));
        update_child(self, PTR(self, 0x1D10));
        func_00231C48(self);
        func_00266900(PTR(self, 0x1D10), 0);
        func_00265E50(PTR(self, 0x1D10), 0);
    }

    if (I32(self, 0x6DC) != 0)
    {
        void *prev = func_0022F350(self);
        if (prev != func_0022F2A0(self))  /* focus changed */
        {
            if (func_0022F2A0(self))
                post_focus_event(self, 0x0066E148u, &ev0, 0);
            func_0022F2F8(self, (int)func_0022F350(self));
            if (func_0022F2A0(self))
                post_focus_event(self, 0x0066ABD8u, &ev1, 1);
        }
    }

    func_00232210(self);
    if (func_0022F0F8(self))
    {
        func_00230B68(self, func_0022F0F8(self));
        if (I32(self, 0x1D50) != 0)
        {
            func_00230CF8(self);
            /* Port: with the PC mouse in use the cursor stays where the mouse put it instead of
             * gliding onto the newly focused widget (the glide locks it, +0x1D40). */
            if (gt4_mouse_mode())
                I32(self, 0x1D40) = 0;
        }
    }

    /* Port: while the PC mouse is in use the cursor shows on every screen with a cursor model, also
     * where the game keeps it hidden (+0x1D48), and keeps the arrow's resting tilt, which the game
     * only eases to at the end of the glide that mouse mode skips. */
    if (I32(self, 0x1D08) != 0 && (I32(self, 0x1D48) != 0 || gt4_mouse_pointer_wanted()))
    {
        if (gt4_mouse_mode() && I32(self, 0x1D40) == 0)
        {
            /* the PC mouse: the arrow keeps the tilt it rests at on the PS2 (-22.5 degrees, as the
             * focus glide leaves it on the menus); some pages aim the glide at 0, upright */
            const float tz = -22.5f;
            float dz = tz - F32(sz, 8);
            if (!(0.0f <= dz)) dz = -dz;
            if (dz < 1.0f) F32(sz, 8) = tz;
            else func_0057B0F8(sz, tz, F32(PTR(self, 0x10), 0xA0) * k15.f);
        }
        if (I32(self, 0x6E0) == 0 && I32(self, 0x1D50) != 0)
        {
            if (I32(self, 0x1D40) != 0)  /* easing scroll toward targets 0x1D2C/30/34 */
            {
                float tx = F32(self, 0x1D2C);
                float dx = tx - F32(sx, 8);
                float dy = F32(self, 0x1D30) - F32(sy, 8);
                float spd = F32(PTR(self, 0x10), 0xA0) * k15.f;
                float dz;
                if (!(0.0f <= dx)) dx = -dx;
                if (!(0.0f <= dy)) dy = -dy;
                if (dx < 1.0f) F32(sx, 8) = tx;
                else func_0057B0F8(sx, tx, spd);
                if (dy < 1.0f) F32(sy, 8) = F32(self, 0x1D30);
                else func_0057B0F8(sy, F32(self, 0x1D30), spd);
                if (dx < 1.0f && dy < 1.0f)
                {
                    float tz = F32(self, 0x1D34);
                    dz = tz - F32(sz, 8);
                    if (!(0.0f <= dz)) dz = -dz;
                    if (dz < 1.0f) F32(sz, 8) = tz;
                    else func_0057B0F8(sz, tz, spd);
                    if (dz < 1.0f)
                        I32(self, 0x1D40) = 0;
                    I32(self, 0x1D44) = 1;
                }
            }
            if (I32(self, 0x1D44) != 0)  /* step cursor one cell toward 0x1D38/0x1D3C */
            {
                int ddx, ddy;
                func_002A3A18(PTR(self, 0x1D0C), &ix, &iy);
                ddx = I32(self, 0x1D38) - ix;
                ddy = I32(self, 0x1D3C) - iy;
                if (ddx == 0 && ddy == 0)
                    I32(self, 0x1D44) = 0;
                else
                {
                    if (ddx < 0) ix--; else if (ddx > 0) ix++;
                    if (ddy < 0) iy--; else if (ddy > 0) iy++;
                    func_002A3A30(PTR(self, 0x1D0C), ix, iy);
                }
            }
        }

        if (func_0022F350(self))
            func_002665A0(PTR(self, 0x1D0C), func_00266590(func_0022F350(self)));
        else
            func_002665A0(PTR(self, 0x1D0C), 0);
        func_00267808(local, PTR(self, 0x1D0C));
        func_0025B498(PTR(self, 0x1D0C), &hw, &hh);
        hw *= 0.5f;
        hh *= 0.5f;
        func_0024C060(*(void **)local);
        func_0024BEF8(*(void **)local, F32(sz, 8));
        func_0024BEB0(*(void **)local, -hw, 0.0f);
        func_00267930(PTR(self, 0x1D0C), local);
        func_0025BA68(PTR(self, 0x1D0C), F32(sx, 8), F32(sy, 8));
        update_child(self, PTR(self, 0x1D0C));
        func_0024B248(local, 2);
    }

    o = PTR(owner_slot, 0);
    if (o && func_0024D1B0(o))
    {
        fn = vt(o, 0x1C8, &a);
        fn(a, self);
    }
}
