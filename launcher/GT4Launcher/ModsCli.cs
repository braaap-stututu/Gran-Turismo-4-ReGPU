using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Encodings.Web;
using System.Text.Json;

namespace GT4Launcher;

/// <summary>
/// "GT4Launcher mods ...": what the Mods tab does, for scripts and AI agents (docs/MODS.md). Nothing is asked and no
/// window opens: one JSON object goes to standard output (and to --out's file), and the exit code says how it went.
/// </summary>
internal static class ModsCli
{
    const int Ok = 0, Failed = 1, Usage = 2, Needs = 3;
    static readonly JsonSerializerOptions Json = new(JsonSerializerDefaults.Web) { WriteIndented = true, Encoder = JavaScriptEncoder.UnsafeRelaxedJsonEscaping };
    static readonly string[] Commands =
    [
        "list: the mods installed, and where they are",
        "files [text]: the disc's files whose path has this text in it",
        "get <path in GT4.VOL> <folder>: copy a file, or a folder of them, off the disc, unpacked",
        "check <zip, folder or files>: where each file would go, and what is wrong. Changes nothing",
        "install <zip, folder or files> [--replace]: install it",
        "on <mod>, off <mod>, remove <mod>: by the folder name that list gives",
        "log: what the game said about mods the last time it ran",
        "options: --name <name> for loose files, --place <file>=<path in GT4.VOL> for a file whose name GT4 uses more than once, --out <file> to write the answer to a file too",
    ];

    sealed class UsageError(string message) : Exception(message);

    public static int Run(string[] args)
    {
        string? file = null;
        int code;
        object answer;
        try
        {
            var words = new List<string>();
            var place = new List<(string File, string To)>();
            string? name = null;
            bool replace = false;
            for (int i = 0; i < args.Length; i++)
            {
                string Value() => ++i < args.Length ? args[i] : throw new UsageError($"{args[i - 1]} needs a value.");
                switch (args[i])
                {
                    case "--out": file = Path.GetFullPath(Value()); break;
                    case "--name": name = Value(); break;
                    case "--replace": replace = true; break;
                    case "--place":
                        var v = Value();
                        int eq = v.LastIndexOf('=');
                        if (eq <= 0) throw new UsageError("--place takes <file>=<path in GT4.VOL>.");
                        place.Add((v[..eq], v[(eq + 1)..].Replace('\\', '/')));
                        break;
                    default:
                        if (args[i].StartsWith("--")) throw new UsageError($"Unknown option {args[i]}.");
                        words.Add(args[i]);
                        break;
                }
            }
            (code, answer) = Do(words, place, name, replace).GetAwaiter().GetResult();
        }
        catch (UsageError x) { (code, answer) = (Usage, new { ok = false, error = x.Message, commands = Commands }); }
        catch (Exception x) { (code, answer) = (Failed, new { ok = false, error = x.Message }); }
        var text = JsonSerializer.Serialize(answer, Json);
        try { if (file is not null) File.WriteAllText(file, text); }
        catch (Exception x) when (x is IOException or UnauthorizedAccessException) { code = Failed; text = JsonSerializer.Serialize(new { ok = false, error = $"{file} can't be written: {x.Message}" }, Json); }
        Say(text);
        return code;
    }

    static async Task<(int, object)> Do(List<string> words, List<(string File, string To)> place, string? name, bool replace)
    {
        string One() => words.Count == 2 ? words[1] : throw new UsageError($"{words[0]} takes one name.");
        switch (words.FirstOrDefault())
        {
            case "list":
                return (Ok, new { ok = true, modsFolder = Mods.Root, offFolder = Mods.Off, gameFolder = Paths.GameDir, disc = GameSettings.Load().Disc, state = Mods.State() });
            case "files":
                {
                    var text = words.Count > 1 ? string.Join(' ', words.Skip(1)).Replace('\\', '/') : "";
                    var found = (await Mods.DiscFiles()).Where(f => f.Contains(text, StringComparison.OrdinalIgnoreCase)).ToArray();
                    return (Ok, new { ok = true, count = found.Length, files = found });
                }
            case "get":
                if (words.Count != 3) throw new UsageError("get takes a path in GT4.VOL and a folder.");
                return (Ok, await Get(words[1], Path.GetFullPath(words[2])));
            case "check" or "install":
                return await Add(words, place, name, replace);
            case "on" or "off":
                Mods.Set(One(), words[0] == "on");
                return (Ok, new { ok = true, state = Mods.State() });
            case "remove":
                Mods.Remove(One());
                return (Ok, new { ok = true, state = Mods.State() });
            case "log":
                {
                    var log = Path.Combine(Paths.GameDir, "gt4.log");
                    if (!File.Exists(log)) throw new FileNotFoundException("There is no gt4.log yet: the game hasn't run.");
                    using var r = new StreamReader(new FileStream(log, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete));
                    var lines = (await r.ReadToEndAsync()).Split('\n').Where(l => l.Contains("mods:")).Select(l => l.Trim()).ToArray();
                    return (Ok, new { ok = true, file = log, written = File.GetLastWriteTime(log), lines });
                }
            case null: throw new UsageError("Which command?");
            default: throw new UsageError($"Unknown command {words[0]}.");
        }
    }

