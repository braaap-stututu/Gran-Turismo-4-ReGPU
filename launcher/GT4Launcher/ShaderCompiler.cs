using System.Text;

namespace GT4Launcher;

/// <summary>
/// Linux: the game compiles its shaders with Microsoft's d3dcompiler_47.dll, which lies beside the exe and is preferred
/// over Wine's own with WINEDLLOVERRIDES (Game.Command). Without it Wine's builtin answers: it can't build the native
/// renderer's vertex shader and draws parts of the race HUD invisible (the position, the lap, the times; src/host/
/// shader_compiler.h). A game started that way looks like it works, so it is not started: the player is told what is missing.
/// </summary>
public static class ShaderCompiler
{
    public const string Dll = "d3dcompiler_47.dll";

    /// <summary>What is wrong with the compiler beside <paramref name="exe"/> for running it under Proton or Wine, or null
    /// when it is Microsoft's (not a Wine builtin) and of the exe's architecture.</summary>
    public static string? Problem(string exe)
    {
        var name = Path.GetFileName(exe);
        var dll = Path.Combine(Path.GetDirectoryName(Path.GetFullPath(exe))!, Dll);
        const string get = "It comes with the Linux release (copy it from there), or from the Windows SDK (Redist\\D3D\\x64 or x86); " +
                           "linux/build.sh puts it there in a source build.";
        if (!File.Exists(dll))
            return $"Microsoft's {Dll} isn't beside {name}. Under Proton the game needs it to compile its shaders: Wine's own " +
                   $"can't build the new renderer's and draws parts of the race HUD invisible. {get}";
        var d = Head(dll);
        if (WineBuiltin(d))
            return $"The {Dll} beside {name} is Wine's own, not Microsoft's: it can't build all of the game's shaders. {get}";
        var dm = Machine(d);
        if (dm is null)
            return $"The {Dll} beside {name} isn't a Windows DLL. {get}";
        var em = File.Exists(exe) ? Machine(Head(exe)) : null;
        if (em is not null && dm != em)
            return $"The {Dll} beside {name} is {Arch(dm.Value)}, the game is {Arch(em.Value)}: Windows would not load it. {get}";
        return null;
    }

    static byte[] Head(string path)
    {
        using var f = File.OpenRead(path);
        var b = new byte[4096];
        var n = f.Read(b, 0, b.Length);
        return b[..n];
    }

    /// <summary>Every Wine builtin DLL has this in its DOS stub.</summary>
    static bool WineBuiltin(byte[] h) => h.Length >= 0x50 && Encoding.ASCII.GetString(h, 0x40, 16) == "Wine builtin DLL";

    /// <summary>The PE header's machine (0x14C x86, 0x8664 x64), or null if it isn't a PE file.</summary>
    static ushort? Machine(byte[] h)
    {
        if (h.Length < 0x40 || h[0] != 'M' || h[1] != 'Z') return null;
        var pe = BitConverter.ToInt32(h, 0x3C);
        if (pe < 0x40 || pe + 6 > h.Length || h[pe] != 'P' || h[pe + 1] != 'E' || h[pe + 2] != 0 || h[pe + 3] != 0) return null;
        return BitConverter.ToUInt16(h, pe + 4);
    }

    static string Arch(ushort m) => m switch { 0x14C => "32-bit", 0x8664 => "64-bit", 0xAA64 => "ARM64", _ => $"machine 0x{m:X}" };
}
