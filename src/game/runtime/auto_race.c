/* Game-side race automation bridge (src/host/automation.h):
 *   - Multi-car state readback for every entrant (0..count-1)
 *   - Deterministic pause / step(N) lockstep gate
 *   - Car teleportation (world coords or track distance+lane+lateral offset) with ground/wheel rebuild & velocity
 *   - Per-car AI mode / lane / B-spec command control
 *   - Course spline sampling via GT4's own runway query (func_0034C5E0)
 *   - Full DynamicsConductor (+ extended grid overflow) snapshot save / restore
 *   - Clean race exit for hot direct-race switching
 */
typedef unsigned char u8;
typedef unsigned short u16;
typedef signed char s8;
typedef int s32;
typedef unsigned int u32;
typedef float f32;

#define F(p, o) (*(const float *)((const u8 *)(p) + (o)))
#define I(p, o) (*(const int *)((const u8 *)(p) + (o)))
#define U8(p, o) (*((const u8 *)(p) + (o)))
#define S8(p, o) (*((const s8 *)(p) + (o)))

typedef struct Gt4AutoWheelState
{
    float press;
    float slip_along;
    float grip;
    int ground;
    int surface;
    float spin_speed;
    float steer_angle;
    float load;
    float fx;
    float fy;
} Gt4AutoWheelState;

typedef struct Gt4AutoCarState
{
    int index;
    int driver_kind;
    int rank;
    int lap;
    int sector;
    int gear;
    u32 addr;
    char car_name[64];
    int drivetrain;
    int layout_raw;
    int hold_timer;
    int active_hold;
    int auto_mode;
    int car_countdown;
    int shift_state;
    int tcs_state;
    unsigned lap_start_ms;
    unsigned current_lap_ms;
    float pos[3];
    float vel[3];
    float speed;
    float pitch, roll, yaw;
    float yaw_rate, pitch_rate, roll_rate;
    float rpm, rpm_max, rpm_idle;
    float throttle, throttle_effective, brake, handbrake, steer;
    float abs_level, tcs_level;
    float v_long, v_lat, a_long, a_lat;
    float course_v;
    float fuel, fuel_max, boost;
    Gt4AutoWheelState wheel[4];
} Gt4AutoCarState;

typedef struct Gt4AutoRaceMeta
{
    unsigned step_serial;
    unsigned race_clock_ms;
    int run_mode;
    int countdown;
    float course_length;
    int car_count;
    int total_laps;
    int start_type_used;
    int phys_div;
    int phys_ai_div;
    u32 race_base_addr;
    u32 race_org_addr;
    u32 conductor_addr;
    char course_code[64];
    char race_label[64];
} Gt4AutoRaceMeta;

typedef struct Gt4AutoTeleportCmd
{
    int car;
    int by_track;
    float x, y, z;
    float heading;
    float distance;
    int lane;
    float lateral;
    int set_speed;
    float speed;
    int set_lap;
    int lap;
    int sync_sector;
    int skip_countdown;
} Gt4AutoTeleportCmd;

typedef struct Gt4AutoAiCmd
{
    int car;
    int set_mode;
    int driver_mode;
    int set_lane;
    int lane;
    int send_bspec;
    int bspec_cmd;
    int bspec_arg;
} Gt4AutoAiCmd;

typedef struct Gt4AutoCourseSampleReq
{
    unsigned long long id;
    int lane;
    float step_m;
} Gt4AutoCourseSampleReq;

typedef struct Gt4AutoCoursePoint
{
    float d;
    float x, y, z;
    float heading;
    int point_id;
} Gt4AutoCoursePoint;

typedef struct Gt4AutoSnapshotCmd
{
    unsigned long long id;
    int save;
    char slot[64];
} Gt4AutoSnapshotCmd;

typedef struct Gt4AutoCarControl
{
    int active;
    float steer;
    float throttle;
    float brake;
    float handbrake;
    int boost;
    int set_gear;
    int gear;
} Gt4AutoCarControl;

