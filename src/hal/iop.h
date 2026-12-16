// The IOP side, natively (src/hal/iop.cpp).
#pragma once
#include "hal/game_abi.h"
#include <cstdint>

namespace hal
{
// A native RPC server: answers function `fno` with `send` in and `recv` out, returns 0 on success.
using RpcServer = int (*)(uint32_t fno, void* send, uint32_t ssize, void* recv, uint32_t rsize);

void RegisterRpcServer(uint32_t sid, RpcServer server);
bool BindRpc(uint32_t client, uint32_t sid);
int CallRpc(uint32_t client, uint32_t fno, uint32_t mode, void* send, uint32_t ssize, void* recv, uint32_t rsize);
// An EE address as a host address. Guest RAM is identity-mapped, so only the EE's uncached mirrors of it
// (0x2xxxxxxx, 0x3xxxxxxx) lose their top bits. Windows can put the game's native stacks and heap there
// too: those are host addresses already and stay as they are.
uint32_t EeAddress(uint32_t address);
// The IOP's 2 MB of RAM: what sceSifSetDma sends lands here (the sound driver's banks and streams)
constexpr uint32_t kIopRamBytes = 2u << 20;
uint8_t* IopRam();
// sceSifSetDma: n transfers {EE address, IOP address, size, mode}
void SifSetDma(const uint32_t* transfers, uint32_t n);
}

extern "C"
{
// called from the game library's native SIF layer (src/game/runtime/sif_native.c)
int GT4_GAME_ABI gt4_sif_bind(uint32_t client, uint32_t sid);
int GT4_GAME_ABI gt4_sif_call(uint32_t client, uint32_t fno, uint32_t mode, void* send, uint32_t ssize, void* recv, uint32_t rsize);
}

namespace hal
{
void CdvdInit(const wchar_t* disc); // src/hal/iop_cdvd.cpp
void PadInit(); // src/hal/iop_pad.cpp
void PadStop(); // the same: the controller's motors still and triggers free, before the process ends
int LgDevRpc(uint32_t fno, void* send, uint32_t ssize, void* recv, uint32_t rsize); // src/hal/iop_lgdev.cpp
void PdiInit(); // src/hal/iop_cdvd.cpp
void PdiClock(); // the same: the clock in the game's memory, kept up to date from the VBLANK thread
void McInit(); // src/hal/iop_mc.cpp
void SoundInit(); // src/hal/iop_sound.cpp
void BgmInit(); // src/hal/iop_bgm.cpp
// Where a stream lives on the disc: a named file (read from `sector` * 2048 into it) or, with an
// empty path, the raw disc from that sector; `bytes` long. Byte offset and size into the image.
bool DiscLocate(const char* rawPath, uint32_t sector, uint32_t bytes, uint64_t& base, uint64_t& size);
bool DiscRead(uint64_t offset, void* dst, uint32_t bytes);
uint64_t DiscSize(); // the image's length in bytes
void DiscSetOverlay(void (*overlay)(uint64_t offset, void* out, size_t size)); // see IsoImage::SetOverlay
}
