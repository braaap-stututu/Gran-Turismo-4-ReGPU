// Pure C++20 core utilities for the GT4 ReGPU automation server:
//   - Minimal JSON parser & serializer (no external dependencies)
//   - Base64 encoder / decoder
//   - Pure Pursuit + Stanley + curvature-limited speed spline controller (GT4 world coords)
// Header-only and OS-independent so it can be unit-tested directly on Linux or Windows hosts.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace auto_json
{

struct Value
{
    enum class Type { Null, Bool, Number, String, Array, Object };
    Type type = Type::Null;
    bool b = false;
    double n = 0.0;
    std::string s;
    std::vector<Value> arr;
    std::vector<std::pair<std::string, Value>> obj;

    Value() = default;
    static Value Null() { return Value{}; }
    static Value Bool(bool v) { Value r; r.type = Type::Bool; r.b = v; return r; }
    static Value Num(double v) { Value r; r.type = Type::Number; r.n = v; return r; }
    static Value Int(int64_t v) { Value r; r.type = Type::Number; r.n = double(v); return r; }
    static Value Str(std::string v) { Value r; r.type = Type::String; r.s = std::move(v); return r; }
    static Value Array() { Value r; r.type = Type::Array; return r; }
    static Value Object() { Value r; r.type = Type::Object; return r; }

    bool IsNull() const { return type == Type::Null; }
    bool IsBool() const { return type == Type::Bool; }
    bool IsNum() const { return type == Type::Number; }
    bool IsStr() const { return type == Type::String; }
    bool IsArr() const { return type == Type::Array; }
    bool IsObj() const { return type == Type::Object; }

    void Push(Value v) { arr.push_back(std::move(v)); }

    void Set(std::string k, Value v)
    {
        for (auto& kv : obj)
            if (kv.first == k) { kv.second = std::move(v); return; }
        obj.emplace_back(std::move(k), std::move(v));
    }

    const Value* Find(const char* k) const
    {
        if (type != Type::Object) return nullptr;
        for (const auto& kv : obj)
            if (kv.first == k) return &kv.second;
        return nullptr;
    }

    bool GetBool(const char* k, bool def = false) const
    {
        const Value* v = Find(k);
        if (!v) return def;
        if (v->type == Type::Bool) return v->b;
        if (v->type == Type::Number) return v->n != 0.0;
        return def;
    }
    double GetNum(const char* k, double def = 0.0) const
    {
        const Value* v = Find(k);
        return (v && v->type == Type::Number) ? v->n : def;
    }
    int64_t GetInt(const char* k, int64_t def = 0) const
    {
        const Value* v = Find(k);
        return (v && v->type == Type::Number) ? int64_t(std::llround(v->n)) : def;
    }
    std::string GetStr(const char* k, const std::string& def = {}) const
    {
        const Value* v = Find(k);
        return (v && v->type == Type::String) ? v->s : def;
    }
    bool Has(const char* k) const { return Find(k) != nullptr; }
};

namespace detail
{
struct Parser
{
    const char* s;
    size_t n;
    size_t i = 0;
    std::string err;

    void SkipWs()
    {
        while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) i++;
    }
    bool Fail(const char* msg) { if (err.empty()) err = msg; return false; }

    bool ParseHex4(uint32_t& out)
    {
        if (i + 4 > n) return Fail("short \\u escape");
        out = 0;
        for (int k = 0; k < 4; k++)
        {
            char c = s[i++];
            out <<= 4;
            if (c >= '0' && c <= '9') out |= uint32_t(c - '0');
            else if (c >= 'a' && c <= 'f') out |= uint32_t(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') out |= uint32_t(c - 'A' + 10);
            else return Fail("bad hex in \\u");
        }
        return true;
    }

    static void AppendUtf8(std::string& out, uint32_t cp)
    {
        if (cp < 0x80) out.push_back(char(cp));
        else if (cp < 0x800)
        {
            out.push_back(char(0xC0 | (cp >> 6)));
            out.push_back(char(0x80 | (cp & 0x3F)));
        }
        else if (cp < 0x10000)
        {
            out.push_back(char(0xE0 | (cp >> 12)));
            out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(char(0x80 | (cp & 0x3F)));
        }
        else
        {
            out.push_back(char(0xF0 | (cp >> 18)));
            out.push_back(char(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(char(0x80 | (cp & 0x3F)));
        }
    }

    bool ParseString(std::string& out)
    {
        if (i >= n || s[i] != '"') return Fail("expected '\"'");
        i++;
        out.clear();
        while (i < n)
        {
            char c = s[i++];
            if (c == '"') return true;
            if (static_cast<unsigned char>(c) < 0x20) return Fail("unescaped control char");
            if (c == '\\')
            {
                if (i >= n) return Fail("unterminated escape");
                char e = s[i++];
                switch (e)
                {
                case '"': case '\\': case '/': out.push_back(e); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u':
                {
                    uint32_t cp = 0;
                    if (!ParseHex4(cp)) return false;
                    if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 <= n && s[i] == '\\' && s[i + 1] == 'u')
                    {
                        i += 2;
                        uint32_t lo = 0;
                        if (!ParseHex4(lo)) return false;
                        if (lo >= 0xDC00 && lo <= 0xDFFF)
                            cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
                    }
                    AppendUtf8(out, cp);
                    break;
                }
                default: return Fail("unknown escape");
                }
            }
            else
                out.push_back(c);
        }
        return Fail("unterminated string");
    }

    bool ParseNumber(Value& out)
    {
        const size_t start = i;
        if (i < n && s[i] == '-') i++;
        if (i >= n || s[i] < '0' || s[i] > '9') return Fail("invalid number");
        if (s[i] == '0') i++;
        else while (i < n && s[i] >= '0' && s[i] <= '9') i++;
        if (i < n && s[i] == '.')
        {
            i++;
            if (i >= n || s[i] < '0' || s[i] > '9') return Fail("invalid fraction");
            while (i < n && s[i] >= '0' && s[i] <= '9') i++;
        }
        if (i < n && (s[i] == 'e' || s[i] == 'E'))
        {
            i++;
            if (i < n && (s[i] == '+' || s[i] == '-')) i++;
            if (i >= n || s[i] < '0' || s[i] > '9') return Fail("invalid exponent");
            while (i < n && s[i] >= '0' && s[i] <= '9') i++;
        }
        std::string tok(s + start, i - start);
        char* end = nullptr;
        double v = std::strtod(tok.c_str(), &end);
        if (!end || end != tok.c_str() + tok.size() || !std::isfinite(v))
            return Fail("number out of range");
        out = Value::Num(v);
        return true;
    }

    bool ParseValue(Value& out, int depth = 0)
    {
        if (depth > 64) return Fail("nesting too deep");
        SkipWs();
        if (i >= n) return Fail("unexpected end");
        char c = s[i];
        if (c == '"')
        {
            std::string str;
            if (!ParseString(str)) return false;
            out = Value::Str(std::move(str));
            return true;
        }
        if (c == '{')
        {
            i++;
            out = Value::Object();
            SkipWs();
            if (i < n && s[i] == '}') { i++; return true; }
            for (;;)
            {
                SkipWs();
                std::string k;
                if (!ParseString(k)) return false;
                SkipWs();
                if (i >= n || s[i] != ':') return Fail("expected ':'");
                i++;
                Value v;
                if (!ParseValue(v, depth + 1)) return false;
                out.Set(std::move(k), std::move(v));
                SkipWs();
                if (i >= n) return Fail("unterminated object");
                if (s[i] == '}') { i++; return true; }
                if (s[i] != ',') return Fail("expected ',' or '}'");
                i++;
            }
        }
        if (c == '[')
        {
            i++;
            out = Value::Array();
            SkipWs();
            if (i < n && s[i] == ']') { i++; return true; }
            for (;;)
            {
                Value v;
                if (!ParseValue(v, depth + 1)) return false;
                out.Push(std::move(v));
                SkipWs();
                if (i >= n) return Fail("unterminated array");
                if (s[i] == ']') { i++; return true; }
                if (s[i] != ',') return Fail("expected ',' or ']'");
                i++;
            }
        }
        if (c == 't' && i + 4 <= n && memcmp(s + i, "true", 4) == 0) { i += 4; out = Value::Bool(true); return true; }
        if (c == 'f' && i + 5 <= n && memcmp(s + i, "false", 5) == 0) { i += 5; out = Value::Bool(false); return true; }
        if (c == 'n' && i + 4 <= n && memcmp(s + i, "null", 4) == 0) { i += 4; out = Value::Null(); return true; }
        if (c == '-' || (c >= '0' && c <= '9')) return ParseNumber(out);
        return Fail("unexpected token");
    }
};

inline void EscapeString(std::string& out, const std::string& s)
{
    out.push_back('"');
    for (unsigned char c : s)
    {
        switch (c)
        {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20)
            {
                char b[8];
                snprintf(b, sizeof b, "\\u%04x", c);
                out += b;
            }
            else
                out.push_back(char(c));
        }
    }
    out.push_back('"');
}

inline void DumpInto(std::string& out, const Value& v)
{
    switch (v.type)
    {
    case Value::Type::Null: out += "null"; break;
    case Value::Type::Bool: out += v.b ? "true" : "false"; break;
    case Value::Type::Number:
        if (!std::isfinite(v.n)) { out += "null"; break; }
        if (std::fabs(v.n) < 9007199254740992.0 && std::floor(v.n) == v.n)
        {
            char b[32];
            snprintf(b, sizeof b, "%lld", (long long)int64_t(v.n));
            out += b;
        }
        else
        {
            char b[48];
            snprintf(b, sizeof b, "%.9g", v.n);
            out += b;
        }
        break;
    case Value::Type::String: EscapeString(out, v.s); break;
    case Value::Type::Array:
        out.push_back('[');
        for (size_t i = 0; i < v.arr.size(); i++)
        {
            if (i) out.push_back(',');
            DumpInto(out, v.arr[i]);
        }
        out.push_back(']');
        break;
    case Value::Type::Object:
        out.push_back('{');
        for (size_t i = 0; i < v.obj.size(); i++)
        {
            if (i) out.push_back(',');
            EscapeString(out, v.obj[i].first);
            out.push_back(':');
            DumpInto(out, v.obj[i].second);
        }
        out.push_back('}');
        break;
    }
}
} // namespace detail

inline bool Parse(const std::string& input, Value& out, std::string* err = nullptr)
{
    detail::Parser p{ input.data(), input.size(), 0, {} };
    if (!p.ParseValue(out)) { if (err) *err = p.err; return false; }
    p.SkipWs();
    if (p.i != p.n) { if (err) *err = "trailing characters"; return false; }
    return true;
}

inline std::string Dump(const Value& v)
{
    std::string out;
    out.reserve(256);
    detail::DumpInto(out, v);
    return out;
}

} // namespace auto_json

