// Texture packs made for PCSX2 (the textures folder beside the exe): the pictures found there, and which
// of them replaces a texture the game draws. PCSX2 names a picture by hashes of the GS memory the texture
// is read from, so the same names are worked out here, on the GS back thread, where that memory is at hand.
// The naming follows GT3 Revisited's reading of it (MIT, third_party/gt3-revisited/LICENSE).
#pragma once
#include <cstdint>
#include <filesystem>
#include <string>

#include "hal/gs_tex.h"

namespace hal
{
// Looks through dir (any depth, "dumps" folders apart) on a thread of its own.
void PackStart(const std::filesystem::path& dir);
// true once pictures were found
bool PackOn();
int PackCount();
std::filesystem::path PackFile(int picture);

// Back thread: the picture for the texture a primitive draws, whose decoded pixels hash to texHash, with this
// TEX0 and CLAMP: its number * 4 + the axes CLAMP cuts a part out of the texture along (1 U, 2 V; the picture
// is of that part alone), or -1.
int PackFind(const uint8_t* mem, const GsClut& clut, uint64_t tex0, uint64_t clamp, uint64_t texHash);
}
