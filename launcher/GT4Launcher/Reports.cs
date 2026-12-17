using System.IO.Compression;
using System.Net.Http.Headers;
using System.Net.Http.Json;
using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;
using Microsoft.Win32;

namespace GT4Launcher;

/// <summary>
/// Bug reports, sent to the reports server (server\reports: a Cloudflare Worker that files them in a private
/// GitHub repo). Nothing is sent unless the user presses Send on the Report tab; everything sent goes through
/// Redact first, and the tab shows the redacted log before it goes.
/// </summary>
public static class Reports
{
    // GT4_REPORTS_URL points the launcher at a local Worker (wrangler dev) for testing.
    static readonly string Endpoint = Environment.GetEnvironmentVariable("GT4_REPORTS_URL") ?? "https://gt4-reports.fm2-reports.workers.dev/v1/report";
    const int MaxLogBytes = 4 << 20; // the tail of a longer log

    static readonly HttpClient Http = MakeClient();

    static HttpClient MakeClient()
    {
        var h = new HttpClient { Timeout = TimeSpan.FromSeconds(60) };
        h.DefaultRequestHeaders.UserAgent.Add(new ProductInfoHeaderValue("GT4Launcher", Updater.InstalledVersion()));
        return h;
    }

    /// <summary>The launcher's own reporting file (not the game's gt4.ini): just the random install id.</summary>
    sealed class Options
    {
        public string InstallId { get; set; } = "";

        static string File => Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "GT4ReGPU", "reporting.json");

