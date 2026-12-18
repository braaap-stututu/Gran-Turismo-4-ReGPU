// Host unit tests for src/host/automation_core.h:
//   - JSON parser / serializer (objects, arrays, escapes, unicode, NaN/Inf safety, error handling)
//   - Base64 encoder / decoder
//   - Pure Pursuit + Stanley + curvature-limited speed spline controller (simulated bicycle model
//     in GT4 right-handed Y-up world coordinates)
// Run: bash tests/automation/run_unit.sh
#include "../../src/host/automation_core.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

static int g_checks = 0, g_fails = 0;
#define CHECK(cond, msg, ...)                                                     \
    do                                                                            \
    {                                                                             \
        ++g_checks;                                                               \
        if (!(cond))                                                              \
        {                                                                         \
            ++g_fails;                                                            \
            std::printf("FAIL %s:%d: " msg "\n", __FILE__, __LINE__, ##__VA_ARGS__); \
        }                                                                         \
    } while (0)

static void TestJson()
{
    using namespace auto_json;
    Value v;
    std::string err;
    CHECK(Parse(R"({"cmd":"teleport_car","car":0,"pos":[12.5,-3.25,100.0],"loop":true,"note":"a\"b\\c\n\u0041","nil":null})", v, &err),
          "valid json parse failed: %s", err.c_str());
    CHECK(v.IsObj(), "root should be object");
    CHECK(v.GetStr("cmd") == "teleport_car", "cmd mismatch");
    CHECK(v.GetInt("car") == 0, "car mismatch");
    CHECK(v.GetBool("loop") == true, "loop mismatch");
    CHECK(v.GetStr("note") == "a\"b\\c\nA", "escape/unicode decode mismatch: %s", v.GetStr("note").c_str());
    CHECK(v.Find("nil") && v.Find("nil")->IsNull(), "null mismatch");
    const Value* pos = v.Find("pos");
    CHECK(pos && pos->IsArr() && pos->arr.size() == 3, "pos array mismatch");
    CHECK(std::fabs(pos->arr[0].n - 12.5) < 1e-6 && std::fabs(pos->arr[1].n + 3.25) < 1e-6, "pos nums mismatch");

    // Round-trip dump & parse
    Value out = Value::Object();
    out.Set("ok", Value::Bool(true));
    out.Set("nan", Value::Num(std::numeric_limits<double>::quiet_NaN()));
    out.Set("inf", Value::Num(std::numeric_limits<double>::infinity()));
    out.Set("i", Value::Int(42));
    out.Set("s", Value::Str("hello\t\"world\""));
    std::string dumped = Dump(out);
    Value rt;
    CHECK(Parse(dumped, rt, &err), "round-trip parse failed (%s): %s", err.c_str(), dumped.c_str());
    CHECK(rt.GetBool("ok") && rt.Find("nan")->IsNull() && rt.Find("inf")->IsNull() && rt.GetInt("i") == 42, "round-trip values mismatch");
    CHECK(rt.GetStr("s") == "hello\t\"world\"", "round-trip string mismatch");

    // Invalid JSON rejected
    CHECK(!Parse("{bad}", v, &err), "should reject unquoted key");
    CHECK(!Parse("[1, 2,]", v, &err), "should reject trailing comma");
    CHECK(!Parse("123 trailing", v, &err), "should reject trailing tokens");
    CHECK(!Parse("\"unterminated", v, &err), "should reject unterminated string");
}

static void TestBase64()
{
    std::vector<uint8_t> raw;
    for (int i = 0; i < 257; i++) raw.push_back(uint8_t((i * 37 + 13) & 0xFF));
    std::string enc = auto_b64::Encode(raw.data(), raw.size());
    std::vector<uint8_t> dec;
    CHECK(auto_b64::Decode(enc, dec), "base64 decode failed");
    CHECK(dec == raw, "base64 round-trip mismatch (%zu vs %zu)", dec.size(), raw.size());

    std::vector<uint8_t> bad;
    CHECK(!auto_b64::Decode("!!!invalid!!!", bad), "should reject invalid base64");
}

static void TestSplineStraightAndSign()
{
    using namespace auto_spline;
    // Straight line along -Z (yaw=0 direction in GT4) offset 4m to the RIGHT (+X = +4).
    std::vector<Waypoint> pts;
    for (int i = 0; i <= 20; i++)
        pts.push_back({ 4.0f, 0.0f, -float(i) * 10.0f, 25.0f, true });
    Config cfg;
    cfg.loop = false;
    Controller ctl;
    ctl.SetPath(pts, cfg);

    CarPose car{};
    car.x = 0.0f; car.z = 0.0f; car.yaw = 0.0f; car.speed = 15.0f;
    Output o = ctl.Step(car);
    CHECK(o.cross_track_error > 3.5f, "path to the right should give positive CTE (got %.3f)", o.cross_track_error);
    CHECK(o.steer > 0.1f, "path to the right should steer right (+steer, got %.3f)", o.steer);
    CHECK(o.throttle > 0.5f && o.brake == 0.0f, "below target speed should throttle (thr %.2f brk %.2f)", o.throttle, o.brake);

    // Path to the LEFT (-X = -4): should steer left (-steer).
    car.x = 8.0f;
    o = ctl.Step(car);
    CHECK(o.cross_track_error < -3.5f, "path to the left should give negative CTE (got %.3f)", o.cross_track_error);
    CHECK(o.steer < -0.1f, "path to the left should steer left (-steer, got %.3f)", o.steer);
}

