#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <utility>
#include "memory.h"

#include <windows.h>

#include "host/log.h"

static_assert(sizeof(void*) == 4, "the guest memory map needs a 32-bit process");

// Why a relaunch: by the time main() runs, Windows has put the main stack, the process heap, NLS
// tables and loader thread stacks across 0x00100000-0x02000000. So the process starts itself again
// suspended, maps the guest RAM views into that child at their addresses before its loader runs
// (it then puts its own allocations elsewhere), resumes it and waits. The child is the game.
namespace hal
{
namespace
{
struct View
{
    uint32_t address, offset, size;
};
// Main RAM is the PS2's 32 MB, or more for the bigger race grid option ("Fun stuff", gt4.ini
// grid_cars / GT4_GRID_CARS): past eight cars each extra car's models need about 1.4 MB of game heap
// the PS2's RAM doesn't have, so the section grows and the game heap runs on into it
// (src/game/override/libstream/unit_005676B0/func_00575C78.cpp). The launcher decides and tells the
// game process through GT4_GUEST_RAM_MB.
uint32_t GridCarsEarly()
{
    char buf[32];
    if (GetEnvironmentVariableA("GT4_GRID_CARS", buf, sizeof(buf)))
        return strtoul(buf, nullptr, 10);
    wchar_t path[MAX_PATH];
    if (!GetEnvironmentVariableW(L"GT4_INI", path, MAX_PATH))
    {
        GetModuleFileNameW(nullptr, path, MAX_PATH);
        if (wchar_t* slash = wcsrchr(path, L'\\'))
            wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - path), L"gt4.ini");
    }
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return 6;
    char text[16384];
    DWORD got = 0;
    ReadFile(f, text, sizeof(text) - 1, &got, nullptr);
    CloseHandle(f);
    text[got] = 0;
    for (char* line = strtok(text, "\r\n"); line; line = strtok(nullptr, "\r\n"))
    {
        while (*line == ' ' || *line == '\t')
            line++;
        if (!strncmp(line, "grid_cars", 9))
            if (const char* eq = strchr(line, '='))
                return strtoul(eq + 1, nullptr, 10);
    }
    return 6;
}

uint32_t g_ramSize = 0;
}

uint32_t GuestRamSize()
{
    if (g_ramSize)
        return g_ramSize;
    char buf[16];
    uint32_t mb = 32;
    if (GetEnvironmentVariableA("GT4_GUEST_PROCESS", buf, sizeof(buf)))
    {
        if (GetEnvironmentVariableA("GT4_GUEST_RAM_MB", buf, sizeof(buf)))
            mb = strtoul(buf, nullptr, 10);
    }
    else if (const uint32_t cars = GridCarsEarly(); cars > 8)
        mb = 32 + ((std::min(cars, 32u) - 8) * 2 + 15) / 16 * 16; // 2 MB a car past eight, in 16 MB steps
    if (mb < 32 || mb > 128)
        mb = 32;
    return g_ramSize = mb << 20;
}

