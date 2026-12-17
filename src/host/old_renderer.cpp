// old_renderer = true in gt4.ini (the launcher's Graphics page; off by default): races drawn as they were up to 0.7.3,
// for a PC the new renderer has trouble on. The VU1 programs run on the CPU again, and everything that came with the
// new renderer is off: its passes and shortcuts in gs_renderer.cpp, the new waits and threads, the added looks.
// Each of those parts has a GT4_... variable that turns it off, several read before main: so the file is read here,
// before any other of the program's own initialisers, and the variables set. One already set (a test run's) wins.
#pragma warning(disable : 4073) // (init_seg(lib) is what this is for)
#pragma init_seg(lib)
#include "host/settings.h"
#include <windows.h>
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <string>

namespace
{
std::wstring IniPath()
{
    wchar_t p[32768];
    if (const DWORD n = GetEnvironmentVariableW(L"GT4_INI", p, DWORD(std::size(p))); n && n < std::size(p))
        return p;
    const std::wstring exe(p, GetModuleFileNameW(nullptr, p, DWORD(std::size(p))));
    return exe.substr(0, exe.find_last_of(L"\\/") + 1) + L"gt4.ini";
}

bool Wanted()
{
    if (const char* e = getenv("GT4_OLD_RENDERER"); e && *e) // (test runs)
        return atoi(e) != 0;
    const HANDLE f = CreateFileW(IniPath().c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return false;
    std::string text(std::min<DWORD>(GetFileSize(f, nullptr), 1u << 20), '\0');
    DWORD got = 0;
    if (!ReadFile(f, text.data(), DWORD(text.size()), &got, nullptr))
        got = 0;
    CloseHandle(f);
    text.resize(got);
    bool on = false;
    for (size_t at = 0; at < text.size();)
    {
        const size_t end = std::min(text.find('\n', at), text.size());
        std::string line; // (no spaces, small letters, up to a '#')
        for (size_t k = at; k < end && text[k] != '#'; k++)
            if (!std::isspace(static_cast<unsigned char>(text[k])))
                line += char(std::tolower(static_cast<unsigned char>(text[k])));
        at = end + 1;
        if (line.rfind("old_renderer=", 0) == 0)
            line.erase(0, 13), on = line == "1" || line == "true" || line == "yes" || line == "on";
    }
    return on;
}

const bool g_old = [] {
    if (!Wanted())
        return false;
    static const char* const off[][2] = {
        { "GT4_NATIVE", "0" },                                     // the shapes: the VU1 programs on the CPU
        { "GT4_NATIVE_LINES", "0" }, { "GT4_SCENE_LINES", "2" },   // the targets' sizes
        { "GT4_SHARP", "0" }, { "GT4_SSLIGHT", "0" }, { "GT4_RT_SHADOWS", "0" }, { "GT4_MSAA", "0" }, // the looks
        { "GT4_ALPHA_KNOWN", "0" }, { "GT4_CURVES", "0" }, { "GT4_CURVE_PASS", "0" }, { "GT4_TILE_SETS", "0" }, { "GT4_DARKEN", "0" }, // the passes
        { "GT4_DEPTH_FIRST", "0" }, { "GT4_DROP_DEAD", "0" }, { "GT4_FOLD_SCENE", "0" }, { "GT4_FILL_CLEARS", "0" }, { "GT4_LEAN", "0" },
        { "GT4_LIGHT_COPIES", "0" }, { "GT4_PLAIN_PSO", "0" }, { "GT4_SELF_INPLACE", "0" }, { "GT4_TARGET_REUSE", "0" }, { "GT4_RT_OWN", "0" }, { "GT4_TARGET_PAGES", "0" }, { "GT4_UP_REUSE", "0" },
        { "GT4_LAZY_UPLOADS", "0" }, { "GT4_TRIM_APART", "0" }, { "GT4_TONE_TABLE", "0" }, { "GT4_CURVE_CACHE", "0" },
        { "GT4_RB_FAST", "0" }, { "GT4_RB_FAMILY", "0" }, { "GT4_RB_KEEP", "8" }, // the readbacks
        { "GT4_LAZY_FLUSH", "0" }, { "GT4_DMA_NUDGE", "0" }, { "GT4_DMA_SPINS", "2000" }, { "GT4_WATCH_US", "0" }, { "GT4_IRQ_DIRECT", "0" }, // the waits
        { "GT4_PRESENT_THREAD", "0" }, { "GT4_SUBMIT_THREAD", "0" },
    };
    for (const auto& v : off)
        if (!getenv(v[0]))
            _putenv_s(v[0], v[1]);
    return true;
}();
}

bool OldRenderer() { return g_old; }
