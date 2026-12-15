/* Extended Grid: the race pages' entry list.

   The race pages list the cars in six fixed rows Grid1..Grid6 (an mComposite of GridNumber and
   CarName, mTextFace, and ColorChip, mColorChipFace):
   - GT Mode (_tmp_quick-event.ad, RaceEventProject): RaceEventRoot before the race, AfterRoot after
     it (with a Time column);
   - Arcade (_tmp_quick-arcade.ad, QuickArcadeProject): ArcadeRoot, before and after, with PS, KG
     and Tire columns (MQuickWork.getPower / getWeight / getTireType, quick_tune.ad's setTireText).
   onInitialize fills row i + 1 from MQuickWork for i < numberOfEntries, which is at most six here
   (func_005C4368), and colours row playerGridNumber + 1 (at most the sixth, func_005C4660) with
   Hidden::MyGridColor.

   Above six cars the rows scroll: after onInitialize of any page with such rows (gt4_page_init, from
   mRootWindow__virtual_89) the six rows are rewritten from the runner's notes of every car
   (gt4_grid_note, grid_ext.c), first with the player's row in view, and L1 / R1 or the mouse wheel
   move the list a row (gt4_page_poll, each frame of the page: it is a pointer page, the d-pad and
   the stick move the pointer). */
#include "../include/grid_ext.h"

typedef struct { int len, cap, ref, sel; } Rep;
typedef struct { const char *name; } Alloc;
typedef struct { short delta, index; void (*fn)(void *, void *); } VEntry;

extern Rep g_gl_empty_rep __asm__("_D_00659FA8");
char *g_gl_5C2560(Rep *r) __asm__("_func_005C2560");
int g_gl_57F260(const char *s) __asm__("_func_0057F260");
void *g_gl_5C2630(void *s, int pos, int n, const char *lit, int len) __asm__("_func_005C2630");
Alloc *g_gl_5C11A8(void) __asm__("_func_005C11A8");
void g_gl_326798(void *p, int size, int align, const char *name) __asm__("_func_00326798");
int g_gl_GetID(void *str) __asm__("_HSymID__GetID");
const char *g_gl_GetName(int id) __asm__("_HSymID__GetName");
void g_gl_30BB18(void *value) __asm__("_func_0030BB18");            /* hValue ctor (nil) */
void g_gl_309378(void *value, int flags) __asm__("_func_00309378");  /* hValue dtor */
void g_gl_3069F8(void *obj, int *out, int *sym) __asm__("_func_003069F8"); /* obj's named value */
void g_gl_245270(void *face, char **str) __asm__("_func_00245270");  /* mTextFace: set the text */
void g_gl_245658(void *face) __asm__("_func_00245658");              /* mTextFace: abbreviate */
void g_gl_158A88(void *chip) __asm__("_func_00158A88");              /* mColorChipFace: rebuild */
void *g_gl_245240(char **out, void *face) __asm__("_func_00245240"); /* mTextFace: its text */
void g_gl_GetTimeString(int t, char *buf, int size) __asm__("_GranTurismo4__GetTimeString");
char *g_gl_25C110(char *widget) __asm__("_func_0025C110");                 /* its project */
char *g_gl_module_name(char *module) __asm__("_hModule__getName");
char *g_gl_229D40(char *project, char *page, char *key) __asm__("_func_00229D40"); /* the text for key (a game string), or 0 */

extern char *gt4_quick_work(void);
extern const char *gt4_grid_note_name(int k);
extern const int *gt4_grid_note_chip(int k);
extern int gt4_grid_note_time_of(int k);
extern int gt4_grid_note_stat(int k, int which);
extern int gt4_envflag(const char *name);
extern void gt4_dbg(const char *, ...);

#define ROWS 6
#define TEXT_VT 0x00666370u /* mTextFace */
#define CHIP_VT 0x0065BAB8u /* mColorChipFace */

static void str_init(char **s, const char *lit)
{
    Rep *r = &g_gl_empty_rep;
    if (r->sel) *s = g_gl_5C2560(r);
    else { r->ref++; *s = (char *)(r + 1); }
    g_gl_5C2630(s, 0, -1, lit, g_gl_57F260(lit));
}

