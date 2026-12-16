#pragma once
// New cars, makers and rims (docs/MODS.md, "New cars"): mods made for GT3 Revisited and GT4 Revisited. A mod describes
// a car in cars/<label>.ini, a maker in makers/<key>.ini, a rim in wheels/<label>.ini, with glTF models and pictures.
// From them the files GT4 would have had are made in memory: the rows in its tables, the lists in its menus' scripts,
// the models and pictures. disc_volume.cpp hands them to the game with the disc's own.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace mods
{
using Bytes = std::vector<uint8_t>;
using Reader = std::function<Bytes(const std::string&)>; // a file of GT4.VOL, unpacked; empty: not there

// Every file the mods in dir need, by its path in GT4.VOL. cache: where the made models are kept for the next start.
// The game's data has to be in its memory (its lists of makers are read).
std::map<std::string, Bytes> BuildCars(const std::filesystem::path& dir, const Reader& read, const std::filesystem::path& cache);

// A mod's mod.ini: its priority (the higher one's file is used; 0 without one), and whether it is for this disc
struct ModInfo
{
    int priority = 0;
    bool ours = true, any = false; // any: there is a mod.ini
};
ModInfo ReadModInfo(const std::filesystem::path& folder);
}
