using GT4Launcher;
using System.Text.Json;

var dir = Directory.CreateTempSubdirectory("gt4-profile-test");
var path = Path.Combine(dir.FullName, "gt4.ini");
void Check(bool ok, string description)
{
    if (!ok) throw new Exception(description);
}
GameSettings Read(string text)
{
    File.WriteAllText(path, text);
    return GameSettings.Load(path);
}
try
{
    void CheckEnhanced(GameSettings fresh)
    {
        Check(fresh.Profile == "enhanced" && fresh.PhysicsHz == 360 && fresh.NativeLines && fresh.RenderScale == 0 && !fresh.FrameInterpolation, "enhanced timing");
        Check(fresh.Aspect == "native" && fresh.Ultrawide && fresh.TexturePacks && !fresh.Deflicker && fresh.Clarity && fresh.SharpUi && fresh.CarDetail == "high", "enhanced image");
        Check(fresh.ClearSound && fresh.ChaseCamera && fresh.LookCamera && fresh.TriggerEffects && fresh.ShowroomRotate, "controls and filter");
        Check(!fresh.SsLighting && !fresh.RtShadows && fresh.PaintCoat == 0 && !fresh.Tonemap && !fresh.Hdr && !fresh.SharpTextures && fresh.Msaa == 0, "optional effects");
    }
    CheckEnhanced(new GameSettings());
    CheckEnhanced(GameSettings.Load(path));
    CheckEnhanced(Read("disc = GT4.iso\n"));
    CheckEnhanced(Read("settings_version = 4\nwidth = 1024\n"));
    CheckEnhanced(Read("profile = unknown\n"));
    CheckEnhanced(Read("profile = enhanced\n"));
    var hd = Read("profile = original_hd\n");
    Check(hd.PhysicsHz == 60 && hd.Aspect == "4:3" && hd.NativeLines && hd.RenderScale == 0 && hd.Deflicker && !hd.SharpUi && !hd.LookCamera, "explicit Original HD");
    Check(Read("settings_version = 3\n").PhysicsHz == 360, "legacy implicit values");
    var old = Read("settings_version = 3\nphysics_hz = 60\nsound_filter = ps2\nlook_camera = false\nmsaa = 4\ncustom_key = test\n");
    old.Save(path);
    var saved = GameSettings.Load(path);
    Check(saved.Profile == "enhanced" && saved.PhysicsHz == 60 && saved.Clarity && saved.ChaseCamera && !saved.LookCamera && !saved.ClearSound, "legacy overrides");
    Check(saved.Msaa == 4 && File.ReadAllText(path).Contains("custom_key = test"), "retain other preferences");
    var custom = Read("physics_hz = 120\nprofile = enhanced\nprofile = original\nsharp_ui = true\n");
    Check(custom.PhysicsHz == 120 && custom.SharpUi && custom.RenderScale == 1 && !custom.NativeLines, "profile before overrides, last profile wins");
    foreach (var name in new[] { "original", "original_hd", "enhanced" })
    {
        var s = Read($"profile = {name}\n");
        s.Save(path);
        var loaded = GameSettings.Load(path);
        Check(loaded.Profile == name && loaded.PhysicsHz == s.PhysicsHz && loaded.NativeLines == s.NativeLines && loaded.RenderScale == s.RenderScale, name);
        var patch = JsonSerializer.SerializeToElement(GameSettings.ProfilePatch(name), JsonSerializerOptions.Web);
        Check(patch.GetProperty("profile").GetString() == name && !patch.TryGetProperty("disc", out _) && !patch.TryGetProperty("resolution", out _), "preset scope");
        var actual = JsonSerializer.SerializeToElement(loaded, JsonSerializerOptions.Web);
        foreach (var field in patch.EnumerateObject())
            Check(JsonElement.DeepEquals(field.Value, actual.GetProperty(field.Name)), $"{name} round trip of {field.Name}");
    }
    Console.WriteLine("Launcher profile tests passed");
}
finally { dir.Delete(true); }
