using System.IO.Compression;
using System.Text;
using System.Text.Json.Serialization;

namespace GT4Launcher;

/// <summary>
/// The memory cards: each one a folder in memcard beside gt4pc.exe, as the game keeps port 1's card
/// (src/hal/iop_mc.cpp). The one played is memory_card in gt4.ini (port0 when unset). Backups are zips in
/// memcard\backups. As the FM2 launcher's profiles (Profiles.cs there), with PS2 card images and .psu saves
/// read too, so a save from PCSX2 or a real PS2 comes over.
/// </summary>
public static class Saves
{
    public const string Default = "port0";
    /// <summary>GT4's save folder on the card (the US disc, SCUS-97328).</summary>
    public const string Gt4Save = "BASCUS-97328GAMEDATA";
    /// <summary>Spec II's save folder (the GT4 Online Public Beta, SCUS-97436): its cards are tagged Spec II.</summary>
    public const string SpecIISave = "BASCUS-97436GAMEDATA";
    public static string Root => Paths.MemoryCard;
    public static string Backups => Path.Combine(Root, "backups");

    /// <summary>A card. Active: GT4 plays it. SpecII: it has a Spec II save. SpecIIActive: Spec II plays it.</summary>
    public sealed record Card(string Name, long Bytes, DateTime? LastSaved, bool Active, bool Gt4, string[] Saves,
        // (named for the page as written: camelCase would make them specII, specIIActive)
        [property: JsonPropertyName("specii")] bool SpecII = false, [property: JsonPropertyName("speciiActive")] bool SpecIIActive = false,
        Cheats? Cheats = null);
    public sealed record Backup(string File, string Card, long Bytes, DateTime Made, string Tag);

    public static string ActiveName => string.IsNullOrWhiteSpace(GameSettings.Load().MemoryCard) ? Default : GameSettings.Load().MemoryCard;

    public static List<Card> List()
    {
        SpecII.MoveOldCards();
        var active = ActiveName;
        var spec = SpecIICard;
        var cards = new List<Card>();
        if (Directory.Exists(Root))
            foreach (var d in new DirectoryInfo(Root).EnumerateDirectories())
            {
                if (string.Equals(d.Name, "backups", StringComparison.OrdinalIgnoreCase)) continue;
                cards.Add(Info(d, string.Equals(d.Name, active, StringComparison.OrdinalIgnoreCase), spec is not null && string.Equals(d.Name, spec, StringComparison.OrdinalIgnoreCase)));
            }
        // the cards played, before the game has made them (Spec II's once Spec II is installed)
        if (!cards.Any(c => c.Active))
            cards.Add(new Card(active, 0, null, true, false, [], SpecIIActive: string.Equals(active, spec, StringComparison.OrdinalIgnoreCase)));
        if (spec is not null && !cards.Any(c => c.SpecIIActive))
            cards.Add(new Card(spec, 0, null, false, false, [], SpecIIActive: true));
        return cards.OrderBy(c => c.Name, StringComparer.OrdinalIgnoreCase).ToList();
    }

    /// <summary>The card Spec II plays (SpecII.CardName), or null while Spec II isn't installed.</summary>
    static string? SpecIICard => File.Exists(GT4Launcher.SpecII.Exe) ? GT4Launcher.SpecII.CardName : null;

    static Card Info(DirectoryInfo d, bool active, bool specActive)
    {
        long bytes = 0;
        DateTime? last = null;
        foreach (var f in d.EnumerateFiles("*", SearchOption.AllDirectories))
        {
            if (f.Name == Cheats.FileName) continue; // the launcher's, not a save
            bytes += f.Length;
            if (last is null || f.LastWriteTime > last) last = f.LastWriteTime;
        }
        // a Spec II save's title is the beta's ("Gran Turismo 4" too): tagged so the two aren't confused
        var saves = d.EnumerateDirectories().Select(s => (Title(s.FullName) ?? s.Name)
            + (string.Equals(s.Name, SpecIISave, StringComparison.OrdinalIgnoreCase) ? " (Spec II)" : "")).ToArray();
        var gt4 = File.Exists(Path.Combine(d.FullName, Gt4Save, Gt4Save));
        var specii = Directory.Exists(Path.Combine(d.FullName, SpecIISave));
        return new Card(d.Name, bytes, last, active, gt4, saves, specii, specActive, Cheats.Load(d.FullName));
    }

