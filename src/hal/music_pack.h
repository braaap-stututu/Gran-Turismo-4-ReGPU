#pragma once
#include <filesystem>

namespace hal
{
// Reads the extra menu songs: <page>.sqt and <page>.ins pairs in dir (map.sqt, map.ins for the
// World Map), in the game's own formats; and starts on the MIDI files in midi, for any page, and in midi/<page>.
// Called once at startup; no folders, no extra songs.
void MusicPackStart(const std::filesystem::path& dir, const std::filesystem::path& midi);
}