static void str_release(char **s)
{
    Rep *q = (Rep *)(*s - 0x10);
    if (--q->ref == 0) g_gl_326798(q, q->cap + 0x10, 4, g_gl_5C11A8()->name);
}

static const char *name_of(char *w)
{
    int id = w ? *(int *)(w + 0x10) : 0;
    const char *n = id ? g_gl_GetName(id) : 0;
    return n ? n : "";
}

static int same(const char *a, const char *b)
{
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}

/* obj.name: a page's child widget (the page holds it) */
static char *child(char *obj, const char *name)
{
    char *s;
    int sym, v[4];
    char *r;
    if (!obj) return 0;
    str_init(&s, name);
    sym = g_gl_GetID(&s);
    str_release(&s);
    g_gl_30BB18(v);
    g_gl_3069F8(obj, v, &sym);
    r = (char *)v[0];
    g_gl_309378(v, 2);
    return r;
}

static int is(char *w, unsigned vt) { return w && *(unsigned *)(w + 4) == vt; }

static void set_text(char *face, const char *text)
{
    char *s;
    str_init(&s, text);
    g_gl_245270(face, &s);
    str_release(&s);
    /* (as MTextFace.text does: the scale back to its own) */
    *(float *)(face + 0xCC) = *(float *)(face + 0xD4);
    *(float *)(face + 0xD0) = *(float *)(face + 0xD8);
}

static void set_color(char *w, const float *c) /* mWidget::setColor (vtable +0x1E0) */
{
    VEntry *e = (VEntry *)(*(char **)(w + 4) + 0x1E0);
    float v[4];
    v[0] = c[0], v[1] = c[1], v[2] = c[2], v[3] = c[3];
    e->fn(w + e->delta, v);
}

static void get_color(char *w, float *c) /* mTextFace: its colour at +0xA0 */
{
    const float *p = (const float *)(w + 0xA0);
    c[0] = p[0], c[1] = p[1], c[2] = p[2], c[3] = p[3];
}

/* MColorChipFace.setColor(getColorChipInfo(k)) (func_001588C8 from the record's four words) */
static void set_chip(char *chip, const int *rec)
{
    int i, n = 0;
    for (i = 0; i < 8; i++) chip[0xD4 + i] = 0;
    for (i = 0; i < 4; i++)
        if (rec[i] & 0x01000000) n++;
    if (!n) return;
    *(short *)(chip + 0xB0) = (short)n;
    for (i = 0; i < 4; i++) ((unsigned *)(chip + 0xC0))[i] = (rec[i] & 0xFFFFFF) | 0xFF000000u;
    *(int *)(chip + 0xB8) = (rec[0] >> 25) & 1;
    *(int *)(chip + 0xB4) = (rec[0] >> 26) & 1;
    *(int *)(chip + 0xBC) = (rec[0] >> 27) & 1;
    g_gl_158A88(chip);
}

static struct {
    char *root;                 /* the page (0: none) */
    char *grid[ROWS], *num[ROWS], *name[ROWS], *chip[ROWS], *time[ROWS];
    char *ps[ROWS], *kg[ROWS], *tire[ROWS];     /* Arcade: power, weight, tyres */
    float statColor[4], tireColor[3][4];        /* PS / KG as the page has them; normal, sports, racing tyres */
    int arcade;
    char *header;               /* Car_text: the column's title, with the rows in view after it */
    char title[48];
    float nameColor[4], numColor[4], timeColor[4], myColor[4];
    int n, player, top;
} g_list;

static void put_int(char *b, int *j, int v)
{
    if (v >= 10) put_int(b, j, v / 10);
    b[(*j)++] = (char)('0' + v % 10);
}

static const char *const kTireName[13] = { /* quick_tune.ad's tirename_tbl */
    "tire_short_name_Economy", "tire_short_name_Comfort", "tire_short_name_Street",
    "tire_short_name_SprortsHard", "tire_short_name_SprortsMedium", "tire_short_name_SprortsSoft",
    "tire_short_name_RacingSuperHard", "tire_short_name_RacingHard", "tire_short_name_RacingMedium",
    "tire_short_name_RacingSoft", "tire_short_name_RacingSuperSoft", "tire_short_name_Dirt",
    "tire_short_name_Snow" };