namespace
{
std::vector<View> Views()
{
    const uint32_t size = GuestRamSize() - kRamFirst;
    std::vector<View> v = {
        { kRamFirst, kRamFirst, size },
        { kUncachedMirror + kRamFirst, kRamFirst, size },
        { kUncachedAccelMirror + kRamFirst, kRamFirst, size },
#if GT4_SPECII
        // The Spec II build runs the game's own MIPS translated, which also reaches RAM through the
        // kernel segments KSEG0 (0x80000000, cached) and KSEG1 (0xA0000000, uncached).
        { 0x80000000u + kRamFirst, kRamFirst, size },
        { 0xA0000000u + kRamFirst, kRamFirst, size },
#endif
    };
    return v;
}

void LogOccupant(HANDLE process, uint32_t address, uint32_t size)
{
    MEMORY_BASIC_INFORMATION mbi{};
    for (uintptr_t a = address; a < uintptr_t(address) + size;)
    {
        if (!VirtualQueryEx(process, reinterpret_cast<void*>(a), &mbi, sizeof(mbi)))
            break;
        if (mbi.State != MEM_FREE)
            Log("memory:   in use: %p-%p (allocation %p, state 0x%lX, type 0x%lX)", mbi.BaseAddress,
                reinterpret_cast<void*>(uintptr_t(mbi.BaseAddress) + mbi.RegionSize), mbi.AllocationBase, mbi.State, mbi.Type);
        a = uintptr_t(mbi.BaseAddress) + mbi.RegionSize;
    }
}

// Wine (Linux, macOS): MapViewOfFile2 into another process is a stub there (MapViewOfFileNuma2
// aborts the program), so the views go in through ntdll (MapViewInto)
bool UnderWine()
{
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    return ntdll && GetProcAddress(ntdll, "wine_get_version");
}

// the register windows (plain memory)
constexpr std::pair<uint32_t, uint32_t> kWindows[] = { { kEeRegisters, 0x10000 }, { kVuMemory, 0x10000 }, { kGsPrivileged, 0x10000 } };

// One view of the RAM section at its address in the (suspended) game process: MapViewOfFile2, or
// under Wine ntdll's NtMapViewOfSection, which Wine carries out in the other process for us
void* MapViewInto(HANDLE ram, HANDLE process, const View& v, bool wine)
{
    if (!wine)
        return MapViewOfFile2(ram, process, v.offset, Ptr(v.address), v.size, 0, PAGE_READWRITE);
    using MapFn = LONG(NTAPI*)(HANDLE, HANDLE, void**, ULONG_PTR, SIZE_T, LARGE_INTEGER*, SIZE_T*, DWORD, ULONG, ULONG);
    static const auto map = reinterpret_cast<MapFn>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtMapViewOfSection"));
    void* base = Ptr(v.address);
    LARGE_INTEGER offset{};
    offset.QuadPart = v.offset;
    SIZE_T size = v.size;
    const LONG status = map ? map(ram, process, &base, 0, 0, &offset, &size, 2 /* ViewUnmap */, 0, PAGE_READWRITE) : -1;
    if (status < 0)
    {
        Log("memory: NtMapViewOfSection status 0x%08lX", static_cast<unsigned long>(status));
        return nullptr;
    }
    return base;
}
}

bool GuestMemoryMapped()
{
    // Set by the launcher for the child only; without it something else may sit at these
    // addresses (a read-only system mapping can start exactly at 0x00100000).
    if (!GetEnvironmentVariableW(L"GT4_GUEST_PROCESS", nullptr, 0))
        return false;
    MEMORY_BASIC_INFORMATION mbi{};
    for (const View& v : Views())
        if (!VirtualQuery(Ptr(v.address), &mbi, sizeof(mbi)) || mbi.Type != MEM_MAPPED || mbi.AllocationBase != Ptr(v.address) ||
            mbi.RegionSize < v.size || mbi.Protect != PAGE_READWRITE)
        {
            Log("memory: guest RAM view at 0x%08X is missing in the game process", v.address);
            return false;
        }
    // A write through the cached address must be visible through both uncached mirrors.
    volatile uint32_t* probe = reinterpret_cast<volatile uint32_t*>(Ptr(kRamFirst));
    const uint32_t old = *probe;
    *probe = 0x47543450;
    const bool mirrored = *reinterpret_cast<volatile uint32_t*>(Ptr(kUncachedMirror + kRamFirst)) == 0x47543450 &&
                          *reinterpret_cast<volatile uint32_t*>(Ptr(kUncachedAccelMirror + kRamFirst)) == 0x47543450;
    *probe = old;
    if (!mirrored)
        Log("memory: RAM mirrors do not alias");
    return mirrored;
}

