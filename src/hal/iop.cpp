// The IOP side, natively (docs/ARCHITECTURE.md, "HAL").
//
// On the console the EE reaches the I/O processor's modules (file system, CD/DVD, pad, memory
// card, sound) through SIF remote procedure calls: sceSifBindRpc(client, server id) once, then
// sceSifCallRpc(client, function, mode, send, ssize, recv, rsize, end, arg). There is no IOP here:
// the EE-side entry points (src/game/runtime/sif_native.c) call into this file, which answers each
// server's calls with native code (src/hal/iop_*.cpp).
#include "hal/game_abi.h"
#include "hal/iop.h"

#include <windows.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>

#include "host/log.h"

extern "C" unsigned GT4_GAME_ABI gt4_guest_ram_top(void); // hal/memory.cpp

namespace
{
std::mutex g_mutex;
std::map<uint32_t, hal::RpcServer> g_servers;
std::map<uint32_t, uint32_t> g_clients; // client struct address -> server id
std::set<uint64_t> g_unknownCalls;
}

namespace hal
{
void RegisterRpcServer(uint32_t sid, RpcServer server)
{
    std::lock_guard lock(g_mutex);
    g_servers[sid] = server;
}

bool BindRpc(uint32_t client, uint32_t sid)
{
    std::lock_guard lock(g_mutex);
    g_clients[client] = sid;
    const bool known = g_servers.count(sid) != 0;
    Log("iop: bind client %08X to server %08X%s", client, sid, known ? "" : " (no native server yet)");
    return true;
}

uint8_t* IopRam()
{
    static uint8_t* ram = static_cast<uint8_t*>(calloc(kIopRamBytes, 1));
    return ram;
}

uint32_t EeAddress(uint32_t address)
{
    if ((address >> 28) != 2 && (address >> 28) != 3)
        return address;
    const NT_TIB* tib = reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
    if (address >= uintptr_t(tib->StackLimit) && address < uintptr_t(tib->StackBase))
        return address;
    const uint32_t ram = address & 0x0FFFFFFF;
    return ram < gt4_guest_ram_top() ? ram : address;
}

void SifSetDma(const uint32_t* t, uint32_t n)
{
    uint8_t* ram = IopRam();
    for (uint32_t i = 0; i < n; i++, t += 4)
    {
        const uint32_t ee = EeAddress(t[0]);
        const uint32_t iop = t[1] & (kIopRamBytes - 1), size = std::min(t[2], kIopRamBytes - iop);
        memcpy(ram + iop, reinterpret_cast<const uint8_t*>(uintptr_t(ee)), size); // guest memory is mapped at its own addresses
    }
}

int CallRpc(uint32_t client, uint32_t fno, uint32_t mode, void* send, uint32_t ssize, void* recv, uint32_t rsize)
{
    RpcServer server = nullptr;
    uint32_t sid = 0;
    {
        std::lock_guard lock(g_mutex);
        auto c = g_clients.find(client);
        if (c != g_clients.end())
        {
            sid = c->second;
            auto s = g_servers.find(sid);
            if (s != g_servers.end())
                server = s->second;
        }
    }
    if (server)
        return server(fno, send, ssize, recv, rsize);
    std::lock_guard lock(g_mutex);
    if (g_unknownCalls.insert((uint64_t(sid) << 32) | fno).second)
        Log("iop: client %08X: call to server %08X function %08X (send %u, recv %u, mode %u) has no native server; answering zeros", client, sid, fno, ssize, rsize,
            mode);
    if (recv && rsize)
        memset(recv, 0, rsize);
    return 0;
}
}

namespace
{
// The IOP's module loader (loadfile, server 0x80000006). Modules are never loaded here (the EE's
// load calls are native no-ops, src/game/runtime/game_native.c), so stopping and unloading one
// succeed at once. The EE library first asks for the server's version (function 0xFF) and retries
// every call forever unless it is "3000" (or "...."): leaving a GT Mode country page stops its
// media module this way, and answering zeros hung the game there.
int LoadFile(uint32_t fno, void* send, uint32_t ssize, void* recv, uint32_t rsize)
{
    uint32_t out[2] = {0, 0};
    const uint32_t id = send && ssize >= 4 ? *static_cast<const uint32_t*>(send) : 0;
    switch (fno)
    {
    case 0xFF: // version
        memcpy(out, "3000", 4);
        break;
    case 7: // stop module {id, arg length, ...} -> {id, the module's stop result}
        out[0] = id;
        out[1] = 1; // NO_RESIDENT_END
        break;
    case 8: // unload module {id} -> {id}
        out[0] = id;
        break;
    default:
        Log("iop: loadfile function %u (send %u, recv %u) answered with zeros", fno, ssize, rsize);
        break;
    }
    if (recv && rsize)
    {
        memset(recv, 0, rsize);
        memcpy(recv, out, rsize < sizeof out ? rsize : sizeof out);
    }
    return 0;
}
struct LoadFileRegistration
{
    LoadFileRegistration() { hal::RegisterRpcServer(0x80000006, LoadFile); }
} g_loadFileRegistration;
}

extern "C" int GT4_GAME_ABI gt4_sif_bind(uint32_t client, uint32_t sid) { return hal::BindRpc(client, sid) ? 0 : -1; }
extern "C" int GT4_GAME_ABI gt4_sif_call(uint32_t client, uint32_t fno, uint32_t mode, void* send, uint32_t ssize, void* recv, uint32_t rsize)
{
    return hal::CallRpc(client, fno, mode, send, ssize, recv, rsize);
}
