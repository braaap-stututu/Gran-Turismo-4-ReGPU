using System.Text.Json;
using System.Text.Json.Nodes;
using Photino.NET;

namespace GT4Launcher;

/// <summary>
/// The page's calls: { id, cmd, args } over the window's message channel (wwwroot/host.js), answered with
/// { id, ok, result | error }. Progress goes out as { event, data }. As the FM2 and PGR4 launchers.
/// </summary>
public sealed class Bridge
{
    static readonly JsonSerializerOptions Json = new(JsonSerializerDefaults.Web);
    readonly PhotinoWindow _window;
    Updater.Release? _latest;
    DateTime _lastAsked; // the Spec II page's own release lookups
    readonly WheelWatch _watch;

    public Bridge(PhotinoWindow window)
    {
        _window = window;
        // the Wheel tab's live inputs: each line from gt4pc --wheel-watch is already JSON
        _watch = new WheelWatch(line => { if (line.StartsWith("{")) _window.SendWebMessage("{\"event\":\"wheel\",\"data\":" + line + "}"); });
        window.RegisterWebMessageReceivedHandler((_, text) => OnMessage(text));
    }

    // File dialogs: GTK's on Linux, where a filter's patterns are matched with case (GT4.ISO isn't *.iso), "*.*"
    // leaves out names without a dot, and a save dialog doesn't add the extension.
    static (string Name, string[] Extensions)[] Filters((string Name, string[] Extensions)[] filters) => !Platform.Linux ? filters
        : [.. filters.Select(f => (f.Name, f.Extensions.Contains("*.*") ? ["*"] : f.Extensions.Concat(f.Extensions.Select(e => e.ToUpperInvariant())).Distinct().ToArray()))];

    Task<string[]> OpenFiles(string title, string? folder, bool multi, (string Name, string[] Extensions)[] filters) =>
        _window.ShowOpenFileAsync(title, folder, multi, Filters(filters));

    async Task<string?> SaveFile(string title, string name, (string Name, string[] Extensions)[] filters)
    {
        var file = await _window.ShowSaveFileAsync(title, name, Filters(filters));
        var ext = Path.GetExtension(name);
        return Platform.Linux && !string.IsNullOrEmpty(file) && ext.Length > 0 && !file.EndsWith(ext, StringComparison.OrdinalIgnoreCase) ? file + ext : file;
    }

    async void OnMessage(string text)
    {
        JsonNode? msg;
        try { msg = JsonNode.Parse(text); } catch { return; }
        var id = msg?["id"]?.GetValue<int>() ?? 0;
        var cmd = msg?["cmd"]?.GetValue<string>() ?? "";
        var args = msg?["args"];
        try
        {
            var result = await Run(cmd, args);
            Post(new { id, ok = true, result });
        }
        catch (Exception ex)
        {
            Post(new { id, ok = false, error = ex.Message });
        }
    }

    // Photino takes messages from any thread (update progress comes from a worker).
    void Post(object o) => _window.SendWebMessage(JsonSerializer.Serialize(o, Json));
    void Push(string name, object data) => Post(new { @event = name, data });

