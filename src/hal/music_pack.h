#pragma once
#include <filesystem>

namespace hal
{
// Reads the extra menu songs: <page>.sqt and <page>.ins pairs in dir (map.sqt, map.ins for the
// World Map), in the game's own formats; and starts on the MIDI files in the midi folder beside dir, for any page, and in
// midi/<page> (GT4_MIDI_DIR: another folder, for test runs).
// Called once at startup; no folders, no extra songs.
void MusicPackStart(const std::filesystem::path& dir);
}
