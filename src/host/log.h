#pragma once
#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>

// Thread-safe log to stderr and gt4.log in the working folder (GT4_LOG_DIR: another folder).
// GT4_LOG_ASYNC=1: a writer thread does the writing, so a slow drive doesn't stall the caller.
void Log(const char* fmt, ...);
// Waits (up to 2 s) until queued lines are written: call before the process dies (a crash handler).
void LogFlush();
[[noreturn]] void Fatal(const char* fmt, ...);
// The last n lines (up to 4000 are kept), for the debug server.
std::vector<std::string> LogTail(size_t n);
struct LogEntry
{
    uint64_t seq = 0;
    std::string line;
};
// Lossless cursor-based log readback: returns entries with seq > sinceSeq (up to maxLines), optionally
// filtered by substring `filter`, and writes the current latest sequence number to `latestSeq`.
std::vector<LogEntry> LogSince(uint64_t sinceSeq, size_t maxLines, const std::string& filter, uint64_t& latestSeq);

#define LOG_ONCE(...)                \
    do                               \
    {                                \
        static bool logged_ = false; \
        if (!logged_)                \
        {                            \
            logged_ = true;          \
            Log(__VA_ARGS__);        \
        }                            \
    } while (0)
