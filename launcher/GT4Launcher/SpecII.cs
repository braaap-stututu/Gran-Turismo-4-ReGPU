using System.Diagnostics;
using System.Text.Json.Nodes;
using System.IO.Compression;
using System.Security.Cryptography;

namespace GT4Launcher;

/// <summary>
/// Gran Turismo 4 Spec II, the fan mod of the GT4 Online beta (SCUS-97436): its own exe, gt4pc-specii.exe, in a
/// specii folder beside gt4pc.exe, so its gt4.ini, gt4.log, memory card and shader cache stay apart from the retail
/// game's. It runs the player's own Spec II 1.10 disc image (the beta disc patched with Spec II's own patcher),
/// checked here by size and MD5 once and remembered in specii\disc.txt; the image is only ever read.
/// The exe is set up by Play itself (EnsureExeAsync): copied from a gt4pc-specii.exe shipped beside gt4pc.exe, else
/// downloaded from the latest release's GT4-SpecII-x.y.z.zip.
/// Graphics, enhancements and wheel settings are the retail game's: they're copied into specii\gt4.ini at each start.
/// </summary>
public static class SpecII
{
    public static string Dir => Path.Combine(Paths.GameDir, "specii");
    public const string ExeName = "gt4pc-specii.exe";
    public static string Exe => Path.Combine(Dir, ExeName);
    public static string SettingsFile => Path.Combine(Dir, "gt4.ini");
    public static string Log => Path.Combine(Dir, "gt4.log");
    /// <summary>Where 0.3.0 kept Spec II's memory cards. Spec II's cards are now in the shared memcard folder beside
    /// gt4pc.exe (Saves.cs), tagged Spec II there; MoveOldCards brings these over.</summary>
    static string OldMemoryCards => Path.Combine(Dir, "memcard");
    static string CardFile => Path.Combine(Dir, "card.txt");
    /// <summary>The card Spec II plays when card.txt names none: a card of its own beside GT4's.</summary>
    public const string DefaultCard = "Spec II";
    static string DiscFile => Path.Combine(Dir, "disc.txt");
    /// <summary>A gt4pc-specii.exe that came with the install (beside gt4pc.exe; a development tree's build\Release).</summary>
    static string Bundled => Path.Combine(Paths.GameDir, ExeName);

    /// <summary>The bundled exe is there and isn't the one in the specii folder (none yet, or an older copy).</summary>
    static bool BundledNewer()
    {
        var b = new FileInfo(Bundled);
        if (!b.Exists) return false;
        var e = new FileInfo(Exe);
        return !e.Exists || e.Length != b.Length || e.LastWriteTimeUtc != b.LastWriteTimeUtc;
    }

    // Spec II 1.10 (docs/SPEC-II-SPIKE.md): the beta disc patched with "Gran Turismo 4 Spec II (1.10 Full).xdelta"
    public const long DiscBytes = 3683418112;
    public const string DiscMd5 = "2c89bc11ccf68dc68f8af39c9e75096a";
    // the GT4 Online Public Beta before the patch, and the retail disc (installer/gt4.iss), told apart for a clearer message
    const long BetaBytes = 2654109696;
    const string BetaMd5 = "3306538778dda2ded87ceaf52c944a98";
    const long RetailBytes = 5314478080;

    /// <summary>The checked disc image: (path, bytes, last write time UTC ticks) in disc.txt, still the same file; else null.</summary>
    public static string? Disc
    {
        get
        {
            try
            {
                if (!File.Exists(DiscFile)) return null;
                var l = File.ReadAllLines(DiscFile);
                if (l.Length < 3) return null;
                var f = new FileInfo(l[0]);
                return f.Exists && f.Length.ToString() == l[1] && f.LastWriteTimeUtc.Ticks.ToString() == l[2] ? l[0] : null;
            }
            catch { return null; }
        }
    }

    /// <summary>The image named in disc.txt, checked or not (to say it moved or changed).</summary>
    static string? DiscNamed()
    {
        try { return File.Exists(DiscFile) ? File.ReadAllLines(DiscFile).FirstOrDefault() : null; }
        catch { return null; }
    }

