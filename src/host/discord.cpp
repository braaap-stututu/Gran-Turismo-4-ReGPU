#include "host/livery.h"
#include "discord.h"
#include "hal/game_abi.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cctype>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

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

struct Party // co-op's (PresenceParty); id empty: none
{
    std::string id, secret;
    int size = 0, max = 0;
};

struct State
{
    std::string area, mode, page; // area: AreaOf's ("": starting up)
    Race race;
    Party party;
    int64_t gameStart = UnixNow();
    bool joinable = false;        // PresenceAllowJoin
    std::string joined;           // a join secret Discord handed over, until taken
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
    Party party;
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
    a.party = s.party;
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
    // a party with a join secret: Discord shows its size and a Join (Ask to Join) button to friends
    if (!a.party.id.empty() && a.party.max > 0)
    {
        act += ",\"party\":{\"id\":" + Json(a.party.id) + ",\"size\":[" + std::to_string(std::max(1, a.party.size)) + "," +
               std::to_string(a.party.max) + "]}";
        if (!a.party.secret.empty() && a.party.size < a.party.max)
            act += ",\"secrets\":{\"join\":" + Json(a.party.secret) + "}";
    }
    act += "}";
    return "{\"cmd\":\"SET_ACTIVITY\",\"nonce\":\"" + std::to_string(nonce) + "\",\"args\":{\"pid\":" +
           std::to_string(GetCurrentProcessId()) + ",\"activity\":" + act + "}}";
}