typedef struct Gt4AutoControlPkt
{
    u8 flags;
    u8 mode;
    u8 b2;
    u8 pad3;
    short steer;
    u8 pad6;
    u8 boost;
    short accel;
    short brake;
    short clutch;
    short handbrake;
    u8 event;
    u8 pad11[3];
    u8 msg;
    u8 msgArg;
    u8 pad16[10];
} Gt4AutoControlPkt;

/* Host automation bridges (src/host/automation.cpp) */
extern int gt4_auto_active(void);
extern int gt4_auto_race_gate_wait(unsigned step_serial);
extern void gt4_auto_race_gate_end(unsigned step_serial);
extern void gt4_auto_publish_race(const Gt4AutoRaceMeta *meta, const Gt4AutoCarState *cars);
extern int gt4_auto_take_skip_countdown(void);
extern void gt4_auto_finish_skip_countdown(int ok);
extern int gt4_auto_take_teleport(Gt4AutoTeleportCmd *out);
extern void gt4_auto_finish_teleport(int ok, const char *msg);
extern int gt4_auto_take_ai(Gt4AutoAiCmd *out);
extern void gt4_auto_finish_ai(int ok, const char *msg);
extern int gt4_auto_take_course_sample(Gt4AutoCourseSampleReq *out);
extern void gt4_auto_finish_course_sample(unsigned long long id, int ok, float course_length,
                                          int count, const Gt4AutoCoursePoint *pts);
extern int gt4_auto_take_snapshot(Gt4AutoSnapshotCmd *out);
extern void gt4_auto_save_snapshot_data(unsigned long long id, const char *slot,
                                        const void *cond, unsigned cond_size,
                                        const void *ext, unsigned ext_size);
extern int gt4_auto_load_snapshot_data(unsigned long long id, const char *slot,
                                       void *cond, unsigned cond_size,
                                       void *ext, unsigned ext_size);
extern int gt4_auto_take_race_exit(void);
extern int gt4_auto_car_control(int car_index, float x, float y, float z,
                                float vx, float vy, float vz, float yaw, float speed,
                                Gt4AutoCarControl *out);

/* Game & runtime functions */
extern void func_003484D0(void *w, void *pkt);
extern void func_00349F48(void *car, void *pkt);
extern float func_00348800(float);
extern void *gt4_grid_slot(void *base, unsigned off, unsigned stride, int i);
extern void gt4_grid_snapshot_buf(void **ptr, unsigned *size);
extern u8 *func_00359510(void *);           /* wheel layout */
extern u8 *func_00360F80(void *, int, int); /* wheel tyre record */
extern float DynamicsConductor__GetCourseLength(void *);
extern int DynamicsConductor__BSpecCommand(void *, int, int, int);
extern int func_0034C5E0(void *con, int *point, float *px, float *py, float *pz, float *pa, int dist, int lane);
extern void func_003630C0(void *car, int groundId, float px, float py, float pz, float heading);
extern void func_003455F0(void *car);
extern void func_00363560(void *car);
extern void func_003F4B20(void *con);
extern void func_0045B8C0(void *a, void *con, int c);
extern void func_003455C8(void *car);
extern void func_003F71A0(void *car, int b);
extern void func_00363868(void *car, float speed_ms);
extern void func_004639E0(void *pilot, int lane);
extern void func_0035DF80(void *race, int a, int player, int b);
extern int func_003B76F0(void *a, int b, int c, int d);
extern char *func_004472A0(void *spec);
extern char *SPEC_DATABASE__RaceSpec__getRaceLabel(void *spec);
extern long long func_004454C0(void *id);
extern int SPEC_DATABASE__DatabaseStorage__getRow_2(void *db, int key, int table, void *row);
extern const char *func_00449CD8(int pool, int string);
extern char D_006235A8[];
extern int gt4port_start_used;
extern int gt4port_phys_div;
extern int gt4port_phys_ai_div;
extern s32 *D_006187A8;

