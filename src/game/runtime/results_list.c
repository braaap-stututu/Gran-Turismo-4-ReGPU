/* Extended Grid: the results table after the finish line (include/results_list.h).

   The movie asks for its rows 0..5 through ResultArcade__callFunction (CB_GETNAME, CB_GETTIME,
   CB_STABLE, CB_PLAYERRANK) and the car icon callback; those read row gt4_res_top() + r. Its row
   numbers are pictures of 1 to 6, so above six cars they are drawn with the race display's position
   digits instead (gt4_res_number). The list opens with the player's row in view and L1 / R1, the right
   stick and the mouse wheel scroll it, as the pages' entry list (grid_list.c). */
#include "../include/grid_ext.h"
#include "../include/results_list.h"

#define ROWS 6
#define ROW 0xC0
#define I(p, o) (*(int *)((char *)(p) + (o)))
#define P(p, o) (*(char **)((char *)(p) + (o)))

extern int gt4_pad_results_scroll(void);
extern void gt4_dbg(const char *, ...);
extern char *g_rl_font_manager __asm__("_PDISTD__global_font_manager");
extern char g_rl_font[] __asm__("_D_00623838");       /* the race display's font state */
extern const char g_rl_font_name[] __asm__("_D_006A1400"); /* the position digits (RaceRankDisplay) */
void g_rl_font_begin(void *font, const char *name) __asm__("_func_0044D920");
void g_rl_font_end(void *font) __asm__("_func_0044D988");
void g_rl_font_pos(void *font, float x, float y, float z) __asm__("_func_0044DDF8");
void g_rl_font_color(void *font, unsigned color) __asm__("_func_0044DE80");
void g_rl_font_print(void *font, const char *fmt, ...) __asm__("_func_0044E088");
void *memcpy(void *, const void *, unsigned);

static char g_rows[GT4_GRID_MAX - ROWS][ROW];
static struct {
    char *self;         /* the results object */
    int top, scrolled;  /* first rank shown; moved by the user (else it follows the player) */
    char *movie;        /* the movie the numbers below are from */
    signed char number[256]; /* shape -> 0, or the row (1 to 6) it numbers */
} g;

char *gt4_res_row(void *self, int k)
{
    if (k < ROWS || !gt4_grid_on()) return (char *)self + 0x68 + k * ROW;
    if (k >= GT4_GRID_MAX) k = GT4_GRID_MAX - 1;
    return g_rows[k - ROWS];
}

static int cars(void *self)
{
    int n = gt4_grid_on() ? I(self, 0x4F4) : 0;
    return n > GT4_GRID_MAX ? GT4_GRID_MAX : n;
}

static void set_top(char *self, int top)
{
    int n = cars(self), r;
    if (top > n - ROWS) top = n - ROWS;
    if (top < 0) top = 0;
    if (top == g.top) return;
    g.top = top;
    for (r = 0; r < ROWS; r++) I(gt4_res_row(self, top + r), 0xB4) = 1; /* (the movie redraws a changed row) */
}

int gt4_res_top(void *self)
{
    if ((char *)self != g.self || cars(self) <= ROWS) return 0;
    return g.top;
}

void gt4_res_reset(void *self)
{
    g.self = (char *)self;
    g.top = g.scrolled = 0;
    g.movie = 0;
}

void gt4_res_poll(void *selfp)
{
    char *self = (char *)selfp;
    int step;
    if (self != g.self || cars(self) <= ROWS) return;
    step = gt4_pad_results_scroll();
    if (step) {
        g.scrolled = 1;
        set_top(self, g.top + step);
    } else if (!g.scrolled) {
        int rank = I(self, 0x4F0);
        if (rank >= g.top + ROWS) set_top(self, rank - (ROWS - 1));
        else if (rank < g.top) set_top(self, rank);
    }
}