    public static string? ExeVersion()
    {
        try { return File.Exists(Exe) ? FileVersionInfo.GetVersionInfo(Exe).ProductVersion?.Trim() : null; }
        catch { return null; }
    }

    public static object State(Updater.Release? latest)
    {
        var disc = Disc;
        var named = DiscNamed();
        var version = ExeVersion();
        bool exe = File.Exists(Exe), bundled = File.Exists(Bundled), download = latest?.SpecIIUrl is not null;
        // what Play does about the exe: ready (run it), copy (from beside gt4pc.exe), download, or none (no way to get it)
        var game = BundledNewer() ? "copy"
            : !bundled && download && (!exe || version is null || Updater.IsNewer(latest!.SpecIIVersion, version)) ? "download"
            : exe ? "ready" : "none";
        return new
        {
            folder = Dir,
            exe,
            exeVersion = version,
            game,
            disc = disc is not null,
            discName = named is null ? "" : Path.GetFileName(named),
            // named but no longer the checked file: moved, deleted or changed since
            discChanged = disc is null && named is not null,
            log = File.Exists(Log),
            running = Game.Running,
            // GitHub was asked (else offline, or the startup check hasn't answered yet)
            releaseKnown = latest is not null,
            downloadBytes = latest?.SpecIIBytes ?? 0,
            downloadVersion = download ? latest!.SpecIIVersion : null,
            discBytes = DiscBytes,
            discMd5 = DiscMd5,
            make = MakeState(),
        };
    }

    /// <summary>Checks a disc image is Spec II 1.10 (reading it all for its MD5: progress 0..1) and remembers it.</summary>
    public static void SetDisc(string path, Action<double, string> progress)
    {
        if (path.Contains('#')) throw new ArgumentException("The game can't read a path with # in it: move or rename the image.");
        if (!Game.IsDiscImage(path)) throw new ArgumentException($"{Path.GetFileName(path)} isn't a PS2 DVD image (an .iso of the disc).");
        var size = new FileInfo(path).Length;
        if (size == RetailBytes)
            throw new ArgumentException("That's the retail Gran Turismo 4 disc, which is played from the Play page. Spec II needs the GT4 Online beta disc patched with Spec II 1.10.");
        if (size != DiscBytes && size != BetaBytes)
            throw new ArgumentException($"This isn't the Spec II 1.10 disc image: it is {size:N0} bytes, and the patched image is {DiscBytes:N0} bytes.");
        var md5 = Md5Of(path, progress);
        if (md5 == BetaMd5)
        {
            // the unpatched beta: it's what Make Spec II disc image takes
            _beta = Path.GetFullPath(path);
            throw new ArgumentException("This is the GT4 Online beta disc without Spec II. It's now set as the beta disc image: add the Spec II download and press Make Spec II disc image.");
        }
        if (md5 != DiscMd5)
            throw new ArgumentException($"This image is the right size but its contents differ from Spec II 1.10 (MD5 {md5}, expected {DiscMd5}). Make it again from the beta disc image and the Spec II download.");
        Remember(path);
    }

    static void Remember(string path)
    {
        var f = new FileInfo(path);
        Directory.CreateDirectory(Dir);
        File.WriteAllLines(DiscFile, [f.FullName, f.Length.ToString(), f.LastWriteTimeUtc.Ticks.ToString()]);
    }

    // ---- making the disc image: the player's beta disc image and Spec II download, patched here (VcDiff.cs)

    /// <summary>The Spec II patches this port runs: the MD5 of the .xdelta, its version, and the image it makes.
    /// gt4pc-specii.exe is built from that version's game, so another version needs a new build (and a line here).</summary>
    static readonly (string PatchMd5, string Version, long Bytes, string DiscMd5)[] Patches =
        [("beccd78d9adbb73e73fe08be26a3e33f", "1.10", DiscBytes, DiscMd5)];

    static string? _beta;                       // the checked beta disc image, this session
    static (string File, string? Entry)? _mod;  // the checked Spec II patch: an .xdelta, or one in the Spec II zip
    static CancellationTokenSource? _making;

    /// <summary>Where the made image goes: beside the beta image.</summary>
    static string MadePath(string beta) => Path.Combine(Path.GetDirectoryName(beta)!, "Gran Turismo 4 Spec II 1.10.iso");

