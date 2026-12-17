using System.Text;

namespace GT4Launcher;

/// <summary>
/// Mods in the form GT3 and GT4 Revisited use, which add cars, makers and rims (docs/MODS.md, "New cars"; the game
/// reads them in src/hal/mod_cars.cpp): a folder with cars, makers or wheels in it, each of them .ini files that name
/// the models and pictures beside them. Their files go in as they are; here is only what the launcher has to know.
/// </summary>
public static class CarMods
{
    static readonly string[] Ours = ["cars", "makers", "wheels"];
    static readonly string[] Others = ["events", "liveries", "textures", "replacements"]; // theirs too, and not used here
    static readonly HashSet<string> Kept = new(StringComparer.OrdinalIgnoreCase) { ".ini", ".glb", ".png", ".txt", ".md" };

    /// <summary>The folder a path's car mod starts at ("" the top, ending in / otherwise), or null.</summary>
    static string? RootOf(string path)
    {
        var parts = path.Replace('\\', '/').Split('/');
        return parts.Length >= 2 && parts[^1].EndsWith(".ini", StringComparison.OrdinalIgnoreCase) && Ours.Contains(parts[^2], StringComparer.OrdinalIgnoreCase)
            ? string.Concat(parts[..^2].Select(p => p + "/")) : null;
    }

    public static string[] Roots(IEnumerable<string> paths) =>
        [.. paths.Select(RootOf).OfType<string>().Where(r => !r.StartsWith("__MACOSX/")).Distinct(StringComparer.OrdinalIgnoreCase).OrderByDescending(r => r.Length)];

    public sealed record Item(string Kind, string Label, string Name);
    public sealed record Contents(Item[] Adds, string[] Warnings);

    /// <summary>A file's path in its mod made safe, or null when it isn't one a mod needs.</summary>
    public static string? Place(string path)
    {
        var parts = path.Replace('\\', '/').Split('/');
        if (parts.Any(p => p.Length == 0 || p.Trim('.', ' ').Length == 0 || p.TrimEnd('.', ' ') != p || p.IndexOfAny(Path.GetInvalidFileNameChars()) >= 0)) return null;
        if (parts.Length > 1 && Others.Contains(parts[0], StringComparer.OrdinalIgnoreCase)) return null;
        if (parts.Length > 1 && parts[0].Equals("files", StringComparison.OrdinalIgnoreCase)) return string.Join('/', parts); // the disc's files, of any kind
        return Kept.Contains(Path.GetExtension(parts[^1])) ? string.Join('/', parts) : null;
    }

    /// <summary>What a mod adds, and what in it can't work. Open gives a file by its path in the mod.</summary>
    public static Contents Read(IReadOnlyDictionary<string, Func<Stream>> files, Func<string, bool> rimKnown)
    {
        var adds = new List<Item>();
        var odd = new List<string>();
        var rims = new List<(string Car, string Rim)>();
        foreach (var (path, open) in files.OrderBy(f => f.Key, StringComparer.OrdinalIgnoreCase))
        {
            var parts = path.Split('/');
            if (parts.Length != 2 || !parts[1].EndsWith(".ini", StringComparison.OrdinalIgnoreCase)) continue;
            var kind = parts[0].ToLowerInvariant() switch { "cars" => "car", "makers" => "maker", "wheels" => "rim", _ => "" };
            if (kind == "") continue;
            string text;
            using (var r = new StreamReader(open(), Encoding.UTF8)) text = r.ReadToEnd();
            var v = Sections(text);
            string Get(string key) => v.GetValueOrDefault(key, "");
            var head = kind == "rim" ? "wheel." : kind + ".";
            var label = Get(head + "label") is { Length: > 0 } l ? l : Path.GetFileNameWithoutExtension(parts[1]).ToLowerInvariant();
            adds.Add(new Item(kind, label, Get(head + "name") is { Length: > 0 } n ? n : label));
            if (kind == "car" && Get("car.records").Length > 0) odd.Add($"{path}: a car exported with its own records ([car] records) isn't supported yet: it won't be in the game.");
            if (kind == "car" && Get("model.wheel") is { Length: > 0 } rim) rims.Add((path, rim));
            foreach (var key in new[] { "model.file", "wheel.model", "wheel.menu", "wheel.race", "wheel.picture", "dealer.picture", "dealer.thumb", "dealer.logo", "maker.icon", "maker.logo" })
                if (Get(key) is { Length: > 0 } file && Path.HasExtension(file) && !files.Keys.Any(f => f.Equals(file.Replace('\\', '/'), StringComparison.OrdinalIgnoreCase)))
                    odd.Add($"{path} names {file}, which isn't in the mod.");
        }
        foreach (var (car, rim) in rims)
            if (!adds.Any(a => a.Kind == "rim" && a.Label == rim) && !rimKnown(rim))
                odd.Add($"{car} uses the rim {rim}, which is neither here nor installed: without the mod it comes from, the car gets the rims of the car it is based on.");
        return new Contents([.. adds], [.. odd]);
    }

    /// <summary>The same of an installed mod's folder.</summary>
    public static Contents Read(DirectoryInfo dir)
    {
        var files = new Dictionary<string, Func<Stream>>(StringComparer.OrdinalIgnoreCase);
        foreach (var sub in Ours.Select(o => Path.Combine(dir.FullName, o)).Where(Directory.Exists))
            foreach (var f in new DirectoryInfo(sub).EnumerateFiles("*.ini"))
                files[Path.GetFileName(sub) + "/" + f.Name] = f.OpenRead;
        try { return files.Count == 0 ? new Contents([], []) : Read(files, _ => true) with { Warnings = [] }; }
        catch (Exception x) when (x is IOException or UnauthorizedAccessException) { return new Contents([], []); }
    }

    /// <summary>Things of Revisited's that are in the mod and aren't used here.</summary>
    public static string[] Unused(IEnumerable<string> paths)
    {
        var has = paths.Select(p => p.Replace('\\', '/').Split('/')).Where(p => p.Length > 1).Select(p => p[0].ToLowerInvariant()).ToHashSet();
        var odd = new List<string>();
        if (has.Contains("events")) odd.Add("Its events (the events folder) aren't supported yet: they are left out.");
        if (has.Contains("liveries")) odd.Add("Its liveries and paint colours (the liveries folder) aren't supported yet: they are left out.");
        if (has.Contains("replacements")) odd.Add("Its texture pack (the replacements folder) is left out: put that folder in the textures folder (Graphics page).");
        if (has.Contains("textures")) odd.Add("Its textures folder is left out: only texture packs made for PCSX2 can be used.");
        return [.. odd];
    }

    /// <summary>"section.key" to value, as Revisited reads them: "; " starts a note.</summary>
    static Dictionary<string, string> Sections(string ini)
    {
        var v = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        var section = "";
        foreach (var line in ini.Split('\n'))
        {
            var t = line.Trim().TrimStart('\uFEFF');
            if (t.Length == 0 || t[0] is '#' or ';') continue;
            if (t[0] == '[' && t.IndexOf(']') is > 0 and int end) { section = t[1..end].Trim() + "."; continue; }
            int eq = t.IndexOf('=');
            if (eq <= 0) continue;
            var value = t[(eq + 1)..];
            if (value.IndexOf(" ;", StringComparison.Ordinal) is >= 0 and int note) value = value[..note];
            v[section + t[..eq].Trim()] = value.Trim();
        }
        return v;
    }
}
