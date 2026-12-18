/* The title menu's Quit entry (the PC port's; the PS2 has none).

   The menu is the script page TopRoot (_tmp_arcade.ad): its onInitialize copies the entries of the
   list button_list (hidden.Arcade .. hidden.Credit) into StartScroll.SelectBox. Before that runs
   (gt4_title_quit_init, from mRootWindow__virtual_89) an eighth entry goes on the end of the list:
   a copy of hidden.Credit named Quit. Activating it (mWidget__onActivate) asks with the game's own
   dialog, as Save Game does, then closes the game as the window's close button does. */
typedef struct { int len, cap, ref, sel; } Rep;
typedef struct { const char *name; } Alloc;
typedef struct { short delta, index; void (*fn)(); } VEntry;

extern Rep g_tq_empty_rep __asm__("_D_00659FA8");
char *g_tq_5C2560(Rep *r) __asm__("_func_005C2560");
int g_tq_57F260(const char *s) __asm__("_func_0057F260");
void *g_tq_5C2630(void *s, int pos, int n, const char *lit, int len) __asm__("_func_005C2630");
Alloc *g_tq_5C11A8(void) __asm__("_func_005C11A8");
void g_tq_326798(void *p, int size, int align, const char *name) __asm__("_func_00326798");
int g_tq_GetID(void *str) __asm__("_HSymID__GetID");
const char *g_tq_GetName(int id) __asm__("_HSymID__GetName");
void g_tq_30BB18(void *value) __asm__("_func_0030BB18");            /* hValue ctor (nil) */
void g_tq_309348(void *value, void *obj) __asm__("_func_00309348"); /* hValue ctor (an object) */
void g_tq_309378(void *value, int flags) __asm__("_func_00309378"); /* hValue dtor */
void g_tq_2FE278(void *value, int v) __asm__("_func_002FE278");     /* hValue of an hInt */
void g_tq_314B20(void *value, char **str) __asm__("_func_00314B20"); /* hValue of an hString */
void g_tq_3069F8(void *obj, int *out, int *sym) __asm__("_func_003069F8"); /* obj's named value */
void g_tq_323D08(void *handle) __asm__("_func_00323D08");           /* hVariable handle ctor */
void g_tq_323B60(void *handle, int flags) __asm__("_func_00323B60");
void *g_tq_263368(int *out, char *widget) __asm__("_func_00263368"); /* MWidget.doCopy */
void g_tq_2550B8(void *handle, int flags) __asm__("_func_002550B8");
int *g_tq_2EEEB0(int *out, char *array, int *value) __asm__("_func_002EEEB0"); /* Array.push */
int g_tq_array_size(char *array) __asm__("_hArray__size");
char *g_tq_231FC8(char *context, const char *name) __asm__("_func_00231FC8"); /* MRenderContext.getCommonPage */
void g_tq_245270(void *face, char **str) __asm__("_func_00245270"); /* mTextFace: set the text */
void g_tq_2450E8(void *face, char **key) __asm__("_func_002450E8"); /* mTextFace: set the key of its text */
void g_tq_23FB80(void *handle) __asm__("_func_0023FB80");           /* main::sound */
void g_tq_23F8C8(int sound, const char *name) __asm__("_func_0023F8C8"); /* play */
void g_tq_23DDF0(void *handle, int flags) __asm__("_func_0023DDF0");

extern void gt4_quit_game(void); /* host: as the window's close button */
extern void gt4_dbg(const char *, ...);

#define TEXT_VT 0x00666370u  /* mTextFace */

static void str_init(char **s, const char *lit)
{
    Rep *r = &g_tq_empty_rep;
    if (r->sel) *s = g_tq_5C2560(r);
    else { r->ref++; *s = (char *)(r + 1); }
    g_tq_5C2630(s, 0, -1, lit, g_tq_57F260(lit));
}

static void str_release(char **s)
{
    Rep *q = (Rep *)(*s - 0x10);
    if (--q->ref == 0) g_tq_326798(q, q->cap + 0x10, 4, g_tq_5C11A8()->name);
}

static int symbol(const char *name)
{
    char *s;
    int id;
    str_init(&s, name);
    id = g_tq_GetID(&s);
    str_release(&s);
    return id;
}

static int named(char *obj, const char *name)
{
    int id = obj ? *(int *)(obj + 0x10) : 0;
    const char *n = id ? g_tq_GetName(id) : 0;
    if (!n) return 0;
    while (*n && *n == *name) n++, name++;
    return *n == *name;
}

/* obj.name (obj holds it) */
static char *member(char *obj, const char *name)
{
    int sym, v[4];
    char *r;
    if (!obj) return 0;
    sym = symbol(name);
    g_tq_30BB18(v);
    g_tq_3069F8(obj, v, &sym);
    r = (char *)v[0];
    g_tq_309378(v, 2);
    return r;
}