// The courses' names, by code: GT4's own (the Arcade project's text, projects/arcade/US/rtext.rt2); the database's
// COURSE_NAME table names only a few old courses
const char* CourseName(const std::string& code)
{
    static const struct { const char* code; const char* name; } kCourses[] = {
    { "20r60r", "Beginner Course" },
    { "akasaka", "Tokyo R246" },
    { "apricot", "Apricot Hill Raceway" },
    { "assisi", "Citta di Aria" },
    { "autumn", "Autumn Ring" },
    { "capri", "Costa di Amalfi" },
    { "deepforest", "Deep Forest Raceway" },
    { "fisco", "Fuji Speedway '90s" },
    { "fisco_old", "Fuji Speedway '80s" },
    { "fisco_slalom", "Fuji Speedway" },
    { "grandcanyon", "Grand Canyon" },
    { "grandvalley", "Grand Valley Speedway" },
    { "grandvalley_east", "Grand Valley East" },
    { "gymkhana", "Gymkhana" },
    { "gymkhana_free", "Gymkhana - OPEN" },
    { "gymkhana_maze", "Gymkhana - MAZE" },
    { "gymkhana_spiral_r", "Gymkhana - SPIRAL REVERSE" },
    { "gymkhana_spral", "Gymkhana - SPIRAL" },
    { "gymkhana_super", "Gymkhana - ADVANCED" },
    { "highspeedring", "High-Speed Ring" },
    { "hongkong", "Hong Kong" },
    { "icerace", "Ice Arena" },
    { "infineon", "Infineon Raceway - Sports Car Course" },
    { "infineon_nascar", "Infineon Raceway - Stock Car Course" },
    { "kashiwa", "Motorland" },
    { "laguna", "Mazda Raceway Laguna Seca" },
    { "lasvegas", "Las Vegas Drag Strip" },
    { "midfield", "Mid-Field Raceway" },
    { "mini", "Autumn Ring Mini" },
    { "montecarlo", "C\xC3\xB4""te d'Azur" },
    { "motegi", "Twin Ring Motegi - Road Course" },
    { "motegi_east", "Twin Ring Motegi - East Short Course" },
    { "motegi_west", "Twin Ring Motegi - West Short Course" },
    { "new_fisco", "Fuji Speedway 2005" },
    { "new_fisco_gt", "Fuji Speedway 2005 GT" },
    { "newyork", "New York" },
    { "nurburgring", "N\xC3\xBC""rburgring Nordschleife" },
    { "nursnow", "Chamonix" },
    { "oval", "Twin Ring Motegi Super Speedway" },
    { "paris_rally", "George V Paris" },
    { "paris_tarmac", "Opera Paris" },
    { "r_20r60r", "Beginner Course Reverse" },
    { "r_akasaka", "Tokyo R246 Reverse" },
    { "r_apricot", "Apricot Hill Raceway Reverse" },
    { "r_assisi", "Citta di Aria Reverse" },
    { "r_autumn", "Autumn Ring Reverse" },
    { "r_capri", "Costa di Amalfi Reverse" },
    { "r_deepforest", "Deep Forest Raceway Reverse" },
    { "r_grandcanyon", "Grand Canyon Reverse" },
    { "r_grandvalley", "Grand Valley Speedway Reverse" },
    { "r_grandvalley_east", "Grand Valley East Reverse" },
    { "r_highspeedring", "High-Speed Ring Reverse" },
    { "r_hongkong", "Hong Kong Reverse" },
    { "r_icerace", "Ice Arena Reverse" },
    { "r_kashiwa", "Motorland Reverse" },
    { "r_midfield", "Mid-Field Raceway Reverse" },
    { "r_mini", "Autumn Ring Mini Reverse" },
    { "r_newyork", "New York Reverse" },
    { "r_nursnow", "Chamonix Reverse" },
    { "r_paris_rally", "George V Paris Reverse" },
    { "r_paris_tarmac", "Opera Paris Reverse" },
    { "r_route5", "Special Stage Route 5 Reverse" },
    { "r_route5_club", "Clubman Stage Route 5 Reverse" },
    { "r_seattle", "Seattle Circuit Reverse" },
    { "r_seoul", "Seoul Central Reverse" },
    { "r_smtsouth", "Swiss Alps Reverse" },
    { "r_tahiti_maze", "Tahiti Maze Reverse" },
    { "r_trialmt", "Trial Mountain Reverse" },
    { "r_yosemite", "El Capitan Reverse" },
    { "r_yosemite_dirt", "Cathedral Rocks Trail I Reverse" },
    { "r_yosemite_dirt_short", "Cathedral Rocks Trail II Reverse" },
    { "route5", "Special Stage Route 5" },
    { "route5_club", "Clubman Stage Route 5" },
    { "sarthe", "Circuit de la Sarthe I" },
    { "sarthe24", "Circuit de la Sarthe I" },
    { "sarthe_old", "Circuit de la Sarthe II" },
    { "sarthe_old24", "Circuit de la Sarthe II" },
    { "seattle", "Seattle Circuit" },
    { "seoul", "Seoul Central" },
    { "smtsouth", "Swiss Alps" },
    { "ss_brooklyn", "Brooklyn" },
    { "ss_forum", "Marunouchi" },
    { "ss_fremont", "Las Vegas" },
    { "ss_gion", "Gion" },
    { "ss_grandcanyon", "Grand Canyon" },
    { "ss_louisburg", "Beacon Hill" },
    { "ss_nanzenji", "Nanzenji Temple" },
    { "ss_rialt", "Ponte di Rialto" },
    { "ss_sagano", "Sagano" },
    { "ss_sanmarco", "Piazza San Marco" },
    { "ss_shibuya", "Shibuya" },
    { "ss_snow", "Togakushi Highlands" },
    { "ss_times", "Times Square" },
    { "ss_tsukiji", "Fish Market" },
    { "ss_tsumago", "Tsumago" },
    { "suzuka", "Suzuka Circuit" },
    { "suzuka_east", "Suzuka Circuit East Course" },
    { "suzuka_west", "Suzuka Circuit West Course" },
    { "tahiti_maze", "Tahiti Maze" },
    { "testcourse", "Test Course" },
    { "testcourse_1000m", "Test Course - 1000m" },
    { "testcourse_100m", "Test Course - 100m" },
    { "testcourse_200m", "Test Course - 200m" },
    { "testcourse_500m", "Test Course - 500m" },
    { "trialmt", "Trial Mountain Circuit" },
    { "tsukuba", "Tsukuba Circuit" },
    { "tsukuba_wet", "Tsukuba Circuit - WET" },
    { "yosemite", "El Capitan" },
    { "yosemite_dirt", "Cathedral Rocks Trail I" },
    { "yosemite_dirt_short", "Cathedral Rocks Trail II" },
    };
    for (const auto& c : kCourses)
        if (code == c.code)
            return c.name;
    return nullptr;
}

