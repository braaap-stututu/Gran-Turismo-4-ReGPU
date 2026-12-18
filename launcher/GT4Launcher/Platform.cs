using System.Diagnostics;
using System.Runtime.InteropServices;

namespace GT4Launcher;

/// <summary>What differs between Windows and Linux outside the window: opening folders, files and links, message boxes
/// before there is a window, the desktop entry. On Linux the game itself runs through Proton or Wine (Game.Command), as
/// in the FM2 launcher.</summary>
public static class Platform
{
    public static bool Linux => OperatingSystem.IsLinux();

    /// <summary>Linux: Wayland takes a window's icon from the .desktop file named by the app id, not from the window,
    /// so name the app before GTK starts and keep a .desktop file for it (with the icon) in the user's applications.
    /// GT4_DESKTOP_EXEC, when set, is what the entry runs instead of this launcher: a source build's script
    /// (linux/build.sh run) that builds what changed before it starts the launcher, so the menu never starts an old game.</summary>
    public static void DesktopEntry()
    {
        const string id = "gt4-regpu-launcher";
        try { g_set_prgname(id); } catch (Exception) { return; }
        try
        {
            var dir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), ".local", "share", "applications");
            var exe = Environment.ProcessPath ?? Path.Combine(AppContext.BaseDirectory, "GT4Launcher");
            var run = Environment.GetEnvironmentVariable("GT4_DESKTOP_EXEC") is { Length: > 0 } set ? set : $"\"{exe}\"";
            var text = "[Desktop Entry]\nType=Application\nName=Gran Turismo 4 ReGPU\n" +
                $"Exec={run}\nIcon={Path.Combine(AppContext.BaseDirectory, "wwwroot", "icon.png")}\n" +
                $"StartupWMClass={id}\nCategories=Game;\nTerminal=false\n";
            var file = Path.Combine(dir, id + ".desktop");
            if (File.Exists(file) && File.ReadAllText(file) == text) return;
            Directory.CreateDirectory(dir);
            File.WriteAllText(file, text);
        }
        catch (Exception) { }
    }

    [DllImport("libglib-2.0.so.0")]
    static extern void g_set_prgname(string name);

    /// <summary>A folder in Explorer, or the desktop's file manager.</summary>
    public static void OpenFolder(string path)
    {
        if (Linux) Start("xdg-open", path);
        else Process.Start("explorer.exe", $"\"{path}\"");
    }

    /// <summary>A file in the program that opens its kind (gt4.log: a text editor).</summary>
    public static void OpenFile(string path)
    {
        if (Linux) Start("xdg-open", path);
        else Process.Start(new ProcessStartInfo(path) { UseShellExecute = true });
    }

    public static void OpenUrl(string url)
    {
        if (Linux) Start("xdg-open", url);
        else Process.Start(new ProcessStartInfo(url) { UseShellExecute = true });
    }

    /// <summary>An error before (or without) a window: --play from a shortcut, no web view.</summary>
    public static void Error(string title, string text)
    {
        if (!Linux) { MessageBoxW(IntPtr.Zero, text, title, 0x10); return; }
        Console.Error.WriteLine($"{title}: {text}");
        try { Start("zenity", "--error", "--no-markup", "--title", title, "--text", text)?.WaitForExit(); } catch { }
    }

    /// <summary>What a file or folder name can't hold for the game (a Windows program on either system): Windows'
    /// own list, which on Linux .NET cuts down to '/' and NUL.</summary>
    public static readonly char[] BadNameChars =
        [.. Enumerable.Range(0, 32).Select(c => (char)c), '"', '<', '>', '|', ':', '*', '?', '\\', '/'];

    /// <summary>A unix path as the Windows game (under Wine) opens it: Z: is the whole file system in every prefix.</summary>
    public static string WinePath(string path) => Linux && path.StartsWith('/') ? "Z:" + path.Replace('/', '\\') : path;

    /// <summary>A path the Windows game wrote or was given (Z:\home\...) as this side opens it.</summary>
    public static string HostPath(string path) =>
        Linux && path.Length > 2 && (path[0] is 'Z' or 'z') && path[1] == ':' ? path[2..].Replace('\\', '/') : path;

    static Process? Start(string file, params string[] args)
    {
        var psi = new ProcessStartInfo(file) { UseShellExecute = false };
        foreach (var a in args) psi.ArgumentList.Add(a);
        try { return Process.Start(psi); }
        catch (System.ComponentModel.Win32Exception) when (file == "xdg-open")
        {
            throw new InvalidOperationException("Opening it needs xdg-open (the xdg-utils package).");
        }
    }

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    static extern int MessageBoxW(IntPtr hwnd, string text, string caption, uint type);
}