    /// <summary>A save's title from its icon.sys (Shift-JIS, often full-width letters), on one line.</summary>
    static string? Title(string dir)
    {
        try
        {
            var b = File.ReadAllBytes(Path.Combine(dir, "icon.sys"));
            if (b.Length < 0xC0 + 68 || Encoding.ASCII.GetString(b, 0, 4) != "PS2D") return null;
            int len = 0;
            while (len + 1 < 68 && (b[0xC0 + len] != 0 || b[0xC0 + len + 1] != 0)) len += 2;
            Encoding.RegisterProvider(CodePagesEncodingProvider.Instance);
            // two lines: the second starts at the byte offset in +6
            int cut = Math.Clamp((int)BitConverter.ToUInt16(b, 6), 0, len);
            var sjis = Encoding.GetEncoding(932);
            var text = (sjis.GetString(b, 0xC0, cut) + " " + sjis.GetString(b, 0xC0 + cut, len - cut)).Normalize(NormalizationForm.FormKC);
            text = string.Join(' ', text.Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries));
            return text.Length > 0 ? text : null;
        }
        catch { return null; }
    }

    static string Dir(string name)
    {
        var dir = Path.Combine(Root, Clean(name));
        if (!Directory.Exists(dir)) throw new ArgumentException($"There's no card called {name}.");
        return dir;
    }

    static string Clean(string name)
    {
        name = (name ?? "").Trim();
        if (name.Length == 0 || name.Length > 32 || name is "." or ".." || name.EndsWith('.')
            || name.IndexOfAny(Path.GetInvalidFileNameChars()) >= 0 || name.Any(c => c is '#' or '=' || char.IsControl(c))
            || string.Equals(name, "backups", StringComparison.OrdinalIgnoreCase))
            throw new ArgumentException("A card name is up to 32 letters, without \\ / : * ? \" < > | # =.");
        return name;
    }

    /// <summary>A name Clean accepts (a card name read from a file: card.txt, gt4.ini).</summary>
    public static bool IsCardName(string? name)
    {
        try { Clean(name ?? ""); return true; }
        catch (ArgumentException) { return false; }
    }

    static string NewName(string name)
    {
        name = Clean(name);
        if (Directory.Exists(Path.Combine(Root, name))) throw new ArgumentException($"A card called {name} already exists.");
        return name;
    }

    /// <summary>A free name near the one given (for imports): "name", "name 2", ...</summary>
    public static string FreeName(string name)
    {
        var chars = (name ?? "").Where(c => !char.IsControl(c) && c is not '#' and not '=' && Array.IndexOf(Path.GetInvalidFileNameChars(), c) < 0);
        var stem = new string(chars.Take(28).ToArray()).Trim().TrimEnd('.');
        if (stem.Length == 0 || string.Equals(stem, "backups", StringComparison.OrdinalIgnoreCase)) stem = "Imported";
        var n = stem;
        for (int i = 2; Directory.Exists(Path.Combine(Root, n)); i++) n = $"{stem} {i}";
        return n;
    }

    static void NotRunning()
    {
        // both games play cards from this folder
        if (Game.Running) throw new InvalidOperationException("Close the game first: it has the memory card open.");
    }

    public static void SetActive(string name)
    {
        name = Clean(name);
        if (!Directory.Exists(Path.Combine(Root, name)) && name != Default) throw new ArgumentException($"There's no card called {name}.");
        var s = GameSettings.Load();
        s.MemoryCard = name == Default ? "" : name;
        s.Save();
    }

    /// <summary>The card Spec II plays (SpecII.CardName): any card, its own "Spec II" by default.</summary>
    public static void SetSpecII(string name)
    {
        name = Clean(name);
        if (!Directory.Exists(Path.Combine(Root, name)) && name != GT4Launcher.SpecII.DefaultCard) throw new ArgumentException($"There's no card called {name}.");
        GT4Launcher.SpecII.SetCard(name);
    }

    /// <summary>A card's cheats, from the next start of the game that plays it.</summary>
    public static void SetCheats(string name, Cheats cheats)
    {
        name = Clean(name);
        if (!List().Any(c => string.Equals(c.Name, name, StringComparison.OrdinalIgnoreCase))) throw new ArgumentException($"There's no card called {name}.");
        cheats.Save(Path.Combine(Root, name)); // (made here when the game hasn't yet)
    }

    public static string Create(string name)
    {
        name = NewName(name);
        Directory.CreateDirectory(Path.Combine(Root, name));
        return name;
    }

    public static string Duplicate(string name, string newName)
    {
        NotRunning();
        var from = Dir(name);
        newName = NewName(newName);
        CopyDir(from, Path.Combine(Root, newName));
        return newName;
    }

    public static string Rename(string name, string newName)
    {
        NotRunning();
        var from = Dir(name);
        newName = NewName(newName);
        Directory.Move(from, Path.Combine(Root, newName));
        if (string.Equals(ActiveName, Path.GetFileName(from), StringComparison.OrdinalIgnoreCase)) SetActive(newName);
        if (string.Equals(GT4Launcher.SpecII.CardName, Path.GetFileName(from), StringComparison.OrdinalIgnoreCase)) GT4Launcher.SpecII.SetCard(newName);
        return newName;
    }

    /// <summary>Deletes a card, backing it up first (the backup is the way back).</summary>
    public static Backup Delete(string name)
    {
        NotRunning();
        var dir = Dir(name);
        var backup = MakeBackup(name, "deleted");
        Directory.Delete(dir, true);
        // the card played: play another (port0, made empty by the game, when there's none)
        if (string.Equals(ActiveName, Path.GetFileName(dir), StringComparison.OrdinalIgnoreCase))
        {
            // another GT4 card: not one only Spec II plays or has a save on
            var left = List().Where(c => !c.Active && (c.Gt4 || !(c.SpecII || c.SpecIIActive))).Select(c => c.Name).ToList();
            var next = left.Contains(Default) ? Default : left.FirstOrDefault() ?? Default;
            var s = GameSettings.Load();
            s.MemoryCard = next == Default ? "" : next;
            s.Save();
        }
        // Spec II's card: its own again (made empty by the game when gone)
        if (string.Equals(GT4Launcher.SpecII.CardName, Path.GetFileName(dir), StringComparison.OrdinalIgnoreCase))
            GT4Launcher.SpecII.SetCard(GT4Launcher.SpecII.DefaultCard);
        return backup;
    }

    public static Backup MakeBackup(string name, string? tag = null)
    {
        var dir = Dir(name);
        Directory.CreateDirectory(Backups);
        var stamp = DateTime.Now.ToString("yyyy-MM-dd HHmmss");
        var file = Path.Combine(Backups, $"{Path.GetFileName(dir)} {stamp}{(tag is null ? "" : " " + tag)}.zip");
        Zip(dir, file);
        var fi = new FileInfo(file);
        return new Backup(fi.FullName, Path.GetFileName(dir), fi.Length, fi.LastWriteTime, tag ?? "");
    }

    public static List<Backup> ListBackups()
    {
        if (!Directory.Exists(Backups)) return [];
        return new DirectoryInfo(Backups).EnumerateFiles("*.zip").OrderByDescending(f => f.LastWriteTime)
            .Select(f => new Backup(f.FullName, CardInZip(f.FullName)?.Name ?? "?", f.Length, f.LastWriteTime, TagOf(f.Name))).ToList();
    }

    // "name yyyy-MM-dd HHmmss tag.zip": the tag ("deleted", "before restore"), or ""
    static string TagOf(string file)
    {
        var parts = Path.GetFileNameWithoutExtension(file).Split(' ');
        for (int i = 0; i + 1 < parts.Length; i++)
            if (parts[i].Length == 10 && parts[i][4] == '-' && parts[i + 1].Length == 6 && parts[i + 1].All(char.IsAsciiDigit))
                return string.Join(' ', parts.Skip(i + 2));
        return "";
    }

    public static void DeleteBackup(string zip)
    {
        var full = Path.GetFullPath(zip);
        if (!string.Equals(Path.GetDirectoryName(full), Path.GetFullPath(Backups), StringComparison.OrdinalIgnoreCase) || !full.EndsWith(".zip", StringComparison.OrdinalIgnoreCase))
            throw new ArgumentException("That isn't one of the backups.");
        File.Delete(full);
    }

    /// <summary>Restores a backup over the card it came from (that card backed up first).</summary>
    public static string Restore(string zip)
    {
        NotRunning();
        var (name, _) = CardInZip(zip) ?? throw new InvalidDataException("That zip doesn't hold a memory card.");
        name = Clean(name);
        var dir = Path.Combine(Root, name);
        if (Directory.Exists(dir))
        {
            MakeBackup(name, "before restore");
            Directory.Delete(dir, true);
        }
        Unzip(zip, dir);
        return name;
    }

    /// <summary>A memory card from a file or folder, as a new card: a zip made by Export or Back up, a PS2 card image
    /// (PCSX2's .ps2), a .psu save, a PCSX2 folder card or one save's folder.</summary>
    public static string Import(string path)
    {
        if (Directory.Exists(path)) return ImportFolder(path);
        var ext = Path.GetExtension(path).ToLowerInvariant();
        string name;
        if (ext == ".zip")
        {
            var (inZip, _) = CardInZip(path) ?? throw new InvalidDataException("That zip doesn't hold a memory card or a PS2 save.");
            name = FreeName(inZip);
            Unzip(path, Path.Combine(Root, name));
            return name;
        }
        if (ext == ".psu")
        {
            var save = Ps2Save.ReadPsu(File.ReadAllBytes(path));
            name = FreeName(Path.GetFileNameWithoutExtension(path));
            WriteSaves(Path.Combine(Root, name), [save]);
            return name;
        }
        if (ext == ".max") throw new InvalidDataException("Action Replay .max saves aren't read here: convert it to .psu first (with mymc or uLaunchELF).");
        var saves = Ps2Save.ReadCard(path);
        if (saves.Count == 0) throw new InvalidDataException("That memory card is empty.");
        name = FreeName(Path.GetFileNameWithoutExtension(path));
        WriteSaves(Path.Combine(Root, name), saves);
        return name;
    }

    static string ImportFolder(string folder)
    {
        var dir = new DirectoryInfo(folder);
        string name;
        if (File.Exists(Path.Combine(folder, "icon.sys"))) // one save
        {
            name = FreeName(dir.Name);
            CopyDir(folder, Path.Combine(Root, name, dir.Name));
            return name;
        }
        var saves = dir.EnumerateDirectories().Where(s => File.Exists(Path.Combine(s.FullName, "icon.sys"))).ToList();
        if (saves.Count == 0) throw new InvalidDataException("That folder has no PS2 saves in it (a save is a folder with an icon.sys).");
        name = FreeName(dir.Name.EndsWith(".ps2", StringComparison.OrdinalIgnoreCase) ? dir.Name[..^4] : dir.Name); // PCSX2 names them like its card files
        foreach (var s in saves) CopyDir(s.FullName, Path.Combine(Root, name, s.Name)); // (PCSX2's _pcsx2_ files left out)
        return name;
    }

    public static void Export(string name, string file) => Zip(Dir(name), file);

    /// <summary>The card's GT4 save as one .psu file: for a real PS2 (uLaunchELF) or PCSX2's card tools (mymc).</summary>
    public static void ExportPsu(string name, string file)
    {
        var save = Path.Combine(Dir(name), Gt4Save);
        if (!Directory.Exists(save)) throw new InvalidOperationException($"{name} has no GT4 save.");
        File.WriteAllBytes(file, Ps2Save.WritePsu(save));
    }

    /// <summary>Copies one card's GT4 save onto another (the other backed up first when it has one).</summary>
    public static void CopySave(string from, string into)
    {
        NotRunning();
        var src = Path.Combine(Dir(from), Gt4Save);
        if (!Directory.Exists(src)) throw new InvalidOperationException($"{from} has no GT4 save.");
        var dst = Path.Combine(Dir(into), Gt4Save);
        if (Directory.Exists(dst))
        {
            MakeBackup(into, "before copy");
            Directory.Delete(dst, true);
        }
        CopyDir(src, dst);
    }

    static void WriteSaves(string card, List<Ps2Save.Save> saves)
    {
        try
        {
            foreach (var s in saves)
            {
                var dir = Path.Combine(card, SafeName(s.Name));
                Directory.CreateDirectory(dir);
                foreach (var f in s.Files)
                {
                    var path = Path.Combine(dir, SafeName(f.Name));
                    File.WriteAllBytes(path, f.Data);
                    if (f.Modified is { } m) File.SetLastWriteTime(path, m);
                }
            }
        }
        catch
        {
            if (Directory.Exists(card)) Directory.Delete(card, true);
            throw;
        }
    }

    static string SafeName(string name)
    {
        if (name is "" or "." or ".." || name.IndexOfAny(Path.GetInvalidFileNameChars()) >= 0)
            throw new InvalidDataException($"The card has a file the PC can't name: {name}.");
        return name;
    }

    /// <summary>The card in a zip: its top folder when the saves sit in one (Export and Back up), else the zip's name
    /// with the saves at the top. Found by the saves' icon.sys files.</summary>
    static (string Name, string Prefix)? CardInZip(string zip)
    {
        try
        {
            using var archive = ZipFile.OpenRead(zip);
            var icon = archive.Entries.Select(e => e.FullName.Replace('\\', '/'))
                .Where(n => n.EndsWith("/icon.sys", StringComparison.OrdinalIgnoreCase)).OrderBy(n => n.Count(c => c == '/')).FirstOrDefault();
            if (icon is null) return null;
            var parts = icon.Split('/');
            if (parts.Length >= 3) return (parts[^3], string.Join('/', parts[..^2]) + "/");
            return (Path.GetFileNameWithoutExtension(zip), "");
        }
        catch { return null; }
    }

    static void Unzip(string zip, string target)
    {
        var (_, prefix) = CardInZip(zip) ?? throw new InvalidDataException("That zip doesn't hold a memory card.");
        Directory.CreateDirectory(target);
        var root = Path.GetFullPath(target) + Path.DirectorySeparatorChar;
        try
        {
            using var archive = ZipFile.OpenRead(zip);
            foreach (var e in archive.Entries)
            {
                var rel = e.FullName.Replace('\\', '/');
                if (!rel.StartsWith(prefix, StringComparison.OrdinalIgnoreCase) || rel.EndsWith('/')) continue;
                var dest = Path.GetFullPath(Path.Combine(target, rel[prefix.Length..]));
                if (!dest.StartsWith(root, StringComparison.OrdinalIgnoreCase)) continue;
                Directory.CreateDirectory(Path.GetDirectoryName(dest)!);
                e.ExtractToFile(dest, true);
            }
        }
        catch
        {
            Directory.Delete(target, true);
            throw;
        }
    }

    static void Zip(string dir, string file)
    {
        var tmp = file + ".tmp";
        if (File.Exists(tmp)) File.Delete(tmp);
        ZipFile.CreateFromDirectory(dir, tmp, CompressionLevel.Optimal, includeBaseDirectory: true);
        File.Move(tmp, file, true);
    }

    static void CopyDir(string from, string to)
    {
        Directory.CreateDirectory(to);
        foreach (var d in Directory.GetDirectories(from, "*", SearchOption.AllDirectories))
            Directory.CreateDirectory(Path.Combine(to, Path.GetRelativePath(from, d)));
        foreach (var f in Directory.GetFiles(from, "*", SearchOption.AllDirectories))
        {
            var dest = Path.Combine(to, Path.GetRelativePath(from, f));
            File.Copy(f, dest);
            File.SetLastWriteTime(dest, File.GetLastWriteTime(f));
        }
    }
}