typedef struct { int count, pad; char **items; } Gt4AutoEntries;

static void copy_str(char *dst, int cap, const char *src)
{
    int i = 0;
    if (!dst || cap <= 0) return;
    if (src)
    {
        for (; i < cap - 1 && src[i]; i++)
            dst[i] = src[i];
    }
    dst[i] = 0;
}

static float clamp01(float x) { return x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x; }
static float slip_level(float past)
{
    const float x = clamp01(past / 1.5f);
    const float level = 0.6f * x * (x > 0.0f ? __builtin_sqrtf(x) : 0.0f);
    return level < 0.05f ? 0.0f : level;
}
static int is_driven_wheel(int layout, int side)
{
    if (layout == 1) return side > 0;
    if (layout == 0 || (layout >= 5 && layout <= 7)) return side < 0;
    return 1;
}

int gt4_auto_force_exit = 0;

static float auto_sqrt(float x) { return x > 0.0f ? __builtin_sqrtf(x) : 0.0f; }

struct VEntI { short d, i; int (*f)(char *); };
struct VEntFI { short d, i; float (*f)(char *, int); };

static int cond_vcall_i(char *con, int off)
{
    char *vt = *(char **)(con + 0x10140);
    struct VEntI *v = (struct VEntI *)(vt + off);
    return v->f(con + v->d);
}
static float cond_vcall_fi(char *con, int off, int n)
{
    char *vt = *(char **)(con + 0x10140);
    struct VEntFI *v = (struct VEntFI *)(vt + off);
    return v->f(con + v->d, n);
}