namespace auto_b64
{
inline std::string Encode(const uint8_t* data, size_t len)
{
    static const char* kTab = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3)
    {
        uint32_t v = uint32_t(data[i]) << 16;
        if (i + 1 < len) v |= uint32_t(data[i + 1]) << 8;
        if (i + 2 < len) v |= uint32_t(data[i + 2]);
        out.push_back(kTab[(v >> 18) & 63]);
        out.push_back(kTab[(v >> 12) & 63]);
        out.push_back(i + 1 < len ? kTab[(v >> 6) & 63] : '=');
        out.push_back(i + 2 < len ? kTab[v & 63] : '=');
    }
    return out;
}

inline bool Decode(const std::string& in, std::vector<uint8_t>& out)
{
    auto val = [](unsigned char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    out.clear();
    out.reserve((in.size() * 3) / 4);
    uint32_t buf = 0;
    int bits = 0;
    for (unsigned char c : in)
    {
        if (c == '=' || c == ' ' || c == '\r' || c == '\n' || c == '\t') continue;
        int v = val(c);
        if (v < 0) return false;
        buf = (buf << 6) | uint32_t(v);
        bits += 6;
        if (bits >= 8)
        {
            bits -= 8;
            out.push_back(uint8_t((buf >> bits) & 0xFF));
        }
    }
    return true;
}
} // namespace auto_b64

