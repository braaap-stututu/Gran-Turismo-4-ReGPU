#include "host/livery.h"
#include "hal/game_abi.h"
#include "events.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "automation.h"
#include "discord.h"
#include "log.h"
#include "settings.h"

extern "C" double GT4_GAME_ABI gt4_race_step_ago(void); // hal/gs.cpp: seconds since the last race step, -1 before the first

namespace
{
constexpr uint32_t kSlots = 40;
struct Slot
{
    std::atomic<uint32_t> number{ 0 }; // the event's number from 1; 0 while it is written
    std::atomic<uint32_t> times{ 1 };
    ULONGLONG at = 0;
    char tag[8] = {};
    char text[200] = {};
};
Slot g_slots[kSlots];
std::atomic<uint32_t> g_last{ 0 };
std::atomic_flag g_writing = ATOMIC_FLAG_INIT; // writers among themselves; a reader skips a slot being written
const ULONGLONG g_start = GetTickCount64();
}

void Event(const char* tag, const char* fmt, ...)
{
    char text[sizeof Slot::text];
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof text, fmt, args);
    va_end(args);
    for (char* p = text; *p; p++)
        if (static_cast<unsigned char>(*p) < ' ')
            *p = ' ';
    while (g_writing.test_and_set(std::memory_order_acquire))
        Sleep(0);
    const uint32_t last = g_last.load(std::memory_order_relaxed);
    Slot& before = g_slots[last % kSlots];
    if (last && !strcmp(before.text, text) && !strncmp(before.tag, tag, sizeof before.tag - 1))
    {
        before.times.fetch_add(1, std::memory_order_relaxed);
        g_writing.clear(std::memory_order_release);
        return;
    }
    Slot& s = g_slots[(last + 1) % kSlots];
    s.number.store(0, std::memory_order_release);
    s.at = GetTickCount64();
    snprintf(s.tag, sizeof s.tag, "%s", tag);
    memcpy(s.text, text, sizeof text);
    s.times.store(1, std::memory_order_relaxed);
    s.number.store(last + 1, std::memory_order_release);
    g_last.store(last + 1, std::memory_order_release);
    g_writing.clear(std::memory_order_release);
    Log("event: %s: %s", tag, text);
    PresenceNote(tag, text);
    if (!strcmp(tag, "page"))
        livery::NotePage(text);
    if (tag && !strcmp(tag, "page"))
        host::AutomationNotePage(text);
    else if (tag && !strcmp(tag, "mode"))
        host::AutomationNoteMode(text);
}

std::vector<EventRecord> EventsSnapshot(uint32_t sinceSeq, uint32_t& latestSeq)
{
    std::vector<EventRecord> out;
    const ULONGLONG now = GetTickCount64();
    const uint32_t last = g_last.load(std::memory_order_acquire);
    latestSeq = last;
    const uint32_t first = last > kSlots ? last - kSlots + 1 : 1;
    for (uint32_t n = first; n <= last; n++)
    {
        if (n <= sinceSeq)
            continue;
        const Slot& s = g_slots[n % kSlots];
        if (s.number.load(std::memory_order_acquire) != n)
            continue;
        EventRecord r;
        r.seq = n;
        r.times = s.times.load(std::memory_order_relaxed);
        r.ageSec = double(now - std::min(now, s.at)) / 1000.0;
        r.tag = s.tag;
        r.text = s.text;
        out.push_back(std::move(r));
    }
    return out;
}

void EventsDump()
{
    const ULONGLONG now = GetTickCount64();
    const double race = gt4_race_step_ago();
    char running[64] = "no race yet";
    if (race >= 0)
        snprintf(running, sizeof running, race < 1 ? "a race is running" : "the last race step was %.1f s ago", race);
    MEMORYSTATUSEX m{ sizeof m };
    GlobalMemoryStatusEx(&m);
    Log("recent: %.0f s after the start; %s; render scale %.2f; %llu MB of the program's address space free", double(now - g_start) / 1000,
        running, GetSettings().renderScale, (unsigned long long)(m.ullAvailVirtual >> 20));
    const uint32_t last = g_last.load(std::memory_order_acquire);
    Log("recent: the last %u of %u events:", std::min(last, kSlots), last);
    for (uint32_t n = last > kSlots ? last - kSlots + 1 : 1; n <= last; n++)
    {
        const Slot& s = g_slots[n % kSlots];
        if (s.number.load(std::memory_order_acquire) != n)
            continue; // (being written as the game stopped, or written over since)
        char times[24] = "";
        if (const uint32_t t = s.times.load(std::memory_order_relaxed); t > 1)
            snprintf(times, sizeof times, " (x%u)", t);
        Log("recent: %8.1f s before: %-7s %s%s", double(now - std::min(now, s.at)) / 1000, s.tag, s.text, times);
    }
}

// --- from the game's code: the names are read here, at once
extern "C" void GT4_GAME_ABI gt4_event(const char* tag, const char* a, const char* b)
{
    Event(tag, "%s%s%s", a ? a : "?", b && *b ? " " : "", b ? b : "");
}
// a race about to load, and later its start (run mode 0, 1 with the B-Spec driver) or replay (2, 3), with the
// cars' codes
extern "C" void GT4_GAME_ABI gt4_event_race(const char* course, const char* event, int cars)
{
    Event("race", "loading: course %s, event %s, %d cars", course ? course : "?", event ? event : "?", cars);
}
extern "C" void GT4_GAME_ABI gt4_event_cars(int mode, int cars, const char* codes)
{
    Event("race", "%s: %d cars: %s", mode == 0 ? "starts" : mode == 1 ? "starts (B-Spec)" : "replay", cars, codes);
}