static void fill_car_state(const char *conductor, const u8 *car, const char *carName,
                           unsigned clockMs, int idx, Gt4AutoCarState *t)
{
    int i, w, wheels, layout;
    const u8 *data = *(const u8 *const *)(car + 0x10);
    const u8 *info = 0;
    float absLvl = 0.0f, tcsLvl = 0.0f;
    __builtin_memset(t, 0, sizeof(*t));
    t->index = idx;
    t->addr = (u32)(unsigned long)car;
    copy_str(t->car_name, (int)sizeof(t->car_name), carName);
    t->driver_kind = (int)S8(car, 0x56A);
    t->rank = (int)S8(car, 0x5B3);
    t->lap = (int)(*(const short *)(car + 0x5B0));
    t->sector = (int)U8(car, 0x5B2);
    t->gear = (int)U8(car, 0x624);
    t->hold_timer = (int)(*(const u16 *)(car + 0x5BE));
    t->active_hold = (int)U8(car, 0x5C0);
    t->auto_mode = (int)U8(car, 0x56B);
    t->car_countdown = *(const int *)gt4_grid_slot((void *)conductor, 0xCBFC, 4, idx);
    t->shift_state = (int)U8(car, 0x626);
    t->tcs_state = (int)U8(car, 0x6FD);
    t->lap_start_ms = (unsigned)I(car, 0x718);
    t->current_lap_ms = clockMs >= t->lap_start_ms ? clockMs - t->lap_start_ms : 0u;
    for (i = 0; i < 3; i++)
    {
        t->pos[i] = F(car, 0x888 + i * 4);
        t->vel[i] = F(car, 0xA28 + i * 4);
    }
    t->speed = F(car, 0x640);
    t->v_long = F(car, 0x640);
    t->v_lat = F(car, 0x644);
    t->a_long = F(car, 0x654);
    t->a_lat = F(car, 0x658);
    t->pitch = F(car, 0x66C);
    t->roll = F(car, 0x670);
    t->yaw = F(car, 0x674);
    t->yaw_rate = F(car, 0x680);
    t->pitch_rate = F(car, 0x684);
    t->roll_rate = F(car, 0x688);
    t->rpm = F(car, 0x738);
    t->throttle = F(car, 0x58C);
    t->throttle_effective = F(car, 0x598);
    t->brake = F(car, 0x590);
    t->handbrake = F(car, 0x594);
    t->steer = -F(car, 0x560);
    t->course_v = F(car, 0x5A8); /* state(0x104) + 0x4A4 = 0x5A8 */
    t->fuel_max = F(car, 0x5D0);
    t->fuel = F(car, 0x5D4);
    if (!data) return;
    t->rpm_max = (float)(*(const u16 *)(data + 0x200));
    t->rpm_idle = (float)(*(const u16 *)(data + 0x202));
    layout = (int)U8(data, 0x234);
    t->layout_raw = layout;
    t->drivetrain = layout == 1 ? 0 : (layout == 0 || (layout >= 5 && layout <= 7)) ? 1 : 2;
    t->boost = F(data, 0x10D8) > 0.0f ? F(car, 0x5E4) : 0.0f;
    info = func_00359510((void *)data);
    wheels = info[1];
    for (w = 0; w < 4; w++)
    {
        const u8 *r = car + 0x164 + w * 0xEC;
        t->wheel[w].spin_speed = F(r, 0x20);
        t->wheel[w].steer_angle = F(r, 0x24);
        t->wheel[w].load = F(r, 0x48);
        t->wheel[w].fx = F(r, 0x68);
        t->wheel[w].fy = F(r, 0x6C);
        t->wheel[w].press = -F(r, 0x94);
        t->wheel[w].ground = t->wheel[w].load > 0.0f ? 1 : 0;
        t->wheel[w].surface = (int)U8(r, 0x89);
        t->wheel[w].slip_along = 0.0f;
        t->wheel[w].grip = 0.0f;
        if (w < wheels && t->wheel[w].ground)
        {
            const u8 *tyre = func_00360F80((void *)data, w, r[0x89]);
            const float slip = F(r, 0x38), circle = F(r, 0x58) * F(r, 0x4C);
            const float best = slip > 0.0f ? F(tyre, 0x168) : -F(tyre, 0x164);
            if (best > 0.0f)
                t->wheel[w].slip_along = slip / best;
            if (circle > 0.0f)
                t->wheel[w].grip = auto_sqrt(t->wheel[w].fx * t->wheel[w].fx + t->wheel[w].fy * t->wheel[w].fy) / circle;
            /* ABS & TCS intervention levels (matching pad_feel.c) */
            if (t->throttle > 0.05f && is_driven_wheel(layout, (int)(s8)info[0x3C + w]))
            {
                const float bestDrive = -F(tyre, 0x164);
                if (bestDrive > 0.0f)
                {
                    const float along = slip < 0.0f ? -slip / bestDrive : 0.0f;
                    const float across = t->wheel[w].grip;
                    const float lvl = slip_level(auto_sqrt(along * along + across * across) - 1.0f);
                    if (lvl > tcsLvl) tcsLvl = lvl;
                }
            }
            if (t->brake > 0.05f && slip > 0.0f && F(tyre, 0x168) > 0.0f)
            {
                const int axle = (int)info[0x14 + w];
                const float target = F(tyre, 0x168), over = slip - target;
                float lvl = 0.4f * clamp01((slip / target - 0.85f) / 0.15f);
                if (over > 0.0f)
                {
                    const float gain = F(data, 0x1024 + axle * 4) * F(r, 0x3C);
                    lvl = 0.4f + 0.6f * clamp01(gain > 0.0f ? over * gain : over * 2.0f);
                }
                if (lvl > absLvl) absLvl = lvl;
            }
        }
    }
    if (t->tcs_state == 2 && t->shift_state != 3 && t->throttle > 0.0f)
    {
        const float lvl = slip_level(1.5f * clamp01(1.0f - t->throttle_effective / t->throttle));
        if (lvl > tcsLvl) tcsLvl = lvl;
    }
    t->abs_level = absLvl;
    t->tcs_level = tcsLvl * clamp01(t->throttle * 2.0f);
}

