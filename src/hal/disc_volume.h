#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace hal
{
// A file out of GT4.VOL, the disc's big archive ("music/us/map.ins"); empty when it is not there.
// For the port's own reading: the game has its own way in. Safe from any thread.
std::vector<uint8_t> DiscVolumeFile(const char* path);
// Where that file is: its byte offset in the disc image, and its size. False when it is not there.
bool DiscVolumeWhere(const char* path, uint64_t& at, uint32_t& bytes);

// Every file's path in it, sorted.
std::vector<std::string> DiscVolumeList();
// A file (or every file of a folder) copied out to outDir/<its path>, unpacked: what a mod starts from. How many;
// -1 when one could not be written.
int DiscVolumeCopyOut(const std::string& path, const std::filesystem::path& outDir);

// Mods (docs/MODS.md): files in this folder, by the volume's own paths, take the place of the volume's files of
// those names, at any size: mods/<a mod's folder>/projects/slide/slide.adc, or mods/projects/slide/slide.adc. Two
// mods with the same file: the higher priority in their mod.ini wins, then the folder later in the alphabet, and files
// straight in mods win over all. New cars, makers and rims: hal/mod_cars.h. Set the folder at start-up; the disc's
// server puts them in place once the image is open (DiscModsStart), before the game reads.
void DiscModsFolder(const std::filesystem::path& dir);
void DiscModsStart();
// The files the mods add to the volume (new cars' and so on) written to a folder, to look at. Their paths.
std::vector<std::string> DiscModsCopyOut(const std::filesystem::path& outDir);
}
