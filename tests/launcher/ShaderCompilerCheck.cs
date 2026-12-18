// ShaderCompiler.Problem: the Linux launcher starts the game only with Microsoft's d3dcompiler_47.dll beside it, of the
// game's architecture. It used to start it anyway, Wine's builtin compiled the shaders, the native renderer stayed off and
// the race HUD's numbers were invisible. GT4_D3DCOMPILER_X64, _X86 and _WINE add the real DLLs to the checks.
using GT4Launcher;

var failed = 0;
void Check(bool ok, string what)
{
    if (ok) return;
    Console.WriteLine($"FAIL {what}");
    failed++;
}

// a PE file's first bytes: MZ, the PE header at 0x80 with this machine, Wine's mark in the DOS stub or not
static byte[] Pe(ushort machine, bool wine = false)
{
    var b = new byte[0x200];
    b[0] = (byte)'M'; b[1] = (byte)'Z';
    BitConverter.GetBytes(0x80).CopyTo(b, 0x3C);
    if (wine) "Wine builtin DLL"u8.ToArray().CopyTo(b, 0x40);
    "PE\0\0"u8.ToArray().CopyTo(b, 0x80);
    BitConverter.GetBytes(machine).CopyTo(b, 0x84);
    return b;
}

var root = Directory.CreateTempSubdirectory("gt4-shadercompiler-").FullName;
try
{
    string Dir(string name, byte[] exe, byte[]? dll)
    {
        var d = Directory.CreateDirectory(Path.Combine(root, name)).FullName;
        File.WriteAllBytes(Path.Combine(d, "gt4pc.exe"), exe);
        if (dll is not null) File.WriteAllBytes(Path.Combine(d, ShaderCompiler.Dll), dll);
        return Path.Combine(d, "gt4pc.exe");
    }
    var missing = ShaderCompiler.Problem(Dir("missing", Pe(0x8664), null));
    Check(missing is not null && missing.Contains("isn't beside gt4pc.exe"), $"no DLL: {missing}");
    var wine = ShaderCompiler.Problem(Dir("wine", Pe(0x8664), Pe(0x8664, wine: true)));
    Check(wine is not null && wine.Contains("Wine's own"), $"Wine's builtin: {wine}");
    var arch = ShaderCompiler.Problem(Dir("arch", Pe(0x8664), Pe(0x14C)));
    Check(arch is not null && arch.Contains("32-bit") && arch.Contains("64-bit"), $"x86 DLL, x64 game: {arch}");
    var junk = ShaderCompiler.Problem(Dir("junk", Pe(0x8664), new byte[100]));
    Check(junk is not null && junk.Contains("isn't a Windows DLL"), $"not a PE: {junk}");
    Check(ShaderCompiler.Problem(Dir("ok64", Pe(0x8664), Pe(0x8664))) is null, "Microsoft's, x64 game");
    Check(ShaderCompiler.Problem(Dir("ok86", Pe(0x14C), Pe(0x14C))) is null, "Microsoft's, x86 game");

    // the real DLLs
    var real = 0;
    foreach (var (env, machine, good) in new[] { ("GT4_D3DCOMPILER_X64", (ushort)0x8664, true), ("GT4_D3DCOMPILER_X86", (ushort)0x14C, true), ("GT4_D3DCOMPILER_WINE", (ushort)0x8664, false) })
        if (Environment.GetEnvironmentVariable(env) is { Length: > 0 } path)
        {
            var exe = Dir("real" + real++, Pe(machine), File.ReadAllBytes(path));
            var p = ShaderCompiler.Problem(exe);
            Check(good ? p is null : p is not null, $"{env} ({path}): {p ?? "accepted"}");
        }
    Console.WriteLine($"{(failed == 0 ? "PASS" : "FAIL")} ({real} real DLLs)");
}
finally
{
    Directory.Delete(root, true);
}
return failed == 0 ? 0 : 1;
