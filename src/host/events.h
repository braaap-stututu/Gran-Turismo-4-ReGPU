#pragma once
#include <cstdint>
#include <string>
#include <vector>

// What the player was doing: the last events (a menu page, a race loaded, a setting changed), kept so the log
// ends with them when the game stops by itself: a crash, a fatal error, a lost GPU, a freeze. (GT3 and GT4
// Revisited's crash log does this, which the idea is from.) No file paths or names of players: gt4.log gets shared.

// Adds one (tag: up to 7 characters) and logs it. The same as the last one only counts up. Any thread.
void Event(const char* tag, const char* fmt, ...);
// Logs the list, oldest first, and what is running now. Takes no lock of its own, so a crash handler can call it.
void EventsDump();

struct EventRecord
{
    uint32_t seq = 0;
    uint32_t times = 1;
    double ageSec = 0.0;
    std::string tag;
    std::string text;
};
// Snapshot of structured events with seq > sinceSeq, oldest first.
std::vector<EventRecord> EventsSnapshot(uint32_t sinceSeq, uint32_t& latestSeq);
