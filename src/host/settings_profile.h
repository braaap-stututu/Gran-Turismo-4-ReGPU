#pragma once
#include "settings.h"
#include <cstdlib>
#include <utility>
#include <vector>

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
        if (name == "original" || name == "original_hd")
        {
            s.profile = name == "original" ? Profile::Original : Profile::OriginalHD;
            s.physicsHz = 60;
            s.aspect = AspectMode::Classic;
            s.carDetail = 0;
            s.sharpHud = s.ultrawide = s.texturePacks = s.clarity = false;
            s.deflicker = true;
            s.clearSound = s.triggerEffects = s.lookCamera = s.showroomRotate = s.roofsDown = s.chase.inCycle = false;
            if (s.profile == Profile::Original)
            {
                s.nativeLines = false;
                s.renderScale = 1;
            }
        }
        return s;
    }
    using Keys = std::vector<std::pair<std::string, std::string>>;
    void PrepareSave(Keys& want, const Settings& s) const
    {
        // Partial saves must not turn inherited defaults into explicit overrides.
        // Version 3 already has the desired legacy defaults without any migration.
        if (Explicit() || version >= 3)
            return;
        const auto settle = [&](const char* key, std::string value) {
            for (const auto& entry : want)
                if (entry.first == key)
                    return;
            want.emplace_back(key, std::move(value));
        };
        // A disc-only file would look like a legacy installation after its first edit.
        settle("settings_version", "4");
        if (!Legacy())
            return;
        settle("profile", "enhanced");
        if (version < 2)
        {
            settle("physics_hz", std::to_string(s.physicsHz));
            settle("frame_interpolation", s.frameInterpolation ? "true" : "false");
        }
        settle("sound_filter", s.clearSound ? "clear" : "ps2");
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
