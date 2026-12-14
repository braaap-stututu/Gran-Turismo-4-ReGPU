// Optional cheats, per memory card: cheats.ini in the card's folder, written by the launcher's Saves page and read
// once at the first use. The game's code asks for each one (GT4: the overrides of func_0043AF68 and its neighbours,
// func_0042EA80 and func_00430D20; Spec II: src/specii/rt/cheats.c).
//   [cheats]
//   infinite_money=1   GT Mode: credits read as 99,999,999, and buying costs nothing
//   all_licenses=1     GT Mode: every licence test counts as passed
//   arcade_unlock=1    Arcade: every car and course is open
#include "hal/game_abi.h"
#include <windows.h>

#include "hal/cheats.h"
#include "host/log.h"

namespace
{
struct Cheats
{
    bool money, licences, arcade;
};

const Cheats& Get()
{
    static const Cheats c = [] {
        const std::wstring file = (hal::CardRoot() / hal::kCheatsFile).wstring();
        const auto on = [&](const wchar_t* key) { return GetPrivateProfileIntW(L"cheats", key, 0, file.c_str()) != 0; };
        const Cheats c{ on(L"infinite_money"), on(L"all_licenses"), on(L"arcade_unlock") };
        if (c.money || c.licences || c.arcade)
            Log("cheats: infinite money %d, all licences %d, Arcade unlocked %d", int(c.money), int(c.licences), int(c.arcade));
        return c;
    }();
    return c;
}
}

extern "C" int GT4_GAME_ABI gt4_cheat_money_host(void) { return Get().money; }
extern "C" int GT4_GAME_ABI gt4_cheat_arcade_host(void) { return Get().arcade; }

// GT Mode's licence tests as passed. An event's record is one word (func_00430958 clears it, func_00430A58 updates it):
//   bits 0-3 kind (0 never tried, 1 licence), 4-7 best result (9 gold, 10 silver, 11 bronze, 12 passed, above: failed),
//   8-11 last result, 12-15 and 16-23 others, 24-31 unused and saved as they are.
// 12 is what the game gives for a licence brought over from GT4 Prologue (func_001D4698): passed, no medal. A test with
// no pass gets it here, with 0xA0 + its own best result in the unused byte, so that without the cheat the next look puts
// the record back. A medal won meanwhile is better than 12 and stays.
extern "C" void GT4_GAME_ABI gt4_cheat_licence_record(const char* name, unsigned* rec)
{
    unsigned r, best;
    if (!rec || name[0] != 'l' || (name[1] != '0' && name[1] != 'i') || name[3] != '0' || name[4] != '0')
        return;
    if (!(name[1] == '0' ? name[2] == 'b' || name[2] == 'a' || name[2] == 's' : name[2] == 'b' || name[2] == 'a'))
        return; /* l0b l0a lib lia l0s: the licences (l0m is the missions) */
    r = *rec;
    best = r >> 4 & 15;
    if (Get().licences)
    {
        if ((r & 15) == 0)
            *rec = (r & 0x00FFF000) | 0xAF000CC1;
        else if ((r & 15) == 1 && best > 12)
            *rec = (r & 0x00FFFF0F) | 0xC0 | (0xA0 | best) << 24;
    }
    else if ((r & 15) == 1 && best == 12 && r >> 28 == 0xA)
    {
        best = r >> 24 & 15;
        *rec = best == 15 ? (r & 0x00FF0000) | 0xFFF0 : (r & 0x00FFFF0F) | best << 4;
    }
}
