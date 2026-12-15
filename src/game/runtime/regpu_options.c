/* The ReGPU section of GT4's Options screen (the PC port's settings; src/hal/regpu_menu.cpp has the pages).

   The screen is the script page OptionRoot (_tmp_option.ad): its onInitialize makes a tile of each
   OptionPage in the list options, under the headers of the 'Group' ones. Before that runs
   (gt4_regpu_init, from mRootWindow__virtual_89) a ReGPU group goes in after the General one, made as the
   script makes its own. The pages they open have no script: their tiles, OK and Cancel are activated here
   (mWidget__onActivate), the cancel button comes here (mWidget__onCancel), and their pull-downs are set
   as they open. OK applies and saves the settings. Some of GT4's own tiles and rows are left
   out: they do nothing on a PC. */
typedef struct { int len, cap, ref, sel; } Rep;
typedef struct { const char *name; } Alloc;
typedef struct { short delta, index; void (*fn)(); } VEntry;

extern Rep g_ro_empty_rep __asm__("_D_00659FA8");
char *g_ro_5C2560(Rep *r) __asm__("_func_005C2560");
int g_ro_57F260(const char *s) __asm__("_func_0057F260");
void *g_ro_5C2630(void *s, int pos, int n, const char *lit, int len) __asm__("_func_005C2630");
Alloc *g_ro_5C11A8(void) __asm__("_func_005C11A8");
void g_ro_326798(void *p, int size, int align, const char *name) __asm__("_func_00326798");
int g_ro_GetID(void *str) __asm__("_HSymID__GetID");
const char *g_ro_GetName(int id) __asm__("_HSymID__GetName");
void g_ro_30BB18(void *value) __asm__("_func_0030BB18");            /* hValue ctor (nil) */
void g_ro_309348(void *value, void *obj) __asm__("_func_00309348"); /* hValue ctor (an object) */
void g_ro_309378(void *value, int flags) __asm__("_func_00309378"); /* hValue dtor */
void g_ro_2FE278(void *value, int v) __asm__("_func_002FE278");     /* hValue of an hInt */
void g_ro_314B20(void *value, char **str) __asm__("_func_00314B20"); /* hValue of an hString */
void g_ro_3069F8(void *obj, int *out, int *sym) __asm__("_func_003069F8"); /* obj's named value */
void g_ro_323D08(void *handle) __asm__("_func_00323D08");           /* hVariable handle ctor */
void g_ro_323B60(void *handle, int flags) __asm__("_func_00323B60");
int *g_ro_2EEEB0(int *out, char *array, int *value) __asm__("_func_002EEEB0"); /* Array.push */
int g_ro_array_size(char *array) __asm__("_hArray__size");
void g_ro_23FB80(void *handle) __asm__("_func_0023FB80");           /* main::sound */
void g_ro_23F8C8(int sound, const char *name) __asm__("_func_0023F8C8"); /* play */
void g_ro_23DDF0(void *handle, int flags) __asm__("_func_0023DDF0");
void g_ro_2F2ED8(int *ret, char **cls, int n, int *args) __asm__("_func_002F2ED8"); /* a class called: a new object */
float g_ro_25B3D0(char *widget) __asm__("_mWidget__getWindowH");
void g_ro_25B400(char *widget, float h) __asm__("_mWidget__setWindowH");
void g_ro_265E50(char *widget, int visible) __asm__("_func_00265E50");      /* MWidget.visible = */
char *g_ro_25C110(char *widget) __asm__("_func_0025C110");               /* its project */
void g_ro_235C80(char *root, char *widget) __asm__("_func_00235C80");    /* MRootWindow.setFocus */
void g_ro_2C9898(char *menu, char *context, int index) __asm__("_func_002C9898"); /* MOptionMenu.setIndex */

extern int gt4_regpu_rows(int page);           /* -1: no such page */
extern const char *gt4_regpu_page(int page);   /* its name */
extern const char *gt4_regpu_title(int page);
extern const char *gt4_regpu_tile(int page);
extern int gt4_regpu_get(int page, int row);
extern void gt4_regpu_apply(int page, const int *index, int n);
extern void gt4_dbg(const char *, ...);
extern char *g_ro_game __asm__("_D_00622F4C");
extern void gt4_wide_apply(int *config); /* func_004365B8's override */

#define ROWS 10      /* at most, a page */
#define PER_ROW 5    /* tiles */
#define GT_OPTIONS 33 /* in GT4's own list */
#define GT_GROUPS 5
#define MAX_OPTIONS 80

