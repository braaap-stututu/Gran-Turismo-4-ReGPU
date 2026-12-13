// A texture pack's picture read from its file (PNG and JPG through WIC, DDS as it is): off the render thread.
#pragma once
#include <dxgiformat.h>

#include <cstdint>
#include <filesystem>
#include <vector>

struct PackLevel { uint32_t w = 0, h = 0, pitch = 0, rows = 0; size_t at = 0; }; // rows: of blocks in a compressed format
struct PackImage
{
    DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
    std::vector<PackLevel> levels; // the largest first
    std::vector<uint8_t> bytes;
};
// maxSide: a larger picture is shrunk to it. False: not a picture this reads (why says what is wrong).
bool LoadPackImage(const std::filesystem::path& file, uint32_t maxSide, PackImage& out, const char*& why);