// A car's name short enough for Discord's card: "Nissan SKYLINE GT-R (R33) '97" as "Nissan GT-R R33". No year; a chassis
// code in brackets kept at the end (others, as "(PaceCar)", dropped); capitals of long words lowered; the maker's name
// not twice; "Skyline GT-R" as "GT-R"; then words off the end until it fits.
std::string ShortCar(std::string n)
{
    for (size_t at; (at = n.find("\xEF\xBD\xA5")) != std::string::npos;) // (GT4's half-width middle dot: "V･spec")
        n.replace(at, 3, " ");
    std::vector<std::string> words;
    std::string code;
    for (size_t at = 0; at < n.size();)
    {
        if (n[at] == ' ')
        {
            at++;
            continue;
        }
        if (n[at] == '(')
        {
            const size_t end = n.find(')', at);
            const std::string in = n.substr(at + 1, (end == std::string::npos ? n.size() : end) - at - 1);
            bool plain = in.size() >= 2 && in.size() <= 6; // (not "(J)", the Japanese car's mark)
            for (const char ch : in)
                plain = plain && (isdigit(static_cast<unsigned char>(ch)) || isupper(static_cast<unsigned char>(ch)));
            if (plain && code.empty())
                code = in;
            at = end == std::string::npos ? n.size() : end + 1;
            continue;
        }
        const size_t end = std::min(n.find(' ', at), n.size());
        words.push_back(n.substr(at, end - at));
        at = end;
    }
    if (!words.empty()) // the year: '97, also stuck on ("Ltd.'97")
    {
        std::string& w = words.back();
        if (w.size() >= 3 && w[w.size() - 3] == '\'' && isdigit(static_cast<unsigned char>(w[w.size() - 2])) &&
            isdigit(static_cast<unsigned char>(w.back())))
            w.resize(w.size() - 3);
        if (w.empty())
            words.pop_back();
    }
    auto lower = [](std::string w) {
        for (char& ch : w)
            ch = char(tolower(static_cast<unsigned char>(ch)));
        return w;
    };
    std::vector<std::string> out;
    for (size_t i = 0; i < words.size(); i++)
    {
        std::string w = words[i];
        bool caps = w.size() >= 4, vowel = false; // (a word, not letters: SKYLINE, not GTSR)
        for (const char ch : w)
            caps = caps && isupper(static_cast<unsigned char>(ch)), vowel = vowel || strchr("AEIOU", ch);
        caps = caps && vowel;
        if (caps)
            w = w.substr(0, 1) + lower(w.substr(1));
        if (i && !out.empty() && lower(w) == lower(out[0]))
            continue;
        if (lower(w) == "skyline" && i + 1 < words.size() && lower(words[i + 1]) == "gt-r")
            continue;
        out.push_back(w);
    }
    auto joined = [&] {
        std::string j;
        for (const std::string& w : out)
            j += (j.empty() ? "" : " ") + w;
        return j;
    };
    if (joined().size() > 24)
    {
        while (out.size() > 2 && joined().size() > 24)
            out.pop_back();
        while (out.size() > 2 && (out.back() == "Race" || out.back() == "Le" || out.back() == "Type" || out.back() == "&"))
            out.pop_back();
    }
    const std::string j = joined();
    return code.empty() ? j : j + " " + code;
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

// A string field's value in Discord's JSON ("name":"value", the first after `after`), unescaped; empty: none
std::string Field(const std::string& json, const char* name, size_t after = 0)
{
    const std::string key = std::string("\"") + name + "\":\"";
    size_t at = json.find(key, after);
    if (at == std::string::npos)
        return "";
    std::string v;
    for (at += key.size(); at < json.size() && json[at] != '"'; at++)
    {
        if (json[at] == '\\' && at + 1 < json.size())
            at++;
        v += json[at];
    }
    return v;
}

// So Discord can start the game for a friend who pressed Join when it isn't running: the discord-<app> URL scheme
// under HKCU\Software\Classes (as Discord's own SDKs register it), opening the launcher's --play (the installed
// layout: launcher\GT4Launcher.exe beside the game), else this game as it was started.
void RegisterLaunch(const std::string& app)
{
    wchar_t exe[MAX_PATH];
    if (!GetModuleFileNameW(nullptr, exe, MAX_PATH))
        return;
    std::wstring dir = exe, command;
    dir.resize(dir.find_last_of(L"\\/") + 1);
    const std::wstring launcher = dir + L"launcher\\GT4Launcher.exe";
    if (GetFileAttributesW(launcher.c_str()) != INVALID_FILE_ATTRIBUTES)
        command = L"\"" + launcher + L"\" --play";
    else
        command = GetCommandLineW();
    const std::wstring key = L"Software\\Classes\\discord-" + std::wstring(app.begin(), app.end());
    auto set = [](const std::wstring& path, const wchar_t* name, const std::wstring& value) {
        HKEY k;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) != ERROR_SUCCESS)
            return false;
        const bool ok = RegSetValueExW(k, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                                       DWORD((value.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
        RegCloseKey(k);
        return ok;
    };
    const bool ok = set(key, nullptr, L"URL:Run game " + std::wstring(app.begin(), app.end()) + L" protocol") &&
                    set(key, L"URL Protocol", L"") && set(key + L"\\DefaultIcon", nullptr, std::wstring(exe)) &&
                    set(key + L"\\shell\\open\\command", nullptr, command);
    if (!ok)
        Log("discord: couldn't register the game for Discord's Join");
}

void Run()
{
    const std::string app = EnvOr("GT4_DISCORD_APP", GetSettings().discordAppId);
    // GT4_DISCORD_PARTY=id,size,max,secret (a test switch): a party as co-op would set it, joining on
    if (const std::string t = EnvOr("GT4_DISCORD_PARTY", ""); !t.empty())
    {
        std::string f[4];
        for (size_t i = 0, at = 0; i < 4; i++)
        {
            const size_t end = i < 3 ? t.find(',', at) : std::string::npos;
            f[i] = t.substr(at, end == std::string::npos ? std::string::npos : end - at);
            at = end == std::string::npos ? t.size() : end + 1;
        }
        std::lock_guard lock(g_lock);
        g_state.party = Party{ f[0], f[3], atoi(f[1].c_str()), atoi(f[2].c_str()) };
        g_state.joinable = true;
    }
    Pipe pipe;
    ULONGLONG nextTry = 0, sentAt = 0;
    std::string sent;
    uint32_t nonce = 0;
    bool told = false, registered = false, subscribed = false;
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
            sent.clear(), subscribed = false;
        }
        bool joinable, partied;
        {
            std::lock_guard lock(g_lock);
            joinable = g_state.joinable, partied = !g_state.party.id.empty();
        }
        if (joinable && !registered)
            RegisterLaunch(app), registered = true;
        if (joinable && !subscribed) // Join pressed on this player's status (ACTIVITY_JOIN), or a friend asks to (..._REQUEST)
        {
            for (const char* evt : { "ACTIVITY_JOIN", "ACTIVITY_JOIN_REQUEST" })
                pipe.Write(1, std::string("{\"cmd\":\"SUBSCRIBE\",\"evt\":\"") + evt + "\",\"nonce\":\"" + std::to_string(++nonce) + "\"}");
            subscribed = true;
        }
        uint32_t op;
        std::string reply;
        while (pipe.Read(op, reply))
        {
            // (events come as DISPATCH; a SUBSCRIBE's answer names its event in data and has "evt":null)
            const std::string evt = Field(reply, "cmd") == "DISPATCH" || Field(reply, "evt") == "ERROR" ? Field(reply, "evt") : "";
            if (evt == "ERROR")
                Log("discord: %s", Utf8Of(reply.c_str(), 300).c_str());
            else if (evt == "ACTIVITY_JOIN")
            {
                const std::string secret = Field(reply, "secret");
                Log("discord: joining a friend's co-op session from Discord");
                std::lock_guard lock(g_lock);
                g_state.joined = secret;
            }
            else if (evt == "ACTIVITY_JOIN_REQUEST")
            {
                // A friend asked to join: anyone with the code may (co-op has no host approval), so accept while
                // there's a party with room
                const size_t user = reply.find("\"user\"");
                const std::string id = Field(reply, "id", user == std::string::npos ? 0 : user);
                if (partied && !id.empty())
                {
                    pipe.Write(1, "{\"cmd\":\"SEND_ACTIVITY_JOIN_INVITE\",\"args\":{\"user_id\":" + Json(id) + "},\"nonce\":\"" +
                                      std::to_string(++nonce) + "\"}");
                    Log("discord: a friend asked to join the co-op session: invited");
                }
            }
        }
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
        const std::string key = a.details + "\n" + a.state + "\n" + std::to_string(a.start) + "\n" + a.party.id + "\n" +
                                std::to_string(a.party.size) + "/" + std::to_string(a.party.max) + "\n" + a.party.secret;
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
extern "C" int GT4_GAME_ABI gt4_presence_on(void)
{
    // (the livery editor names a new livery after the player's car: host/livery.h)
    if (!On())
        return livery::WantsCarName() ? 1 : 0;
    Start();
    return 1;
}

extern "C" void GT4_GAME_ABI gt4_presence_race(const char* course, const char* car, const char* label, int runMode, int rank, int cars,
                                  int lap, int laps)
{
    // (GT4 writes an apostrophe as a backquote: "Ka `01")
    auto name = [](const char* n) { std::string o = Utf8Of(n); for (char& ch : o) if (ch == '`') ch = '\''; return o; };
    if (car)
        livery::SetPlayerCar(name(car).c_str());
    if (!On())
        return;
    const ULONGLONG now = GetTickCount64();
    std::lock_guard lock(g_lock);
    Race& r = g_state.race;
    const char* known = course ? CourseName(course) : nullptr;
    const std::string c = known ? std::string(known) : name(course), l = label ? label : "";
    const bool fresh = !r.at || now - r.at > 5000 || c != r.course || l != r.label || (runMode >= 2) != (r.runMode >= 2) ||
                       lap < r.lap;
    if (fresh)
        r.start = UnixNow();
    r.course = c, r.label = l, r.car = ShortCar(name(car));
    if (getenv("GT4_DISCORD_LOG")) Log("discord: race %s %s run %d rank %d of %d lap %d/%d", c.c_str(), l.c_str(), runMode, rank, cars, lap, laps);
    r.runMode = runMode, r.rank = rank, r.cars = cars, r.lap = lap, r.laps = laps, r.at = now;
}


void PresenceParty(const std::string& id, int size, int max, const std::string& joinSecret)
{
    std::lock_guard lock(g_lock);
    g_state.party = Party{ id, joinSecret, size, max };
}

void PresenceAllowJoin()
{
    if (!On())
        return;
    Start();
    std::lock_guard lock(g_lock);
    g_state.joinable = true;
}

bool PresenceTakeJoin(std::string& secret)
{
    std::lock_guard lock(g_lock);
    if (g_state.joined.empty())
        return false;
    secret.swap(g_state.joined);
    g_state.joined.clear();
    return true;
}