/// <summary>PS2 saves in the formats other tools keep them: a whole card image (PCSX2's .ps2, 8 MB, with or without
/// ECC) and EMS .psu files (one save: uLaunchELF, mymc). The card's file system as mymc documents it: a
/// superblock, a two-level FAT and 512-byte directory entries.</summary>
public static class Ps2Save
{
    public sealed record File_(string Name, byte[] Data, DateTime? Modified);
    public sealed record Save(string Name, List<File_> Files);

    const ushort Exists = 0x8000, IsDir = 0x0020, IsFile = 0x0010;

    static ushort U16(byte[] b, int o) => BitConverter.ToUInt16(b, o);
    static uint U32(byte[] b, int o) => BitConverter.ToUInt32(b, o);

    static string NameOf(byte[] e, int o)
    {
        int n = 0;
        while (n < 32 && e[o + 0x40 + n] != 0) n++;
        return Encoding.ASCII.GetString(e, o + 0x40, n);
    }

    // The card's clock is Japan time: [_, s, m, h, day, month, year16]
    static DateTime? Tod(byte[] e, int o)
    {
        try
        {
            var t = new DateTime(U16(e, o + 6), e[o + 5], e[o + 4], e[o + 3], e[o + 2], e[o + 1], DateTimeKind.Utc).AddHours(-9);
            return t.ToLocalTime();
        }
        catch { return null; }
    }