/* the page's script variable = v */
static void set_int(char *obj, const char *name, int v)
{
    int sym = symbol(name), var[4], value[4];
    VEntry *e = (VEntry *)(*(char **)(obj + 4) + 0x198); /* find the variable */
    g_tq_323D08(var);
    ((void (*)(void *, void *, int *))e->fn)(obj + e->delta, var, &sym);
    if (var[0]) {
        char *o = (char *)var[0];
        e = (VEntry *)(*(char **)(o + 4) + 0x50); /* hStaticValue: assign(scope, value) */
        g_tq_2FE278(value, v);
        ((void (*)(void *, void *, void *))e->fn)(o + e->delta, 0, value);
        g_tq_309378(value, 2);
    }
    g_tq_323B60(var, 2);
}

static char *g_title; /* the title page while one is up, as last initialised */

/* A page is about to run its onInitialize. */
void gt4_event(const char *tag, const char *a, const char *b); /* the crash log's recent events (src/host/events.cpp) */
void gt4_riding_car_note(void); /* the riding car's name, for the livery (telemetry.c) */
void gt4_title_quit_init(char *root)
{
    int id = root ? *(int *)(root + 0x10) : 0; /* the page's name, as named() reads it */
    char *list, *credit, *label, *s;
    int copy[4], ret[4], n;
    VEntry *e;
    if (id && !named(root, "CursorRoot")) gt4_event("page", g_tq_GetName(id), 0), gt4_riding_car_note();
    if (!named(root, "TopRoot")) return;
    list = member(root, "button_list");
    credit = member(member(root, "hidden"), "Credit");
    if (!list || !credit) return;
    g_title = root;
    n = g_tq_array_size(list);
    /* (the list lasts as long as the script: once is enough) */
    if (n != 7 || !named(((char ***)(list + 0x14))[0][n - 1], "Credit")) return;
    g_tq_263368(copy, credit);
    if (copy[0]) {
        char *w = (char *)copy[0];
        str_init(&s, "Quit");
        e = (VEntry *)(*(char **)(w + 4) + 0x190); /* setName */
        ((void (*)(void *, char **))e->fn)(w + e->delta, &s);
        label = member(w, "label");
        if (label && *(unsigned *)(label + 4) == TEXT_VT) {
            char *none; /* no key, or the menu's words for it (Credits) come back */
            str_init(&none, "");
            g_tq_2450E8(label, &none);
            str_release(&none);
            g_tq_245270(label, &s);
        } else gt4_dbg("title quit: no label");
        str_release(&s);
        g_tq_2EEEB0(ret, list, copy);
        g_tq_309378(ret, 2);
    }
    g_tq_2550B8(copy, 2);
}

/* A widget is activated (its page's script handler would run next): 1 if it was Quit. */
int gt4_title_quit_activate(char *widget, char *context)
{
    char *dialog, *open, *s;
    int args[7], ret[4], fn[4], i, yes, sym, sound[8];
    VEntry *e;
    if (!g_title || !named(widget, "Quit")) return 0;
    g_tq_23FB80(sound);
    g_tq_23F8C8(sound[0], "return");
    g_tq_23DDF0(sound, 2);
    dialog = g_tq_231FC8(context, "ConfirmDialog");
    g_tq_30BB18(fn); /* (held over the call: the lookup may make it) */
    if (dialog) {
        sym = symbol("open");
        g_tq_3069F8(dialog, fn, &sym);
    }
    open = (char *)fn[0];
    if (!open) {
        gt4_quit_game();
        return 1;
    }
    set_int(g_title, "timeout_enable", 0); /* (no demo behind the dialog) */
    /* open(context, 3: OK and Cancel with Cancel first, message, title, root, yes, no) */
    g_tq_309348(&args[0], &context);
    g_tq_2FE278(&args[1], 3);
    str_init(&s, "Do you want to quit the game?");
    g_tq_314B20(&args[2], &s);
    str_release(&s);
    for (i = 3; i < 7; i++) g_tq_30BB18(&args[i]);
    g_tq_30BB18(ret);
    e = (VEntry *)(*(char **)(open + 4) + 0xA8); /* call */
    ((void (*)(void *, int *, int, int *))e->fn)(open + e->delta, ret, 7, args);
    yes = 0;
    if (ret[0]) {
        char *o = (char *)ret[0];
        e = (VEntry *)(*(char **)(o + 4) + 0x58); /* toInt */
        yes = ((int (*)(void *))e->fn)(o + e->delta);
    }
    for (i = 6; i >= 0; i--) g_tq_309378(&args[i], 2);
    g_tq_309378(ret, 2);
    g_tq_309378(fn, 2);
    if (yes) gt4_quit_game();
    else set_int(g_title, "timeout_enable", 1);
    return 1;
}
