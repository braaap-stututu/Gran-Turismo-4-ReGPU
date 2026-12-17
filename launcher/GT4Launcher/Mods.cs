using System.Diagnostics;
using System.IO.Compression;
using System.Text;

namespace GT4Launcher;

/// <summary>
/// Mods: files that take the place of the disc's GT4.VOL files (docs/MODS.md; src/hal/disc_volume.cpp uses them). Each
/// one is a folder in mods beside gt4pc.exe, its files in the volume's own folders; one switched off is moved to
/// mods_off. Installed from a zip, a folder or loose files: each file's place is found from the disc's own list of
/// files (gt4pc --list-files), so nothing is ever written outside the mod's folder. Mods that add cars, in the form
/// GT3 and GT4 Revisited use, go in as they are (CarMods.cs).
/// </summary>
public static class Mods
{
    public static string Root => Paths.Mods;
    public static string Off => Path.Combine(Paths.GameDir, "mods_off");

    /// <summary>A mod. Beaten: how many of its files another mod's take the place of, and By: that mod (or mods).</summary>
    public sealed record Mod(string Name, string Title, string Author, string Version, string About, bool On, int Files, long Bytes, int Beaten, string By, CarMods.Item[] Adds);
    /// <summary>What an install did, or (dry) would do: each file's place, and what is odd about it.</summary>
    public sealed record Report(string Name, string Folder, bool Replaces, Placed[] Files, string[] Left, string[] Warnings, CarMods.Item[] Adds);
    public sealed record Placed(string From, string To, long Bytes);

    /// <summary>GT4.VOL's top folders: one of these straight in mods holds files put there by hand, not a mod.</summary>
    static readonly HashSet<string> VolumeFolders = new(StringComparer.OrdinalIgnoreCase)
    {
        "advertise", "bgm", "cameras", "car", "character", "config", "crs", "description", "dnas", "eyetoy", "fep", "font", "icon",
        "menu", "music", "narration", "photo", "piece", "pit", "printer", "projects", "race", "race_display", "replay", "rtext",
        "script", "sound", "specdb", "text", "tire", "usedcar", "wheel", "wing",
    };
    static readonly string[] Notes = [".txt", ".md"];

    // ---- the list

