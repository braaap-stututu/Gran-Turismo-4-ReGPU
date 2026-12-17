namespace GT4Launcher;

internal static class Program
{
    public const string Title = "Gran Turismo 4 ReGPU";

    [STAThread]
    static int Main(string[] args)
    {
        // mods <command>: the mods, for scripts and AI agents (ModsCli.cs)
        if (args.Length > 0 && args[0] == "mods") return ModsCli.Run(args[1..]);
        // --apply <patch.zip>: install a downloaded patch (as the Updates tab does) and report how it went
        int apply = Array.IndexOf(args, "--apply");
        if (apply >= 0 && apply + 1 < args.Length)
        {
            var log = Path.Combine(Path.GetTempPath(), "GT4Launcher-apply.log");
            try
            {
                if (Game.Running) throw new InvalidOperationException("Close the game first.");
                var r = Updater.Apply(Path.GetFullPath(args[apply + 1]), deleteZip: false);
                File.WriteAllText(log, $"ok: {r.Files} files, launcher changed: {r.LauncherChanged}");
                return 0;
            }
            catch (Exception ex) { File.WriteAllText(log, "error: " + ex.Message); return 1; }
        }
        // --gt2-music <GT2 image>: make the GT2 music pack (as the Enhancements tab does) and report how it went
        int music = Array.IndexOf(args, "--gt2-music");
        if (music >= 0 && music + 1 < args.Length)
        {
            var log = Path.Combine(Path.GetTempPath(), "GT4Launcher-gt2-music.log");
            try { Gt2Music.Install(Path.GetFullPath(args[music + 1])); File.WriteAllText(log, "ok"); return 0; }
            catch (Exception ex) { File.WriteAllText(log, "error: " + ex.Message + (ex.InnerException is { } why ? "\n" + why : "")); return 1; }
        }
        // --play: start the game with the saved settings, without the window (shortcuts, tests)
        if (args.Contains("--play"))
        {
            try { Game.Launch().GetAwaiter().GetResult(); return 0; }
            catch (Exception ex) { Platform.Error(Title, ex.Message); return 1; }
        }
        // one window: starting the launcher again brings the open one forward
        using var single = new Mutex(true, "GT4ReGPU.Launcher", out bool first);
        // After an update the old launcher starts this one and only then closes: wait for it a moment.
        if (!first)
            try { first = single.WaitOne(TimeSpan.FromSeconds(5)); }
            catch (AbandonedMutexException) { first = true; }
        if (!first)
        {
            if (OperatingSystem.IsWindows())
                foreach (var p in System.Diagnostics.Process.GetProcessesByName("GT4Launcher"))
                    if (p.Id != Environment.ProcessId && p.MainWindowHandle != IntPtr.Zero) SetForegroundWindow(p.MainWindowHandle);
            return 0;
        }
        Updater.CleanUp();
        // WebKitGTK's DMA-BUF renderer fails on some Wayland setups (Gdk "Error 71 (Protocol error)", FM2 issue 16).
        // setenv, not Environment.SetEnvironmentVariable: .NET keeps its own copy that native code never sees.
        if (Platform.Linux && Environment.GetEnvironmentVariable("WEBKIT_DISABLE_DMABUF_RENDERER") == null)
            setenv("WEBKIT_DISABLE_DMABUF_RENDERER", "1", 0);
        // and without a working GPU path (WSL, some NVIDIA drivers) its compositing leaves the window blank: the
        // pages are plain enough to draw without it (set it to 0 to have it back)
        if (Platform.Linux && Environment.GetEnvironmentVariable("WEBKIT_DISABLE_COMPOSITING_MODE") == null)
            setenv("WEBKIT_DISABLE_COMPOSITING_MODE", "1", 0);
        if (Platform.Linux) Platform.DesktopEntry();
        Photino.NET.PhotinoWindow window;
        // GT4_LAUNCHER_TAB=graphics: open on that tab (screenshots, tests)
        var tab = Environment.GetEnvironmentVariable("GT4_LAUNCHER_TAB");
        try { window = Web.Create(Title, "index.html" + (string.IsNullOrEmpty(tab) ? "" : "#" + Uri.EscapeDataString(tab)), 1190, 720, 800, 544); }
        catch (Exception ex)
        {
            Platform.Error(Title, (Platform.Linux
                ? "The launcher needs WebKitGTK (libwebkit2gtk-4.1) and GTK 3."
                : "The launcher needs Microsoft Edge WebView2 (part of Windows 11; a free download for Windows 10).") + "\n\n" + ex.Message);
            return 1;
        }
        _ = new Bridge(window);
        window.WaitForClose();
        return 0;
    }

    [System.Runtime.InteropServices.DllImport("user32.dll")]
    static extern bool SetForegroundWindow(IntPtr hWnd);

    [System.Runtime.InteropServices.DllImport("libc")]
    static extern int setenv(string name, string value, int overwrite);
}