    public static JsonObject MakeState() => new()
    {
        ["beta"] = _beta is null ? null : Path.GetFileName(_beta),
        ["mod"] = _mod is null ? null : Path.GetFileName(_mod.Value.File),
        ["output"] = _beta is null ? null : MadePath(_beta),
        ["making"] = _making is not null,
    };

    /// <summary>Checks the GT4 Online Public Beta image (size and MD5, as Spec II's own instructions ask).</summary>
    public static void SetBeta(string path, Action<double, string> progress)
    {
        if (path.Contains('#')) throw new ArgumentException("The game can't read a path with # in it: move or rename the image.");
        if (!Game.IsDiscImage(path)) throw new ArgumentException($"{Path.GetFileName(path)} isn't a PS2 DVD image (an .iso of the disc).");
        var size = new FileInfo(path).Length;
        if (size == RetailBytes) throw new ArgumentException("That's the retail Gran Turismo 4 disc. Spec II is made from the GT4 Online Public Beta disc (SCUS-97436).");
        if (size == DiscBytes) throw new ArgumentException("This looks like a disc image that's already patched: choose it under Spec II disc image instead.");
        if (size != BetaBytes) throw new ArgumentException($"This isn't the GT4 Online Public Beta disc image (SCUS-97436): it is {size:N0} bytes, and that image is {BetaBytes:N0} bytes.");
        var md5 = Md5Of(path, progress, "Checking the beta disc image");
        if (md5 != BetaMd5)
            throw new ArgumentException($"This image is the right size but isn't the plain GT4 Online Public Beta (MD5 {md5}, expected {BetaMd5}). Pre-modded builds, such as the DNAS bypass one, don't patch: use a clean image of the disc.");
        _beta = Path.GetFullPath(path);
    }

    /// <summary>Checks the Spec II download: its zip (the .xdelta inside is used) or the .xdelta itself.</summary>
    public static string SetMod(string path, Action<double, string> progress)
    {
        var found = new List<(string? Entry, string Md5)>();
        if (path.EndsWith(".zip", StringComparison.OrdinalIgnoreCase))
        {
            using var zip = System.IO.Compression.ZipFile.OpenRead(path);
            var patches = zip.Entries.Where(e => e.Name.EndsWith(".xdelta", StringComparison.OrdinalIgnoreCase)).ToList();
            if (patches.Count == 0) throw new ArgumentException($"{Path.GetFileName(path)} has no .xdelta patch in it: choose the Spec II download.");
            foreach (var e in patches)
            {
                using var s = e.Open();
                found.Add((e.FullName, Md5Of(s, e.Length, progress, "Checking the Spec II download")));
            }
        }
        else
        {
            using var s = File.OpenRead(path);
            var head = new byte[4];
            if (s.Read(head) != 4 || head[0] != 0xD6 || head[1] != 0xC3 || head[2] != 0xC4)
                throw new ArgumentException($"{Path.GetFileName(path)} isn't the Spec II download (a .zip) or its .xdelta patch.");
            s.Position = 0;
            found.Add((null, Md5Of(s, s.Length, progress, "Checking the Spec II patch")));
        }
        foreach (var (entry, md5) in found)
            if (Patches.FirstOrDefault(p => p.PatchMd5 == md5) is { Version: not null } known)
            {
                _mod = (Path.GetFullPath(path), entry);
                return known.Version;
            }
        throw new ArgumentException("This Spec II patch isn't one this port runs. The port is built for Spec II 1.10 (the Full patch, made from the beta disc); "
            + "an upgrade patch, or another version, needs a port build of its own.");
    }

    public static void CancelMake() => _making?.Cancel();