    public static object State()
    {
        var mods = new List<Mod>();
        var owner = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase); // a file's path: the mod used for it
        var files = new Dictionary<string, List<string>>(StringComparer.OrdinalIgnoreCase);
        int loose = 0;
        if (Directory.Exists(Root))
        {
            // as the game goes: the higher priority (mod.ini) wins, then the later name, and files straight in mods win over all
            foreach (var dir in Folders(Root).OrderBy(d => Priority(d.FullName)))
            {
                files[dir.Name] = Places(dir);
                foreach (var f in files[dir.Name]) owner[f] = dir.Name;
            }
            foreach (var f in new DirectoryInfo(Root).EnumerateDirectories().Where(d => VolumeFolders.Contains(d.Name)).SelectMany(d => d.EnumerateFiles("*", SearchOption.AllDirectories)))
            {
                loose++;
                owner[Path.GetRelativePath(Root, f.FullName).Replace('\\', '/')] = "";
            }
            foreach (var dir in Folders(Root))
            {
                var beaten = files[dir.Name].Where(f => owner[f] != dir.Name).ToList();
                var by = string.Join(", ", beaten.Select(f => owner[f]).Distinct().Select(n => n == "" ? "the files put in by hand" : Info(Path.Combine(Root, n)).Title));
                mods.Add(Read(dir, true, files[dir.Name].Count, beaten.Count, by));
            }
        }
        if (Directory.Exists(Off))
            foreach (var dir in Folders(Off)) mods.Add(Read(dir, false, Places(dir).Count, 0, ""));
        return new { mods = mods.OrderBy(m => m.Title, StringComparer.OrdinalIgnoreCase), loose, running = Game.Running, disc = File.Exists(GameSettings.Load().Disc) };
    }

    static IEnumerable<DirectoryInfo> Folders(string root) =>
        new DirectoryInfo(root).EnumerateDirectories().Where(d => !d.Name.StartsWith('.') && !(root == Root && VolumeFolders.Contains(d.Name)))
            .OrderBy(d => Lower(d.Name), StringComparer.Ordinal);

    static string Lower(string s) => string.Concat(s.Select(c => c is >= 'A' and <= 'Z' ? (char)(c + 32) : c)); // as the game compares them

    /// <summary>The files' paths in GT4.VOL: from the first of its top folders on (a mod unpacked by hand can sit deeper).</summary>
    static List<string> Places(DirectoryInfo dir)
    {
        var list = new List<string>();
        if (CarMods.Read(dir).Adds.Length > 0) // (one that adds cars: what is in its files folder, if it has one)
        {
            var files = new DirectoryInfo(Path.Combine(dir.FullName, "files"));
            if (files.Exists) list.AddRange(files.EnumerateFiles("*", SearchOption.AllDirectories).Select(f => Path.GetRelativePath(files.FullName, f.FullName).Replace('\\', '/')));
            return list;
        }
        foreach (var f in dir.EnumerateFiles("*", SearchOption.AllDirectories))
        {
            var parts = Path.GetRelativePath(dir.FullName, f.FullName).Split('\\', '/');
            int at = Array.FindIndex(parts, 0, parts.Length - 1, VolumeFolders.Contains);
            if (at >= 0) list.Add(string.Join('/', parts[at..]));
        }
        return list;
    }

    static Mod Read(DirectoryInfo dir, bool on, int files, int beaten, string by)
    {
        var i = Info(dir.FullName);
        return new Mod(dir.Name, i.Title, i.Author, i.Version, i.About, on, files, dir.EnumerateFiles("*", SearchOption.AllDirectories).Sum(f => f.Length), beaten, by, CarMods.Read(dir).Adds);
    }

    /// <summary>mod.ini: name, author, version, description (key = value). All of it optional.</summary>
    static (string Title, string Author, string Version, string About) Info(string dir)
    {
        var v = Ini(dir);
        return (v.GetValueOrDefault("name", "") is { Length: > 0 } n ? n : Path.GetFileName(dir), v.GetValueOrDefault("author", ""), v.GetValueOrDefault("version", ""), v.GetValueOrDefault("description", ""));
    }

    static int Priority(string dir) => int.TryParse(Ini(dir).GetValueOrDefault("priority", ""), out int n) ? n : 0;

    static Dictionary<string, string> Ini(string dir)
    {
        var file = Path.Combine(dir, "mod.ini");
        string text = "";
        try { if (File.Exists(file) && new FileInfo(file).Length < 64 << 10) text = File.ReadAllText(file); }
        catch (Exception x) when (x is IOException or UnauthorizedAccessException) { }
        return Values(text);
    }

    static Dictionary<string, string> Values(string ini)
    {
        var v = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        foreach (var line in ini.Split('\n'))
        {
            var t = line.Trim().TrimStart('\uFEFF');
            int eq = t.IndexOf('=');
            if (eq <= 0 || t[0] is '#' or ';') continue;
            var value = t[(eq + 1)..];
            if (value.IndexOf(" ;", StringComparison.Ordinal) is >= 0 and int note) value = value[..note];
            value = value.Trim();
            v[t[..eq].Trim()] = value.Length > 300 ? value[..300] : value;
        }
        return v;
    }

    // ---- on, off, away

    static string Existing(string name)
    {
        if (name.Length == 0 || name.IndexOfAny(Path.GetInvalidFileNameChars()) >= 0 || name.StartsWith('.') || VolumeFolders.Contains(name)) throw new ArgumentException("No such mod.");
        foreach (var root in new[] { Root, Off })
            if (Directory.Exists(Path.Combine(root, name))) return Path.Combine(root, name);
        throw new ArgumentException($"{name} isn't installed any more.");
    }

    static void NotRunning()
    {
        if (Game.Running) throw new InvalidOperationException("The game is running: close it first.");
    }

    public static void Set(string name, bool on)
    {
        NotRunning();
        var from = Existing(name);
        var to = Path.Combine(on ? Root : Off, name);
        if (string.Equals(from, to, StringComparison.OrdinalIgnoreCase)) return;
        if (Directory.Exists(to)) throw new InvalidOperationException($"There is already a folder {to}.");
        Directory.CreateDirectory(Path.GetDirectoryName(to)!);
        Directory.Move(from, to);
    }

    public static void Remove(string name)
    {
        NotRunning();
        Directory.Delete(Existing(name), recursive: true);
    }

    // ---- installing

    /// <summary>One mod to install: where its files come from, and what the player still has to say.</summary>
    sealed class Package
    {
        public string Source = "";            // the zip or folder, or "" for loose files
        public string Name = "";
        public string Folder = "";            // a mod that adds cars: its own, kept as it is
        public bool Named, Replace;
        public bool Rest;                     // what else was beside such mods: nothing wrong if it's of no use
        public List<(string Path, long Bytes, Func<Stream> Open)> Files = [];
        public Dictionary<string, string> Picked = []; // a file here: its place in GT4.VOL
        public void Dispose() { _zip?.Dispose(); _zip = null; }
        ZipArchive? _zip;
        public void Zip(ZipArchive z) => _zip = z;
    }

    static readonly Queue<Package> Waiting = new();
    static readonly List<string> Done = [], Left = [];
    static bool _dry; // find every file's place, write nothing
    public static List<Report> Reports { get; } = [];
    static (string Key, Dictionary<string, string> All, ILookup<string, string> ByName)? _volume;

    /// <summary>Files (zips: a mod each; anything else: one mod together) or one folder. Then Continue until it has no question.</summary>
    public static void Begin(string[] paths, bool folder, bool dry = false)
    {
        Cancel();
        Reports.Clear();
        _dry = dry;
        if (!dry) NotRunning();
        if (folder)
        {
            var dir = new DirectoryInfo(paths[0]);
            var p = new Package { Source = dir.Name, Name = dir.Name };
            foreach (var f in dir.EnumerateFiles("*", SearchOption.AllDirectories))
            {
                if (p.Files.Count >= 50000) throw new InvalidDataException($"{dir.Name} has too many files to be a mod. Pick the mod's own folder.");
                p.Files.Add((Path.GetRelativePath(dir.Parent?.FullName ?? dir.FullName, f.FullName), f.Length, () => File.OpenRead(f.FullName)));
            }
            Waiting.Enqueue(p);
            return;
        }
        var loose = new Package();
        foreach (var path in paths)
        {
            var name = Path.GetFileName(path);
            switch (Path.GetExtension(path).ToLowerInvariant())
            {
                case ".zip":
                    var p = new Package { Source = name, Name = Path.GetFileNameWithoutExtension(path) };
                    ZipArchive zip;
                    try { zip = ZipFile.OpenRead(path); }
                    catch (InvalidDataException) { throw new InvalidDataException($"{name} can't be read: it's damaged, or isn't really a zip."); }
                    p.Zip(zip);
                    Waiting.Enqueue(p);
                    foreach (var e in zip.Entries)
                        if (e.Name.Length > 0 && !e.FullName.StartsWith("__MACOSX/")) p.Files.Add((e.FullName, e.Length, e.Open));
                    break;
                case ".7z" or ".rar":
                    Cancel();
                    throw new InvalidDataException($"{name}: the launcher opens .zip files only. Unpack it, then use Add a folder.");
                case ".iso" or ".chd" or ".xdelta" or ".bin" when new FileInfo(path).Length > 100 << 20:
                case ".xdelta":
                    Cancel();
                    throw new InvalidDataException($"{name} is a disc image or a patch for one, not a mod's files. Only files that take the place of GT4's own can go in.");
                default:
                    loose.Files.Add((path, new FileInfo(path).Length, () => File.OpenRead(path)));
                    break;
            }
        }
        if (loose.Files.Count > 0) Waiting.Enqueue(loose);
    }

    public static void Cancel()
    {
        foreach (var p in Waiting) p.Dispose();
        Waiting.Clear();
        Done.Clear();
        Left.Clear();
    }

    /// <summary>The player's answer to the question last asked.</summary>
    public static void Answer(string kind, string file, string value)
    {
        if (!Waiting.TryPeek(out var p)) throw new InvalidOperationException("Nothing is being installed.");
        if (kind == "place") p.Picked[file] = value;
        else if (kind == "name") (p.Name, p.Named) = (value, true);
        else if (kind == "replace") p.Replace = true;
        else throw new ArgumentException("Unknown answer.");
    }

    /// <summary>A package that holds mods which add cars: one for each of them, and one for whatever else is there.</summary>
    static void Split(Package p)
    {
        var roots = CarMods.Roots(p.Files.Select(f => f.Path.Replace('\\', '/')));
        if (roots.Length == 0) return;
        var found = roots.ToDictionary(r => r, _ => new List<(string Path, long Bytes, Func<Stream> Open)>(), StringComparer.OrdinalIgnoreCase);
        var rest = new List<(string Path, long Bytes, Func<Stream> Open)>();
        foreach (var f in p.Files)
        {
            var path = f.Path.Replace('\\', '/');
            var root = roots.FirstOrDefault(r => path.StartsWith(r, StringComparison.OrdinalIgnoreCase)); // (the deepest first)
            if (root is null) rest.Add(f);
            else found[root].Add((path[root.Length..], f.Bytes, f.Open));
        }
        foreach (var (root, files) in found.OrderBy(f => f.Key, StringComparer.OrdinalIgnoreCase))
        {
            var name = root.TrimEnd('/').Split('/')[^1] is { Length: > 0 } n ? n : p.Name;
            Waiting.Enqueue(new Package { Source = p.Source, Name = name, Folder = FolderName(name), Named = true, Files = files });
        }
        p.Files = rest;
        p.Rest = true;
    }

    /// <summary>Installs what can be: { ask } with a question for Answer, or { installed, left } when all of it is done.</summary>
    public static async Task<object> Continue()
    {
        try
        {
            var (all, byName) = await Volume();
            while (Waiting.TryPeek(out var p))
            {
                if (p is { Folder: "", Rest: false, Source.Length: > 0 }) Split(p);
                if (p.Rest && Waiting.Count > 1 && Waiting.Any(w => w.Folder.Length > 0)) // its zip stays open for the others: they go first
                {
                    Waiting.Dequeue();
                    Waiting.Enqueue(p);
                    continue;
                }
                if (Install(p, all, byName) is { } ask) return new { ask };
                Waiting.Dequeue().Dispose();
            }
            var r = new { installed = Done.ToArray(), warnings = Reports.SelectMany(x => x.Warnings).Distinct().Take(12).ToArray(), left = Left.Take(12).ToArray(), leftCount = Left.Count };
            Cancel();
            return r;
        }
        catch { Cancel(); throw; }
    }

    static object? Install(Package p, Dictionary<string, string> all, ILookup<string, string> byName)
    {
        var what = p.Source.Length > 0 ? p.Source : "These files";
        if (p.Folder.Length > 0) return InstallCars(p, what);
        // each file's place: its path there with the folders above it (the zip's, the mod's) passed over; else by its
        // name and as many of its folders as agree
        var place = new Dictionary<string, (string From, long Bytes, Func<Stream> Open)>(StringComparer.OrdinalIgnoreCase);
        var keep = new List<(string Name, long Bytes, Func<Stream> Open)>();
        var left = new List<string>();
        foreach (var (path, bytes, open) in p.Files)
        {
            var parts = path.Split('/', '\\');
            string? to = null;
            for (int i = 0; i < parts.Length - 1 && to is null; i++) all.TryGetValue(string.Join('/', parts[i..]), out to);
            if (to is null && p.Picked.TryGetValue(path, out var picked))
            {
                if (picked.Length == 0) { left.Add(parts[^1]); continue; } // left out by the player
                all.TryGetValue(picked, out to);
            }
            var ext = Path.GetExtension(path).ToLowerInvariant();
            if (to is null && (Notes.Contains(ext) || parts[^1].Equals("mod.ini", StringComparison.OrdinalIgnoreCase)))
            {
                if (bytes < 1 << 20 && !keep.Any(k => k.Name.Equals(parts[^1], StringComparison.OrdinalIgnoreCase))) keep.Add((parts[^1], bytes, open));
                continue;
            }
            if (to is null)
            {
                var could = byName[Lower(parts[^1])].ToArray();
                int Agree(string v) { var q = v.Split('/'); int n = 0; while (n < q.Length && n < parts.Length && q[^(n + 1)].Equals(parts[^(n + 1)], StringComparison.OrdinalIgnoreCase)) n++; return n; }
                if (could.Length > 1) { int best = could.Max(Agree); could = could.Where(c => Agree(c) == best).ToArray(); }
                if (could.Length > 1) // the folder picked for another of its files goes for this one too
                {
                    var same = could.Where(c => p.Picked.Values.Any(v => v.Length > 0 && v[..v.LastIndexOf('/')] == c[..c.LastIndexOf('/')])).ToArray();
                    if (same.Length == 1) could = same;
                }
                if (could.Length > 1) return new { kind = "place", file = path, name = parts[^1], source = p.Source, places = could };
                if (could.Length == 0) { left.Add(parts[^1]); continue; }
                to = could[0];
            }
            if (!place.TryAdd(to, (path, bytes, open)))
                throw new InvalidDataException($"{what}: there are two files for {to} ({place[to].From} and {path}). If it holds several versions of the mod, unpack it and add the folder of the one you want.");
        }
        if (place.Count == 0 && p.Rest) { Left.AddRange(left); return null; }
        if (place.Count == 0) throw new InvalidDataException(What(p, what));

        if (!p.Named && keep.FirstOrDefault(k => k.Name.Equals("mod.ini", StringComparison.OrdinalIgnoreCase)) is { Name: not null } ini)
        {
            using var r = new StreamReader(ini.Open(), Encoding.UTF8);
            if (Values(r.ReadToEnd()).GetValueOrDefault("name", "") is { Length: > 0 } n) p.Name = n;
        }
        if (p.Name.Length == 0) return new { kind = "name", file = "", name = Path.GetFileNameWithoutExtension(place.Values.First().From) };
        var folder = FolderName(p.Name);

        return Put(p, what, folder, place.ToDictionary(f => f.Key, f => f.Value), keep, left, Odd(place), []);
    }

    /// <summary>A mod that adds cars: every file of it as it is, in a folder of its own name.</summary>
    static object? InstallCars(Package p, string what)
    {
        var place = new Dictionary<string, (string From, long Bytes, Func<Stream> Open)>(StringComparer.OrdinalIgnoreCase);
        var left = new List<string>();
        foreach (var (path, bytes, open) in p.Files)
            if (CarMods.Place(path) is { } to) { if (!place.TryAdd(to, (path, bytes, open))) throw new InvalidDataException($"{what}: there are two files for {to}."); }
            else left.Add(path.Split('/')[^1]);
        if (place.TryGetValue("mod.ini", out var ini))
        {
            using var r = new StreamReader(ini.Open(), Encoding.UTF8);
            if (Values(r.ReadToEnd()).GetValueOrDefault("name", "") is { Length: > 0 } n) p.Name = n;
        }
        var rims = Waiting.Where(w => w.Folder.Length > 0).SelectMany(w => w.Files).Where(f => f.Path.StartsWith("wheels/", StringComparison.OrdinalIgnoreCase)).Select(f => Path.GetFileNameWithoutExtension(f.Path))
            .Concat(Reports.SelectMany(r => r.Adds).Where(a => a.Kind == "rim").Select(a => a.Label))
            .Concat(Directory.Exists(Root) ? Folders(Root).SelectMany(d => CarMods.Read(d).Adds).Where(a => a.Kind == "rim").Select(a => a.Label) : [])
            .ToHashSet(StringComparer.OrdinalIgnoreCase);
        var has = CarMods.Read(place.ToDictionary(f => f.Key, f => f.Value.Open, StringComparer.OrdinalIgnoreCase), rims.Contains);
        return Put(p, what, p.Folder, place, [], left, [.. has.Warnings, .. CarMods.Unused(p.Files.Select(f => f.Path))], has.Adds);
    }

    static object? Put(Package p, string what, string folder, Dictionary<string, (string From, long Bytes, Func<Stream> Open)> place, List<(string Name, long Bytes, Func<Stream> Open)> keep, List<string> left, string[] odd, CarMods.Item[] adds)
    {
        var was = new[] { Root, Off }.Select(r => Path.Combine(r, folder)).FirstOrDefault(Directory.Exists);
        if (was is not null && !p.Replace && !_dry) return new { kind = "replace", file = "", name = folder };

        long need = place.Values.Sum(f => f.Bytes) + keep.Sum(f => f.Bytes);
        var drive = new DriveInfo(Path.GetPathRoot(Path.GetFullPath(Paths.GameDir))!);
        if (drive.AvailableFreeSpace < need + (64 << 20)) throw new IOException($"{what} needs {need >> 20} MB, more than drive {drive.Name} has free.");

        Reports.Add(new Report(p.Name, folder, was is not null, [.. place.Select(f => new Placed(f.Value.From, f.Key, f.Value.Bytes))], [.. left], odd, adds));
        if (_dry)
        {
            Done.Add(p.Name);
            Left.AddRange(left);
            return null;
        }

        // made beside, then moved in whole
        var made = Path.Combine(Off, ".new");
        if (Directory.Exists(made)) Directory.Delete(made, true);
        try
        {
            foreach (var (to, f) in place) Copy(f.Open, f.Bytes, Path.Combine(made, to.Replace('/', '\\')));
            foreach (var f in keep) Copy(f.Open, f.Bytes, Path.Combine(made, f.Name));
            NotRunning();
            var target = was ?? Path.Combine(Root, folder); // one that was off stays off
            var old = Path.Combine(Off, ".old");
            if (Directory.Exists(old)) Directory.Delete(old, true);
            if (was is not null) Directory.Move(was, old);
            Directory.CreateDirectory(Path.GetDirectoryName(target)!);
            try { Directory.Move(made, target); }
            catch { if (was is not null) Directory.Move(old, was); throw; }
            if (Directory.Exists(old)) Directory.Delete(old, true);
        }
        finally
        {
            if (Directory.Exists(made)) Directory.Delete(made, true);
            if (Directory.Exists(Off) && !Directory.EnumerateFileSystemEntries(Off).Any()) Directory.Delete(Off);
        }
        Done.Add(p.Name);
        Left.AddRange(left);
        return null;
    }

    /// <summary>Files that are in the right place and still can't work.</summary>
    static string[] Odd(Dictionary<string, (string From, long Bytes, Func<Stream> Open)> place)
    {
        var odd = new List<string>();
        foreach (var (to, f) in place)
        {
            if (f.Bytes == 0) { odd.Add($"{to} is empty."); continue; }
            var head = new byte[4];
            using var s = f.Open();
            if (s.ReadAtLeast(head, 4, throwOnEndOfStream: false) == 4 && head is [0xC5, 0xEE, 0xF7, 0xFF])
                odd.Add($"{to} is still packed as on the disc. Mods need it unpacked.");
        }
        return [.. odd];
    }

    /// <summary>Why nothing in it can be used.</summary>
    static string What(Package p, string what)
    {
        var ext = p.Files.Select(f => Path.GetExtension(f.Path).ToLowerInvariant()).ToHashSet();
        var start = p.Source.Length > 0 ? $"{what} has no files" : "None of these are files";
        if (ext.Contains(".glb")) return $"{start} of GT4's. A mod that adds a car has a cars folder with the car's .ini in it, which this one doesn't.";
        if (p.Files.Any(f => f.Path.Replace('\\', '/').Split('/') is [.., "events", _]) && ext.Contains(".ini")) return $"{start} of GT4's. Mods with events of their own aren't supported yet.";
        if (p.Files.Any(f => f.Path.Replace('\\', '/').Contains("liveries/"))) return $"{start} of GT4's. Mods with liveries and paint colours aren't supported yet.";
        if (ext.Overlaps([".dds", ".png"])) return $"{start} of GT4's. It looks like a texture pack: put its folder in the textures folder (Graphics page).";
        if (ext.Contains(".mp3")) return $"{start} of GT4's. Songs go in the mp3 folder (Enhancements, Sound).";
        if (ext.Contains(".xdelta") || ext.Contains(".iso")) return $"{start} of GT4's: it's a disc image or a patch for one, which can't be installed here.";
        if (ext.Contains(".pnach")) return $"{start} of GT4's: .pnach files are PCSX2 cheats, which can't be used here.";
        if (ext.Contains(".zip")) return $"{what} holds another zip: unpack it and add that one.";
        return $"{start} that GT4's disc has. A mod's files need the names they have in GT4.VOL.";
    }

    static void Copy(Func<Stream> open, long bytes, string file)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(file)!);
        using var from = open();
        using var to = File.Create(file);
        var part = new byte[1 << 20];
        long done = 0;
        for (int n; (n = from.Read(part)) > 0;)
        {
            if ((done += n) > bytes) throw new InvalidDataException($"{Path.GetFileName(file)} is bigger than the zip says: the zip is damaged.");
            to.Write(part, 0, n);
        }
        if (done != bytes) throw new InvalidDataException($"{Path.GetFileName(file)} can't be read whole: the zip is damaged.");
    }

    static string FolderName(string name)
    {
        var bad = Path.GetInvalidFileNameChars();
        var s = string.Concat(name.Select(c => bad.Contains(c) ? ' ' : c)).Trim().TrimEnd('.').TrimStart('.').Trim();
        if (s.Length > 60) s = s[..60].Trim();
        if (s.Length == 0) s = "Mod";
        var stem = s.Split('.')[0].Trim().ToUpperInvariant(); // names Windows keeps for itself
        if (VolumeFolders.Contains(s) || stem is "CON" or "PRN" or "AUX" or "NUL" || (stem.Length == 4 && (stem.StartsWith("COM") || stem.StartsWith("LPT")) && char.IsDigit(stem[3]))) s = "Mod " + s;
        return s;
    }

    /// <summary>GT4.VOL's files, asked of the game once per disc image: by their path, and by their name alone.</summary>
    public static async Task<string[]> DiscFiles() => [.. (await Volume()).All.Values.Order(StringComparer.Ordinal)];

    static async Task<(Dictionary<string, string> All, ILookup<string, string> ByName)> Volume()
    {
        var disc = GameSettings.Load().Disc;
        if (!File.Exists(disc)) throw new InvalidOperationException("Pick your Gran Turismo 4 disc image first (Play page): its list of files tells where a mod's files go.");
        if (!File.Exists(Paths.Exe)) throw new InvalidOperationException("gt4pc.exe is missing from this install.");
        var key = disc + "|" + File.GetLastWriteTimeUtc(disc).Ticks;
        if (_volume is { } v && v.Key == key) return (v.All, v.ByName);
        var dir = Path.Combine(Path.GetTempPath(), "gt4pc-files");
        Directory.CreateDirectory(dir);
        var file = Path.Combine(dir, "files.txt");
        File.Delete(file);
        var psi = new ProcessStartInfo(Paths.Exe) { WorkingDirectory = Paths.GameDir, UseShellExecute = false, CreateNoWindow = true };
        foreach (var arg in new[] { "--list-files", disc, file }) psi.ArgumentList.Add(arg);
        psi.Environment["GT4_LOG_DIR"] = dir; // the player's gt4.log stays as it was
        using (var p = Process.Start(psi) ?? throw new InvalidOperationException("gt4pc.exe didn't start."))
        {
            using var cts = new CancellationTokenSource(TimeSpan.FromSeconds(60));
            try { await p.WaitForExitAsync(cts.Token); }
            catch (OperationCanceledException) { try { p.Kill(entireProcessTree: true); } catch { } }
        }
        var all = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        if (File.Exists(file))
            foreach (var line in await File.ReadAllLinesAsync(file)) if (line.Length > 0) all.TryAdd(line, line);
        if (all.Count == 0) throw new InvalidDataException("The disc image's list of files couldn't be read. Is it Gran Turismo 4 (SCUS-97328)?");
        var byName = all.Values.ToLookup(p => Lower(p[(p.LastIndexOf('/') + 1)..]));
        _volume = (key, all, byName);
        return (all, byName);
    }
}