static void do_skip_countdown(char *conductor, char *race)
{
    int count, i;
    if (race)
    {
        int *pending = (int *)(race + 0xB0);
        int *timer = (int *)(race + 0xBC);
        *pending = 0;
        if (*timer > 0)
        {
            *timer = 0;
            func_003B76F0(race + 0xF4, 4, -1, 0);
        }
    }
    if (!conductor) return;
    count = I(conductor, 0xF8A0);
    if (count < 0) count = 0;
    if (count > 32) count = 32;
    for (i = 0; i < count; i++)
    {
        int *cd = (int *)gt4_grid_slot(conductor, 0xCBFC, 4, i);
        char *car = (char *)gt4_grid_slot(conductor, 0x6698, 0x10A0, i);
        if (*cd > 0)
        {
            *cd = 0;
            if (race)
                func_0035DF80(race, 4, (int)(unsigned char)car[0x544], 0);
        }
        *(u16 *)(car + 0x5BE) = 0; /* clear 120-frame standing-start launch freeze (state->m4BA) */
        *(s8 *)(car + 0x5C0) = 0;  /* info->active = 0 */
        *(u8 *)(car + 0x56B) = 0;  /* clear rolling-start auto override */
    }
}

static int g_race_meta_dirty = 1;

static void publish_race_state(char *raceBase, char *conductor, char *race, unsigned step, int runMode)
{
    static Gt4AutoCarState cars[32];
    static char cachedRacePtr[sizeof(void *)];
    static char cachedSpecPtr[sizeof(void *)];
    static unsigned cachedLastClock = 0;
    static char cachedCourse[64];
    static char cachedLabel[64];
    static char cachedCarNames[32][64];
    Gt4AutoRaceMeta meta;
    int count, i;
    unsigned clockMs;
    void *spec;
    if (!conductor) return;
    if (!race) race = *(char **)conductor;
    count = I(conductor, 0xF8A0);
    if (count < 0) count = 0;
    if (count > 32) count = 32;
    clockMs = (unsigned)I(conductor, 0xF898) / 3u;
    spec = race ? *(void **)(race + 0x70) : 0;

    /* Resolve course code, race label & car names on a new race (even if heap reuses the same address) */
    if (race && (g_race_meta_dirty ||
                 __builtin_memcmp(cachedRacePtr, &race, sizeof(void *)) != 0 ||
                 __builtin_memcmp(cachedSpecPtr, &spec, sizeof(void *)) != 0 ||
                 clockMs < cachedLastClock))
    {
        const Gt4AutoEntries *l = *(const Gt4AutoEntries **)(race + 0x60);
        __builtin_memcpy(cachedRacePtr, &race, sizeof(void *));
        __builtin_memcpy(cachedSpecPtr, &spec, sizeof(void *));
        g_race_meta_dirty = 0;
        cachedCourse[0] = 0;
        cachedLabel[0] = 0;
        if (spec)
        {
            copy_str(cachedCourse, (int)sizeof(cachedCourse), func_004472A0(spec));
            copy_str(cachedLabel, (int)sizeof(cachedLabel), SPEC_DATABASE__RaceSpec__getRaceLabel(spec));
        }
        for (i = 0; i < 32; i++)
        {
            cachedCarNames[i][0] = 0;
            if (l && i < l->count && l->items && l->items[i])
            {
                int row[16];
                const long long id = func_004454C0(l->items[i] + 0x20);
                if (SPEC_DATABASE__DatabaseStorage__getRow_2(D_006235A8, (int)id, 0x27, row))
                    copy_str(cachedCarNames[i], 64, func_00449CD8(I(D_006235A8, 0x1E4), row[0]));
            }
        }
    }
    cachedLastClock = clockMs;

    __builtin_memset(&meta, 0, sizeof(meta));
    meta.step_serial = step;
    meta.race_clock_ms = (unsigned)I(conductor, 0xF898) / 3u;
    meta.run_mode = runMode;
    meta.countdown = race ? I(race, 0xBC) : 0;
    meta.course_length = DynamicsConductor__GetCourseLength(conductor);
    meta.car_count = count;
    meta.total_laps = race ? I(race, 0) : 0;
    meta.start_type_used = gt4port_start_used;
    meta.phys_div = gt4port_phys_div;
    meta.phys_ai_div = gt4port_phys_ai_div;
    meta.race_base_addr = (u32)(unsigned long)raceBase;
    meta.race_org_addr = (u32)(unsigned long)race;
    meta.conductor_addr = (u32)(unsigned long)conductor;
    copy_str(meta.course_code, (int)sizeof(meta.course_code), cachedCourse);
    copy_str(meta.race_label, (int)sizeof(meta.race_label), cachedLabel);

    for (i = 0; i < count; i++)
    {
        const u8 *car = (const u8 *)gt4_grid_slot(conductor, 0x6698, 0x10A0, i);
        fill_car_state(conductor, car, cachedCarNames[i], meta.race_clock_ms, i, &cars[i]);
    }
    gt4_auto_publish_race(&meta, cars);
}

