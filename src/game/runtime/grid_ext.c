/* Overflow storage for races with more than six cars (src/game/include/grid_ext.h). */
#include "../include/grid_ext.h"

extern int gt4_grid_cars_host(void); /* src/hal/game.cpp: gt4.ini grid_cars / GT4_GRID_CARS */
extern int gt4_lap_percent_host(void); /* src/hal/game.cpp: gt4.ini lap_multiplier / GT4_LAP_MULTIPLIER */
extern void gt4_dbg(const char *, ...);

int gt4_grid_cars(void)
{
    static int n = 0;
    if (!n) {
        n = gt4_grid_cars_host();
        if (n < GT4_GRID_GAME)
            n = GT4_GRID_GAME;
        if (n > GT4_GRID_MAX)
            n = GT4_GRID_MAX;
        if (n > GT4_GRID_GAME)
            gt4_dbg("grid: races hold up to %d cars", n);
    }
    return n;
}

static int starts(const char *s, const char *with)
{
    while (*with)
        if (*s++ != *with++)
            return 0;
    return 1;
}

int gt4_career_laps(int laps, const char *label)
{
    int percent = gt4_lap_percent_host(), n;
    if (laps <= 0 || percent <= 100 || !label || !label[0] || !label[1])
        return laps;
    if (label[2] == 'l' || starts(label, "en_") || starts(label, "mt") || starts(label, "sample_") || starts(label, "preview_"))
        return laps; /* a licence or mission, an endurance race, a machine test, Arcade's and the preview's rows */
    n = (laps * percent + 50) / 100; /* to the nearest lap, a half up */
    return n < GT4_LAPS_MAX ? n : GT4_LAPS_MAX;
}

int gt4_champ_slots = GT4_GRID_GAME;

/* One overflow block per distinct array (by its offset in the owning object). The biggest per-car
   strides are the conductor's entrants (0x10A0) and car data (0x1100). */
#define REGIONS 64
#define POOL (6u << 20)
static struct { unsigned off, size; unsigned char *p; } g_reg[REGIONS];
static int g_nreg;
static unsigned char g_pool[POOL] __attribute__((aligned(64)));
static unsigned g_used;
/* the regions by offset, open addressing (index + 1, 0 empty): with 64 cars the collision pass alone
   asks for a slot tens of thousands of times a frame, and a walk of the list was 13% of the game thread */
#define HASH 256
static unsigned char g_hash[HASH];

static unsigned char *region(unsigned off, unsigned size)
{
    unsigned h = (off * 2654435761u) >> 24;
    int k;
    for (; (k = g_hash[h]) != 0; h = (h + 1) & (HASH - 1))
        if (g_reg[k - 1].off == off)
            return g_reg[k - 1].p;
    if (g_nreg == REGIONS || g_used + size > POOL) {
        gt4_dbg("grid: out of overflow storage (array +0x%X, %u bytes)", off, size);
        return 0;
    }
    g_reg[g_nreg].off = off;
    g_reg[g_nreg].size = size;
    g_reg[g_nreg].p = g_pool + g_used;
    g_used += (size + 63) & ~63u;
    g_hash[h] = (unsigned char)(g_nreg + 1);
    return g_reg[g_nreg++].p;
}

void *gt4_grid_slot(void *base, unsigned off, unsigned stride, int i)
{
    unsigned char *r;
    if (i < GT4_GRID_GAME || !gt4_grid_on()) /* off: the game's own address for any index */
        return (unsigned char *)base + off + (unsigned)i * stride;
    if (i >= GT4_GRID_MAX) {
        gt4_dbg("grid: car %d past the grid's %d (array +0x%X)", i, GT4_GRID_MAX, off);
        i = GT4_GRID_MAX - 1;
    }
    r = region(off, stride * (GT4_GRID_MAX - GT4_GRID_GAME));
    return r ? r + (unsigned)(i - GT4_GRID_GAME) * stride : (unsigned char *)base + off; /* out of room: slot 0 */
}

void *gt4_grid_pair(void *base, unsigned off, unsigned elem, int a, int b)
{
    unsigned char *r;
    if (!gt4_grid_on())
        return (unsigned char *)base + off + ((unsigned)a * GT4_GRID_GAME + (unsigned)b) * elem;
    r = region(0x80000000u | off, elem * GT4_GRID_MAX * GT4_GRID_MAX);
    return r ? r + ((unsigned)a * GT4_GRID_MAX + (unsigned)b) * elem : (unsigned char *)base + off;
}

void gt4_grid_reset(void)
{
    __builtin_memset(g_pool, 0, g_used);
}