    /// <summary>Patches the beta image with the Spec II patch into a new image beside it, checks the result's MD5 as it's
    /// written, and remembers it as the disc image. The player's files are only read.</summary>
    public static void MakeDisc(Action<double, string> progress)
    {
        var beta = _beta ?? throw new InvalidOperationException("Choose the GT4 Online Public Beta disc image first.");
        var mod = _mod ?? throw new InvalidOperationException("Choose the Spec II download first.");
        if (!File.Exists(beta)) throw new InvalidOperationException("The beta disc image isn't there any more: choose it again.");
        if (!File.Exists(mod.File)) throw new InvalidOperationException("The Spec II download isn't there any more: choose it again.");
        var output = MadePath(beta);
        if (File.Exists(output))
        {
            // made before (or by Spec II's own patcher, with this name): used if it checks out, never overwritten
            if (new FileInfo(output).Length == DiscBytes && Md5Of(output, progress, "Checking the image made before") == DiscMd5) { Remember(output); return; }
            throw new InvalidOperationException($"There's already a file called {Path.GetFileName(output)} beside the beta image, and it isn't Spec II 1.10. Move or rename it, then try again.");
        }
        var drive = new DriveInfo(Path.GetPathRoot(output)!);
        if (drive.AvailableFreeSpace < DiscBytes + (64 << 20))
            throw new InvalidOperationException($"Making the Spec II image needs {DiscBytes / 1e9:0.0} GB free on {drive.Name.TrimEnd(Path.DirectorySeparatorChar)}, beside the beta image; {drive.AvailableFreeSpace / 1e9:0.0} GB is free.");

        var part = output + ".part";
        using var cancel = new CancellationTokenSource();
        _making = cancel;
        try
        {
            using var hash = IncrementalHash.CreateHash(HashAlgorithmName.MD5);
            long written = 0;
            using (var outFile = new FileStream(part, FileMode.Create, FileAccess.Write, FileShare.None, 1 << 20))
            {
                outFile.SetLength(DiscBytes);
                System.IO.Compression.ZipArchive? zip = null;
                try
                {
                    Stream patch;
                    long patchBytes;
                    if (mod.Entry is null) { var fs = File.OpenRead(mod.File); patch = fs; patchBytes = fs.Length; }
                    else
                    {
                        zip = System.IO.Compression.ZipFile.OpenRead(mod.File);
                        var e = zip.GetEntry(mod.Entry) ?? throw new InvalidOperationException("The Spec II download changed: choose it again.");
                        patch = e.Open(); patchBytes = e.Length;
                    }
                    using (patch)
                        VcDiff.Apply(patch, patchBytes, beta, (b, n) =>
                        {
                            if (written + n > DiscBytes) throw new InvalidDataException("The patch makes a bigger image than Spec II 1.10.");
                            outFile.Write(b, 0, n);
                            hash.AppendData(b, 0, n);
                            written += n;
                        }, f => progress(f, $"Making the Spec II disc image: {(int)(f * 100)}%"), cancel.Token);
                }
                finally { zip?.Dispose(); }
            }
            var md5 = Convert.ToHexStringLower(hash.GetHashAndReset());
            if (written != DiscBytes || md5 != DiscMd5)
                throw new InvalidDataException($"The made image isn't Spec II 1.10 (MD5 {md5}, expected {DiscMd5}). Check the beta disc image and the Spec II download, and try again.");
            File.Move(part, output);
            Remember(output);
        }
        catch (OperationCanceledException) { throw new OperationCanceledException("Stopped: nothing was kept."); }
        finally
        {
            _making = null;
            try { if (File.Exists(part)) File.Delete(part); } catch { }
        }
    }