    async Task<object?> Run(string cmd, JsonNode? a)
    {
        switch (cmd)
        {
            case "state": return State();
            case "save":
                {
                    var s = a.Deserialize<GameSettings>(Json) ?? throw new ArgumentException("No settings.");
                    var on = GameSettings.Load();
                    s.Disc = on.Disc; // picked with disc.pick only
                    s.MemoryCard = on.MemoryCard; // picked on the Saves page only
                    s.Save();
                    return State();
                }
            case "launch":
                {
                    _watch.Stop();
                    var s = a?["settings"]?.Deserialize<GameSettings>(Json);
                    if (s is not null) { var on = GameSettings.Load(); s.Disc = on.Disc; s.MemoryCard = on.MemoryCard; s.Save(); }
                    await Game.Launch(a?["mode"]?.GetValue<string>() ?? "normal");
                    return null;
                }
            case "disc.pick":
                {
                    var files = await OpenFiles("Choose your Gran Turismo 4 disc image", null, false,
                        [("PS2 disc images", ["*.iso", "*.chd", "*.bin", "*.img"]), ("All files", ["*.*"])]);
                    if (files is not { Length: > 0 }) return State();
                    var file = files[0];
                    if (file.Contains('#')) throw new ArgumentException("The game can't read a path with # in it: move or rename the image.");
                    if (!Game.IsDiscImage(file)) throw new ArgumentException($"{Path.GetFileName(file)} isn't a PS2 DVD image (an .iso of the disc, or a .chd).");
                    var s = GameSettings.Load();
                    s.Disc = file;
                    s.Save();
                    return State();
                }
            case "font.pick":
                {
                    var files = await OpenFiles("Choose a font for the game's text", null, false,
                        [("Fonts", ["*.ttf", "*.otf", "*.ttc"]), ("All files", ["*.*"])]);
                    if (files is not { Length: > 0 }) return State();
                    if (files[0].Contains('#')) throw new ArgumentException("The game can't read a path with # in it: move or rename the font.");
                    var s = GameSettings.Load();
                    s.UiFont = files[0];
                    s.Save();
                    return State();
                }
            // ---- the GT2 music pack (Gt2Music.cs)
            case "gt2.state": return Gt2Music.State();
            case "gt2.install": // null: cancelled
                {
                    var files = await OpenFiles("Choose your Gran Turismo 2 GT Mode (Simulation) disc image", null, false,
                        [("PS1 disc images", ["*.cue", "*.bin", "*.iso", "*.img"]), ("All files", ["*.*"])]);
                    if (files is not { Length: > 0 }) return null;
                    await Task.Run(() => Gt2Music.Install(files[0]));
                    return Gt2Music.State();
                }
            case "gt2.remove":
                await Task.Run(Gt2Music.Remove);
                return Gt2Music.State();
            // ---- mods (Mods.cs)
            case "mods.state": return await Task.Run(Mods.State);
            case "mods.add": // null: cancelled
                {
                    bool folder = a?["folder"]?.GetValue<bool>() == true;
                    var picked = folder
                        ? await _window.ShowOpenFolderAsync("Choose a mod's folder", null, false)
                        : await OpenFiles("Choose mods: zips, or a mod's files", null, true, [("Mods and their files", ["*.*"]), ("Zips", ["*.zip"])]);
                    if (picked is not { Length: > 0 }) return null;
                    return await Task.Run(async () => { Mods.Begin(picked, folder); return await Mods.Continue(); });
                }
            case "mods.answer":
                return await Task.Run(async () => { Mods.Answer(Str(a, "kind"), Str(a, "file"), Str(a, "value")); return await Mods.Continue(); });
            case "mods.cancel":
                Mods.Cancel();
                return null;
            case "mods.set":
                await Task.Run(() => Mods.Set(Str(a, "name"), a?["on"]?.GetValue<bool>() == true));
                return await Task.Run(Mods.State);
            case "mods.remove":
                await Task.Run(() => Mods.Remove(Str(a, "name")));
                return await Task.Run(Mods.State);
            case "wheel.probe": // the wheels; with seconds, the axis moved in them
                return await Wheels.Probe(Math.Clamp(a?["seconds"]?.GetValue<double>() ?? 0, 0, 10));
            case "wheel.watch": // the Wheel tab shown (live inputs as "wheel" events) or left
                if (a?["on"]?.GetValue<bool>() == true) _watch.Start(); else _watch.Stop();
                return null;
            case "wheel.bindings":
                {
                    var (map, names) = WheelBindings.Load();
                    return new { bindings = map, names, running = Game.Running };
                }
            case "wheel.saveBindings":
                {
                    var map = a?["bindings"].Deserialize<Dictionary<string, List<string>>>(Json) ?? [];
                    var names = a?["names"].Deserialize<Dictionary<string, string>>(Json) ?? [];
                    WheelBindings.Save(map, names);
                    return new { running = Game.Running };
                }
            case "open":
                {
                    var path = a?.GetValue<string>() switch
                    {
                        "install" => Paths.Root,
                        "game" => Paths.GameDir,
                        "memcard" => Directory.CreateDirectory(Paths.MemoryCard).FullName,
                        "textures" => Directory.CreateDirectory(Paths.Textures).FullName,
                        "midi" => Directory.CreateDirectory(Paths.Midi).FullName,
                        "mp3" => Directory.CreateDirectory(Paths.Mp3).FullName,
                        "mods" => Directory.CreateDirectory(Paths.Mods).FullName,
                        "specii" => Directory.CreateDirectory(SpecII.Dir).FullName,
                        "disc" => Path.GetDirectoryName(GameSettings.Load().Disc) is { Length: > 0 } d && Directory.Exists(d) ? d : throw new ArgumentException("No disc image picked."),
                        _ => throw new ArgumentException("Unknown folder."),
                    };
                    Platform.OpenFolder(path);
                    return null;
                }
            case "log":
                {
                    if (!File.Exists(Paths.Log)) throw new InvalidOperationException("No gt4.log yet: it's written when the game runs.");
                    Platform.OpenFile(Paths.Log);
                    return null;
                }
            case "report.preview": return new { log = Reports.LogPreview(), system = Reports.GetSystem() };
            case "report.send":
                return await Reports.SendBugAsync(Str(a, "title"), Str(a, "description"), a?["contact"]?.GetValue<string>() ?? "",
                    a?["withLog"]?.GetValue<bool>() ?? false);
            case "url":
                {
                    var url = a?.GetValue<string>() ?? "";
                    if (!url.StartsWith("https://github.com/", StringComparison.OrdinalIgnoreCase)) throw new ArgumentException("Only GitHub links open from here.");
                    Platform.OpenUrl(url);
                    return null;
                }
            case "sound.ok":
                {
                    var disc = GameSettings.Load().Disc;
                    var wav = await Task.Run(() => DiscSound.Ok(disc));
                    return "data:audio/wav;base64," + Convert.ToBase64String(wav);
                }
            case "update.check":
                _latest = await Updater.LatestAsync();
                return UpdateInfo();
            case "update.apply":
                {
                    // (the patch is the Windows install's files)
                    if (Platform.Linux) throw new InvalidOperationException("On Linux, download GT4-ReGPU-Linux from the release page and unpack it over this folder.");
                    _latest ??= await Updater.LatestAsync();
                    var applied = await Updater.DownloadAndApplyAsync(_latest, (p, text) => Push("progress", new { p, text }));
                    return new { applied.Files, applied.LauncherChanged, update = UpdateInfo(), state = State() };
                }
            case "saves.list": return SavesState();
            case "saves.use":
                Saves.SetActive(Str(a, "name"));
                return SavesState();
            case "saves.useSpecII":
                Saves.SetSpecII(Str(a, "name"));
                return SavesState();
            case "saves.cheats":
                Saves.SetCheats(Str(a, "name"), a!["cheats"].Deserialize<Cheats>(Json)!);
                return SavesState();
            case "saves.create": return Named(Saves.Create(Str(a, "name")));
            case "saves.duplicate": return Named(Saves.Duplicate(Str(a, "name"), Str(a, "newName")));
            case "saves.rename": return Named(Saves.Rename(Str(a, "name"), Str(a, "newName")));
            case "saves.delete":
                Saves.Delete(Str(a, "name"));
                return SavesState();
            case "saves.backup":
                Saves.MakeBackup(Str(a, "name"));
                return SavesState();
            case "saves.restore": return Named(Saves.Restore(Str(a, "file")));
            case "saves.deleteBackup":
                Saves.DeleteBackup(Str(a, "file"));
                return SavesState();
            case "saves.copy":
                Saves.CopySave(Str(a, "from"), Str(a, "into"));
                return SavesState();
            case "saves.import":
                {
                    var files = await OpenFiles("Choose a memory card or a save to import", null, false,
                        [("Memory cards and saves", ["*.ps2", "*.mcd", "*.mc2", "*.bin", "*.psu", "*.zip"]), ("PCSX2 memory cards", ["*.ps2"]),
                         ("PS2 saves (.psu)", ["*.psu"]), ("Zips made here", ["*.zip"]), ("All files", ["*.*"])]);
                    if (files is not { Length: > 0 }) return null;
                    return Named(await Task.Run(() => Saves.Import(files[0])));
                }
            case "saves.importFolder":
                {
                    var dirs = await _window.ShowOpenFolderAsync("Choose a PCSX2 folder memory card, or a save's folder", null, false);
                    if (dirs is not { Length: > 0 }) return null;
                    return Named(await Task.Run(() => Saves.Import(dirs[0])));
                }
            case "saves.export":
                {
                    var name = Str(a, "name");
                    var file = await SaveFile($"Export the {name} memory card", $"GT4 {name}.zip",
                        [("Zip", ["*.zip"])]);
                    if (string.IsNullOrEmpty(file)) return false;
                    await Task.Run(() => Saves.Export(name, file));
                    return true;
                }
            case "saves.exportPsu":
                {
                    var name = Str(a, "name");
                    var file = await SaveFile($"Export the GT4 save on {name} as a .psu", $"{Saves.Gt4Save}.psu",
                        [("PS2 save", ["*.psu"])]);
                    if (string.IsNullOrEmpty(file)) return false;
                    Saves.ExportPsu(name, file);
                    return true;
                }
            case "saves.open":
                {
                    var name = a?["name"]?.GetValue<string>();
                    var dir = name is null ? Directory.CreateDirectory(Saves.Backups).FullName : Path.Combine(Saves.Root, name);
                    if (!Directory.Exists(dir)) Directory.CreateDirectory(dir);
                    Platform.OpenFolder(dir);
                    return null;
                }
            // ---- Spec II page (SpecII.cs)
            case "specii.state":
                // the startup update check failed (offline) or hasn't answered: ask again, at most once a minute
                if (_latest is null && DateTime.UtcNow - _lastAsked > TimeSpan.FromMinutes(1))
                {
                    _lastAsked = DateTime.UtcNow;
                    try { _latest = await Updater.LatestAsync(); } catch { }
                }
                return SpecII.State(_latest);
            case "specii.disc":
                {
                    var files = await OpenFiles("Choose your Spec II 1.10 disc image", null, false,
                        [("PS2 disc images", ["*.iso"]), ("All files", ["*.*"])]);
                    if (files is not { Length: > 0 }) return SpecII.State(_latest);
                    await Task.Run(() => SpecII.SetDisc(files[0], (p, text) => Push("specii", new { p, text })));
                    return SpecII.State(_latest);
                }
            case "specii.beta":
                {
                    var files = await OpenFiles("Choose your GT4 Online Public Beta disc image", null, false,
                        [("PS2 disc images", ["*.iso"]), ("All files", ["*.*"])]);
                    if (files is not { Length: > 0 }) return SpecII.State(_latest);
                    await Task.Run(() => SpecII.SetBeta(files[0], (p, text) => Push("specii", new { p, text })));
                    return SpecII.State(_latest);
                }
            case "specii.mod":
                {
                    var files = await OpenFiles("Choose the Spec II download", null, false,
                        [("Spec II download", ["*.zip", "*.xdelta"]), ("All files", ["*.*"])]);
                    if (files is not { Length: > 0 }) return SpecII.State(_latest);
                    await Task.Run(() => SpecII.SetMod(files[0], (p, text) => Push("specii", new { p, text })));
                    return SpecII.State(_latest);
                }
            case "specii.make":
                await Task.Run(() => SpecII.MakeDisc((p, text) => Push("specii", new { p, text })));
                return SpecII.State(_latest);
            case "specii.stop":
                SpecII.CancelMake();
                return null;
            case "specii.launch":
                {
                    _watch.Stop();
                    var s = a?["settings"]?.Deserialize<GameSettings>(Json);
                    if (s is not null) { var on = GameSettings.Load(); s.Disc = on.Disc; s.MemoryCard = on.MemoryCard; s.Save(); }
                    if (_latest is null) try { _latest = await Updater.LatestAsync(); } catch { } // offline: the installed exe, if any
                    await SpecII.EnsureExeAsync(_latest, (p, text) => Push("specii", new { p, text }));
                    await SpecII.Launch();
                    return null;
                }
            case "specii.log":
                {
                    if (!File.Exists(SpecII.Log)) throw new InvalidOperationException("No Spec II gt4.log yet: it's written when Spec II runs.");
                    Platform.OpenFile(SpecII.Log);
                    return null;
                }
            case "restart":
                System.Diagnostics.Process.Start(Environment.ProcessPath!);
                _window.Invoke(_window.Close);
                return null;
            default:
                throw new ArgumentException($"Unknown command {cmd}.");
        }
    }