static void do_teleport(char *conductor, char *race, const Gt4AutoTeleportCmd *cmd)
{
    int count = I(conductor, 0xF8A0);
    char *car;
    int point = 0;
    float px = 0.0f, py = 0.0f, pz = 0.0f, pa = 0.0f;
    if (cmd->car < 0 || cmd->car >= count || cmd->car >= 32)
    {
        gt4_auto_finish_teleport(0, "car index out of range");
        return;
    }
    car = (char *)gt4_grid_slot(conductor, 0x6698, 0x10A0, cmd->car);
    if (cmd->by_track)
    {
        int d = (int)(cmd->distance);
        int lane = cmd->lane;
        int len = (int)DynamicsConductor__GetCourseLength(conductor);
        if (len > 0)
        {
            while (d >= len) d -= len;
            while (d < 0) d += len;
        }
        if (func_0034C5E0(conductor, &point, &px, &py, &pz, &pa, d, lane) == 0)
        {
            if (lane != -1 && func_0034C5E0(conductor, &point, &px, &py, &pz, &pa, d, -1) == 0)
            {
                gt4_auto_finish_teleport(0, "course query returned no point at distance");
                return;
            }
        }
        if (cmd->lateral != 0.0f)
        {
            int i2;
            float x0, y0, x1, y1, zz, aa;
            if (func_0034C5E0(conductor, &i2, &x0, &y0, &zz, &aa, d - 2, lane) != 0 &&
                func_0034C5E0(conductor, &i2, &x1, &y1, &zz, &aa, d + 2, lane) != 0)
            {
                float fx = x1 - x0, fy = y1 - y0;
                float n = auto_sqrt(fx * fx + fy * fy);
                if (n > 0.01f)
                {
                    /* Right vector in physics (px=worldX, py=-worldZ): (fy/n, -fx/n) */
                    px += cmd->lateral * (fy / n);
                    py += cmd->lateral * (-fx / n);
                }
            }
        }
    }
    else
    {
        /* World coords (x, y_up, z) -> physics coords (px=x, py=-z, pz=y_up), matching func_003FAB10 */
        px = cmd->x;
        py = -cmd->z;
        pz = cmd->y;
        pa = cmd->heading;
    }

    if (cmd->skip_countdown)
        do_skip_countdown(conductor, race);
    /* Full live-race placement sequence (matching func_003FAB10.c, without func_003455C8's unk467=8 freeze) */
    func_003630C0(car, point, px, py, pz, pa);
    func_003455F0(car);
    func_00363560(car);
    func_003F4B20(conductor);
    func_0045B8C0(conductor + 0xDA6C, conductor, *(s32 *)(conductor + 0xCBD8));
    *(u8 *)(car + 0x56B) = 0; /* ensure normal driving mode, not restart-freeze (8) */
    func_003F71A0(car, 1);
    if (cmd->set_speed)
        func_00363868(car, cmd->speed);
    if (cmd->set_lap)
        *(short *)(car + 0x5B0) = (short)cmd->lap;
    if (cmd->sync_sector)
    {
        float v = *(float *)(car + 0x5A8);
        int splits = cond_vcall_i(conductor, 0x150) - 1;
        int sec = splits > 0 ? splits : 0;
        int i;
        for (i = 0; i < splits; i++)
        {
            if (v < cond_vcall_fi(conductor, 0x158, i)) { sec = i; break; }
        }
        *(u8 *)(car + 0x5B2) = (u8)sec;
    }
    gt4_auto_finish_teleport(1, 0);
}

