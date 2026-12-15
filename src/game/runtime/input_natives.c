/* Input natives with no decomp source, from the R5900 disassembly:
 *  - 0x005666E0, the pad packet source's "current packet" vtable method (slot +0x10), and
 *  - 0x00252A50 (map name mButtonPressEvent__structor_0), the per-window pointer/button event
 *    dispatcher of the UI root (called from func_002531D8 when a window has flag 4).
 * Packets are the 0xAE-byte buffers of the libstream packet code (see packet_natives.c). */
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;

struct PacketBuffer { u16 length, type; u16 data[0x55]; };

short func_0055EF50(void *words, int i);          /* word i of a word-list block */
void func_0055F250(struct PacketBuffer *dst, u32 type, const void *words, const void *bits, const void *sized);
void func_00576788(void *lock);
void func_005767C0(void *lock);
int func_005554E0(void *owner, int idx, void *out); /* pad state of port idx; 2 = ok */
void *func_005A48D8(void *, int, unsigned int);    /* memset */
unsigned int func_00566460(unsigned int in);        /* button bits by pad kind */
unsigned int func_005664B0(unsigned int in);
unsigned int func_005665E8(unsigned int in);
unsigned int func_00566578(unsigned int k);

/* 0x005666E0: under the source's lock (self+4) poll pad port self[0x34] into self+0x3C (a 0x2C-byte
 * state, zeroed when the poll fails), then build a packet of kind 1/2/3 by the pad id at self+0x3C
 * (0x46DC293/294/298): three analog words and a 32-bit button set (pad bits plus stick-threshold
 * bits). self+0x38 counts consecutive successful polls; the bitset mask is 3 once it is non-zero. */
struct PacketBuffer game_5666E0(char *self) __asm__("_func_005666E0");
struct PacketBuffer game_5666E0(char *self)
{
    struct PacketBuffer out;
    struct { u16 x0, count; u16 w[3]; } words;          /* sp+0xB0 */
    struct { u16 x0, mask; u8 nbits; u8 bytes[4]; } bits; /* sp+0x100 */
    int info[11];                                         /* sp+0x130 */
    u32 b = 0, kind = 0, id;
    int st, i;

    func_00576788(self + 4);
    st = func_005554E0((void *)0x0064CD00u, *(int *)(self + 0x34), info);
    words.x0 = 0; /* never written on the PS2 */
    bits.x0 = 0;
    if (st == 2)
    {
        info[7] >>= 8;
        info[8] >>= 8;
        info[1] >>= 2;
        for (i = 0; i < 11; i++)
            ((int *)(self + 0x3C))[i] = info[i];
    }
    else
        func_005A48D8(self + 0x3C, 0, 0x2C);
    words.count = 0;
    bits.mask = 0;
    bits.nbits = 0;
    if (st == 0)
        *(int *)(self + 0x38) = 0;
    else
    {
        if (*(int *)(self + 0x38) != 0)
            bits.mask = 3;
        *(int *)(self + 0x38) += 1;
    }

    id = *(u32 *)(self + 0x3C);
    if (id == 0x046DC293u || id == 0x046DC294u)
    {
        if (id == 0x046DC293u)
        {
            b = func_00566460(*(u32 *)(self + 0x64)) | 0x10000;
            kind = 1;
        }
        else
        {
            b = func_005664B0(*(u32 *)(self + 0x64)) | 0x20000;
            kind = 2;
            b |= func_00566578(*(u32 *)(self + 0x60));
        }
        words.count = 3;
        words.w[0] = *(u16 *)(self + 0x40);
        words.w[1] = *(u16 *)(self + 0x58);
        words.w[2] = *(u16 *)(self + 0x5C);
        if (func_0055EF50(&words, 0) < -0x1000)
            b |= 0x1000000;
        if (func_0055EF50(&words, 0) > 0x1000)
            b |= 0x2000000;
    }
    else if (id == 0x046DC298u)
    {
        b = func_005665E8(*(u32 *)(self + 0x64)) | 0x40000;
        kind = 3;
        b |= func_00566578(*(u32 *)(self + 0x60));
        words.w[0] = *(u16 *)(self + 0x40);
        words.w[1] = *(u16 *)(self + 0x58);
        words.w[2] = *(u16 *)(self + 0x5C);
        words.count = 3;
    }
    if (kind != 0)
    {
        if (func_0055EF50(&words, 1) >= 0x80)
            b |= 0x40000000;
        if (func_0055EF50(&words, 2) >= 0x80)
            b |= 0x80000000u;
    }
    bits.nbits = 0x20;
    bits.bytes[0] = (u8)b;
    bits.bytes[1] = (u8)(b >> 8);
    bits.bytes[2] = (u8)(b >> 16);
    bits.bytes[3] = (u8)(b >> 24);
    func_0055F250(&out, kind, &words, &bits, 0);
    func_005767C0(self + 4);
    return out;
}