namespace
{
constexpr DWORD64 kCfgOff = 2ull << 40, kCfgBits = 3ull << 40; // PROCESS_CREATION_MITIGATION_POLICY_CONTROL_FLOW_GUARD_*

// Starts the game process suspended, with Control Flow Guard off: forced on in Windows' exploit protection, it reserves
// 64 MB from the bottom of the new process's addresses, over the guest's RAM, every time. The exe isn't built for it.
// GT4_TEST_ASLR=<hex>: also start it under these PROCESS_CREATION_MITIGATION_POLICY bits (test runs of what Windows'
// exploit protection settings do: 100 = Mandatory ASLR, 10000 = Bottom-up ASLR, 10100 = both, 10000000000 = CFG)
BOOL StartSuspended(const wchar_t* exe, bool wine, PROCESS_INFORMATION& pi)
{
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(STARTUPINFOW);
    DWORD64 policy = 0;
    char buf[32];
    if (GetEnvironmentVariableA("GT4_TEST_ASLR", buf, sizeof(buf)))
        policy = strtoull(buf, nullptr, 16);
    if (!(policy & kCfgBits))
        policy |= kCfgOff;
    // Data Execution Prevention has to be asked for too: a policy list without it turns it off, whatever the exe says.
    // The crash handler needs it: a call to a PS2 code address must fault, and Windows keeps its thread tables at some
    // of those addresses.
    policy |= PROCESS_CREATION_MITIGATION_POLICY_DEP_ENABLE;
    if (!wine)
    {
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        std::vector<char> list(size);
        const auto attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(list.data());
        if (InitializeProcThreadAttributeList(attributes, 1, 0, &size))
        {
            BOOL started = FALSE;
            if (UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY, &policy, sizeof(policy), nullptr, nullptr))
            {
                si.lpAttributeList = attributes;
                si.StartupInfo.cb = sizeof(si);
                started = CreateProcessW(exe, GetCommandLineW(), nullptr, nullptr, TRUE, CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT,
                                         nullptr, nullptr, &si.StartupInfo, &pi);
                si.lpAttributeList = nullptr;
                si.StartupInfo.cb = sizeof(STARTUPINFOW);
            }
            DeleteProcThreadAttributeList(attributes);
            if (started)
                return TRUE;
        }
    }
    return CreateProcessW(exe, GetCommandLineW(), nullptr, nullptr, TRUE, CREATE_SUSPENDED, nullptr, nullptr, &si.StartupInfo, &pi);
}

bool HasControlFlowGuard(HANDLE process)
{
    PROCESS_MITIGATION_CONTROL_FLOW_GUARD_POLICY cfg{};
    return GetProcessMitigationPolicy(process, ProcessControlFlowGuardPolicy, &cfg, sizeof(cfg)) && cfg.EnableControlFlowGuard;
}

// Maps the guest's memory into the suspended game process. False: something already sits at one of the addresses
// (said in the log if tell).
bool MapGuest(HANDLE ram, HANDLE process, bool wine, bool tell)
{
    for (const View& v : Views())
        if (MapViewInto(ram, process, v, wine) != Ptr(v.address))
        {
            if (tell)
            {
                Log("memory: cannot map 0x%08X-0x%08X into the game process (%lu)", v.address, v.address + v.size, GetLastError());
                LogOccupant(process, v.address, v.size);
            }
            return false;
        }
    if (VirtualAllocEx(process, Ptr(kScratchpad), 64u << 10, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) != Ptr(kScratchpad))
    {
        if (tell)
        {
            Log("memory: cannot allocate the scratchpad at 0x%08X (%lu)", kScratchpad, GetLastError());
            LogOccupant(process, kScratchpad, 64u << 10);
        }
        return false;
    }
    // Hardware register windows as plain memory: EE registers (timers, DMAC, INTC, VIF/GIF
    // FIFOs), VU micro/data memory, GS privileged registers. The native device thread
    // (src/hal/devices.cpp) acts on what the game writes there, as the hardware runs beside the CPU.
    for (const auto& [address, size] : kWindows)
    {
#if GT4_SPECII
        // Spec II: each window is a section seen at its address and through KSEG1 (0xA0000000 + address),
        // where the game's translated library code also writes registers.
        HANDLE window = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, size, nullptr);
        bool ok = window != nullptr;
        for (const uint32_t at : { address, 0xA0000000u + address })
            if (ok && MapViewInto(window, process, View{ at, 0, size }, wine) != Ptr(at))
            {
                if (tell)
                {
                    Log("memory: cannot map the register window at 0x%08X (%lu)", at, GetLastError());
                    LogOccupant(process, at, size);
                }
                ok = false;
            }
        if (window)
            CloseHandle(window);
        if (!ok)
            return false;
#else
        if (VirtualAllocEx(process, Ptr(address), size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) != Ptr(address))
        {
            if (tell)
            {
                Log("memory: cannot allocate the register window at 0x%08X (%lu)", address, GetLastError());
                LogOccupant(process, address, size);
            }
            return false;
        }
#endif
    }
    return true;
}
}