void gt4_grid_snapshot_buf(void **ptr, unsigned *size)
{
    if (ptr) *ptr = g_pool;
    if (size) *size = g_used;
}

int gt4_grid_hide(void *conductor)
{
    int *count = (int *)((unsigned char *)conductor + 0xF8A0);
    int n = *count;
    if (gt4_grid_on() && n > GT4_GRID_GAME)
        *count = GT4_GRID_GAME;
    return n;
}

void gt4_grid_show(void *conductor, int count)
{
    *(int *)((unsigned char *)conductor + 0xF8A0) = count;
}

#define D_00621D28 ((char *)0x00621D28) /* guest RAM is mapped at its PS2 addresses */
char *gt4_grid_planes(void)
{
    static float planes[GT4_GRID_MAX * 5 * 4] __attribute__((aligned(16)));
    return gt4_grid_on() ? (char *)planes : D_00621D28;
}

static unsigned char *g_conductor;
void gt4_grid_set_conductor(void *conductor)
{
    g_conductor = (unsigned char *)conductor;
}

void *gt4_grid_item(void *p)
{
    unsigned char *items, *q = (unsigned char *)p;
    unsigned d;
    if (!g_conductor || !gt4_grid_on())
        return p;
    items = g_conductor + 0xDA78;
    if (q < items + GT4_GRID_GAME * 0x4F0u || q >= items + GT4_GRID_MAX * 0x4F0u)
        return p;
    d = (unsigned)(q - items);
    return (unsigned char *)gt4_grid_slot(g_conductor, 0xDA78, 0x4F0, (int)(d / 0x4F0u)) + d % 0x4F0u;
}

/* The extra car icon slots' buffers (race CarIconMaker__render): game heap, aligned like the race's
   own (func_00393700). Here rather than in the override, which keeps the game's allocator
   prototypes as the imported code has them. */
extern int func_00575E60(int align, int size);
extern void func_00575DA0(int p);
int gt4_icon_buffer_alloc(int size) { return func_00575E60(0x40, size); }
void gt4_icon_buffer_free(int p) { func_00575DA0(p); }

/* The race event pages' entry list (src/hal/grid_list.c): every car's name, colour chip record and
   time as the runner fills its six-row tables, by the same index (grid slot or rank) past the sixth. */
extern char *func_00445450(char *entry);
extern int func_00445AE8(char *entry, char *out16);
static char g_noteName[GT4_GRID_MAX][0x80];
static int g_noteChip[GT4_GRID_MAX][4];
static int g_noteTime[GT4_GRID_MAX];

void gt4_grid_note(int k, char *entry)
{
    const char *s;
    int i;
    if (k < 0 || k >= GT4_GRID_MAX || !entry)
        return;
    s = func_00445450(entry);
    for (i = 0; i < 0x7F && s && s[i]; i++)
        g_noteName[k][i] = s[i];
    g_noteName[k][i] = 0;
    func_00445AE8(entry, (char *)g_noteChip[k]);
}
void gt4_grid_note_time(int k, int t)
{
    if (k >= 0 && k < GT4_GRID_MAX)
        g_noteTime[k] = t;
}
const char *gt4_grid_note_name(int k) { return k >= 0 && k < GT4_GRID_MAX ? g_noteName[k] : ""; }
const int *gt4_grid_note_chip(int k) { return g_noteChip[k >= 0 && k < GT4_GRID_MAX ? k : 0]; }
int gt4_grid_note_time_of(int k) { return k >= 0 && k < GT4_GRID_MAX ? g_noteTime[k] : 0; }
/* power, weight and tyre type (the Arcade page's PS / KG / Tire columns: MQuickWork +0x364 / +0x37C /
   +0x394); -1 leaves a value as it was */
static int g_noteStat[GT4_GRID_MAX][3];
void gt4_grid_note_stats(int k, int power, int weight, int tire)
{
    if (k < 0 || k >= GT4_GRID_MAX) return;
    if (power != -1) g_noteStat[k][0] = power;
    if (weight != -1) g_noteStat[k][1] = weight;
    if (tire != -1) g_noteStat[k][2] = tire;
}
int gt4_grid_note_stat(int k, int which) { return k >= 0 && k < GT4_GRID_MAX && which >= 0 && which < 3 ? g_noteStat[k][which] : 0; }
extern char D_006187A8[];
/* MQuickWork's backing object (the race runner's info: car count +0x478, player's slot +0x4A0) or 0 */
char *gt4_quick_work(void) { return *(char **)D_006187A8; }