    static void PutTod(byte[] e, int o, DateTime local)
    {
        var t = local.ToUniversalTime().AddHours(9);
        e[o] = 0; e[o + 1] = (byte)t.Second; e[o + 2] = (byte)t.Minute; e[o + 3] = (byte)t.Hour;
        e[o + 4] = (byte)t.Day; e[o + 5] = (byte)t.Month;
        BitConverter.GetBytes((ushort)t.Year).CopyTo(e, o + 6);
    }

    public static List<Save> ReadCard(string path)
    {
        var img = System.IO.File.ReadAllBytes(path);
        if (img.Length < 0x200 || Encoding.ASCII.GetString(img, 0, 28) != "Sony PS2 Memory Card Format ")
            throw new InvalidDataException($"{Path.GetFileName(path)} isn't a PS2 memory card image.");
        int pageLen = U16(img, 0x28), ppc = U16(img, 0x2A);
        uint clusters = U32(img, 0x30), allocOffset = U32(img, 0x34), rootCluster = U32(img, 0x3C);
        if (pageLen is not (512 or 1024) || ppc is < 1 or > 16 || clusters == 0 || clusters > (1u << 20))
            throw new InvalidDataException("The card image's format block is damaged.");
        long pages = (long)clusters * ppc;
        long raw = img.Length / pages; // a page and, on a card with ECC, its 16 spare bytes
        if (raw != pageLen && raw != pageLen + pageLen / 32)
            throw new InvalidDataException("The card image's size doesn't match its format block.");
        int clusterSize = pageLen * ppc, per = clusterSize / 4;
        var ifc = Enumerable.Range(0, 32).Select(i => U32(img, 0x50 + i * 4)).ToArray();

        byte[] Cluster(uint abs)
        {
            if (abs >= clusters) throw new InvalidDataException("The card image points past its end.");
            var b = new byte[clusterSize];
            for (int p = 0; p < ppc; p++) Array.Copy(img, ((long)abs * ppc + p) * raw, b, p * pageLen, pageLen);
            return b;
        }
        uint Fat(uint c)
        {
            uint fo = c % (uint)per, ii = c / (uint)per, io = ii % (uint)per, di = ii / (uint)per;
            if (di >= 32) throw new InvalidDataException("The card image's FAT is damaged.");
            var fat = Cluster(U32(Cluster(ifc[di]), (int)io * 4));
            return U32(fat, (int)fo * 4);
        }
        byte[] Chain(uint first, long length)
        {
            var ms = new MemoryStream();
            uint c = first;
            for (uint guard = 0; ms.Length < length; guard++)
            {
                if (guard > clusters) throw new InvalidDataException("The card image's FAT loops.");
                ms.Write(Cluster(c + allocOffset));
                if (ms.Length >= length) break;
                var e = Fat(c);
                if ((e & 0x80000000) == 0 || e == 0xFFFFFFFF) throw new InvalidDataException("A file on the card image is cut short.");
                c = e & 0x7FFFFFFF;
            }
            return ms.ToArray()[..(int)length];
        }
        // a directory: its entry count is the length in its parent's entry (the root: in its own ".")
        List<(byte[] Buf, int At)> Entries(uint cluster, uint? count = null)
        {
            count ??= U32(Chain(cluster, 512), 4);
            if (count > 4096) throw new InvalidDataException("The card image's directory is damaged.");
            var all = Chain(cluster, count.Value * 512L);
            return Enumerable.Range(0, (int)count.Value).Select(i => (all, i * 512))
                .Where(x => (U16(x.all, x.Item2) & Exists) != 0).ToList();
        }

        var saves = new List<Save>();
        foreach (var (buf, at) in Entries(rootCluster))
        {
            var name = NameOf(buf, at);
            if ((U16(buf, at) & IsDir) == 0 || name is "." or "..") continue;
            var files = new List<File_>();
            foreach (var (fb, fa) in Entries(U32(buf, at + 0x10), U32(buf, at + 4)))
            {
                if ((U16(fb, fa) & IsFile) == 0) continue;
                files.Add(new File_(NameOf(fb, fa), Chain(U32(fb, fa + 0x10), U32(fb, fa + 4)), Tod(fb, fa + 0x18)));
            }
            saves.Add(new Save(name, files));
        }
        return saves;
    }