namespace auto_spline
{

struct Waypoint
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float speed = 0.0f; // m/s (used when has_speed is true)
    bool has_speed = false;
};

struct Config
{
    bool loop = true;
    float lookahead_min = 6.0f;   // m
    float lookahead_gain = 0.40f; // s * speed
    float lookahead_max = 35.0f;  // m
    float wheelbase = 2.6f;       // m
    float max_steer_rad = 0.55f;  // front-wheel angle corresponding to steer = 1.0
    float k_stanley = 0.65f;      // cross-track error gain
    float stanley_weight = 0.35f; // blend with pure pursuit (0..1)
    float max_speed = 40.0f;      // m/s default ceiling
    float min_speed = 6.0f;       // m/s minimum corner speed
    float max_lat_accel = 8.0f;   // m/s^2 for automatic corner speed
    float max_brake_decel = 7.0f; // m/s^2 for lookahead braking envelope
    float kp_throttle = 0.25f;
    float kp_brake = 0.22f;
    bool stop_at_end = true;
};

struct CarPose
{
    float x = 0.0f, y = 0.0f, z = 0.0f;
    float vx = 0.0f, vy = 0.0f, vz = 0.0f;
    float yaw = 0.0f;   // GT4 world yaw (rad): fwd = (-sin(yaw), -cos(yaw)), right = (cos(yaw), -sin(yaw))
    float speed = 0.0f; // m/s
};