static void str_init(char **s, const char *lit)
{
    Rep *r = &g_ro_empty_rep;
    if (r->sel) *s = g_ro_5C2560(r);
    else { r->ref++; *s = (char *)(r + 1); }
    g_ro_5C2630(s, 0, -1, lit, g_ro_57F260(lit));
}

static void str_release(char **s)
{
    Rep *q = (Rep *)(*s - 0x10);
    if (--q->ref == 0) g_ro_326798(q, q->cap + 0x10, 4, g_ro_5C11A8()->name);
}

static int symbol(const char *name)
{
    char *s;
    int id;
    str_init(&s, name);
    id = g_ro_GetID(&s);
    str_release(&s);
    return id;
}

static int named(char *obj, const char *name)
{
    int id = obj ? *(int *)(obj + 0x10) : 0;
    const char *n = id ? g_ro_GetName(id) : 0;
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
    g_ro_30BB18(v);
    g_ro_3069F8(obj, v, &sym);
    r = (char *)v[0];
    g_ro_309378(v, 2);
    return r;
}

/* the page's script variable = v */
static void set_int(char *obj, const char *name, int v)
{
    int sym = symbol(name), var[4], value[4];
    VEntry *e = (VEntry *)(*(char **)(obj + 4) + 0x198); /* find the variable */
    g_ro_323D08(var);
    ((void (*)(void *, void *, int *))e->fn)(obj + e->delta, var, &sym);
    if (var[0]) {
        char *o = (char *)var[0];
        e = (VEntry *)(*(char **)(o + 4) + 0x50); /* hStaticValue: assign(scope, value) */
        g_ro_2FE278(value, v);
        ((void (*)(void *, void *, void *))e->fn)(o + e->delta, 0, value);
        g_ro_309378(value, 2);
    }
    g_ro_323B60(var, 2);
}

static void sound(const char *name)
{
    int h[8];
    g_ro_23FB80(h);
    g_ro_23F8C8(h[0], name);
    g_ro_23DDF0(h, 2);
}

/* fn(args). ret: an hValue, made here */
static void call(char *fn, int *ret, int n, int *args)
{
    VEntry *e = (VEntry *)(*(char **)(fn + 4) + 0xA8);
    g_ro_30BB18(ret);
    ((void (*)(void *, int *, int, int *))e->fn)(fn + e->delta, ret, n, args);
}

/* obj's number (an hInt member) */
static int number(char *obj, const char *name)
{
    int sym = symbol(name), v[4], n = 0;
    g_ro_30BB18(v);
    g_ro_3069F8(obj, v, &sym);
    if (v[0]) {
        char *o = (char *)v[0];
        VEntry *e = (VEntry *)(*(char **)(o + 4) + 0x58); /* toInt */
        n = ((int (*)(void *))e->fn)(o + e->delta);
    }
    g_ro_309378(v, 2);
    return n;
}

/* which of the ReGPU pages root is, or -1 */
static int page_of(char *root)
{
    int p;
    for (p = 0; gt4_regpu_rows(p) >= 0; p++)
        if (named(root, gt4_regpu_page(p))) return p;
    return -1;
}

/* the page a widget is on */
static char *root_of(char *widget)
{
    int d;
    for (d = 0; d < 16 && widget; d++, widget = *(char **)(widget + 0x54))
        if (page_of(widget) >= 0) return widget;
    return 0;
}

static char *menu_of(char *root, int row)
{
    char r[3] = { 'R', (char)('0' + row), 0 };
    return member(member(member(root, "Pane"), r), "OptionMenu");
}

/* the script's start_page(context, page) */
static void start_page(char *context, char *from, const char *name)
{
    char *project = g_ro_25C110(from), *page = member(project, name);
    int args[2], ret[4], fn[4], sym;
    g_ro_30BB18(fn); /* (held over the call: the lookup makes it) */
    if (project) {
        sym = symbol("start_page");
        g_ro_3069F8(project, fn, &sym);
    }
    if (fn[0] && page) {
        g_ro_309348(&args[0], &context);
        g_ro_309348(&args[1], &page);
        call((char *)fn[0], ret, 2, args);
        g_ro_309378(ret, 2);
        g_ro_309378(&args[1], 2);
        g_ro_309378(&args[0], 2);
    } else
        gt4_dbg("regpu options: no page %s", name);
    g_ro_309378(fn, 2);
}