    public static Save ReadPsu(byte[] b)
    {
        if (b.Length < 512 || (U16(b, 0) & IsDir) == 0) throw new InvalidDataException("That isn't a .psu save.");
        var name = NameOf(b, 0);
        var count = U32(b, 4);
        var files = new List<File_>();
        long pos = 512;
        for (uint i = 0; i < count && pos + 512 <= b.Length; i++)
        {
            int at = (int)pos;
            pos += 512;
            var mode = U16(b, at);
            if ((mode & IsFile) == 0) continue; // "." and ".."
            var len = U32(b, at + 4);
            if (pos + len > b.Length) throw new InvalidDataException("The .psu save is cut short.");
            files.Add(new File_(NameOf(b, at), b[(int)pos..(int)(pos + len)], Tod(b, at + 0x18)));
            pos += (len + 1023) / 1024 * 1024;
        }
        if (files.Count == 0) throw new InvalidDataException("The .psu save has no files in it.");
        return new Save(name, files);
    }

    public static byte[] WritePsu(string saveDir)
    {
        var files = new DirectoryInfo(saveDir).GetFiles().OrderBy(f => f.Name, StringComparer.Ordinal).ToList();
        var ms = new MemoryStream();
        byte[] Entry(ushort mode, uint length, string name, DateTime when)
        {
            var e = new byte[512];
            BitConverter.GetBytes(mode).CopyTo(e, 0);
            BitConverter.GetBytes(length).CopyTo(e, 4);
            PutTod(e, 8, when);
            PutTod(e, 0x18, when);
            var n = Encoding.ASCII.GetBytes(name);
            Array.Copy(n, 0, e, 0x40, Math.Min(n.Length, 31));
            return e;
        }
        var made = Directory.GetLastWriteTime(saveDir);
        ms.Write(Entry(0x8427, (uint)files.Count + 2, Path.GetFileName(saveDir), made));
        ms.Write(Entry(0x8427, 0, ".", made));
        ms.Write(Entry(0x8427, 0, "..", made));
        foreach (var f in files)
        {
            var data = System.IO.File.ReadAllBytes(f.FullName);
            ms.Write(Entry(0x8497, (uint)data.Length, f.Name, f.LastWriteTime));
            ms.Write(data);
            ms.Write(new byte[(1024 - data.Length % 1024) % 1024]);
        }
        return ms.ToArray();
    }
}

