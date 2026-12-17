using System.Diagnostics;
using System.IO.Compression;
using System.Net.Http.Headers;
using System.Text.Json;

namespace GT4Launcher;

/// <summary>
/// Updates from GitHub releases: the latest release's GT4-x.y.z-patch.zip is downloaded and unpacked over the
/// install. Files of the running launcher are renamed to *.old first (Windows lets a running exe be renamed, not
/// overwritten); the next start deletes them.
/// </summary>
public static class Updater
{
    public const string Repo = "zer0ducksgiven/Gran-Turismo-4-ReGPU";
    /// <summary>A release; SpecIIUrl: its GT4-SpecII-x.y.z.zip (gt4pc-specii.exe), when the release has one (SpecII.cs).
    /// SpecIIVersion: the x.y.z in that name, which can be older than the release's own (from 0.8.0 a release can
    /// carry Spec II's last build unchanged).</summary>
    public sealed record Release(string Version, string Name, string Notes, string Page, string? PatchUrl, long PatchBytes, DateTime Published,
        string? SpecIIUrl = null, long SpecIIBytes = 0, string? SpecIIName = null)
    {
        public string SpecIIVersion => SpecIIName is { } n && n.Length > "GT4-SpecII-.zip".Length
            ? n["GT4-SpecII-".Length..^".zip".Length] : Version;
    }

    static readonly HttpClient Http = MakeClient();

    static HttpClient MakeClient()
    {
        var h = new HttpClient { Timeout = TimeSpan.FromMinutes(10) };
        h.DefaultRequestHeaders.UserAgent.Add(new ProductInfoHeaderValue("GT4Launcher", InstalledVersion()));
        h.DefaultRequestHeaders.Accept.Add(new MediaTypeWithQualityHeaderValue("application/vnd.github+json"));
        return h;
    }

    /// <summary>The installed game's version: gt4pc.exe's ProductVersion, else version.txt (written by the updater), else 0.0.0.</summary>
    public static string InstalledVersion()
    {
        try
        {
            var v = File.Exists(Paths.Exe) ? FileVersionInfo.GetVersionInfo(Paths.Exe).ProductVersion : null;
            if (!string.IsNullOrWhiteSpace(v)) return v.Trim();
            // gt4pc.exe has no version resource yet: what the updater last installed
            var file = Path.Combine(Paths.Root, "version.txt");
            return File.Exists(file) ? File.ReadAllText(file).Trim() : "0.0.0";
        }
        catch { return "0.0.0"; }
    }

    public static async Task<Release> LatestAsync()
    {
        using var response = await Http.GetAsync($"https://api.github.com/repos/{Repo}/releases/latest");
        if (response.StatusCode == System.Net.HttpStatusCode.NotFound) throw new InvalidOperationException("No releases on GitHub yet.");
        response.EnsureSuccessStatusCode();
        using var doc = JsonDocument.Parse(await response.Content.ReadAsStringAsync());
        var r = doc.RootElement;
        string tag = r.GetProperty("tag_name").GetString() ?? "";
        string? url = null, specii = null, speciiName = null;
        long bytes = 0, speciiBytes = 0;
        foreach (var a in r.GetProperty("assets").EnumerateArray())
        {
            var name = a.GetProperty("name").GetString() ?? "";
            if (name.EndsWith("-patch.zip", StringComparison.OrdinalIgnoreCase))
            {
                url = a.GetProperty("browser_download_url").GetString();
                bytes = a.GetProperty("size").GetInt64();
            }
            else if (name.StartsWith("GT4-SpecII-", StringComparison.OrdinalIgnoreCase) && name.EndsWith(".zip", StringComparison.OrdinalIgnoreCase))
            {
                specii = a.GetProperty("browser_download_url").GetString();
                speciiBytes = a.GetProperty("size").GetInt64();
                speciiName = name;
            }
        }
        return new Release(tag.TrimStart('v', 'V'), r.GetProperty("name").GetString() ?? tag, r.GetProperty("body").GetString() ?? "",
            r.GetProperty("html_url").GetString() ?? $"https://github.com/{Repo}/releases", url, bytes,
            r.TryGetProperty("published_at", out var p) && p.ValueKind == JsonValueKind.String ? p.GetDateTime() : DateTime.MinValue,
            specii, speciiBytes, speciiName);
    }

    public static bool IsNewer(string latest, string installed) =>
        Version.TryParse(Normalise(latest), out var a) && Version.TryParse(Normalise(installed), out var b) && a > b;

    static string Normalise(string v)
    {
        var core = new string(v.TakeWhile(c => char.IsDigit(c) || c == '.').ToArray());
        return core.Count(c => c == '.') == 0 ? core + ".0" : core;
    }

    public sealed record Applied(int Files, bool LauncherChanged);