/* list.push(OptionPage(title, root, nil, path)): root a page, or words */
static void push(char *cls, char *list, const char *title, char *page, const char *words, const char *path)
{
    char *s;
    int args[4], made[4], ret[4], i;
    for (i = 0; i < 4; i++) g_ro_30BB18(&args[i]);
    str_init(&s, title), g_ro_309378(&args[0], 2), g_ro_314B20(&args[0], &s), str_release(&s);
    if (page) g_ro_309378(&args[1], 2), g_ro_309348(&args[1], &page);
    else if (words) str_init(&s, words), g_ro_309378(&args[1], 2), g_ro_314B20(&args[1], &s), str_release(&s);
    if (path) str_init(&s, path), g_ro_309378(&args[3], 2), g_ro_314B20(&args[3], &s), str_release(&s);
    g_ro_30BB18(made);
    g_ro_2F2ED8(made, &cls, 4, args);
    if (made[0]) {
        g_ro_2EEEB0(ret, list, made);
        g_ro_309378(ret, 2);
    }
    g_ro_309378(made, 2);
    for (i = 3; i >= 0; i--) g_ro_309378(&args[i], 2);
}

/* Rows of GT4's own pages left out: they do nothing on a PC */
static const char *const hidden_rows[][2] = {
    { "ReplayRoot", "McSlot" },     /* memory card slot: there is one card (func_004365B8 keeps it at 1) */
    { "AlbumRoot", "McSlot" },
    { "AlbumRoot", "UsbQuality" },  /* photos to a USB flash drive: none here */
    { "SteeringRoot", "ActiveSteering1" }, /* nothing in the game reads these */
    { "SteeringRoot", "ActiveSteering2" },
    { "SteeringRoot", "Assist1" },
    { "SteeringRoot", "Assist2" },
};

/* GT4's groups and the tiles kept in them, by their place in the script's list (0: the end). Left out, as
   they do nothing on a PC: Screen (3: widescreen follows the picture's shape, func_004365B8; 480p / 1080i
   run as normal, func_00436640; the picture's place on a TV), LAN Settings (9), Network (10) and Course Registration (11, LAN Battle's courses); the GT Force (25, 26) and Driving Force (27, 28)
   and the player 2 Driving Force Pro (24): the port has one wheel, a Driving Force Pro. */
static const signed char gt_groups[GT_GROUPS][12] = {
    { 0, 1, 2, 4, 5, 0 },                            /* General: Race, Replay, Picture Quality, Sound */
    { 6, 7, 8, 0 },                                  /* Arcade Mode: Arcade, 2 Player Battle */
    { 12, 13, 0 },                                   /* Photo Mode: Photo Lab */
    { 18, 19, 20, 21, 22, 23, 0 },                   /* Controllers: Vibration, DUALSHOCK 2 1P and 2P, Steering,
                                                        Driving Force Pro 1P */
    { 29, 30, 31, 32, 0 },                           /* Misc: Misc, Unit, Language */
};

/* a group's header and tiles into order, its last row filled up (the next group starts where a row does) */
static int add_group(int *order, int k, char *used, int n, int header, const signed char *tiles, int pages)
{
    int c = 0, d;
    order[k++] = header, used[header] = 1;
    for (; *tiles; tiles++, c++) order[k++] = *tiles, used[(int)*tiles] = 1;
    for (d = GT_OPTIONS + 1 + pages; c % PER_ROW && d < n; d++)
        if (!used[d]) order[k++] = d, used[d] = 1, c++;
    return k;
}