/// <summary>A memory card's cheats: cheats.ini in its folder, read by the game as it starts (src/hal/cheats.cpp). They
/// are undone when turned off: the save's own money, licences and Arcade unlocks are back.</summary>
public sealed class Cheats
{
    public const string FileName = "cheats.ini";
    public bool Money { get; set; }
    public bool Licenses { get; set; }
    public bool Arcade { get; set; }

    public static Cheats Load(string card)
    {
        var c = new Cheats();
        var file = Path.Combine(card, FileName);
        if (!File.Exists(file)) return c;
        foreach (var line in File.ReadAllLines(file))
        {
            var kv = line.Split('=', 2, StringSplitOptions.TrimEntries);
            if (kv.Length != 2) continue;
            var on = kv[1] == "1";
            if (kv[0] == "infinite_money") c.Money = on;
            else if (kv[0] == "all_licenses") c.Licenses = on;
            else if (kv[0] == "arcade_unlock") c.Arcade = on;
        }
        return c;
    }

    public void Save(string card)
    {
        var file = Path.Combine(card, FileName);
        if (!Money && !Licenses && !Arcade) { if (File.Exists(file)) File.Delete(file); return; }
        Directory.CreateDirectory(card);
        File.WriteAllText(file, $"[cheats]\r\ninfinite_money={(Money ? 1 : 0)}\r\nall_licenses={(Licenses ? 1 : 0)}\r\narcade_unlock={(Arcade ? 1 : 0)}\r\n");
    }
}