struct Output
{
    float steer = 0.0f;    // -1 (full left) .. +1 (full right)
    float throttle = 0.0f; // 0 .. 1
    float brake = 0.0f;    // 0 .. 1
    float cross_track_error = 0.0f; // signed m (+ path is to the car's right)
    float heading_error = 0.0f;     // signed rad (+ path points to the car's right)
    float target_speed = 0.0f;      // m/s
    int closest_index = 0;
    bool finished = false;
};

// Pure Pursuit + Stanley hybrid lateral controller + curvature-limited speed controller
// operating in GT4's right-handed Y-up world (X, Z horizontal; yaw=0 faces -Z, +yaw turns left).
struct Controller
{
    std::vector<Waypoint> pts;
    std::vector<float> segLen;
    std::vector<float> curvSpeed; // precomputed curvature-limited speed per waypoint
    Config cfg;
    int lastIdx = -1;

    void Clear()
    {
        pts.clear();
        segLen.clear();
        curvSpeed.clear();
        lastIdx = -1;
    }

    bool Active() const { return pts.size() >= 2; }

    void SetPath(std::vector<Waypoint> waypoints, const Config& config)
    {
        pts = std::move(waypoints);
        cfg = config;
        lastIdx = -1;
        const size_t n = pts.size();
        segLen.assign(n, 0.0f);
        curvSpeed.assign(n, cfg.max_speed);
        if (n < 2) return;

        for (size_t i = 0; i < n; i++)
        {
            const size_t j = (i + 1) % n;
            if (!cfg.loop && i + 1 == n) { segLen[i] = 0.0f; continue; }
            const float dx = pts[j].x - pts[i].x, dz = pts[j].z - pts[i].z;
            segLen[i] = std::hypot(dx, dz);
        }

        // Compute discrete Menger curvature at each vertex -> local corner speed limit.
        for (size_t i = 0; i < n; i++)
        {
            float vlim = pts[i].has_speed ? std::clamp(pts[i].speed, 0.0f, cfg.max_speed) : cfg.max_speed;
            if (n >= 3 && (cfg.loop || (i > 0 && i + 1 < n)))
            {
                const size_t prev = (i + n - 1) % n;
                const size_t next = (i + 1) % n;
                const float ax = pts[i].x - pts[prev].x, az = pts[i].z - pts[prev].z;
                const float bx = pts[next].x - pts[i].x, bz = pts[next].z - pts[i].z;
                const float cx = pts[next].x - pts[prev].x, cz = pts[next].z - pts[prev].z;
                const float la = std::hypot(ax, az), lb = std::hypot(bx, bz), lc = std::hypot(cx, cz);
                const float area2 = std::fabs(ax * bz - az * bx);
                if (la > 0.1f && lb > 0.1f && lc > 0.1f && area2 > 1e-4f)
                {
                    const float kappa = 2.0f * area2 / (la * lb * lc);
                    const float vc = std::sqrt(std::max(cfg.max_lat_accel, 0.5f) / kappa);
                    vlim = std::min(vlim, std::max(vc, cfg.min_speed));
                }
            }
            curvSpeed[i] = vlim;
        }
        if (!cfg.loop && cfg.stop_at_end)
            curvSpeed[n - 1] = 0.0f;

        // Backward braking-envelope pass (two passes for loop wraparound).
        const int passes = cfg.loop ? 2 : 1;
        const float decel = std::max(cfg.max_brake_decel, 1.0f);
        for (int p = 0; p < passes; p++)
        {
            for (int i = int(n) - 1; i >= 0; i--)
            {
                if (!cfg.loop && i == int(n) - 1) continue;
                const int j = (i + 1) % int(n);
                const float vmax = std::sqrt(curvSpeed[j] * curvSpeed[j] + 2.0f * decel * segLen[i]);
                if (vmax < curvSpeed[i])
                    curvSpeed[i] = vmax;
            }
        }
    }

