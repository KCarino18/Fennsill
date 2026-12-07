using System.Diagnostics;
using System.Net.Http.Headers;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace FennsillDesk;

/// <summary>
/// On launch, check for a newer FennSill Setup and apply it (silent elevated
/// install after this process exits). Dev/project builds are skipped.
/// Prefers the public cloud manifest; falls back to GitHub Releases.
/// </summary>
static class AutoUpdate
{
    const string Owner = "KCarino18";
    const string Repo = "Fennsill";
    const string CloudManifest = "https://mcp.fennsill.com/api/updates/desk";
    const string ApiLatest = $"https://api.github.com/repos/{Owner}/{Repo}/releases/latest";

    /// <returns>True if an update installer was scheduled and Desk should exit.</returns>
    public static async Task<bool> TryApplyAsync(Action<string>? status = null)
    {
        if (ShouldSkip())
            return false;

        try
        {
            status?.Invoke("Checking for updates…");
            using var client = new HttpClient { Timeout = TimeSpan.FromSeconds(25) };
            client.DefaultRequestHeaders.UserAgent.ParseAdd("FennsillDesk-AutoUpdate");
            client.DefaultRequestHeaders.Accept.Add(
                new MediaTypeWithQualityHeaderValue("application/vnd.github+json"));

            var info = await TryCloudManifestAsync(client)
                ?? await TryGitHubLatestAsync(client);
            if (info is null)
            {
                Log("No update channel responded.");
                return false;
            }

            var local = ParseVersion(Application.ProductVersion);
            if (info.Remote is null || local is null || info.Remote <= local)
                return false;

            status?.Invoke($"Updating to v{info.Remote}…");
            var dir = Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                "FennsillApp",
                "updates");
            Directory.CreateDirectory(dir);
            var dest = Path.Combine(dir, $"FennsillSetup-{info.Remote}.exe");

            await using (var http = await client.GetStreamAsync(info.SetupUrl))
            await using (var file = File.Create(dest))
                await http.CopyToAsync(file);

            // Setup requires Admin and cannot overwrite this running exe.
            // Schedule it after our PID exits, then quit Desk immediately.
            ScheduleApplyAfterExit(dest);
            status?.Invoke("Installer scheduled — FennSill will reopen after update.");
            Log($"Scheduled update to {info.Remote} via {info.Source}");
            return true;
        }
        catch (Exception ex)
        {
            Log(ex.ToString());
            // Offline / declined UAC / API blip — open the current app.
            return false;
        }
    }

    sealed record UpdateInfo(Version Remote, string SetupUrl, string Source);

    static async Task<UpdateInfo?> TryCloudManifestAsync(HttpClient client)
    {
        try
        {
            using var resp = await client.GetAsync(CloudManifest);
            if (!resp.IsSuccessStatusCode)
                return null;
            await using var stream = await resp.Content.ReadAsStreamAsync();
            using var doc = await JsonDocument.ParseAsync(stream);
            var root = doc.RootElement;
            var ver = root.TryGetProperty("version", out var v) ? v.GetString() : null;
            var url = root.TryGetProperty("url", out var u) ? u.GetString() : null;
            var remote = ParseVersion(ver);
            if (remote is null || string.IsNullOrWhiteSpace(url))
                return null;
            return new UpdateInfo(remote, url, "cloud");
        }
        catch
        {
            return null;
        }
    }

    static async Task<UpdateInfo?> TryGitHubLatestAsync(HttpClient client)
    {
        try
        {
            using var resp = await client.GetAsync(ApiLatest);
            if (!resp.IsSuccessStatusCode)
            {
                Log($"GitHub latest HTTP {(int)resp.StatusCode}");
                return null;
            }

            await using var stream = await resp.Content.ReadAsStreamAsync();
            using var doc = await JsonDocument.ParseAsync(stream);
            var root = doc.RootElement;
            var tag = root.TryGetProperty("tag_name", out var tagEl) ? tagEl.GetString() ?? "" : "";
            var remote = ParseVersion(tag);
            if (remote is null)
                return null;

            string? setupUrl = null;
            if (root.TryGetProperty("assets", out var assets) && assets.ValueKind == JsonValueKind.Array)
            {
                foreach (var asset in assets.EnumerateArray())
                {
                    var name = asset.TryGetProperty("name", out var n) ? n.GetString() ?? "" : "";
                    if (!name.Equals("FennsillSetup.exe", StringComparison.OrdinalIgnoreCase))
                        continue;
                    setupUrl = asset.TryGetProperty("browser_download_url", out var u)
                        ? u.GetString()
                        : null;
                    break;
                }
            }
            if (string.IsNullOrWhiteSpace(setupUrl))
                return null;
            return new UpdateInfo(remote, setupUrl, "github");
        }
        catch (Exception ex)
        {
            Log("GitHub: " + ex.Message);
            return null;
        }
    }

    static void ScheduleApplyAfterExit(string setupPath)
    {
        var pid = Environment.ProcessId;
        var dir = Path.GetDirectoryName(setupPath)!;
        var helper = Path.Combine(dir, "apply-update.cmd");
        // Wait until this Desk PID is gone, then launch Setup (manifest elevates).
        var cmd =
            "@echo off\r\n" +
            $":wait\r\n" +
            $"tasklist /FI \"PID eq {pid}\" 2>nul | find \"{pid}\" >nul\r\n" +
            "if not errorlevel 1 (\r\n" +
            "  timeout /t 1 /nobreak >nul\r\n" +
            "  goto wait\r\n" +
            ")\r\n" +
            $"start \"\" /wait \"{setupPath}\" /S\r\n";
        File.WriteAllText(helper, cmd);
        Process.Start(new ProcessStartInfo
        {
            FileName = helper,
            WorkingDirectory = dir,
            UseShellExecute = true,
            WindowStyle = ProcessWindowStyle.Hidden,
            CreateNoWindow = true,
        });
    }

    static void Log(string message)
    {
        try
        {
            var path = Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                "FennsillApp",
                "auto_update.log");
            File.AppendAllText(
                path,
                DateTime.UtcNow.ToString("o") + " " + message + Environment.NewLine);
        }
        catch
        {
            /* optional */
        }
    }

    static bool ShouldSkip()
    {
        if (string.Equals(
                Environment.GetEnvironmentVariable("FENNSILL_SKIP_UPDATE"),
                "1",
                StringComparison.OrdinalIgnoreCase))
            return true;
        if (Debugger.IsAttached)
            return true;

        var baseDir = AppContext.BaseDirectory;
        if (baseDir.Contains("This Is A Test For The Tablet", StringComparison.OrdinalIgnoreCase))
            return true;
        if (baseDir.Contains($"{Path.DirectorySeparatorChar}bin{Path.DirectorySeparatorChar}", StringComparison.OrdinalIgnoreCase)
            && baseDir.Contains("fennsill-desk", StringComparison.OrdinalIgnoreCase))
            return true;

        return false;
    }

    static Version? ParseVersion(string? raw)
    {
        if (string.IsNullOrWhiteSpace(raw)) return null;
        var m = Regex.Match(raw.Trim(), @"(\d+\.\d+\.\d+)");
        if (!m.Success) return null;
        return Version.TryParse(m.Groups[1].Value, out var v) ? v : null;
    }
}
