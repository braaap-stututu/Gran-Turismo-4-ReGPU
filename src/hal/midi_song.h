#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace hal
{
// A song in the game's own form: its .sqt (notes) and .ins (instruments)
struct GameSong
{
    std::vector<uint8_t> sqt, ins;
};

// Makes one from a MIDI file and a DLS instrument set (Windows' gm.dls). False with the reason in
// note; with true, note may still say what was left out. maxSqt: the most bytes the notes may take.
bool MakeMidiSong(const std::vector<uint8_t>& midi, const std::vector<uint8_t>& dls, size_t maxSqt, GameSong& out, std::string& note);
}
