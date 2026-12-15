#pragma once

#include <cstdint>
#include <filesystem>
#include <vector>

namespace hal
{
// A file out of GT4.VOL, the disc's big archive ("music/us/map.ins"); empty when it is not there.
// For the port's own reading: the game has its own way in. Safe from any thread.
std::vector<uint8_t> DiscVolumeFile(const char* path);
// Where that file is: its byte offset in the disc image, and its size. False when it is not there.
bool DiscVolumeWhere(const char* path, uint64_t& at, uint32_t& bytes);

// Mods: files in this folder, by the volume's own paths (mods/projects/slide/slide.adc), take the place of the
// volume's files of those names, at any size. Set the folder at start-up; the disc's server puts them in place
// once the image is open (DiscModsStart), before the game reads.
void DiscModsFolder(const std::filesystem::path& dir);
void DiscModsStart();
}