    Output Step(const CarPose& car)
    {
        Output out{};
        const int n = int(pts.size());
        if (n < 2) return out;
        const int segCount = cfg.loop ? n : n - 1;

        // 1. Find closest point on polyline (local search around lastIdx, falling back to global).
        int bestSeg = 0;
        float bestT = 0.0f;
        float bestD2 = std::numeric_limits<float>::infinity();
        auto evalSeg = [&](int idx) {
            const int j = (idx + 1) % n;
            const float ax = pts[idx].x, az = pts[idx].z;
            const float bx = pts[j].x, bz = pts[j].z;
            const float abx = bx - ax, abz = bz - az;
            const float ab2 = abx * abx + abz * abz;
            float t = ab2 > 1e-6f ? ((car.x - ax) * abx + (car.z - az) * abz) / ab2 : 0.0f;
            t = std::clamp(t, 0.0f, 1.0f);
            const float px = ax + t * abx, pz = az + t * abz;
            const float d2 = (car.x - px) * (car.x - px) + (car.z - pz) * (car.z - pz);
            if (d2 < bestD2) { bestD2 = d2; bestSeg = idx; bestT = t; }
        };

        if (lastIdx >= 0 && lastIdx < segCount)
        {
            const int window = std::min(segCount, 24);
            for (int off = -4; off < window; off++)
            {
                int idx = lastIdx + off;
                if (cfg.loop) idx = ((idx % segCount) + segCount) % segCount;
                else if (idx < 0 || idx >= segCount) continue;
                evalSeg(idx);
            }
        }
        if (bestD2 > 400.0f || lastIdx < 0) // >20m away or first step: global search
        {
            for (int i = 0; i < segCount; i++) evalSeg(i);
        }
        lastIdx = bestSeg;
        out.closest_index = bestSeg;

        // Closest point P and segment tangent T.
        const int nextSeg = (bestSeg + 1) % n;
        const float px = pts[bestSeg].x + bestT * (pts[nextSeg].x - pts[bestSeg].x);
        const float pz = pts[bestSeg].z + bestT * (pts[nextSeg].z - pts[bestSeg].z);
        float tx = pts[nextSeg].x - pts[bestSeg].x, tz = pts[nextSeg].z - pts[bestSeg].z;
        const float tlen = std::hypot(tx, tz);
        if (tlen > 1e-5f) { tx /= tlen; tz /= tlen; } else { tx = 0.0f; tz = -1.0f; }

        // End-of-path check for non-looping paths.
        if (!cfg.loop && bestSeg == segCount - 1 && bestT >= 0.98f)
        {
            const float dEnd = std::hypot(car.x - pts[n - 1].x, car.z - pts[n - 1].z);
            if (dEnd < 3.0f)
            {
                out.finished = true;
                if (cfg.stop_at_end) { out.throttle = 0.0f; out.brake = 1.0f; return out; }
            }
        }

        // 2. Car horizontal basis in GT4 world coords.
        const float cy = std::cos(car.yaw), sy = std::sin(car.yaw);
        const float fwdX = -sy, fwdZ = -cy;
        const float rightX = cy, rightZ = -sy;
        const float speed = std::fabs(car.speed);

        // Cross-track error (+ = closest path point is to the car's right) and heading error (+ = path points right).
        const float ex = px - car.x, ez = pz - car.z;
        const float cte = ex * rightX + ez * rightZ;
        const float tfwd = tx * fwdX + tz * fwdZ;
        const float tright = tx * rightX + tz * rightZ;
        const float headingErr = std::atan2(tright, tfwd);
        out.cross_track_error = cte;
        out.heading_error = headingErr;

        // 3. Advance along polyline by lookahead distance to find Pure Pursuit target point.
        const float ldWant = std::clamp(cfg.lookahead_min + cfg.lookahead_gain * speed, cfg.lookahead_min, cfg.lookahead_max);
        float rem = ldWant;
        int cur = bestSeg;
        float curT = bestT;
        float lx = px, lz = pz;
        for (int steps = 0; steps < n + 2; steps++)
        {
            const int nxt = (cur + 1) % n;
            const float segRemain = (1.0f - curT) * segLen[cur];
            if (rem <= segRemain && segLen[cur] > 1e-5f)
            {
                const float frac = curT + (rem / segLen[cur]);
                lx = pts[cur].x + frac * (pts[nxt].x - pts[cur].x);
                lz = pts[cur].z + frac * (pts[nxt].z - pts[cur].z);
                break;
            }
            rem -= segRemain;
            if (!cfg.loop && cur + 1 >= segCount)
            {
                lx = pts[n - 1].x;
                lz = pts[n - 1].z;
                break;
            }
            cur = nxt;
            curT = 0.0f;
            lx = pts[cur].x;
            lz = pts[cur].z;
        }

        const float dx = lx - car.x, dz = lz - car.z;
        const float lfwd = dx * fwdX + dz * fwdZ;
        const float lright = dx * rightX + dz * rightZ;
        const float ldist = std::max(std::hypot(dx, dz), 0.5f);
        const float alpha = std::atan2(lright, lfwd);
        const float deltaPP = std::atan2(2.0f * cfg.wheelbase * std::sin(alpha), ldist);
        const float deltaSt = headingErr + std::atan2(cfg.k_stanley * cte, std::max(speed, 2.5f));
        const float wSt = std::clamp(cfg.stanley_weight, 0.0f, 1.0f);
        const float delta = (1.0f - wSt) * deltaPP + wSt * deltaSt;
        out.steer = std::clamp(delta / std::max(cfg.max_steer_rad, 0.1f), -1.0f, 1.0f);

        // 4. Longitudinal speed target (interpolate curvSpeed at current & lookahead, take minimum).
        const float vHere = curvSpeed[bestSeg] * (1.0f - bestT) + curvSpeed[nextSeg] * bestT;
        const float vAhead = curvSpeed[cur];
        const float vTarget = std::min(vHere, vAhead);
        out.target_speed = vTarget;
        const float vErr = vTarget - speed;
        if (vErr >= 0.0f)
        {
            out.throttle = std::clamp(vErr * cfg.kp_throttle, 0.0f, 1.0f);
            out.brake = 0.0f;
        }
        else
        {
            out.throttle = 0.0f;
            out.brake = std::clamp((-vErr) * cfg.kp_brake, 0.0f, 1.0f);
        }
        return out;
    }
};

} // namespace auto_spline