    /// <summary>Downloads the patch and unpacks it over the install. progress: 0..1 while downloading.</summary>
    public static async Task<Applied> DownloadAndApplyAsync(Release release, Action<double, string> progress)
    {
        if (release.PatchUrl is null) throw new InvalidOperationException("This release has no patch zip. Use the installer from the release page.");
        if (Game.Running) throw new InvalidOperationException("Close the game first: its files are about to be replaced.");
        var zipPath = Path.Combine(Path.GetTempPath(), $"GT4-{release.Version}-patch.zip");
        await DownloadAsync(release.PatchUrl, release.PatchBytes, zipPath, progress);
        progress(1, "Installing");
        var applied = Apply(zipPath);
        File.WriteAllText(Path.Combine(Paths.Root, "version.txt"), release.Version);
        return applied;
    }

    /// <summary>A download to a file. progress: 0..1 and "Downloading x of y MB".</summary>
    public static async Task DownloadAsync(string url, long expectedBytes, string zipPath, Action<double, string> progress)
    {
        using (var response = await Http.GetAsync(url, HttpCompletionOption.ResponseHeadersRead))
        {
            response.EnsureSuccessStatusCode();
            long total = response.Content.Headers.ContentLength ?? expectedBytes;
            await using var input = await response.Content.ReadAsStreamAsync();
            await using var output = File.Create(zipPath);
            var buffer = new byte[1 << 16];
            long done = 0;
            int n;
            while ((n = await input.ReadAsync(buffer)) > 0)
            {
                await output.WriteAsync(buffer.AsMemory(0, n));
                done += n;
                if (total > 0) progress(Math.Min(1, (double)done / total), $"Downloading {done / 1048576.0:0.0} of {total / 1048576.0:0.0} MB");
            }
        }
    }

    public static Applied Apply(string zipPath, bool deleteZip = true)
    {
        var root = Path.GetFullPath(Paths.Root) + Path.DirectorySeparatorChar;
        var self = Path.GetFullPath(AppContext.BaseDirectory);
        int files = 0;
        bool launcher = false;
        using var zip = ZipFile.OpenRead(zipPath);
        // check every entry before touching anything: names must stay inside the install
        var entries = new List<(ZipArchiveEntry Entry, string Target)>();
        foreach (var e in zip.Entries)
        {
            if (e.FullName.EndsWith('/') || e.FullName.EndsWith('\\')) continue;
            var name = e.FullName.Replace('\\', '/');
            if (name.Any(char.IsControl)) throw new InvalidDataException($"The patch has a broken file name ({Uri.EscapeDataString(name)}).");
            var target = Path.GetFullPath(Path.Combine(root, name));
            if (!target.StartsWith(root, StringComparison.OrdinalIgnoreCase)) throw new InvalidDataException($"The patch writes outside the install ({name}).");
            entries.Add((e, target));
        }
        foreach (var (e, target) in entries)
        {
            Directory.CreateDirectory(Path.GetDirectoryName(target)!);
            bool ours = target.StartsWith(self, StringComparison.OrdinalIgnoreCase);
            var temp = target + ".new";
            e.ExtractToFile(temp, true);
            if (File.Exists(target) && SameFile(temp, target)) { File.Delete(temp); continue; } // unchanged
            if (File.Exists(target))
            {
                if (ours) { RenameAside(target); launcher = true; } // the running launcher's files: rename, then write the new one
                else
                {
                    try { File.Move(temp, target, true); files++; continue; }
                    catch (Exception x) when (x is UnauthorizedAccessException or IOException) { RenameAside(target); } // loaded by this process
                }
            }
            File.Move(temp, target, true);
            files++;
        }
        if (deleteZip) try { File.Delete(zipPath); } catch { }
        return new Applied(files, launcher);
    }

    static void RenameAside(string target)
    {
        var old = target + ".old";
        if (File.Exists(old)) File.Delete(old);
        File.Move(target, old); // Windows lets a file in use be renamed, not overwritten
    }

    static bool SameFile(string a, string b)
    {
        var fa = new FileInfo(a); var fb = new FileInfo(b);
        if (fa.Length != fb.Length) return false;
        using var sa = File.OpenRead(a);
        using var sb = new FileStream(b, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
        using var h = System.Security.Cryptography.SHA256.Create();
        return h.ComputeHash(sa).AsSpan().SequenceEqual(h.ComputeHash(sb));
    }

    /// <summary>Leftovers of an update (files renamed while in use).</summary>
    public static void CleanUp()
    {
        try
        {
            foreach (var dir in new[] { AppContext.BaseDirectory, Path.GetDirectoryName(Paths.Exe)! })
                if (Directory.Exists(dir))
                    foreach (var f in Directory.EnumerateFiles(dir, "*.old", SearchOption.AllDirectories))
                        try { File.Delete(f); } catch { }
        }
        catch { }
    }
}