        public static Options Load()
        {
            Options o;
            try { o = JsonSerializer.Deserialize<Options>(System.IO.File.ReadAllText(File)) ?? new(); }
            catch { o = new(); }
            if (o.InstallId.Length == 0)
            {
                // Random, so reports from one PC can be grouped without saying who it is.
                o.InstallId = Guid.NewGuid().ToString("N")[..12];
                try
                {
                    Directory.CreateDirectory(Path.GetDirectoryName(File)!);
                    System.IO.File.WriteAllText(File, JsonSerializer.Serialize(o));
                }
                catch { } // sent with a one-off id
            }
            return o;
        }
    }

    /// <summary>
    /// The Windows user and PC names out of a log: paths (C:\Users\name, Wine's Z:\home\name and
    /// /home/name), and the names anywhere else they appear.
    /// </summary>
    public static string Redact(string text)
    {
        text = Regex.Replace(text, @"(?i)([A-Z]:[\\/](?:Users|Documents and Settings)[\\/])[^\\/\r\n""]+", "$1<user>");
        text = Regex.Replace(text, @"(?i)((?:[A-Z]:)?[\\/]home[\\/])[^\\/\r\n""]+", "$1<user>");
        foreach (var (name, mark) in new[] { (Environment.UserName, "<user>"), (Environment.MachineName, "<pc>") })
            if (name.Length >= 3) // shorter names would hit ordinary words
                text = Regex.Replace(text, @"(?i)(?<![A-Za-z0-9])" + Regex.Escape(name) + @"(?![A-Za-z0-9])", mark);
        return text;
    }

    /// <summary>The gt4.log as it would be sent (redacted, the tail when long); null when there is none.</summary>
    public static string? LogPreview()
    {
        // launcher.log's tail goes after the game's log (or alone when the game never wrote one)
        var launcher = LauncherLog.Tail();
        var tail = launcher is null ? "" : "\n---- launcher.log ----\n" + launcher;
        // Linux: what Proton or Wine said last (why a game closed straight away is there, not in gt4.log)
        if (Platform.Linux && ProtonTail() is { } proton) { tail += "\n---- proton.log ----\n" + proton; launcher ??= ""; }
        // the gt4.log of the game played last: the retail game's, or Spec II's (specii\gt4.log)
        var log = Paths.Log;
        if (File.Exists(SpecII.Log) && (!File.Exists(log) || File.GetLastWriteTimeUtc(SpecII.Log) > File.GetLastWriteTimeUtc(log))) log = SpecII.Log;
        if (!File.Exists(log)) return launcher is null ? null : Redact(tail.TrimStart('\n'));
        if (log == SpecII.Log) tail = "\n---- (Spec II's gt4.log) ----" + tail;
        using var f = new FileStream(log, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
        if (f.Length > MaxLogBytes - tail.Length) f.Seek(-(MaxLogBytes - tail.Length), SeekOrigin.End);
        using var r = new StreamReader(f, Encoding.UTF8);
        return Redact(r.ReadToEnd() + tail);
    }

    static string? ProtonTail()
    {
        try
        {
            if (!File.Exists(Paths.RunnerLog)) return null;
            var lines = File.ReadAllLines(Paths.RunnerLog);
            return string.Join('\n', lines.Skip(Math.Max(0, lines.Length - 40)));
        }
        catch (IOException) { return null; }
    }

    static string Gzip64(string text)
    {
        using var ms = new MemoryStream();
        using (var gz = new GZipStream(ms, CompressionLevel.SmallestSize))
            gz.Write(Encoding.UTF8.GetBytes(text));
        return Convert.ToBase64String(ms.ToArray());
    }

    public sealed record SystemInfo(string Os, string Gpu, string Driver);

    static readonly Lazy<SystemInfo> system = new(() => OperatingSystem.IsWindows() ? ProbeSystem() : new SystemInfo("", "", ""));

    /// <summary>The OS, the GPU and its driver, as Device Manager lists them.</summary>
    public static SystemInfo GetSystem() => system.Value;

    [System.Runtime.Versioning.SupportedOSPlatform("windows")]
    static SystemInfo ProbeSystem()
    {
        string os = "Windows";
        try
        {
            using var key = Registry.LocalMachine.OpenSubKey(@"SOFTWARE\Microsoft\Windows NT\CurrentVersion");
            var build = int.TryParse(key?.GetValue("CurrentBuildNumber") as string, out var b) ? b : Environment.OSVersion.Version.Build;
            var name = build >= 22000 ? "Windows 11" : "Windows 10";
            os = $"{name} {key?.GetValue("DisplayVersion") ?? ""} (build {build}.{key?.GetValue("UBR") ?? 0})".Replace("  ", " ");
        }
        catch { }

        string gpu = "", driver = "";
        try
        {
            // The display adapter class: the first one with a driver.
            using var cls = Registry.LocalMachine.OpenSubKey(@"SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}");
            foreach (var sub in cls?.GetSubKeyNames() ?? [])
            {
                if (!int.TryParse(sub, out _))
                    continue;
                using var k = cls!.OpenSubKey(sub);
                if (k?.GetValue("DriverDesc") is string desc && !desc.Contains("Basic", StringComparison.OrdinalIgnoreCase))
                {
                    gpu = desc;
                    driver = $"{k.GetValue("DriverVersion")} ({k.GetValue("DriverDate")})";
                    break;
                }
            }
        }
        catch { }
        return new SystemInfo(os, gpu, driver);
    }

    static async Task<string> SendAsync(object payload)
    {
        using var res = await Http.PostAsJsonAsync(Endpoint, payload);
        var body = await res.Content.ReadAsStringAsync();
        if (!res.IsSuccessStatusCode)
        {
            string? error = null;
            try { error = JsonDocument.Parse(body).RootElement.GetProperty("error").GetString(); } catch { }
            throw new InvalidOperationException(error ?? $"The reports server answered {(int)res.StatusCode}.");
        }
        return JsonDocument.Parse(body).RootElement.GetProperty("id").GetString() ?? "";
    }

    /// <summary>Sends a bug report; returns its id on the server.</summary>
    public static Task<string> SendBugAsync(string title, string description, string contact, bool withLog)
    {
        if (string.IsNullOrWhiteSpace(title)) throw new ArgumentException("Give the report a short title.");
        if (string.IsNullOrWhiteSpace(description)) throw new ArgumentException("Say what happened.");
        var log = withLog ? LogPreview() : null;
        return SendAsync(new
        {
            kind = "bug",
            title = Redact(title.Trim()),
            description = Redact(description.Trim()),
            contact = contact.Trim(),
            version = Updater.InstalledVersion(),
            installId = Options.Load().InstallId,
            system = GetSystem(),
            log = log is null ? null : Gzip64(log),
        });
    }
}