/* the Arcade page's PS / KG / Tire for car k in row r (as _tmp_quick-arcade.ad's onInitialize and
   quick_tune.ad's setTireText) */
static void render_stats(int r, int k, int mine)
{
    char buf[16];
    int j, v, t;
    if (is(g_list.ps[r], TEXT_VT)) {
        v = gt4_grid_note_stat(k, 0), j = 0;
        if (v <= 0) buf[j++] = '-', buf[j++] = '-';
        else put_int(buf, &j, v);
        buf[j] = 0;
        set_text(g_list.ps[r], buf);
        set_color(g_list.ps[r], mine ? g_list.myColor : g_list.statColor);
    }
    if (is(g_list.kg[r], TEXT_VT)) {
        v = gt4_grid_note_stat(k, 1), j = 0;
        if (v < 0) buf[j++] = '-', buf[j++] = '-';
        else put_int(buf, &j, v);
        buf[j] = 0;
        set_text(g_list.kg[r], buf);
        set_color(g_list.kg[r], mine ? g_list.myColor : g_list.statColor);
    }
    if (is(g_list.tire[r], TEXT_VT)) {
        const char *text = 0;
        t = gt4_grid_note_stat(k, 2);
        if (t >= 0 && t < 13) { /* context.translate(ArcadeRoot, key) */
            char *key;
            str_init(&key, kTireName[t]);
            text = g_gl_229D40(g_gl_25C110(g_list.root), g_gl_module_name(g_list.root), (char *)&key);
            str_release(&key);
        }
        set_text(g_list.tire[r], text ? text : "--");
        if (text)
            set_color(g_list.tire[r], g_list.tireColor[t <= 2 ? 0 : t <= 5 ? 1 : 2]);
    }
}

static void render(void)
{
    int r, j;
    char buf[80];
    for (r = 0; r < ROWS; r++) {
        int k = g_list.top + r, mine = k == g_list.player;
        j = 0, put_int(buf, &j, k + 1), buf[j] = 0;
        set_text(g_list.num[r], buf);
        set_color(g_list.num[r], mine ? g_list.myColor : g_list.numColor);
        set_text(g_list.name[r], gt4_grid_note_name(k));
        g_gl_245658(g_list.name[r]);
        set_color(g_list.name[r], mine ? g_list.myColor : g_list.nameColor);
        if (is(g_list.chip[r], CHIP_VT))
            set_chip(g_list.chip[r], gt4_grid_note_chip(k));
        if (g_list.arcade)
            render_stats(r, k, mine);
        if (is(g_list.time[r], TEXT_VT)) { /* MUtility.GetTimeString(getGridTime(k)) */
            g_gl_GetTimeString(gt4_grid_note_time_of(k), buf, 0x40);
            buf[0x3F] = 0;
            set_text(g_list.time[r], buf);
            set_color(g_list.time[r], mine ? g_list.myColor : g_list.timeColor);
        }
    }
    if (g_list.header) { /* "Car   11-16 / 16" */
        for (j = 0; g_list.title[j]; j++) buf[j] = g_list.title[j];
        buf[j++] = ' ', buf[j++] = ' ', buf[j++] = ' ';
        put_int(buf, &j, g_list.top + 1), buf[j++] = '-', put_int(buf, &j, g_list.top + ROWS);
        buf[j++] = ' ', buf[j++] = '/', buf[j++] = ' ', put_int(buf, &j, g_list.n), buf[j] = 0;
        set_text(g_list.header, buf);
    }
}

/* the column title as the page has it (kept per face: a page opened again shows ours) */
static void keep_title(char *face)
{
    static char *kept;
    char *s;
    int i, len;
    if (face == kept) return;
    g_list.title[0] = 0;
    kept = 0;
    if (!is(face, TEXT_VT)) return;
    g_gl_245240(&s, face);
    len = ((Rep *)(s - 0x10))->len;
    for (i = 0; i < len && i < (int)sizeof g_list.title - 1; i++) g_list.title[i] = s[i];
    g_list.title[i] = 0;
    str_release(&s);
    kept = face;
}