static void do_ai_cmd(char *conductor, const Gt4AutoAiCmd *cmd)
{
    int count = I(conductor, 0xF8A0);
    char *car;
    if (cmd->car < 0 || cmd->car >= count || cmd->car >= 32)
    {
        gt4_auto_finish_ai(0, "car index out of range");
        return;
    }
    car = (char *)gt4_grid_slot(conductor, 0x6698, 0x10A0, cmd->car);
    if (cmd->set_mode)
    {
        *(s8 *)(car + 0x56A) = (s8)cmd->driver_mode;
        /* clear rolling-start auto override byte (+0x56B) when handing back to human */
        if (cmd->driver_mode == 0)
            *(u8 *)(car + 0x56B) = 0;
    }
    if (cmd->set_lane)
        func_004639E0(car + 0x14, cmd->lane);
    if (cmd->send_bspec)
        DynamicsConductor__BSpecCommand(conductor, cmd->car, cmd->bspec_cmd, cmd->bspec_arg);
    gt4_auto_finish_ai(1, 0);
}

static void do_course_sample(char *conductor, const Gt4AutoCourseSampleReq *req)
{
    static Gt4AutoCoursePoint pts[4096];
    float courseLen = DynamicsConductor__GetCourseLength(conductor);
    float step = req->step_m >= 1.0f ? req->step_m : 10.0f;
    int count = 0;
    float d;
    if (courseLen <= 0.0f)
    {
        gt4_auto_finish_course_sample(req->id, 0, 0.0f, 0, 0);
        return;
    }
    for (d = 0.0f; d < courseLen && count < 4096; d += step)
    {
        int pid = 0;
        float px = 0.0f, py = 0.0f, pz = 0.0f, pa = 0.0f;
        if (func_0034C5E0(conductor, &pid, &px, &py, &pz, &pa, (int)d, req->lane) != 0)
        {
            pts[count].d = d;
            /* physics (px, py, pz) -> world (x=px, y_up=pz, z=-py) */
            pts[count].x = px;
            pts[count].y = pz;
            pts[count].z = -py;
            pts[count].heading = pa;
            pts[count].point_id = pid;
            count++;
        }
    }
    gt4_auto_finish_course_sample(req->id, count > 0 ? 1 : 0, courseLen, count, pts);
}

static void do_snapshot(char *conductor, const Gt4AutoSnapshotCmd *cmd)
{
    void *extPtr = 0;
    unsigned extSize = 0;
    gt4_grid_snapshot_buf(&extPtr, &extSize);
    if (cmd->save)
        gt4_auto_save_snapshot_data(cmd->id, cmd->slot, conductor, 0x10140u, extPtr, extSize);
    else
        gt4_auto_load_snapshot_data(cmd->id, cmd->slot, conductor, 0x10140u, extPtr, extSize);
}

