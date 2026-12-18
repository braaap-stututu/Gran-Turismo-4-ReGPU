#pragma once
#include <cstdint>
#include <filesystem>
#include <vector>

// Encodes RGBA8 as an uncompressed PNG in memory, or writes it to disk (debug captures).
std::vector<uint8_t> EncodePng(uint32_t width, uint32_t height, const std::vector<uint8_t>& rgba);
bool WritePng(const std::filesystem::path& path, uint32_t width, uint32_t height, const std::vector<uint8_t>& rgba);