/* ---- 0x00252A50 ---- */
struct VEntry { short delta, index; void *fn; }; /* gcc 2.96 vtable entry */

void func_00231020(void *win, float dx, float dy);
/* Port: the window the PC mouse's pointer lives on. A nested root window (the GT Mode map's) keeps a
 * pointer of its own that never moves; src/game/override/ui/mScrollWindow/func_002D3610.c reads this. */
void *gt4_ui_pointer_window;
void func_00230EC0(void *win, float *x, float *y);
void *func_00326750(int size, int align, const char *name);
void func_0026BB40(void *ev, void *win, void *target); /* event base ctor */
void func_002A95E0(void *h, void *pp);  /* handle ctors (take ownership of *pp) */
void func_0027F2F0(void *h, void *pp);
void func_00250CE0(void *root, void *h); /* post event */
void func_002AA7B0(void *h, int);        /* handle dtors */
void func_002AB508(void *h, int);
void func_00280630(void *h, int);
void func_002811A0(void *h, int);
void *func_0022F1F0(void *win);          /* grabbing widget */
void *func_0022F350(void *win);          /* focused widget */
void func_00230ED8(void *win, float x, float y); /* place the cursor (clamped; not while it is locked) */
const float *func_002314A8(void *win);   /* the cursor's bounds {x, y, w, h} */
int gt4_mouse_moved(float *u, float *v); /* host: the Windows mouse moved; u, v 0..1 across the picture */
void gt4_mouse_pointer_shown(void);      /* host: hide the Windows cursor while the game draws its arrow */
void gt4_pad_tap_cross(void);            /* host: press Cross on the pad for a few frames */
void gt4_mouse_native_click(int native); /* host: whether the left button goes to the UI as a mouse button */
int gt4_mouse_left_held(void);           /* host: the left button is down over the window */
int gt4_mouse_pointer_wanted(void);      /* host: show the pointer for the PC mouse on any screen */
int gt4_mouse_mode(void);                /* host: the mouse drives the menus (a click until a key or pad button) */
extern char base_onButtonRelease[] __asm__("_mWidget__onButtonRelease");
extern char selectBox_onKeyPress[] __asm__("_mSelectBox__onKeyPress");
extern char optionMenu_onKeyPress[] __asm__("_mOptionMenu__virtual_71");
int func_00265D98(void *w);              /* hidden */
int func_002661C8(void *w);              /* insensitive */
void func_0057CE40(void *index, int v);  /* store an index */
void *mWidget__getRootWindow(void *w);
void func_00235C80(void *window, void *widget); /* focus widget in its window */
void *func_00206868(void *w);            /* first child */
void *func_0025C300(void *w);            /* next sibling */
void func_002DB080(void *box, void *win, int index); /* mSelectBox moveIndex: highlight + focus row */

/* Port: the PC mouse's hover moves the highlight, as the keys do: a row of a select box (a dropdown's
 * popup, menus) becomes the box's current row; any other widget takes the focus of its window, as a
 * mouse press gives it (mWidget__onButtonPress). A click then confirms what the hover chose. */
static void *KeyHandler(char *w)
{
    return *(void **)(*(char **)(w + 4) + 0x240 + 4);
}

