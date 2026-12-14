// GT4_HEAP_TRACE=1: the game heap's live blocks by who allocated them. Each allocation keeps the
// first native return addresses found on the stack above the allocator; gt4_heap_dump() logs the
// biggest groups. Two dumps at the same place (the menu before and after a race) show what a race
// leaves behind.
#include "hal/game_abi.h"
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <unordered_map>
#include <map>
#include <array>
#include <vector>
#include <algorithm>
#include <intrin.h>
#include "host/log.h"

namespace
{
constexpr int kDepth = 6;
struct Rec
{
    uint32_t size;
    std::array<uint32_t, kDepth> at;
};
std::mutex g_m;
std::unordered_map<uint32_t, Rec> g_live;
bool On()
{
    static const bool on = getenv("GT4_HEAP_TRACE") != nullptr;
    return on;
}
// the code's range (the image), from the linker's symbols
extern "C" char __ImageBase;
}

extern "C" void GT4_GAME_ABI gt4_heap_note(int op, uint32_t ptr, uint32_t size)
{
    if (!On() || !ptr)
        return;
    if (op == 0)
    {
        Rec r{ size, {} };
        const uint32_t lo = uint32_t(uintptr_t(&__ImageBase)), hi = lo + 0x04000000;
        const uint32_t* sp = reinterpret_cast<const uint32_t*>(_AddressOfReturnAddress());
        int n = 0;
        for (int i = 1; i < 256 && n < kDepth; i++)
            if (sp[i] >= lo + 0x1000 && sp[i] < hi)
                r.at[n++] = sp[i];
        std::lock_guard<std::mutex> lock(g_m);
        g_live[ptr] = r;
    }
    else
    {
        std::lock_guard<std::mutex> lock(g_m);
        g_live.erase(ptr);
    }
}

// The game heap (EE 0x008744D0: start, end, first block; blocks {prev, next, -1, -1 when in use}) in a
// line: what the hang watchdog adds, so a stall waiting for memory (func_00578CF0's
// allocate-and-wait) shows as such in a player's log. Read as it is, without its lock.
extern "C" unsigned GT4_GAME_ABI gt4_guest_ram_top(void); // hal/memory.cpp
extern "C" void gt4_heap_summary()
{
    const uint32_t* h = reinterpret_cast<const uint32_t*>(uintptr_t(0x008744D0));
    const uint32_t lo = h[2], hi = h[1]; // the first block can sit 16 bytes past the start, for its data's alignment
    if (lo < 0x00100000 || hi > gt4_guest_ram_top() || lo >= hi)
        return;
    uint64_t used = 0, freeBytes = 0;
    uint32_t largest = 0, blocks = 0;
    for (uint32_t b = lo; b >= lo && b < hi && blocks < 1000000; blocks++)
    {
        const uint32_t* k = reinterpret_cast<const uint32_t*>(uintptr_t(b));
        const uint32_t next = k[1];
        if (next <= b || next > hi)
        {
            Log("game heap: the block at %08X of %08X-%08X doesn't lead on: %08X %08X %08X %08X", b, lo, hi, k[0], k[1], k[2], k[3]);
            break;
        }
        if (k[2] == 0xFFFFFFFFu && k[3] == 0xFFFFFFFFu)
            used += next - b;
        else
            freeBytes += next - b, largest = std::max(largest, next - b);
        b = next;
    }
    Log("game heap: %.2f MB in use, %.2f MB free, the largest free block %u KB (%u blocks)", double(used) / 1e6, double(freeBytes) / 1e6, largest / 1024, blocks);
}

extern "C" void gt4_heap_dump(const char* why)
{
    if (!On())
        return;
    std::map<std::pair<uint32_t, std::array<uint32_t, kDepth>>, std::pair<uint32_t, uint64_t>> groups;
    uint64_t total = 0;
    {
        std::lock_guard<std::mutex> lock(g_m);
        for (const auto& [p, r] : g_live)
        {
            auto& g = groups[{ r.size, r.at }];
            g.first++, g.second += r.size, total += r.size;
        }
    }
    std::vector<std::pair<std::pair<uint32_t, std::array<uint32_t, kDepth>>, std::pair<uint32_t, uint64_t>>> v(groups.begin(), groups.end());
    std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second.first > b.second.first; });
    Log("heap trace (%s): %zu groups, %.2f MB live", why, v.size(), double(total) / 1e6);
    for (size_t i = 0; i < v.size() && i < 40; i++)
    {
        const auto& a = v[i].first.second;
        Log("heap trace:   %5u x %6u B at %08X %08X %08X %08X %08X %08X", v[i].second.first, v[i].first.first, a[0], a[1], a[2], a[3], a[4], a[5]);
    }
}
