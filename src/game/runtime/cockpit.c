/* The cockpit view: the eye where the car's driver has theirs. GT4's cars have a table of cameras (bumper, bonnet, roof,
   the replays' ones: RaceEntryCar +0x2880's model, func_0037B580 draws from it), none inside; but each car's geometry
   says where its seat, steering wheel and rear-view mirror are (for the driver's figure), right- and left-hand drive
   alike. One of the table's empty places (21) gets the camera made from those, for the car being driven. */
#include "../include/cockpit.h"

typedef struct { int vt[8]; } Geo; /* CarGeometry, 0x20 bytes */
extern void CarGeometry__structor_0(Geo *g, void *automobile, int c);
extern void CarGeometry__structor_1(Geo *g, int a);
extern float CarGeometry__GetSeatPosition_X(Geo *g, float t);
extern float CarGeometry__GetSeatPosition_Y(Geo *g, float t);
extern float CarGeometry__GetSeatPosition_Z(Geo *g, float t);
extern float CarGeometry__GetSteeringWheelCenter_X(Geo *g, float t);
extern float CarGeometry__GetSteeringWheelCenter_Y(Geo *g, float t);
extern float CarGeometry__GetSteeringWheelCenter_Z(Geo *g, float t);
extern float CarGeometry__GetSteeringWheelRadius(Geo *g);
extern float CarGeometry__GetSteeringWheelNormal_X(Geo *g, float t);
extern float CarGeometry__GetSteeringWheelNormal_Y(Geo *g, float t);
extern float CarGeometry__GetSteeringWheelNormal_Z(Geo *g, float t);
extern int CarGeometry__HasBackmirror(Geo *g);
extern float CarGeometry__GetBackmirrorPosition_X(Geo *g, float t);
extern float CarGeometry__GetBackmirrorPosition_Y(Geo *g, float t);
extern float CarGeometry__GetBackmirrorPosition_Z(Geo *g, float t);
extern float CarGeometry__GetChairAngle(Geo *g, float t);
extern void gt4_dbg(const char *fmt, ...);
extern int gt4_envflag(const char *name);
extern void gt4_seat_car(const float *seat, const float *wheel, const float *eye);
extern void gt4_dash_car(const float *wheel, const float *normal, float radius, const float *eye);

/* The figures give: seats (the hip) 0.36 to 0.43 m under the wheel's middle, mirrors 0.69 to 0.83 m over them. Eyes are
   about 0.62 m over the hip of a driver leaning back a little, and 0.1 m behind it */
#define kEyeUp 0.62f
#define kEyeBack 0.10f

/* Cars from whose seat the road lies behind the dashboard, or behind the roof's or the roll cage's edge: the eye higher or
   lower (metres), as measured on a picture from each (docs/COCKPIT.md). Known by their seat and steering wheel */
typedef struct { float seatY, seatZ, wheelY, wheelZ, up, level, foot; } CockpitCar; /* (level, foot: cockpit_seat.cpp's) */
#define COCKPIT_CAR(a, b, c, d, up, level, foot) { a, b, c, d, up, level, foot },
static const CockpitCar kCars[] = {
#include "../include/cockpit_cars.inl"
};
static float OwnEye(Geo *g, const float *s)
{
    const float wy = CarGeometry__GetSteeringWheelCenter_Y(g, 0), wz = CarGeometry__GetSteeringWheelCenter_Z(g, 0);
    int i;
#define NEAR(a, b) ((a) - (b) < 0.001f && (b) - (a) < 0.001f)
    for (i = 0; i < (int)(sizeof kCars / sizeof kCars[0]); i++)
        if (NEAR(s[1], kCars[i].seatY) && NEAR(s[2], kCars[i].seatZ) && NEAR(wy, kCars[i].wheelY) && NEAR(wz, kCars[i].wheelZ))
            return kCars[i].up;
#undef NEAR
    return 0;
}