    static string Md5Of(string path, Action<double, string> progress, string label = "Checking the disc image")
    {
        using var f = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read, 1 << 20, FileOptions.SequentialScan);
        return Md5Of(f, f.Length, progress, label);
    }

    static string Md5Of(Stream f, long total, Action<double, string> progress, string label)
    {
        using var h = IncrementalHash.CreateHash(HashAlgorithmName.MD5);
        var buffer = new byte[4 << 20];
        long done = 0;
        int n, told = -1;
        while ((n = f.Read(buffer, 0, buffer.Length)) > 0)
        {
            h.AppendData(buffer, 0, n);
            done += n;
            int pct = total > 0 ? (int)Math.Min(100, done * 100 / total) : 0;
            if (pct != told) { told = pct; progress(pct / 100.0, $"{label}: {pct}%"); }
        }
        return Convert.ToHexStringLower(h.GetHashAndReset());
    }

    /// <summary>Before Play: the exe copied from beside gt4pc.exe, or downloaded from the latest release, when that's
    /// newer than the one in the specii folder (or there's none). A failed update leaves the installed one to run.</summary>
    public static async Task EnsureExeAsync(Updater.Release? latest, Action<double, string> progress)
    {
        if (BundledNewer()) { progress(1, "Setting up Spec II"); await Task.Run(() => InstallExe(Bundled)); return; }
        if (File.Exists(Bundled)) return;
        var version = ExeVersion();
        if (latest?.SpecIIUrl is not null && (!File.Exists(Exe) || version is null || Updater.IsNewer(latest.SpecIIVersion, version)))
        {
            try { await DownloadAsync(latest, progress); }
            catch when (File.Exists(Exe)) { LauncherLog.Note("specii: update failed; playing the installed exe"); }
        }
        if (!File.Exists(Exe))
            throw new InvalidOperationException(latest is null
                ? "Couldn't reach GitHub to get Spec II's game: check your connection and try again."
                : "Spec II's game isn't in a release yet.");
    }

    /// <summary>A gt4pc-specii.exe copied into the specii folder (its time kept: BundledNewer compares it).</summary>
    static void InstallExe(string file)
    {
        if (Game.Running) throw new InvalidOperationException("Close the game first.");
        // a program (MZ) that boots SCUS_974.36, Spec II's game (src/specii/specii_game.cpp): not gt4pc.exe picked by mistake
        var bytes = File.ReadAllBytes(file);
        if (bytes.Length < 1 << 20 || bytes[0] != 'M' || bytes[1] != 'Z' || bytes.AsSpan().IndexOf("SCUS_974.36"u8) < 0)
            throw new ArgumentException($"{Path.GetFileName(file)} isn't gt4pc-specii.exe, the port's build for Spec II.");
        Directory.CreateDirectory(Dir);
        if (!string.Equals(Path.GetFullPath(file), Path.GetFullPath(Exe), StringComparison.OrdinalIgnoreCase))
        {
            // the bytes checked above, through a temporary file: a failed write leaves the installed exe as it was
            var temp = Exe + ".new";
            try { File.WriteAllBytes(temp, bytes); File.SetLastWriteTimeUtc(temp, File.GetLastWriteTimeUtc(file)); File.Move(temp, Exe, true); }
            catch { try { File.Delete(temp); } catch { } throw; }
        }
        CopyFonts();
    }

    /// <summary>The release's GT4-SpecII-x.y.z.zip: its gt4pc-specii.exe unpacked into the specii folder.</summary>
    static async Task DownloadAsync(Updater.Release release, Action<double, string> progress)
    {
        if (release.SpecIIUrl is null) throw new InvalidOperationException("The latest release has no Spec II download yet.");
        if (Game.Running) throw new InvalidOperationException("Close the game first: its files are about to be replaced.");
        var zipPath = Path.Combine(Path.GetTempPath(), $"GT4-SpecII-{release.SpecIIVersion}.zip");
        try
        {
            await Updater.DownloadAsync(release.SpecIIUrl, release.SpecIIBytes, zipPath, progress);
            if (release.SpecIIBytes > 0 && new FileInfo(zipPath).Length != release.SpecIIBytes)
                throw new IOException("The download was cut short: try again.");
            progress(1, "Installing");
            using var zip = ZipFile.OpenRead(zipPath);
            var entry = zip.Entries.FirstOrDefault(e => string.Equals(e.Name, ExeName, StringComparison.OrdinalIgnoreCase))
                ?? throw new InvalidDataException($"The download has no {ExeName}.");
            Directory.CreateDirectory(Dir);
            var temp = Exe + ".new";
            try { entry.ExtractToFile(temp, true); File.Move(temp, Exe, true); }
            catch { try { File.Delete(temp); } catch { } throw; }
        }
        finally { try { File.Delete(zipPath); } catch { } }
        CopyFonts();
    }

    /// <summary>The fonts beside gt4pc.exe (the bundled PC font, ui_font), also beside gt4pc-specii.exe: the game
    /// looks for them in its own folder.</summary>
    static void CopyFonts()
    {
        var from = Path.Combine(Paths.GameDir, "fonts");
        if (!Directory.Exists(from)) return;
        var to = Directory.CreateDirectory(Path.Combine(Dir, "fonts")).FullName;
        foreach (var f in Directory.EnumerateFiles(from))
        {
            var target = Path.Combine(to, Path.GetFileName(f));
            if (!File.Exists(target) || new FileInfo(target).Length != new FileInfo(f).Length) File.Copy(f, target, true);
        }
    }

    /// <summary>The card Spec II plays, a folder in the shared memcard folder (Saves.Root): card.txt, else "Spec II".
    /// It can be a GT4 card too: one card holds both games' saves, as on a PS2.</summary>
    public static string CardName
    {
        get
        {
            try
            {
                var name = File.Exists(CardFile) ? File.ReadAllText(CardFile).Trim() : "";
                return Saves.IsCardName(name) ? name : DefaultCard;
            }
            catch { return DefaultCard; }
        }
    }

    public static void SetCard(string name)
    {
        Directory.CreateDirectory(Dir);
        File.WriteAllText(CardFile, name);
    }

    /// <summary>Spec II's cards from specii\memcard (0.3.0) into the shared memcard folder, once: the one it played
    /// (port0 unless its gt4.ini said otherwise) becomes "Spec II" (or "Spec II 2", ... when that name is taken) and
    /// stays Spec II's card; others keep their names (numbered when taken). Not while a game runs. Once card.txt
    /// exists (moved before, or picked on the Saves page) it is kept: a folder made later by the exe started outside
    /// the launcher (no GT4_MEMCARD) is moved over under its own name, and doesn't take over as Spec II's card.
    /// False when cards are left behind (a move failed, or a game runs).</summary>
    public static bool MoveOldCards()
    {
        try
        {
            if (!Directory.Exists(OldMemoryCards)) return true;
            if (Game.Running) return false;
            bool first = !File.Exists(CardFile);
            var played = GameSettings.Load(SettingsFile).MemoryCard;
            if (!Saves.IsCardName(played)) played = Saves.Default;
            Directory.CreateDirectory(Saves.Root);
            foreach (var d in new DirectoryInfo(OldMemoryCards).GetDirectories())
            {
                bool isPlayed = first && string.Equals(d.Name, played, StringComparison.OrdinalIgnoreCase);
                if (!d.EnumerateFileSystemInfos().Any()) { d.Delete(); continue; } // nothing saved on it
                var old = d.Name;
                var name = Saves.FreeName(isPlayed ? DefaultCard : old);
                d.MoveTo(Path.Combine(Saves.Root, name));
                LauncherLog.Note($@"specii: moved card {old} from specii\memcard to memcard\{name}");
                if (isPlayed) SetCard(name);
            }
            if (Directory.EnumerateFileSystemEntries(OldMemoryCards).Any()) return false;
            Directory.Delete(OldMemoryCards);
            return true;
        }
        catch (Exception x)
        {
            LauncherLog.Note($"specii: moving the old cards failed: {x.GetType().Name}: {x.Message}");
            return false;
        }
    }

    /// <summary>Starts Spec II: the retail game's settings copied into specii\gt4.ini (its own disc kept), then
    /// gt4pc-specii.exe --boot the checked disc, playing its card from the shared memcard folder (GT4_MEMCARD).</summary>
    public static async Task Launch()
    {
        if (!File.Exists(Exe)) throw new InvalidOperationException($"{ExeName} isn't installed yet.");
        if (Game.Running) throw new InvalidOperationException("The game is already running.");
        var disc = Disc ?? throw new InvalidOperationException(DiscNamed() is null
            ? "Choose your Spec II disc image first."
            : "Your Spec II disc image was moved or changed since it was checked: choose it again.");
        var own = GameSettings.Load(SettingsFile);
        var s = GameSettings.Load();
        s.Disc = disc;
        s.MemoryCard = own.MemoryCard;
        s.Save(SettingsFile);
        CopyFonts();
        // not on an empty card while the saves are left behind
        if (!MoveOldCards())
            throw new InvalidOperationException(@"Couldn't move Spec II's saves from specii\memcard into the memcard folder. Close anything using them (the launcher log says what failed) and try again.");
        var card = Path.Combine(Saves.Root, CardName);
        Directory.CreateDirectory(card);
        await Game.Start(Exe, disc, Log, "Spec II", new() { ["GT4_MEMCARD"] = Platform.WinePath(card) });
    }
}
