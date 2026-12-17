#include <algorithm>
#include "hal/low_memory.h"
#include "hal/game_abi.h"
#include "host/log.h"

namespace hal
{
#if GT4_X64
namespace
{
constexpr uintptr_t kTop = 0x80000000u;
constexpr size_t kHeapSize = 64u << 20; // reserved; committed as it fills

HANDLE LowHeap()
{
    static const HANDLE heap = [] {
        MEM_ADDRESS_REQUIREMENTS where = { nullptr, reinterpret_cast<void*>(kTop - 1), 0 };
        MEM_EXTENDED_PARAMETER p = {};
        p.Type = MemExtendedParameterAddressRequirements;
        p.Pointer = &where;
        // (both looked up: VirtualAlloc2 is not in kernel32's import library, RtlCreateHeap in none we link)
        using Alloc2 = PVOID(WINAPI*)(HANDLE, PVOID, SIZE_T, ULONG, ULONG, MEM_EXTENDED_PARAMETER*, ULONG);
        using Create = PVOID(NTAPI*)(ULONG, PVOID, SIZE_T, SIZE_T, PVOID, PVOID);
        const auto alloc = reinterpret_cast<Alloc2>(GetProcAddress(GetModuleHandleW(L"kernelbase.dll"), "VirtualAlloc2"));
        const auto create = reinterpret_cast<Create>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlCreateHeap"));
        // Wine (Linux): RtlCreateHeap on a block of the caller's takes all of it as committed and writes its header
        // straight in (a crash at the block's start + 0x10 as the game starts), where Windows commits it as it fills:
        // committed up front there (untouched pages cost nothing)
        const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        const bool wine = ntdll && GetProcAddress(ntdll, "wine_get_version");
        void* base = alloc ? alloc(GetCurrentProcess(), nullptr, kHeapSize, MEM_RESERVE | (wine ? MEM_COMMIT : 0), PAGE_READWRITE, &p, 1) : nullptr;
        const HANDLE h = base && create ? create(0, base, kHeapSize, 0, nullptr, nullptr) : nullptr;
        if (!h)
            Log("low memory: no heap below 2 GB (block %p, error %lu)", base, GetLastError());
        return h;
    }();
    return heap;
}
}

void* LowAlloc(size_t n) { return LowHeap() ? HeapAlloc(LowHeap(), 0, n) : nullptr; }
void LowFree(void* p)
{
    if (p)
        HeapFree(LowHeap(), 0, p);
}

void LogLowMemory(const char* when)
{
    size_t all = 0, largest = 0;
    MEMORY_BASIC_INFORMATION mbi{};
    for (uintptr_t a = 0x10000; a < kTop && VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof(mbi)); a = uintptr_t(mbi.BaseAddress) + mbi.RegionSize)
        if (mbi.State == MEM_FREE)
        {
            const size_t n = std::min(uintptr_t(mbi.BaseAddress) + mbi.RegionSize, kTop) - a;
            all += n, largest = std::max(largest, n);
        }
    Log("low memory: %zu MB free below 2 GB, the largest block %zu MB (%s)", all >> 20, largest >> 20, when);
}

HANDLE CreateGameThread(size_t stack, LPTHREAD_START_ROUTINE entry, void* param)
{
    // CreateThread has no say in where the stack goes. Its own system call does: ZeroBits, as a mask of the
    // address bits allowed.
    using Create = LONG(NTAPI*)(HANDLE*, ACCESS_MASK, void*, HANDLE, void*, void*, ULONG, SIZE_T, SIZE_T, SIZE_T, void*);
    static const auto create = reinterpret_cast<Create>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtCreateThreadEx"));
    HANDLE h = nullptr;
    // all of it committed from the start: 64-bit game code grows its stack without touching each page in turn
    const LONG status = create ? create(&h, THREAD_ALL_ACCESS, nullptr, GetCurrentProcess(), reinterpret_cast<void*>(entry), param,
                                        0, kTop - 1, stack, stack, nullptr)
                               : -1;
    if (status < 0)
    {
        Log("low memory: no thread with a stack below 2 GB (status %08lX)", status);
        LogLowMemory("now");
        return nullptr;
    }
    return h;
}
#else
HANDLE CreateGameThread(size_t stack, LPTHREAD_START_ROUTINE entry, void* param)
{
    return CreateThread(nullptr, stack, entry, param, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
}
#endif
}