/* mRootWindow__virtual_89, after the page's onInitialize */
void gt4_page_init(char *root)
{
    const char *page;
    char *work;
    int r, mine, other;
    g_list.root = 0;
    work = gt4_quick_work();
    if (!gt4_grid_on() || !work || gt4_envflag("GT4_GRID_LIST_OFF")) return;
    g_list.n = *(int *)(work + 0x478);
    g_list.player = *(int *)(work + 0x4A0);
    if (g_list.n <= ROWS || g_list.n > GT4_GRID_MAX) return;
    /* a race's entry list: rows Grid1-Grid6 of GridNumber, CarName and ColorChip (GT Mode's
       RaceEventRoot / AfterRoot, Arcade's ArcadeRoot) */
    if (!is(child(child(root, "Grid1"), "CarName"), TEXT_VT)) return;
    page = name_of(root);
    for (r = 0; r < ROWS; r++) {
        char nm[8] = { 'G', 'r', 'i', 'd', (char)('1' + r), 0 };
        g_list.grid[r] = child(root, nm);
        g_list.num[r] = child(g_list.grid[r], "GridNumber");
        g_list.name[r] = child(g_list.grid[r], "CarName");
        g_list.chip[r] = child(g_list.grid[r], "ColorChip");
        g_list.time[r] = child(g_list.grid[r], "Time");
        g_list.ps[r] = child(g_list.grid[r], "PS");
        g_list.kg[r] = child(g_list.grid[r], "KG");
        g_list.tire[r] = child(g_list.grid[r], "Tire");
        if (!is(g_list.name[r], TEXT_VT) || !is(g_list.num[r], TEXT_VT)) {
            gt4_dbg("grid list: %s row %d not as expected", page, r + 1);
            return;
        }
    }
    g_list.header = child(root, "Car_text");
    keep_title(g_list.header);
    if (!g_list.title[0]) g_list.header = 0;
    /* the colours as the script left them: the player's row (the sixth at most) and another */
    mine = g_list.player >= 0 ? (g_list.player < ROWS ? g_list.player : ROWS - 1) : -1;
    other = mine == 0 ? 1 : 0;
    get_color(g_list.name[other], g_list.nameColor);
    get_color(g_list.num[other], g_list.numColor);
    if (is(g_list.time[other], TEXT_VT)) get_color(g_list.time[other], g_list.timeColor);
    get_color(g_list.name[mine >= 0 ? mine : other], g_list.myColor);
    g_list.arcade = is(g_list.ps[0], TEXT_VT); /* Arcade: PS, KG and Tire columns */
    if (g_list.arcade) {
        static const char *const kTireColor[3] = { "NormalTireColor", "SportsTireColor", "RacingTireColor" };
        char *hidden = child(root, "Hidden");
        if (is(g_list.ps[other], TEXT_VT)) get_color(g_list.ps[other], g_list.statColor);
        for (r = 0; r < 3; r++) {
            char *c = child(hidden, kTireColor[r]);
            if (is(c, TEXT_VT)) get_color(c, g_list.tireColor[r]);
            else get_color(g_list.name[other], g_list.tireColor[r]);
        }
    }
    /* the player's row in view, as low as it goes */
    g_list.top = g_list.player >= ROWS ? g_list.player - (ROWS - 1) : 0;
    if (g_list.top > g_list.n - ROWS) g_list.top = g_list.n - ROWS;
    g_list.root = root;
    render();
    gt4_dbg("grid list: %s, %d cars, player %d, rows %d-%d", page, g_list.n, g_list.player + 1, g_list.top + 1, g_list.top + ROWS);
}

extern int gt4_pad_list_scroll(void);

/* Each frame of a pointer page (input_natives.c), with the widget it has focused (or under the
   pointer): while that is in the list's page, L1 / R1 and the mouse wheel scroll the list */
void gt4_page_poll(char *focused)
{
    int step, top, d;
    char *w = focused;
    if (!g_list.root || !w) return;
    for (d = 0; d < 16 && w && w != g_list.root; d++) w = *(char **)(w + 0x54);
    if (w != g_list.root) return;
    step = gt4_pad_list_scroll();
    if (!step) return;
    if (child(w, "Grid1") != g_list.grid[0]) { /* (another page made where a freed one was) */
        g_list.root = 0;
        return;
    }
    top = g_list.top + step;
    if (top < 0) top = 0;
    if (top > g_list.n - ROWS) top = g_list.n - ROWS;
    if (top != g_list.top) {
        g_list.top = top;
        render();
    }
}