static void TestSplineClosedLoopCircuit()
{
    using namespace auto_spline;
    // Oval circuit (radius 80m, straight 160m) in GT4 world (X, Z), clockwise/CCW tested.
    std::vector<Waypoint> pts;
    const float R = 70.0f, L = 140.0f;
    constexpr float kPi = 3.14159265358979323846f;
    for (int i = 0; i < 14; i++) pts.push_back({ R, 0.0f, -float(i) * (L / 14.0f), 0.0f, false });
    for (int i = 0; i < 24; i++)
    {
        float a = float(i) * (kPi / 24.0f);
        pts.push_back({ R * std::cos(a), 0.0f, -L - R * std::sin(a), 0.0f, false });
    }
    for (int i = 0; i < 14; i++) pts.push_back({ -R, 0.0f, -L + float(i) * (L / 14.0f), 0.0f, false });
    for (int i = 0; i < 24; i++)
    {
        float a = kPi + float(i) * (kPi / 24.0f);
        pts.push_back({ R * std::cos(a), 0.0f, -R * std::sin(a), 0.0f, false });
    }

    Config cfg;
    cfg.loop = true;
    cfg.max_speed = 35.0f;
    cfg.max_lat_accel = 8.0f;
    Controller ctl;
    ctl.SetPath(pts, cfg);

    // Start 3m off-line on the first straight, facing -Z (yaw=0), v=10 m/s.
    CarPose car{};
    car.x = R - 3.0f;
    car.z = 0.0f;
    car.yaw = 0.0f;
    car.speed = 10.0f;

    const float dt = 1.0f / 60.0f;
    float maxCteAfterSettle = 0.0f;
    float minCornerSpeed = 1e9f, maxStraightSpeed = 0.0f;
    double dist = 0.0;
    for (int step = 0; step < 60 * 35; step++) // 35 seconds (~1 full lap)
    {
        Output o = ctl.Step(car);
        // Kinematic bicycle model in GT4 coords:
        //   fwd = (-sin(yaw), -cos(yaw)); +steer turns RIGHT -> yaw_dot = -(v / wheelbase) * tan(delta)
        const float delta = o.steer * cfg.max_steer_rad;
        const float accel = o.throttle * 6.0f - o.brake * 10.0f - 0.0005f * car.speed * car.speed;
        car.speed = std::max(0.0f, car.speed + accel * dt);
        const float fwdX = -std::sin(car.yaw), fwdZ = -std::cos(car.yaw);
        car.x += car.speed * fwdX * dt;
        car.z += car.speed * fwdZ * dt;
        car.yaw -= (car.speed / cfg.wheelbase) * std::tan(delta) * dt;
        dist += car.speed * dt;
        if (step > 180) // after initial 3s merge from 3m offset
        {
            maxCteAfterSettle = std::max(maxCteAfterSettle, std::fabs(o.cross_track_error));
            minCornerSpeed = std::min(minCornerSpeed, car.speed);
            maxStraightSpeed = std::max(maxStraightSpeed, car.speed);
        }
    }
    CHECK(dist > 600.0, "car should cover >600m in 35s (covered %.1f m)", dist);
    CHECK(maxCteAfterSettle < 2.0f, "max CTE after settle should be <2.0m (got %.3f m)", maxCteAfterSettle);
    CHECK(maxStraightSpeed > 28.0f && minCornerSpeed < 26.0f,
          "speed controller should accelerate on straights (%.1f m/s) and slow for corners (%.1f m/s)",
          maxStraightSpeed, minCornerSpeed);
}

static void TestSplineStopAtEnd()
{
    using namespace auto_spline;
    std::vector<Waypoint> pts;
    for (int i = 0; i <= 10; i++)
        pts.push_back({ 0.0f, 0.0f, -float(i) * 10.0f, 20.0f, true });
    Config cfg;
    cfg.loop = false;
    cfg.stop_at_end = true;
    Controller ctl;
    ctl.SetPath(pts, cfg);

    CarPose car{};
    car.x = 0.0f; car.z = 0.0f; car.yaw = 0.0f; car.speed = 5.0f;
    const float dt = 1.0f / 60.0f;
    bool finished = false;
    for (int step = 0; step < 60 * 15; step++)
    {
        Output o = ctl.Step(car);
        if (o.finished) { finished = true; break; }
        const float accel = o.throttle * 6.0f - o.brake * 10.0f;
        car.speed = std::max(0.0f, car.speed + accel * dt);
        car.z -= car.speed * dt;
    }
    CHECK(finished, "open path should reach end waypoint");
    CHECK(car.speed < 8.0f, "car should decelerate near end waypoint (speed %.2f m/s)", car.speed);
}

int main()
{
    TestJson();
    TestBase64();
    TestSplineStraightAndSign();
    TestSplineClosedLoopCircuit();
    TestSplineStopAtEnd();
    if (g_fails)
    {
        std::printf("automation_unit: %d FAILED of %d checks\n", g_fails, g_checks);
        return 1;
    }
    std::printf("automation_unit: ALL PASS (%d checks)\n", g_checks);
    return 0;
}
