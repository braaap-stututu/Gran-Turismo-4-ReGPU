#pragma once

#include <array>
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

// The game's own instruments: the .ins banks of its menu music, as they are on the disc
using GameBanks = std::array<std::vector<uint8_t>, 11>;
const char* GameBankPath(size_t i); // in GT4.VOL

// Makes one from a MIDI file, played on those. False with the reason in note; with true, note may
// still say what was left out. maxSqt: the most bytes the notes may take.
bool MakeMidiSong(const std::vector<uint8_t>& midi, const GameBanks& banks, size_t maxSqt, GameSong& out, std::string& note);
}