    static async Task<(int, object)> Add(List<string> words, List<(string File, string To)> place, string? name, bool replace)
    {
        bool dry = words[0] == "check";
        var paths = words.Skip(1).Select(Path.GetFullPath).ToArray();
        if (paths.Length == 0) throw new UsageError($"{words[0]} takes a zip, a folder or files.");
        if (paths.FirstOrDefault(p => !File.Exists(p) && !Directory.Exists(p)) is { } gone) throw new FileNotFoundException($"{gone} doesn't exist.");
        bool folder = Directory.Exists(paths[0]);
        if (folder ? paths.Length > 1 : paths.Any(Directory.Exists)) throw new UsageError("One folder at a time, or files and zips.");
        var disc = (await Mods.DiscFiles()).ToHashSet(StringComparer.OrdinalIgnoreCase);
        foreach (var (f, to) in place)
            if (!disc.Contains(to)) throw new UsageError($"--place {f}: the disc has no file {to}.");

        Mods.Begin(paths, folder, dry);
        while (true)
        {
            var r = JsonSerializer.SerializeToNode(await Mods.Continue(), Json)!;
            if (r["ask"] is not { } ask)
                return (Ok, new { ok = true, wrote = !dry, mods = Mods.Reports, note = dry ? "Nothing was installed." : "Used from the game's next start." });
            string kind = ask["kind"]!.GetValue<string>(), file = ask["file"]!.GetValue<string>(), what = ask["name"]!.GetValue<string>();
            if (kind == "place" && place.FirstOrDefault(p => Same(p.File, file)) is { File: not null } at) { Mods.Answer(kind, file, at.To); continue; }
            if (kind == "name" && (name ?? (dry ? what : null)) is { Length: > 0 } n) { Mods.Answer(kind, file, n); continue; }
            if (kind == "replace" && replace) { Mods.Answer(kind, file, "yes"); continue; }
            Mods.Cancel();
            return (Needs, new
            {
                ok = false,
                needs = kind,
                file,
                error = kind switch
                {
                    "place" => $"GT4 has more than one file named {what}. Run it again with --place \"{what}=<one of places>\", or put the file in its folders.",
                    "name" => "Loose files need a name for the mod: --name.",
                    _ => $"A mod named {what} is already installed. Run it again with --replace to put this one in its place.",
                },
                places = ask["places"]?.AsArray().Select(x => x!.GetValue<string>()).ToArray(),
                installed = Mods.Reports.Where(_ => !dry), // those before it
            });
        }
    }

    static bool Same(string given, string file)
    {
        given = given.Replace('\\', '/');
        file = file.Replace('\\', '/');
        return file.Equals(given, StringComparison.OrdinalIgnoreCase) || file.EndsWith("/" + given, StringComparison.OrdinalIgnoreCase);
    }

    static async Task<object> Get(string path, string folder)
    {
        path = path.Replace('\\', '/').Trim('/');
        var wanted = (await Mods.DiscFiles()).Where(f => f.Equals(path, StringComparison.OrdinalIgnoreCase) || f.StartsWith(path + "/", StringComparison.OrdinalIgnoreCase)).ToArray();
        if (wanted.Length == 0) throw new ArgumentException($"The disc has no file or folder {path}. Look for it with: mods files <text>");
        var logs = Path.Combine(Path.GetTempPath(), "gt4pc-files");
        Directory.CreateDirectory(logs);
        var psi = new ProcessStartInfo(Paths.Exe) { WorkingDirectory = Paths.GameDir, UseShellExecute = false, CreateNoWindow = true };
        foreach (var arg in new[] { "--get-files", GameSettings.Load().Disc, path, folder }) psi.ArgumentList.Add(arg);
        psi.Environment["GT4_LOG_DIR"] = logs; // the player's gt4.log stays as it was
        using var p = Process.Start(psi) ?? throw new InvalidOperationException("gt4pc.exe didn't start.");
        await p.WaitForExitAsync();
        if (p.ExitCode != 0) throw new IOException($"The files couldn't be copied out: see {Path.Combine(logs, "gt4.log")}.");
        return new { ok = true, folder, count = wanted.Length, files = wanted };
    }

    /// <summary>To whoever reads standard output; run by hand in a console, to that console.</summary>
    static void Say(string text)
    {
        if (OperatingSystem.IsWindows() && GetStdHandle(-11) is 0 or -1) AttachConsole(-1); // (a window program has none of its own)
        using var to = Console.OpenStandardOutput();
        to.Write(Encoding.UTF8.GetBytes(text + Environment.NewLine));
    }

    [DllImport("kernel32.dll")] static extern nint GetStdHandle(int which);
    [DllImport("kernel32.dll")] static extern bool AttachConsole(int process);
}