static void HoverFocus(void *win, char *w)
{
    char *parent = *(char **)(w + 0x54);
    char *a;
    /* a row of an open dropdown (mOptionMenu, popup open at +0xFC, rows under +0xC4): its index
     * (+0xD8) counts the shown rows before it, as func_002C8100; Enter commits the index */
    for (a = parent; a; a = *(char **)(a + 0x54))
        if (KeyHandler(a) == (void *)optionMenu_onKeyPress)
        {
            char *rows = *(char **)(a + 0xC4), *row = w, *c;
            int index = 0;
            if (!*(int *)(a + 0xFC) || !rows)
                break;
            while (row && *(char **)(row + 0x54) != rows)
                row = *(char **)(row + 0x54);
            if (!row || func_00265D98(row) || func_002661C8(row))
                break;
            for (c = (char *)func_00206868(rows); c && c != row; c = (char *)func_0025C300(c))
                if (!func_00265D98(c))
                    index++;
            if (c)
                func_0057CE40(a + 0xD8, index);
            break;
        }
    if (parent && KeyHandler(parent) == (void *)selectBox_onKeyPress)
    {
        int index = 0;
        char *c;
        for (c = (char *)func_00206868(parent); c && c != w; c = (char *)func_0025C300(c))
            index++;
        if (c && *(int *)(parent + 0xBC) != index)
            func_002DB080(parent, win, index);
        return;
    }
    {
        void *root = mWidget__getRootWindow(w);
        if (root)
            func_00235C80(root, w);
    }
}

/* Port: where a page hides the cursor (the title menu) the widget under the pointer is always the
 * focused one, so a click on the dialog's other button took the focused one. With the mouse in use
 * the pointer picks there too: 1 while the game's confirm dialog has the focus. */
const char *gt4_sym_name(int id) __asm__("_HSymID__GetName");
void *func_0022F0F8(void *win); /* the focused widget */
int gt4_dialog_pointer(void *win)
{
    char *w;
    if (!gt4_mouse_mode())
        return 0;
    for (w = (char *)func_0022F0F8(win); w; w = *(char **)(w + 0x54))
    {
        const char *n = *(int *)(w + 0x10) ? gt4_sym_name(*(int *)(w + 0x10)) : 0, *d = "ConfirmDialog";
        if (!n)
            continue;
        while (*d && *n == *d)
            n++, d++;
        if (!*n && !*d)
            return 1;
    }
    return 0;
}

static void *VCall(char *o, int slot, int arg)
{
    const struct VEntry *e = (const struct VEntry *)(*(char **)(o + 4) + slot);
    return ((void *(*)(void *, int))e->fn)(o + e->delta, arg);
}

static void *NewEvent(int size, void *win, void *target, u32 vtbl, u32 stamp, float x, float y)
{
    char *ev = (char *)func_00326750(size, 4, (const char *)0x00699798u);
    func_0026BB40(ev, win, target);
    *(float *)(ev + 0x28) = x;
    *(float *)(ev + 0x2C) = y;
    *(u32 *)(ev + 0x4) = vtbl;
    *(u32 *)(ev + 0x24) = stamp;
    return ev;
}

/* 0x00252A50 (self = UI root, port idx, window, target widget): pointer input of pad idx. Moves the
 * window's cursor by the pad's delta, posts one 0x34-byte event per entry of the pad's first
 * list (vtable 0x66D768; +0x30 = same id as last time, self+0xB4) and one 0x30-byte event per
 * entry of its second list (vtable 0x66D910, resets self+0xB4 to 0xFFFFFF), then button press
 * (vtable 0x6695C0, buttons 1..5) and release (0x669768, buttons 1..3) events for the edges
 * of the pad's button word against the copy kept at self+0x4C+idx*16. Returns 1 when anything
 * was posted / a pad was present. */
