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
}