void gt4_res_set_icon(void *self, int k, int icon)
{
    char *row = gt4_res_row(self, k);
    I(row, 0) = icon;
    I(row, 0xB4) = 1;
}

static int same(const char *a, const char *b)
{
    if (!a) return 0;
    while (*a && *a == *b) a++, b++;
    return *a == *b;
}

/* The movie's row clips (a child _EXT_CARICONn and a child RANK, whose frames are the number's shape in
   white and in the player's colour): which shape is which row's number. Clips are 36 bytes (children,
   count), children 40 (kind, first frame, .., index at +6, name at +0x20; kind 0 a shape, 2 a clip) */
static void find_numbers(char *movie)
{
    static const char icon[] = "_EXT_CARICON";
    char *clips = P(movie, 0x30);
    int nclip = I(movie, 0x34), c, i, j, found = 0;
    for (i = 0; i < 256; i++) g.number[i] = 0;
    g.movie = movie;
    if (!clips) return;
    for (c = 0; c < nclip; c++) {
        char *kids = P(clips + c * 36, 0);
        int n = I(clips + c * 36, 4), row = 0, rank = -1;
        for (i = 0; i < n; i++) {
            char *k = kids + i * 40;
            const char *name = P(k, 0x20);
            if (*(short *)k != 2 || !name) continue;
            for (j = 0; icon[j] && name[j] == icon[j]; j++) {}
            if (!icon[j]) row = name[j] - '0';
            else if (same(name, "RANK")) rank = *(short *)(k + 6);
        }
        if (row < 1 || row > ROWS || rank < 0 || rank >= nclip) continue;
        kids = P(clips + rank * 36, 0);
        n = I(clips + rank * 36, 4);
        for (i = 0; i < n; i++) {
            char *k = kids + i * 40;
            int shape = *(short *)(k + 6);
            if (*(short *)k != 0 || shape < 0 || shape > 255) continue;
            g.number[shape] = (signed char)row;
            found++;
        }
    }
    gt4_dbg("results list: %d cars, %d number pictures", I(g.self, 0x4F4), found);
}

int gt4_res_number(void *shape, char *ctx)
{
    char *movie = P(ctx, 0x6E20);
    char save[0x7C];
    unsigned i, a;
    int n;
    if (!g.self || !movie || P(g.self, 0x58) != movie || cars(g.self) <= ROWS) return 0;
    if (g.movie != movie) find_numbers(movie);
    i = (unsigned)((char *)shape - P(movie, 0x38)) / 24;
    if (i > 255 || !(n = g.number[i])) return 0;
    n += gt4_res_top(g.self);
    a = *(unsigned char *)(ctx + 0x6E1B);
    if (a > 0x80) a = 0x80;
    memcpy(save, g_rl_font_manager, sizeof save);
    g_rl_font_begin(g_rl_font, g_rl_font_name);
    g_rl_font_color(g_rl_font, (a << 24) | (n == I(g.self, 0x4F0) + 1 ? 0x28B0E8 : 0xE0E0E0));
    I(g_rl_font, 4) = 15; /* (centred) */
    *(float *)(g_rl_font_manager + 0x24) = 0.8f;
    *(float *)(g_rl_font_manager + 0x28) = 0.8f;
    g_rl_font_pos(g_rl_font, n >= 10 ? 2.0f : 0.0f, 0.0f, 0.0f); /* (two digits: clear of the table's edge) */
    /* the font cuts its place to whole pixels, and the movie's own place is on one give or take the
       matrix's rounding: cut as it is, the numbers shook a pixel from picture to picture */
    for (i = 8; i <= 12; i += 4) {
        float *v = (float *)(g_rl_font + i);
        *v = (float)(int)(*v + 0.5f) + 0.25f;
    }
    g_rl_font_print(g_rl_font, "%d", n);
    I(g_rl_font, 4) = 0;
    g_rl_font_end(g_rl_font);
    memcpy(g_rl_font_manager, save, sizeof save);
    return 1;
}
