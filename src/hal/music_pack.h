#pragma once
#include <filesystem>

namespace hal
{
// Reads the extra menu songs: <page>.sqt and <page>.ins pairs in dir (map.sqt, map.ins for the
// World Map), in the game's own formats. Called once at startup; no folder, no extra songs.
void MusicPackStart(const std::filesystem::path& dir);
}