int RunWithGuestMemory()
{
    const bool wine = UnderWine();
    HANDLE ram = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, GuestRamSize(), nullptr);
    if (!ram)
    {
        Log("FATAL: no memory for the game (CreateFileMapping error %lu).", GetLastError());
        return 3;
    }
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    PROCESS_INFORMATION pi{};
    SetEnvironmentVariableW(L"GT4_GUEST_RAM_MB", std::to_wstring(GuestRamSize() >> 20).c_str());
    // Bottom-up ASLR forced on in Windows' exploit protection puts the new process's stack and tables anywhere in the
    // first 20 MB or so, over the guest's RAM about four times in five: start it again until they miss. (Mandatory
    // ASLR would move the exe there too, every time; linked /FIXED, it can't be moved.)
    const ULONGLONG giveUp = GetTickCount64() + 15000;
    for (int tries = 1;; tries++)
    {
        SetEnvironmentVariableW(L"GT4_GUEST_PROCESS", std::to_wstring(tries).c_str()); // inherited by the child only
        const BOOL started = StartSuspended(exe, wine, pi);
        const DWORD error = GetLastError();
        SetEnvironmentVariableW(L"GT4_GUEST_PROCESS", nullptr);
        if (!started)
        {
            Log("FATAL: Windows wouldn't start the game's own process (error %lu).", error);
            return 3;
        }
        const bool last = tries >= 200 || GetTickCount64() >= giveUp;
        if (MapGuest(ram, pi.hProcess, wine, tries == 1 || last))
            break;
        const bool cfg = !wine && HasControlFlowGuard(pi.hProcess); // takes the same addresses every time
        TerminateProcess(pi.hProcess, 3);
        WaitForSingleObject(pi.hProcess, 2000);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        if (cfg)
        {
            Log("FATAL: Windows' Control Flow Guard is forced on and takes the memory addresses the game needs. In Windows "
                "Security, open App & browser control, Exploit protection settings, Program settings, add %ls and override "
                "Control flow guard (CFG) to Off for it.", wcsrchr(exe, L'\\') ? wcsrchr(exe, L'\\') + 1 : exe);
            return 3;
        }
        if (last)
        {
            Log("FATAL: the memory addresses the game needs are already taken in its process (%d tries). Antivirus or "
                "overlay programs can cause this, and so can forced ASLR in Windows Security's Exploit protection. "
                "Send a report from the Report tab.", tries);
            return 3;
        }
    }
    CloseHandle(ram); // the child's views keep the section alive
    Log("memory: guest RAM mapped into the game process (pid %lu), starting it", pi.dwProcessId);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 3;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return int(code);
}
}

// game code (src/game/override/libstream/unit_005676B0/func_00575C78.cpp): the end of guest RAM
extern "C" unsigned gt4_guest_ram_top(void)
{
    return hal::GuestRamSize();
}