void gt4_page_poll(char *focused); /* grid_list.c */
int game_252A50(char *self, int idx, void *win, void *target) __asm__("_mButtonPressEvent__structor_0");
int game_252A50(char *self, int idx, void *win, void *target)
{
    int *info = (int *)VCall(self, 0x1E8, idx); /* pad state: [0] present, [1] u16 buttons @+4, [2..3] delta */
    int *list;
    void *ev;
    char h[16];
    float x, y;
    int ret = 0, i, n;
    u32 stamp, cur, diff, edge;
    char *w;

    gt4_page_poll(*(char **)((char *)win + 0x84) ? *(char **)((char *)win + 0x84) : *(char **)((char *)win + 0x88)); /* port: the Extended Grid entry list (grid_list.c): the focused widget (func_0022F2A0), else the one under the pointer */
    if (info[0] != 0)
        func_00231020(win, (float)info[2], (float)info[3]);
    /* Port: a widget that does nothing on a mouse click of its own (its button release is mWidget's:
     * the Home icons, list and dropdown rows, which act on Cross) gets a Cross tap when the left
     * button comes up over it instead of the UI's mouse press (which focuses it, already done by the
     * hover, and closes a dropdown's popup on its own current row). Widgets with their own release
     * handler (buttons, scroll arrows) get the UI's mouse press and release. */
    {
        static int held;
        const int now = gt4_mouse_left_held();
        char *pw = *(char **)((char *)win + 0x88); /* under the pointer (func_0022F350) */
        static char *hovered;
        if (pw && pw != hovered && gt4_mouse_mode()) /* the PC mouse only: the pad's moves bring the
                                                       * pointer onto the focused widget (onto a dropdown's
                                                       * arrow), which must not take the focus from it */
            HoverFocus(win, pw);
        hovered = pw;
        const int plain = pw && *(void **)(*(char **)(pw + 4) + 0x258 + 4) == (void *)base_onButtonRelease;
        if (held && !now && plain)
            gt4_pad_tap_cross();
        else if (held && !now && !pw && !*(void **)((char *)win + 0x84))
            gt4_pad_tap_cross(); /* nothing under the pointer and nothing focused (func_0022F2A0): the
                                  * page reads the pad itself, as the dealer's colour chips do */
        gt4_mouse_native_click(pw && !plain);
        held = now;
    }
    /* Port: the PC mouse points the cursor directly (the PS2 one only moves by the USB mouse's or the
     * stick's deltas). The window's own hit test (func_002311D0) then marks the widget under it. */
    if (*(int *)((char *)win + 0x1D48) || gt4_mouse_pointer_wanted()) /* shown (func_002306D0), or the PC mouse's */
    {
        float u, v;
        gt4_mouse_pointer_shown();
        if (gt4_mouse_moved(&u, &v))
        {
            const float *b = func_002314A8(win);
            func_00230ED8(win, b[0] + u * b[2], b[1] + v * b[3]);
        }
    }
    func_00230EC0(win, &x, &y);
    gt4_ui_pointer_window = win;
    list = (int *)VCall(self, 0x1F0, idx); /* a1 is junk on the PS2 here */
    stamp = (u32)list[0x88 / 4];

    if (list[0] > 0)
    {
        u32 id = 0;
        for (i = 0; i < list[0]; i++)
        {
            id = (u32)list[1 + i];
            {
                const int same = *(u32 *)(self + 0xB4) == id;
                ev = NewEvent(0x34, win, target, 0x0066D768u, stamp, x, y);
                *(u32 *)((char *)ev + 0x20) = id;
                *(int *)((char *)ev + 0x30) = same;
            }
            func_002A95E0(h, &ev);
            func_00250CE0(self, h);
            func_002AA7B0(h, 2);
        }
        *(u32 *)(self + 0xB4) = id;
        ret = 1;
    }
    n = list[0x44 / 4];
    if (n > 0)
    {
        for (i = 0; i < list[0x44 / 4]; i++)
        {
            ev = NewEvent(0x30, win, target, 0x0066D910u, stamp, x, y);
            *(int *)((char *)ev + 0x20) = list[0x48 / 4 + i];
            func_002A95E0(h, &ev);
            func_00250CE0(self, h);
            func_002AB508(h, 2);
        }
        ret = 1;
        *(u32 *)(self + 0xB4) = 0x00FFFFFFu;
    }
    if (info[0] == 0)
        return ret;

    {
        void *wid = func_0022F1F0(win);
        if (wid == 0)
            wid = func_0022F350(win);
        if (wid == 0)
            return 1;
        w = self + idx * 16;
        cur = *(u16 *)((char *)info + 4);
        diff = *(u16 *)(w + 0x50) ^ cur;
        if (diff == 0)
            return 1;
        edge = diff & cur; /* pressed */
        for (i = 0; i < 5; i++)
            if (edge & (1u << i))
            {
                ev = NewEvent(0x30, win, wid, 0x006695C0u, stamp, x, y);
                *(short *)((char *)ev + 0x20) = (short)(i + 1);
                func_0027F2F0(h, &ev);
                func_00250CE0(self, h);
                func_00280630(h, 2);
            }
        edge = diff & ~cur; /* released */
        for (i = 0; i < 3; i++)
            if (edge & (1u << i))
            {
                ev = NewEvent(0x30, win, wid, 0x00669768u, stamp, x, y);
                *(short *)((char *)ev + 0x20) = (short)(i + 1);
                func_0027F2F0(h, &ev);
                func_00250CE0(self, h);
                func_002811A0(h, 2);
            }
        for (i = 0; i < 4; i++)
            ((int *)(w + 0x4C))[i] = info[i];
    }
    return 1;
}