int gt4_cockpit_eye(void *automobile, float eye[3])
{
    Geo g;
    float s[3];
    if (!automobile)
        return 0;
    CarGeometry__structor_0(&g, automobile, 0);
    s[0] = CarGeometry__GetSeatPosition_X(&g, 0), s[1] = CarGeometry__GetSeatPosition_Y(&g, 0), s[2] = CarGeometry__GetSeatPosition_Z(&g, 0);
    if (gt4_envflag("GT4_COCKPIT_LOG")) {
        float m[3] = { 0, 0, 0 };
        if (CarGeometry__HasBackmirror(&g))
            m[0] = CarGeometry__GetBackmirrorPosition_X(&g, 0), m[1] = CarGeometry__GetBackmirrorPosition_Y(&g, 0), m[2] = CarGeometry__GetBackmirrorPosition_Z(&g, 0);
        gt4_dbg("cockpit: seat %.3f %.3f %.3f wheel %.3f %.3f %.3f radius %.3f mirror %.3f %.3f %.3f chair %.2f", (double)s[0], (double)s[1], (double)s[2],
                (double)CarGeometry__GetSteeringWheelCenter_X(&g, 0), (double)CarGeometry__GetSteeringWheelCenter_Y(&g, 0), (double)CarGeometry__GetSteeringWheelCenter_Z(&g, 0),
                (double)CarGeometry__GetSteeringWheelRadius(&g), (double)m[0], (double)m[1], (double)m[2], (double)CarGeometry__GetChairAngle(&g, 0));
    }
    if (!(s[1] > -1.0f && s[1] < 3.0f && s[0] > -2.0f && s[0] < 2.0f && s[2] > -4.0f && s[2] < 4.0f)) /* (nor a NaN) */
        return 0;
    eye[0] = s[0], eye[1] = s[1] + kEyeUp + OwnEye(&g, s), eye[2] = s[2] + kEyeBack;
    return 1;
}

/* The camera's record in the car's table (32 bytes: position negated, three angles in degrees, the lens, flags: 2 the car
   is drawn, 4 without the shake GT4 gives its bumper view) */
int gt4_cockpit_mount(void *automobile, float *record)
{
    float eye[3];
    if (!gt4_cockpit_eye(automobile, eye))
        return 0;
    {
        Geo g;
        float s[3], w[3];
        CarGeometry__structor_0(&g, automobile, 0);
        s[0] = CarGeometry__GetSeatPosition_X(&g, 0), s[1] = CarGeometry__GetSeatPosition_Y(&g, 0), s[2] = CarGeometry__GetSeatPosition_Z(&g, 0);
        w[0] = CarGeometry__GetSteeringWheelCenter_X(&g, 0), w[1] = CarGeometry__GetSteeringWheelCenter_Y(&g, 0), w[2] = CarGeometry__GetSteeringWheelCenter_Z(&g, 0);
        gt4_seat_car(s, w, eye); /* (src/hal/cockpit_seat.cpp) */
        s[0] = CarGeometry__GetSteeringWheelNormal_X(&g, 0), s[1] = CarGeometry__GetSteeringWheelNormal_Y(&g, 0), s[2] = CarGeometry__GetSteeringWheelNormal_Z(&g, 0);
        gt4_dash_car(w, s, CarGeometry__GetSteeringWheelRadius(&g), eye); /* (src/host/cockpit_dash.cpp) */
    }
    record[0] = -eye[0], record[1] = -eye[1], record[2] = -eye[2];
    record[3] = record[4] = record[5] = 0.0f;
    record[6] = 1.35f;
    ((int *)record)[7] = 2 | 4;
    return 1;
}

/* The driver seen from their own eyes: the figure without its head (its arms and the steering wheel stay) */
static void *g_cockpitCar; /* the RaceEntryCar the view is in, 0 none */
static int g_ownFigure;
void gt4_cockpit_car(void *entry, int mount)
{
    if (mount == kCockpitMount)
        g_cockpitCar = entry;
    else if (g_cockpitCar == entry)
        g_cockpitCar = 0;
}
void gt4_cockpit_figure(char *model) { g_ownFigure = model && g_cockpitCar && model == *(char **)((char *)g_cockpitCar + 0x2880); }
int gt4_cockpit_headless(void) { return g_ownFigure; }
int gt4_cockpit_up(void) { return g_cockpitCar != 0; }