static void drain_race_cmds(char *raceBase, char *conductor, char *race)
{
    Gt4AutoTeleportCmd tc;
    Gt4AutoAiCmd ac;
    Gt4AutoCourseSampleReq sr;
    Gt4AutoSnapshotCmd sc;
    (void)raceBase;
    if (gt4_auto_take_skip_countdown())
    {
        do_skip_countdown(conductor, race);
        gt4_auto_finish_skip_countdown(1);
    }
    while (gt4_auto_take_teleport(&tc))
        do_teleport(conductor, race, &tc);
    while (gt4_auto_take_ai(&ac))
        do_ai_cmd(conductor, &ac);
    while (gt4_auto_take_course_sample(&sr))
        do_course_sample(conductor, &sr);
    while (gt4_auto_take_snapshot(&sc))
        do_snapshot(conductor, &sc);
    if (gt4_auto_take_race_exit() && race)
    {
        g_race_meta_dirty = 1;
        gt4_auto_force_exit = 1;
        if (D_006187A8)
            D_006187A8[0] = 2;
        func_003B76F0(race + 0xF4, 1, 0, 0);
    }
}

void gt4_auto_race_pre_step(char *raceBase, char *conductor, char *race, unsigned step, int runMode)
{
    unsigned completed = step > 0 ? step - 1 : 0;
    if (!gt4_auto_active() || !conductor) return;
    while (gt4_auto_race_gate_wait(step) == 0)
    {
        drain_race_cmds(raceBase, conductor, race);
        publish_race_state(raceBase, conductor, race, completed, runMode);
    }
    drain_race_cmds(raceBase, conductor, race);
}

void gt4_auto_race_post_step(char *raceBase, char *conductor, char *race, unsigned step, int runMode)
{
    if (!gt4_auto_active() || !conductor) return;
    publish_race_state(raceBase, conductor, race, step, runMode);
    gt4_auto_race_gate_end(step);
}

static short auto_clamp4096(float v, float lo, float hi)
{
    if (v < lo) v = lo;
    if (v > hi) v = hi;
    return (short)(v * 4096.0f);
}

void gt4_auto_apply_car_control(void *carPtr, int carIndex)
{
    Gt4AutoCarControl ctl;
    Gt4AutoControlPkt pkt;
    char *car = (char *)carPtr;
    if (!car || !gt4_auto_active()) return;
    if (!gt4_auto_car_control(carIndex,
                              F(car, 0x888), F(car, 0x88C), F(car, 0x890),
                              F(car, 0xA28), F(car, 0xA2C), F(car, 0xA30),
                              F(car, 0x674), F(car, 0x640),
                              &ctl))
        return;
    __builtin_memset(&pkt, 0, sizeof(pkt));
    pkt.flags = 0xFF;
    pkt.mode = 6; /* wheel mode: direct linear analog steering & pedals */
    pkt.steer = auto_clamp4096(-ctl.steer, -1.0f, 1.0f); /* GT4 internal: +steer=left, -steer=right */
    pkt.accel = auto_clamp4096(ctl.throttle, 0.0f, 1.0f);
    pkt.brake = auto_clamp4096(ctl.brake, 0.0f, 1.0f);
    pkt.handbrake = auto_clamp4096(ctl.handbrake, 0.0f, 1.0f);
    pkt.boost = ctl.boost ? 1 : 0;
    if (ctl.set_gear)
        *(s8 *)(car + 0x624) = (s8)ctl.gear;
    if (ctl.boost)
    {
        char *cfg = *(char **)(car + 0x10);
        if (cfg)
        {
            float boostVal = F(cfg, 0x10D4);
            if (boostVal > 0.0f && F(car, 0x5E4) > 0.0f)
            {
                *(u8 *)(car + 0x5E8) = 6;
                *(float *)(car + 0x5EC) *= boostVal + 1.0f;
            }
        }
    }
    func_003484D0(car + 0x104, &pkt);
    func_00349F48(car, &pkt);
    /* Refresh display steering indicator (+0x560 = state+0x45C) from actual wheel angle (+0x56C = state+0x468) */
    *(float *)(car + 0x560) = func_00348800(*(float *)(car + 0x56C)) * 0x1.5559b2p-1f;
}
