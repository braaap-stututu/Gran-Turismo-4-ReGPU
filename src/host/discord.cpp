#include "discord.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#include "log.h"
#include "settings.h"

// Discord's local RPC: frames of {u32 op, u32 length} and that much JSON. op 0 the handshake ({"v":1,"client_id"}),
// answered by a READY frame or a CLOSE (op 2) with the reason; op 1 a command (SET_ACTIVITY), each answered by a frame.
// Discord takes about five activities in 20 s, so a changed status goes out at most once in 5 s; the elapsed time
// counts up in Discord itself.

namespace
{
// Test switches: GT4_DISCORD = 0 | 1 (over discord_status), GT4_DISCORD_APP (over discord_app_id), GT4_DISCORD_PIPE (a
// pipe's whole name, tried alone: a test's stand-in for Discord)
std::string EnvOr(const char* name, const std::string& otherwise)
{
    const char* v = getenv(name);
    return v && *v ? std::string(v) : otherwise;
}

int64_t UnixNow()
{
    FILETIME f;
    GetSystemTimeAsFileTime(&f);
    const uint64_t t = (uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime;
    return int64_t(t / 10000000ull) - 11644473600ll;
}

// The game's names as UTF-8: kept when they already are, else read as Latin-1 (the Western languages' StrDB);
// control characters dropped, cut to max bytes on a character's boundary.
std::string Utf8Of(const char* s, size_t max = 120)
{
    std::string in = s ? s : "", out;
    bool valid = true;
    for (size_t i = 0; i < in.size() && valid;)
    {
        const unsigned char c = in[i];
        const int n = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
        if (!n || i + n > in.size())
            valid = false;
        for (int k = 1; valid && k < n; k++)
            valid = (static_cast<unsigned char>(in[i + k]) & 0xC0) == 0x80;
        i += n ? n : 1;
    }
    for (const char ch : in)
    {
        const unsigned char c = ch;
        if (c < ' ' || c == 0x7F)
            continue;
        if (valid || c < 0x80)
            out += ch;
        else if (c >= 0xA0)
            out += char(0xC0 | (c >> 6)), out += char(0x80 | (c & 0x3F));
    }
    while (out.size() && out.back() == ' ')
        out.pop_back();
    if (out.size() > max)
    {
        size_t cut = max;
        while (cut && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80)
            cut--;
        out.resize(cut);
    }
    return out;
}

std::string Json(const std::string& s)
{
    std::string o = "\"";
    for (const char ch : s)
    {
        const unsigned char c = ch;
        if (c == '"' || c == '\\')
            o += '\\', o += ch;
        else if (c < ' ')
        {
            char e[8];
            snprintf(e, sizeof e, "\\u%04x", c);
            o += e;
        }
        else
            o += ch;
    }
    return o + "\"";
}

std::string Ordinal(int n)
{
    const int t = n % 100, u = n % 10;
    const char* s = t >= 11 && t <= 13 ? "th" : u == 1 ? "st" : u == 2 ? "nd" : u == 3 ? "rd" : "th";
    return std::to_string(n) + s;
}

struct Race
{
    std::string course, car, label;
    int runMode = 0, rank = 0, cars = 0, lap = 0, laps = 0;
    ULONGLONG at = 0; // GetTickCount64 of the last report; 0: none yet
    int64_t start = 0;
};

struct State
{
    std::string area, mode, page; // area: AreaOf's ("": starting up)
    Race race;
    int64_t gameStart = UnixNow();
};

std::mutex g_lock;
State g_state;
std::atomic<bool> g_started{ false };

bool On()
{
    static const bool on = [] {
        const Settings& set = GetSettings();
        const std::string env = EnvOr("GT4_DISCORD", "");
        const bool want = env.empty() ? set.discordStatus : env != "0";
        const std::string app = EnvOr("GT4_DISCORD_APP", set.discordAppId);
        if (want && app.empty())
            Log("discord: status off: no discord_app_id");
        return want && !app.empty();
    }();
    return on;
}

// --- what the status says
struct Activity
{
    std::string details, state, large;
    int64_t start = 0;
};

// The menus' part of the game from a project's name (/<name>.mproject); unknown ones (quick-freerun, labomode) keep the one before
std::string AreaOf(const std::string& project, const std::string& before)
{
    if (project == "boot")
        return "";
    if (project == "arcade" || project == "quick-arcade")
        return "Arcade";
    if (project == "gtmode" || project == "quick-event" || project == "quick-license")
        return "GT Mode";
    if (project == "photo_shoot" || project == "photo_save" || project == "slide")
        return "Photo Travel";
    if (project == "option" || project == "setting")
        return "Options";
    return before;
}

const char* PageText(const std::string& page)
{
    static const struct { const char* page; const char* text; } kPages[] = {
        { "HomeRoot", "At home" },
        { "GarageRoot", "In the garage" },
        { "CarViewRoot", "In the garage" },
        { "StatusRoot", "In the garage" },
        { "LicenseRoot", "At the License Center" },
        { "LicenseDetailRoot", "At the License Center" },
        { "MissionRoot", "At the Mission Hall" },
        { "EventHallRoot", "Choosing an event" },
        { "EventCourseRoot", "Choosing an event" },
        { "RaceEventRoot", "Choosing an event" },
        { "EntryRoot", "Choosing an event" },
        { "NationRoot", "Visiting the dealers" },
        { "DealerRoot", "Visiting the dealers" },
        { "BuyCarRoot", "Buying a car" },
        { "UsedCarRoot", "At the used car lot" },
        { "GetCarRoot", "Picking up a new car" },
        { "PresentRoot", "Picking up a new car" },
        { "TuningRoot", "At the tune shop" },
        { "TuningApplyRoot", "At the tune shop" },
        { "SuspensionRoot", "At the tune shop" },
        { "AeroRoot", "At the tune shop" },
        { "GTAutoRoot", "At GT Auto" },
        { "CarWashRoot", "At GT Auto" },
        { "PrizeRoot", "Collecting prizes" },
        { "ReplayTheaterRoot", "In the replay theater" },
        { "MusicRoot", "In the jukebox" },
        { "CourseRoot", "Choosing a course" },
        { "CourseEntryRoot", "Choosing a course" },
        { "CategoryRoot", "Choosing a course" },
        { "CarRoot", "Choosing a car" },
        { "MakerRoot", "Choosing a car" },
        { "OptionRoot", "Changing the options" },
        { "SettingRoot", "Changing the options" },
        { "PhotoTravelRoot", "Taking photos" },
        { "ShootRoot", "Taking photos" },
        { "PreviewRoot", "Looking at photos" },
    };
    for (const auto& p : kPages)
        if (page == p.page)
            return p.text;
    if (page.rfind("Regpu", 0) == 0)
        return "Changing the options";
    return nullptr;
}

std::string RaceKind(const Race& r, const std::string& area, const std::string& mode)
{
    const std::string& l = r.label;
    if (l.rfind("en_", 0) == 0)
        return "Endurance race";
    if (l.size() > 4 && l[2] == 'l' && l.rfind("sample_", 0) != 0 && l.rfind("preview_", 0) != 0)
        return l[4] == 'm' ? "Mission" : "License test";
    if (mode == "freerun")
        return "Free run";
    if (r.cars == 1)
        return "Time trial";
    if (area == "Arcade" || l.rfind("sample_", 0) == 0)
        return "Arcade race";
    if (area == "GT Mode" || mode == "solo_event")
        return "GT Mode race";
    return "Race";
}

Activity Describe(const State& s, ULONGLONG now)
{
    Activity a;
    a.large = "Gran Turismo 4: ReGPU";
    a.start = s.gameStart;
    const Race& r = s.race;
    const bool racing = r.at && now - r.at < 3000 && s.mode != "autodemo";
    if (racing && r.runMode >= 2)
    {
        a.details = "Watching a replay";
        a.state = r.course;
        return a;
    }
    if (racing)
    {
        a.details = RaceKind(r, s.area, s.mode) + (r.course.empty() ? "" : ": " + r.course);
        std::string st = r.car;
        auto add = [&](const std::string& part) { st += (st.empty() ? "" : " \xC2\xB7 ") + part; };
        if (r.laps > 0 && r.lap > r.laps)
            add("Finished");
        else if (r.laps > 1)
            add("Lap " + std::to_string(std::max(1, r.lap)) + "/" + std::to_string(r.laps));
        if (r.cars > 1 && r.rank >= 1)
            add(Ordinal(r.rank) + " of " + std::to_string(r.cars));
        a.state = st;
        a.start = r.start;
        return a;
    }
    if (s.mode == "autodemo")
    {
        a.details = "At the title screen";
        return a;
    }
    if (s.area.empty())
    {
        a.details = "Starting up";
        return a;
    }
    if (s.page == "TopRoot" && s.area == "Arcade") // (the Arcade project's top is the game's main menu)
    {
        a.details = "In the main menu";
        return a;
    }
    a.details = s.area;
    const char* page = s.page == "TopRoot" && s.area == "GT Mode" ? "On the world map" : PageText(s.page);
    a.state = page ? page : "In the menus";
    return a;
}

std::string ActivityJson(const Activity& a, uint32_t nonce)
{
    std::string act = "{\"type\":0";
    if (a.details.size() >= 2)
        act += ",\"details\":" + Json(Utf8Of(a.details.c_str(), 127));
    if (a.state.size() >= 2)
        act += ",\"state\":" + Json(Utf8Of(a.state.c_str(), 127));
    if (a.start)
        act += ",\"timestamps\":{\"start\":" + std::to_string(a.start) + "}";
    act += ",\"assets\":{\"large_image\":\"logo\",\"large_text\":" + Json(a.large) + "}";
    act += "}";
    return "{\"cmd\":\"SET_ACTIVITY\",\"nonce\":\"" + std::to_string(nonce) + "\",\"args\":{\"pid\":" +
           std::to_string(GetCurrentProcessId()) + ",\"activity\":" + act + "}}";
}

// --- the pipe
class Pipe
{
public:
    ~Pipe() { Close(); }
    bool Open(const std::string& app)
    {
        const std::string one = EnvOr("GT4_DISCORD_PIPE", "");
        for (int n = 0; n < 10 && h_ == INVALID_HANDLE_VALUE; n++)
        {
            char name[64];
            snprintf(name, sizeof name, "\\\\.\\pipe\\discord-ipc-%d", n);
            const std::string path = one.empty() ? name : one;
            h_ = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            if (!one.empty())
                break;
        }
        if (h_ == INVALID_HANDLE_VALUE)
            return false;
        if (!Write(0, "{\"v\":1,\"client_id\":" + Json(app) + "}"))
            return Close(), false;
        uint32_t op = 0;
        std::string reply;
        for (int wait = 0; wait < 60 && !Read(op, reply); wait++)
            Sleep(50);
        if (reply.empty() || op != 1)
        {
            Log("discord: Discord turned the status down: %s", reply.empty() ? "no answer" : Utf8Of(reply.c_str(), 200).c_str());
            refused_ = !reply.empty();
            return Close(), false;
        }
        return true;
    }
    void Close()
    {
        if (h_ != INVALID_HANDLE_VALUE)
            CloseHandle(h_);
        h_ = INVALID_HANDLE_VALUE;
        in_.clear();
    }
    bool IsOpen() const { return h_ != INVALID_HANDLE_VALUE; }
    bool Refused() const { return refused_; }
    bool Write(uint32_t op, const std::string& json)
    {
        std::string frame(8, '\0');
        const uint32_t len = uint32_t(json.size());
        memcpy(&frame[0], &op, 4);
        memcpy(&frame[4], &len, 4);
        frame += json;
        DWORD done = 0;
        return WriteFile(h_, frame.data(), DWORD(frame.size()), &done, nullptr) && done == frame.size();
    }
    // One whole frame if one has come (never blocks); false with the pipe closed when it broke.
    bool Read(uint32_t& op, std::string& json)
    {
        for (;;)
        {
            if (in_.size() >= 8)
            {
                uint32_t len;
                memcpy(&op, &in_[0], 4);
                memcpy(&len, &in_[4], 4);
                if (in_.size() >= 8 + size_t(len))
                {
                    json = in_.substr(8, len);
                    in_.erase(0, 8 + size_t(len));
                    if (op == 2) // CLOSE
                        Log("discord: Discord closed the connection: %s", Utf8Of(json.c_str(), 200).c_str()), Close();
                    return true;
                }
            }
            DWORD avail = 0;
            if (!PeekNamedPipe(h_, nullptr, 0, nullptr, &avail, nullptr))
                return Close(), false;
            if (!avail)
                return false;
            char buf[4096];
            DWORD got = 0;
            if (!ReadFile(h_, buf, std::min<DWORD>(avail, sizeof buf), &got, nullptr))
                return Close(), false;
            in_.append(buf, got);
        }
    }

private:
    HANDLE h_ = INVALID_HANDLE_VALUE;
    std::string in_;
    bool refused_ = false;
};

void Run()
{
    const std::string app = EnvOr("GT4_DISCORD_APP", GetSettings().discordAppId);
    Pipe pipe;
    ULONGLONG nextTry = 0, sentAt = 0;
    std::string sent;
    uint32_t nonce = 0;
    bool told = false;
    for (;; Sleep(1000))
    {
        const ULONGLONG now = GetTickCount64();
        if (!pipe.IsOpen())
        {
            if (now < nextTry)
                continue;
            if (!pipe.Open(app))
            {
                nextTry = now + (pipe.Refused() ? 120000 : 15000);
                continue;
            }
            if (!told)
                Log("discord: connected; the status shows what you're doing"), told = true;
            sent.clear();
        }
        uint32_t op;
        std::string reply;
        while (pipe.Read(op, reply))
            if (reply.find("\"evt\":\"ERROR\"") != std::string::npos)
                Log("discord: %s", Utf8Of(reply.c_str(), 300).c_str());
        if (!pipe.IsOpen())
        {
            nextTry = now + 15000;
            continue;
        }
        Activity a;
        {
            std::lock_guard lock(g_lock);
            a = Describe(g_state, now);
        }
        const std::string key = a.details + "\n" + a.state + "\n" + std::to_string(a.start);
        if (key == sent || (sentAt && now - sentAt < 5000))
            continue;
        if (!pipe.Write(1, ActivityJson(a, ++nonce)))
        {
            pipe.Close();
            nextTry = now + 15000;
            continue;
        }
        sent = key, sentAt = now;
    }
}

void Start()
{
    if (!g_started.exchange(true))
        std::thread(Run).detach();
}
}

void PresenceNote(const char* tag, const char* text)
{
    if (!On() || !tag || !text)
        return;
    Start();
    std::lock_guard lock(g_lock);
    State& s = g_state;
    if (!strcmp(tag, "project"))
        s.area = AreaOf(text, s.area), s.page.clear();
    else if (!strcmp(tag, "mode"))
        s.mode = text;
    else if (!strcmp(tag, "page"))
    {
        const std::string p = text;
        const bool popup = p.find("Dialog") != std::string::npos || p.find("Popup") != std::string::npos;
        if (!popup && p != "LoadRoot" && p != "MovieRoot")
            s.page = p;
    }
}

// --- from the game's code (src/game/runtime/telemetry.c)
extern "C" int gt4_presence_on(void)
{
    if (!On())
        return 0;
    Start();
    return 1;
}

extern "C" void gt4_presence_race(const char* course, const char* car, const char* label, int runMode, int rank, int cars,
                                  int lap, int laps)
{
    const ULONGLONG now = GetTickCount64();
    std::lock_guard lock(g_lock);
    Race& r = g_state.race;
    // (GT4 writes an apostrophe as a backquote: "Ka `01")
    auto name = [](const char* n) { std::string o = Utf8Of(n); for (char& ch : o) if (ch == '`') ch = '\''; return o; };
    const std::string c = name(course), l = label ? label : "";
    const bool fresh = !r.at || now - r.at > 5000 || c != r.course || l != r.label || (runMode >= 2) != (r.runMode >= 2) ||
                       lap < r.lap;
    if (fresh)
        r.start = UnixNow();
    r.course = c, r.label = l, r.car = name(car);
    if (getenv("GT4_DISCORD_LOG")) Log("discord: race %s %s run %d rank %d of %d lap %d/%d", c.c_str(), l.c_str(), runMode, rank, cars, lap, laps);
    r.runMode = runMode, r.rank = rank, r.cars = cars, r.lap = lap, r.laps = laps, r.at = now;
}