/* A page is about to run its onInitialize. */
void gt4_regpu_init(char *root)
{
    char *list, *cls, *project;
    int p, n, had, i, k, pages, *v, order[MAX_OPTIONS], old[MAX_OPTIONS];
    char used[MAX_OPTIONS];
    if (!named(root, "OptionRoot")) return;
    list = member(root, "options");
    cls = member(root, "OptionPage");
    project = g_ro_25C110(root);
    if (!list || !cls || !member(project, gt4_regpu_page(0))) {
        gt4_dbg("regpu options: the option screen is not as expected");
        return;
    }
    had = g_ro_array_size(list);
    /* (the list lasts as long as the script: once is enough. that many are GT4's own) */
    if (had != GT_OPTIONS) return;
    /* what is added goes on the end, then all are put in order: what is left out ends up last, and goes */
    push(cls, list, "Group", 0, "ReGPU", 0);
    for (p = 0; gt4_regpu_rows(p) >= 0; p++)
        push(cls, list, gt4_regpu_title(p), member(project, gt4_regpu_page(p)), 0, gt4_regpu_tile(p));
    pages = p;
    for (i = 0; i < 4 * GT_GROUPS; i++) push(cls, list, "Dummy", 0, 0, 0); /* (fill a group's last row) */
    n = g_ro_array_size(list);
    if (n > MAX_OPTIONS) n = MAX_OPTIONS;
    for (i = 0; i < n; i++) used[i] = 0;
    k = 0;
    for (p = 0; p < GT_GROUPS; p++) {
        k = add_group(order, k, used, n, gt_groups[p][0], gt_groups[p] + 1, pages);
        if (p == 0) { /* ReGPU, after General */
            signed char own[2 * PER_ROW + 1];
            for (i = 0; i < pages && i < 2 * PER_ROW; i++) own[i] = (signed char)(GT_OPTIONS + 1 + i);
            own[i] = 0;
            k = add_group(order, k, used, n, GT_OPTIONS, own, pages);
        }
    }
    had = k;
    for (i = 0; i < n; i++)
        if (!used[i]) order[k++] = i;
    v = *(int **)(list + 0x14);
    for (i = 0; i < n; i++) old[i] = v[i];
    for (i = 0; i < n; i++) v[i] = old[order[i]];
    for (i = n - 1; i >= had; i--) g_ro_309378(&v[i], 2);
    *(int **)(list + 0x18) = v + had;
}

/* ... and has run it */
void gt4_regpu_page_init(char *root, char *context)
{
    int p = page_of(root), r, n;
    char *first;
    for (r = 0; r < (int)(sizeof hidden_rows / sizeof hidden_rows[0]); r++)
        if (named(root, hidden_rows[r][0])) {
            char *pane = member(root, "Pane"), *row = member(pane, hidden_rows[r][1]), *bg = member(pane, "bg");
            if (row && (*(int *)(row + 0x98) >> 14 & 1)) { /* visible (the page can be opened again) */
                g_ro_265E50(row, 0);
                /* the pane packs the rows up; its frame, a fixed size, goes up with them */
                if (bg) g_ro_25B400(bg, g_ro_25B3D0(bg) - g_ro_25B3D0(row));
            }
        }
    if (named(root, "SteeringRoot")) { /* its first row is gone: the cursor starts on the next */
        char *menu = member(member(member(root, "Pane"), "PowerAssist1"), "OptionMenu");
        if (menu) g_ro_235C80(root, menu);
    }
    if (p < 0) return;
    n = gt4_regpu_rows(p);
    for (r = 0; r < n; r++) {
        char *menu = menu_of(root, r);
        if (menu) g_ro_2C9898(menu, context, gt4_regpu_get(p, r));
    }
    first = menu_of(root, 0);
    if (first) g_ro_235C80(root, first);
}

/* A widget is activated (its page's script handler would run next): 1 if it was one of ours. */
int gt4_regpu_activate(char *widget, char *context)
{
    char *root, *page;
    int p, r, n, index[ROWS];
    for (root = widget; root && !named(root, "OptionRoot"); root = *(char **)(root + 0x54)) {}
    if (root) { /* one of its tiles */
        page = root == widget ? 0 : member(widget, "page");
        p = page ? page_of(page) : -1;
        if (p < 0) return 0;
        sound("ok");
        set_int(root, "last_focused_number", number(widget, "number"));
        start_page(context, root, gt4_regpu_page(p));
        return 1;
    }
    if (!named(widget, "OK") && !named(widget, "Cancel")) return 0;
    root = root_of(widget);
    if (!root) return 0;
    sound("ok");
    p = page_of(root);
    if (named(widget, "OK")) {
        n = gt4_regpu_rows(p);
        for (r = 0; r < n && r < ROWS; r++) {
            char *menu = menu_of(root, r);
            index[r] = menu ? *(int *)(menu + 0xD8) : -1;
        }
        gt4_regpu_apply(p, index, r);
        gt4_wide_apply((int *)(g_ro_game + 0x38CB0)); /* (the aspect ratio may have changed) */
    }
    start_page(context, root, "OptionRoot");
    return 1;
}

/* The cancel button, at widget (then at what holds it) */
int gt4_regpu_cancel(char *widget, char *context)
{
    if (page_of(widget) < 0) return 0;
    sound("cancel");
    start_page(context, widget, "OptionRoot");
    return 1;
}
