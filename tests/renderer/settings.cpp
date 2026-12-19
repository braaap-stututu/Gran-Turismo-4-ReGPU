#include "host/settings_profile.h"
#include <cassert>

int main()
{
    SettingsProfile p;
    p.Note("disc", "game.iso");
    Settings s = p.Defaults();
    p.Migrate(s);
    assert(s.profile == Profile::OriginalHD && s.renderScale == 0 && s.nativeLines);
    assert(s.physicsHz == 60 && !s.frameInterpolation && s.deflicker && !s.clearSound);
    assert(s.aspect == AspectMode::Classic && !s.ultrawide && !s.clarity && s.carDetail == 0);
    assert(!s.sharpHud && !s.texturePacks && !s.lookCamera && !s.chase.inCycle && !s.triggerEffects);
    assert(!s.ssLighting && !s.paintCoat && !s.rtShadows && !s.sharpTextures && !s.msaa && !s.hdr);
    p.Note("settings_version", "3");
    s = p.Defaults();
    assert(s.physicsHz == 360 && s.clarity && s.lookCamera && s.chase.inCycle && s.clearSound);
    s.physicsHz = 60;
    s.clearSound = false;
    p.Migrate(s);
    assert(s.physicsHz == 60 && !s.clearSound);
    p.Note("profile", "original");
    s = p.Defaults();
    p.Migrate(s);
    assert(s.renderScale == 1 && !s.nativeLines && s.physicsHz == 60);
    p.Note("profile", "enhanced");
    assert(p.Defaults().physicsHz == 360);
    p.Note("profile", "original_hd");
    assert(!p.Defaults().clarity);

    // Saving F6 cannot change other preferences or freeze inherited values.
    const SettingsProfile::Keys sharp{{"sharp_textures", "true"}};
    for (const char* version : {"3", "4", "5"})
    {
        SettingsProfile disk;
        disk.Note("settings_version", version);
        auto edit = sharp;
        disk.PrepareSave(edit, s);
        assert(edit == sharp);
    }
    SettingsProfile disk;
    disk.Note("disc", "game.iso");
    auto edit = sharp;
    disk.PrepareSave(edit, s);
    assert(edit.size() == 2 && edit.back().first == "settings_version" && edit.back().second == "4");
    disk.Note("profile", "enhanced");
    edit = sharp;
    disk.PrepareSave(edit, s);
    assert(edit == sharp);

    SettingsProfile old;
    old.Note("physics_hz", "60");
    s = old.Defaults();
    old.Migrate(s);
    edit = {{"sound_filter", "ps2"}};
    old.PrepareSave(edit, s);
    assert((edit == SettingsProfile::Keys{{"sound_filter", "ps2"}, {"settings_version", "4"},
        {"profile", "enhanced"}, {"physics_hz", "360"}, {"frame_interpolation", "false"}}));
    old.Note("settings_version", "2");
    edit = sharp;
    old.PrepareSave(edit, s);
    assert(edit.size() == 4 && edit.back().first == "sound_filter" && edit.back().second == "clear");
}
