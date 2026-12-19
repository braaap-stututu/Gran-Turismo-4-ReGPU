#pragma once
#include <atomic>
#include <cstdint>
#include <vector>

namespace native
{
// Single VU producer, ordered GS consumer. Each queued draw pins every page
// it reads, including cache hits. The consumer releases a prefix after the last
// use in command recording. Later copies run after those draws on the same GPU
// queue. The per-frame staging resources have their own GPU completion fences.
class MeshWindow
{
    static constexpr uint32_t page = 4096;
    std::vector<uint64_t> last;
    uint64_t head = 0, issued = 0;
    std::atomic<uint64_t> retired{0};

public:
    // Capacity is a whole number of pages, at least four. Meshes are <= one page.
    explicit MeshWindow(uint32_t capacity) : last(capacity / page) {}
    uint32_t Capacity() const { return uint32_t(last.size()) * page; }
    uint64_t Head() const { return head; }
    bool Live(uint64_t at) const { return head - at <= Capacity() * 3 / 4; }

    bool Allocate(uint32_t bytes, uint64_t& at)
    {
        if (!bytes || bytes > page)
            return false;
        const uint32_t left = Capacity() - uint32_t(head % Capacity());
        const uint64_t start = head + (bytes > left ? left : 0);
        // Check each page on entry. The current page's unallocated tail is safe
        // because Live() stops returning old addresses a quarter ring early.
        for (uint64_t p = (start + page - 1) / page; p <= (start + bytes - 1) / page; ++p)
            if (last[p % last.size()] > retired.load(std::memory_order_acquire))
                return false;
        at = start;
        head = start + bytes;
        return true;
    }

    uint64_t Pin(uint32_t offset, uint32_t bytes)
    {
        ++issued;
        last[offset / page] = last[(offset + bytes - 1) / page] = issued;
        return issued;
    }

    void Retire(uint64_t ticket) { retired.store(ticket, std::memory_order_release); }
};
}