    static string Str(JsonNode? a, string key) => a?[key]?.GetValue<string>() ?? throw new ArgumentException($"No {key}.");

    static object SavesState() => new { cards = Saves.List(), backups = Saves.ListBackups(), running = Game.Running, folder = Saves.Root, speciiInstalled = File.Exists(SpecII.Exe) };
    static object Named(string name) => new { name, state = SavesState() };

    object UpdateInfo()
    {
        var installed = Updater.InstalledVersion();
        return new
        {
            installed,
            latest = _latest?.Version,
            name = _latest?.Name,
            notes = _latest?.Notes,
            page = _latest?.Page,
            published = _latest?.Published,
            patchBytes = _latest?.PatchBytes ?? 0,
            hasPatch = !Platform.Linux && _latest?.PatchUrl is not null,
            available = _latest is not null && Updater.IsNewer(_latest.Version, installed),
            repo = Updater.Repo,
        };
    }

    static object State()
    {
        var settings = GameSettings.Load();
        var resolutions = Options.Resolutions();
        if (!resolutions.Contains(settings.Resolution)) resolutions.Add(settings.Resolution); // a size set by hand
        var scales = Options.RenderScale.Select(x => new { value = x.Value, name = x.Name }).ToList();
        if (!Options.RenderScale.Any(x => x.Value == settings.RenderScale))
            scales.Add(new { value = settings.RenderScale, name = $"{settings.RenderScale:0.##}x (set in gt4.ini)" });
        var mc = Path.Combine(Paths.MemoryCard, Saves.ActiveName);
        return new
        {
            settings,
            platform = Platform.Linux ? "linux" : "windows",
            runner = Game.Runner,
            version = Updater.InstalledVersion(),
            paths = new { root = Paths.Root, game = Paths.GameDir, settings = Paths.SettingsFile, memcard = mc },
            checks = new
            {
                exe = File.Exists(Paths.Exe),
                disc = File.Exists(settings.Disc),
                discName = string.IsNullOrEmpty(settings.Disc) ? "" : Path.GetFileName(settings.Disc),
                save = File.Exists(Path.Combine(mc, Saves.Gt4Save, Saves.Gt4Save)),
                card = Saves.ActiveName,
                running = Game.Running,
                openxr = Game.VrBuilt,
                has32 = Game.Has32,
            },
            options = new
            {
                profiles = new[] { "enhanced", "original", "original_hd" }.Select(GameSettings.ProfilePatch),
                resolutions,
                aspects = Options.Aspects.Select(x => new { value = x.Value, name = x.Name }),
                fps = Options.Fps,
                physicsHz = Options.PhysicsHz,
                gridCars = Options.GridCars,
                lapMultipliers = Options.LapMultipliers,
                startTypes = Options.StartTypes.Select(x => new { value = x.Value, name = x.Name }),
                drivingAids = Options.DrivingAids.Select(x => new { value = x.Value, name = x.Name }),
                raceGauges = Options.RaceGauges.Select(x => new { value = x.Value, name = x.Name, about = x.About }),
                renderScale = scales,
                carDetails = Options.CarDetails.Select(x => new { value = x.Value, name = x.Name }),
                uiUpscale = Options.UiUpscale.Select(x => new { value = x.Value, name = x.Name, scale = x.Scale }),
                fonts = Options.InstalledFonts().Where(f => f != Options.BundledFont),
                bundledFont = Options.BundledFont,
                tripleFov = Options.TripleFov.Select(x => new { value = x.Value, name = x.Name }),
                tripleResolutions = Options.TripleResolutions(),
                vrModes = Options.VrModes.Select(x => new { value = x.Value, name = x.Name }),
            },
        };
    }
}
