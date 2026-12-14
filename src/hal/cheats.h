#pragma once
#include <filesystem>

namespace hal
{
// the memory card's folder (iop_mc.cpp)
std::filesystem::path CardRoot();
// the card's cheats (cheats.cpp): the PC's own file, kept out of what the game sees on the card
inline constexpr const char* kCheatsFile = "cheats.ini";
}
