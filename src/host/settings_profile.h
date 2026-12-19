#pragma once
#include "settings.h"
#include <cstdlib>

// Files predating profiles can rely on omitted settings as well as explicit
// ones. A disc or memory-card path alone can be written before the first run.
struct SettingsProfile
{
    unsigned long version = 0;
    bool configured = false;
    std::string name;

    void Note(const std::string& key, const std::string& value)
    {
        if (key == "profile") name = value;
        else if (key == "settings_version") version = std::strtoul(value.c_str(), nullptr, 10);
        else if (key != "disc" && key != "memory_card") configured = true;
    }
    bool Explicit() const { return name == "original" || name == "original_hd" || name == "enhanced"; }
    bool Legacy() const { return !Explicit() && version < 4 && (version || configured); }
    Settings Defaults() const
    {
        Settings s;
        if (name == "original")
        {
            s.profile = Profile::Original;
            s.nativeLines = false;
            s.renderScale = 1;
        }
        else if (name == "enhanced" || Legacy())
        {
            s.profile = Profile::Enhanced;
            s.physicsHz = 360;
            s.aspect = AspectMode::Native;
            s.carDetail = 1;
            s.sharpHud = s.ultrawide = s.texturePacks = s.clarity = true;
            s.deflicker = false;
            s.clearSound = s.triggerEffects = s.lookCamera = s.showroomRotate = s.chase.inCycle = true;
        }
        return s;
    }
    void Migrate(Settings& s) const
    {
        if (!Legacy()) return;
        // Preserve the migration an existing install already applied on load.
        if (version < 2)
        {
            if (s.physicsHz == 60) s.physicsHz = 360;
            s.frameInterpolation = false;
        }
        if (version < 3) s.clearSound = true;
    }
};

inline const char* ProfileName(Profile p)
{
    return p == Profile::Original ? "original" : p == Profile::Enhanced ? "enhanced" : "original_hd";
}
