using System.Diagnostics;
using System.Drawing.Drawing2D;
using System.Text;
using System.Text.Json;

namespace FennsillDesk;

/// <summary>
/// Fennsill desk: panel identity + display queue. USB cloud delivery is owned by the
/// FennSill Agent Windows service — Desk never starts or kills cloud_agent.py.
/// Page pushes are MCP-only (no local Import/Paste page).
/// </summary>
public class MainForm : Form
{
    readonly string _root;
    readonly Label _readyBanner = new();
    readonly Label _status = new();
    readonly Label _hint = new();
    readonly TextBox _deviceIdBox = new();
    readonly TextBox _serialBox = new();
    readonly Label _queueEmpty = new();
    readonly FlowLayoutPanel _queuePanel = new();
    readonly System.Windows.Forms.Timer _panelTimer = new();
    readonly System.Windows.Forms.Timer _queueTick = new();
    readonly Dictionary<string, Image> _previewCache = new();
    string _queueFingerprint = "";
    bool _panelReady;
    bool _setupRanForThisPlug;
    string _panelPorts = "";
    string _deviceId = "";
    string _serial = "";

    public MainForm()
    {
        _root = FindProjectRoot();
        Directory.CreateDirectory(Path.Combine(_root, "connector", "pages"));
        Directory.CreateDirectory(Path.Combine(_root, "connector", "inbox"));
        Directory.CreateDirectory(Path.Combine(_root, "connector", "queue_previews"));
        BuildUi();
        _panelTimer.Interval = 3000;
        _panelTimer.Tick += async (_, _) => await RefreshPanelStatus();
        _panelTimer.Start();
        // Hold countdown must tick every second; panel status only refreshes every 3–12s.
        _queueTick.Interval = 1000;
        _queueTick.Tick += (_, _) =>
        {
            RefreshQueueUi();
            UpdateHoldCountdowns();
        };
        _queueTick.Start();
        _ = RefreshPanelStatus();
    }

    static bool CloudAgentHealthy()
    {
        try
        {
            var path = Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                "FennsillApp",
                "cloud_agent_status.json");
            if (!File.Exists(path)) return false;
            if ((DateTime.UtcNow - File.GetLastWriteTimeUtc(path)).TotalSeconds > 45)
                return false;
            var text = File.ReadAllText(path);
            return text.Contains("\"ok\": true", StringComparison.OrdinalIgnoreCase)
                || text.Contains("\"ok\":true", StringComparison.OrdinalIgnoreCase);
        }
        catch
        {
            return false;
        }
    }

    static string FindProjectRoot()
    {
        var env = Environment.GetEnvironmentVariable("FENNSILL_ROOT");
        if (!string.IsNullOrWhiteSpace(env) && HasConnector(env)) return env;

        var installed = DeskInstall.InstallRoot;
        if (HasConnector(installed)) return installed;

        var dir = new DirectoryInfo(AppContext.BaseDirectory);
        while (dir != null)
        {
            if (HasConnector(dir.FullName)) return dir.FullName;
            dir = dir.Parent;
        }

        var desktopProject = Path.Combine(
            Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory),
            "This Is A Test For The Tablet");
        if (HasConnector(desktopProject)) return desktopProject;

        return Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, "..", "..", "..", ".."));
    }

    static bool HasConnector(string root) =>
        ResolveUnderRoot(root,
            "mcp_server.py", "mcp_http_server.py",
            "identity_status.py", "panel_status.py",
            "device_bind_tool.py", "bind_device.py") != null;

    static string? ResolveUnderRoot(string root, params string[] names)
    {
        foreach (var name in names)
        {
            foreach (var dir in new[]
                     {
                         Path.Combine(root, "connector"),
                         Path.Combine(root, "connector", "runtime"),
                     })
            {
                var path = Path.Combine(dir, name);
                if (File.Exists(path)) return path;
            }
        }
        return null;
    }

    string? ResolveConnectorScript(params string[] names) => ResolveUnderRoot(_root, names);

    static string ShortVersion()
    {
        var raw = Application.ProductVersion ?? "";
        var m = System.Text.RegularExpressions.Regex.Match(raw, @"\d+\.\d+\.\d+");
        if (m.Success) return m.Value;
        return string.IsNullOrWhiteSpace(raw) ? "?" : raw;
    }

    void BuildUi()
    {
        var bg = Color.FromArgb(18, 20, 24);
        var surface = Color.FromArgb(28, 31, 36);
        var text = Color.FromArgb(242, 240, 235);
        var muted = Color.FromArgb(154, 149, 140);

        Text = "FennSill";
        Width = 820;
        Height = 780;
        MinimumSize = new Size(700, 620);
        StartPosition = FormStartPosition.CenterScreen;
        BackColor = bg;
        ForeColor = text;
        Font = new Font("Segoe UI", 10F);
        try { Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath); } catch { /* default */ }

        var top = new Panel
        {
            Dock = DockStyle.Fill,
            BackColor = surface,
            Padding = new Padding(28, 24, 28, 24),
            AutoScroll = true,
        };

        var title = new Label
        {
            Text = "FennSill",
            Font = new Font("Segoe UI Semibold", 22F),
            ForeColor = text,
            AutoSize = true,
            Location = new Point(28, 28),
        };

        var versionLabel = new Label
        {
            Text = "v" + ShortVersion(),
            Font = new Font("Segoe UI", 9F),
            ForeColor = muted,
            AutoSize = true,
            Anchor = AnchorStyles.Top | AnchorStyles.Right,
        };
        // Place after layout so we can pin to the right padding edge.
        top.Resize += (_, _) =>
        {
            versionLabel.Location = new Point(
                Math.Max(28, top.ClientSize.Width - versionLabel.Width - 28),
                34);
        };

        _readyBanner.Location = new Point(28, 78);
        _readyBanner.Size = new Size(740, 28);
        _readyBanner.Font = new Font("Segoe UI Semibold", 13F);
        _readyBanner.ForeColor = Color.FromArgb(232, 184, 74);
        _readyBanner.Text = "Waiting for panel…";

        _status.Location = new Point(28, 112);
        _status.AutoSize = true;
        _status.MaximumSize = new Size(740, 0);
        _status.ForeColor = muted;
        _status.Text = "Panel updates come from ChatGPT / Claude through cloud MCP.";

        var identityLabel = new Label
        {
            Text = "Copy these into the FennSill website (Link your panel):",
            ForeColor = muted,
            AutoSize = true,
            Location = new Point(28, 148),
        };

        var identity = new TableLayoutPanel
        {
            Location = new Point(28, 176),
            Size = new Size(740, 88),
            ColumnCount = 3,
            RowCount = 2,
            BackColor = Color.Transparent,
        };
        identity.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute, 110));
        identity.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
        identity.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute, 88));
        for (var i = 0; i < 2; i++)
            identity.RowStyles.Add(new RowStyle(SizeType.Absolute, 40));

        void StyleIdBox(TextBox box)
        {
            box.ReadOnly = true;
            box.BorderStyle = BorderStyle.FixedSingle;
            box.BackColor = Color.FromArgb(22, 24, 28);
            box.ForeColor = text;
            box.Font = new Font("Consolas", 10F);
            box.Dock = DockStyle.Fill;
            box.Margin = new Padding(0, 4, 8, 4);
        }

        Button CopyBtn(Func<string> getValue) => new()
        {
            Text = "Copy",
            FlatStyle = FlatStyle.Flat,
            BackColor = Color.FromArgb(40, 44, 52),
            ForeColor = text,
            Dock = DockStyle.Fill,
            Margin = new Padding(0, 4, 0, 4),
            Cursor = Cursors.Hand,
            Tag = getValue,
        };

        StyleIdBox(_deviceIdBox);
        StyleIdBox(_serialBox);
        _deviceIdBox.Text = "(not bound yet)";
        _serialBox.Text = "(not bound yet)";

        var copyDevice = CopyBtn(() => _deviceId);
        var copySerial = CopyBtn(() => _serial);
        void CopyClick(object? sender, EventArgs e)
        {
            if (sender is not Button btn || btn.Tag is not Func<string> getter) return;
            var value = getter();
            if (string.IsNullOrWhiteSpace(value))
            {
                MessageBox.Show(this, "Nothing to copy yet — plug the panel in so FennSill can bind it.", "FennSill");
                return;
            }
            try
            {
                Clipboard.SetText(value);
                _status.Text = "Copied — paste into the website.";
            }
            catch (Exception ex)
            {
                MessageBox.Show(this, ex.Message, "Copy failed");
            }
        }
        copyDevice.Click += CopyClick;
        copySerial.Click += CopyClick;

        Label IdLabel(string caption) => new()
        {
            Text = caption,
            ForeColor = muted,
            Dock = DockStyle.Fill,
            TextAlign = ContentAlignment.MiddleLeft,
            Margin = new Padding(0, 4, 8, 4),
        };

        identity.Controls.Add(IdLabel("Device ID"), 0, 0);
        identity.Controls.Add(_deviceIdBox, 1, 0);
        identity.Controls.Add(copyDevice, 2, 0);
        identity.Controls.Add(IdLabel("Serial"), 0, 1);
        identity.Controls.Add(_serialBox, 1, 1);
        identity.Controls.Add(copySerial, 2, 1);

        _hint.Location = new Point(28, 272);
        _hint.Size = new Size(740, 56);
        _hint.ForeColor = muted;
        _hint.Text =
            "Device ID → website “Link your panel” only (not the ChatGPT/Claude MCP form).\n" +
            "MCP form: URL + Headers Authorization = Bearer <token> (cloud account).\n" +
            "Mint device key → Paste device key here. The FennSill Agent service keeps the panel checked in.";

        var actions = new FlowLayoutPanel
        {
            Location = new Point(28, 336),
            Size = new Size(740, 48),
            FlowDirection = FlowDirection.LeftToRight,
            WrapContents = true,
            BackColor = Color.Transparent,
        };

        Button ActionBtn(string label) => new()
        {
            Text = label,
            AutoSize = true,
            FlatStyle = FlatStyle.Flat,
            BackColor = Color.FromArgb(40, 44, 52),
            ForeColor = text,
            Padding = new Padding(12, 6, 12, 6),
            Margin = new Padding(0, 0, 8, 8),
            Cursor = Cursors.Hand,
        };

        var refresh = ActionBtn("Refresh");
        var pasteKey = ActionBtn("Paste device key");
        refresh.Click += async (_, _) => await RefreshPanelStatus();
        pasteKey.Click += (_, _) => PasteCloudDeviceKey();
        actions.Controls.Add(refresh);
        actions.Controls.Add(pasteKey);

        var queueLabel = new Label
        {
            Text = "Display queue",
            Font = new Font("Segoe UI Semibold", 12F),
            ForeColor = text,
            AutoSize = true,
            Location = new Point(28, 392),
        };

        _queueEmpty.Text = "Queue empty — pushes from your AI land here.";
        _queueEmpty.ForeColor = muted;
        _queueEmpty.AutoSize = true;
        _queueEmpty.Location = new Point(28, 424);

        _queuePanel.Location = new Point(28, 424);
        _queuePanel.Size = new Size(740, 280);
        _queuePanel.AutoScroll = true;
        _queuePanel.FlowDirection = FlowDirection.TopDown;
        _queuePanel.WrapContents = false;
        _queuePanel.BackColor = Color.FromArgb(22, 24, 28);
        _queuePanel.Padding = new Padding(8);
        _queuePanel.Visible = false;

        top.Controls.Add(title);
        top.Controls.Add(versionLabel);
        top.Controls.Add(_readyBanner);
        versionLabel.Location = new Point(
            Math.Max(28, top.ClientSize.Width - versionLabel.PreferredWidth - 28),
            34);
        top.Controls.Add(_status);
        top.Controls.Add(identityLabel);
        top.Controls.Add(identity);
        top.Controls.Add(_hint);
        top.Controls.Add(actions);
        top.Controls.Add(queueLabel);
        top.Controls.Add(_queueEmpty);
        top.Controls.Add(_queuePanel);
        Controls.Add(top);
        ApplyIdentityUi();
        RefreshQueueUi();
    }

    void ApplyIdentityUi()
    {
        _deviceIdBox.Text = string.IsNullOrEmpty(_deviceId) ? "(not bound yet)" : _deviceId;
        _serialBox.Text = string.IsNullOrEmpty(_serial) ? "(not bound yet)" : _serial;
    }

    static string HoldMetaText(DisplayQueue.Item item, out bool showing)
    {
        showing = string.Equals(item.Status, "showing", StringComparison.OrdinalIgnoreCase);
        var holdLabel = item.HoldSec > 0
            ? (item.HoldSec >= 60 ? $"{item.HoldSec / 60} min hold" : $"{item.HoldSec}s hold")
            : "no hold";
        var state = showing ? "Now showing" : "Waiting";
        if (showing && item.HeldUntil is double until)
        {
            var left = Math.Max(0, (int)Math.Ceiling(until - DateTimeOffset.UtcNow.ToUnixTimeSeconds()));
            state = left > 0 ? $"Now showing · {left}s left" : "Now showing · ending";
        }
        return $"{state} · {holdLabel}";
    }

    void UpdateHoldCountdowns()
    {
        foreach (Control row in _queuePanel.Controls)
        {
            foreach (Control child in row.Controls)
            {
                if (child is not Label lbl || lbl.Tag is not DisplayQueue.Item item) continue;
                if (!string.Equals(item.Status, "showing", StringComparison.OrdinalIgnoreCase)) continue;
                // Re-read held_until from disk so Agent advances are picked up.
                var fresh = DisplayQueue.Load(_root).FirstOrDefault(i => i.Id == item.Id);
                if (fresh == null) continue;
                lbl.Tag = fresh;
                lbl.Text = HoldMetaText(fresh, out _);
            }
        }
    }

    void RefreshQueueUi(bool force = false)
    {
        var items = DisplayQueue.Load(_root);
        // Do not put remaining seconds in the fingerprint — countdown updates in place.
        var fingerprint = string.Join("|", items.Select(i =>
            $"{i.Id}:{i.Status}:{i.HoldSec}:{i.HeldUntil}:{i.PreviewPath}"));
        if (!force && fingerprint == _queueFingerprint) return;
        _queueFingerprint = fingerprint;

        foreach (Control c in _queuePanel.Controls)
            c.Dispose();
        _queuePanel.Controls.Clear();

        if (items.Count == 0)
        {
            _queueEmpty.Visible = true;
            _queuePanel.Visible = false;
            return;
        }

        _queueEmpty.Visible = false;
        _queuePanel.Visible = true;

        var text = Color.FromArgb(242, 240, 235);
        var muted = Color.FromArgb(154, 149, 140);

        for (var i = 0; i < items.Count; i++)
        {
            var item = items[i];
            var row = new Panel
            {
                Width = _queuePanel.ClientSize.Width - 28,
                Height = 132,
                Margin = new Padding(0, 0, 0, 8),
                BackColor = Color.FromArgb(28, 31, 36),
            };

            var thumb = new PictureBox
            {
                Location = new Point(8, 6),
                Size = new Size(200, 120),
                SizeMode = PictureBoxSizeMode.Zoom,
                BackColor = Color.FromArgb(18, 20, 24),
                BorderStyle = BorderStyle.FixedSingle,
            };
            thumb.Image = LoadPreview(item.PreviewPath);

            var metaText = HoldMetaText(item, out var showing);

            var titleLbl = new Label
            {
                Text = string.IsNullOrWhiteSpace(item.Title) ? item.Id[..Math.Min(8, item.Id.Length)] : item.Title,
                Font = new Font("Segoe UI Semibold", 11F),
                ForeColor = text,
                Location = new Point(220, 10),
                AutoSize = true,
                MaximumSize = new Size(320, 0),
            };
            var metaLbl = new Label
            {
                Text = metaText,
                ForeColor = showing ? Color.FromArgb(120, 200, 140) : muted,
                Location = new Point(220, 40),
                AutoSize = true,
                Tag = item,
            };

            Button SmallBtn(string caption) => new()
            {
                Text = caption,
                FlatStyle = FlatStyle.Flat,
                BackColor = Color.FromArgb(40, 44, 52),
                ForeColor = text,
                Size = new Size(72, 28),
                Cursor = Cursors.Hand,
            };

            var up = SmallBtn("Up");
            var down = SmallBtn("Down");
            var remove = SmallBtn("Remove");
            up.Location = new Point(220, 88);
            down.Location = new Point(300, 88);
            remove.Location = new Point(380, 88);
            up.Enabled = !showing && i > 0 &&
                         !string.Equals(items[i - 1].Status, "showing", StringComparison.OrdinalIgnoreCase);
            down.Enabled = !showing && i < items.Count - 1;
            var capturedId = item.Id;
            up.Click += (_, _) =>
            {
                if (DisplayQueue.Move(_root, capturedId, -1))
                    RefreshQueueUi(force: true);
            };
            down.Click += (_, _) =>
            {
                if (DisplayQueue.Move(_root, capturedId, 1))
                    RefreshQueueUi(force: true);
            };
            remove.Click += async (_, _) =>
            {
                var removed = DisplayQueue.Remove(_root, capturedId);
                if (removed != null && !string.IsNullOrWhiteSpace(removed.JobId))
                    await DisplayQueue.CompleteCloudJobAsync(removed.JobId, false, "removed from desk queue");
                RefreshQueueUi(force: true);
            };

            row.Controls.Add(thumb);
            row.Controls.Add(titleLbl);
            row.Controls.Add(metaLbl);
            row.Controls.Add(up);
            row.Controls.Add(down);
            row.Controls.Add(remove);
            _queuePanel.Controls.Add(row);
        }
    }

    Image? LoadPreview(string path)
    {
        if (string.IsNullOrWhiteSpace(path) || !File.Exists(path)) return null;
        try
        {
            var stamp = File.GetLastWriteTimeUtc(path).Ticks;
            var key = path + "|" + stamp;
            if (_previewCache.TryGetValue(key, out var cached))
                return cached;
            // Copy into memory so the Agent can rewrite the file.
            using var fs = File.OpenRead(path);
            using var img = Image.FromStream(fs);
            var bmp = new Bitmap(200, 120);
            using (var g = Graphics.FromImage(bmp))
            {
                g.InterpolationMode = InterpolationMode.HighQualityBicubic;
                g.Clear(Color.White);
                g.DrawImage(img, 0, 0, 200, 120);
            }
            // Drop old cache entries for this path.
            foreach (var old in _previewCache.Keys.Where(k => k.StartsWith(path + "|", StringComparison.Ordinal)).ToList())
            {
                _previewCache[old].Dispose();
                _previewCache.Remove(old);
            }
            _previewCache[key] = bmp;
            return bmp;
        }
        catch
        {
            return null;
        }
    }

    static bool UsbPausedForCloudPush()
    {
        try
        {
            var path = Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                "FennsillApp",
                "pause_usb.poll");
            if (!File.Exists(path)) return false;
            var lines = File.ReadAllLines(path);
            if (lines.Length >= 2 && long.TryParse(lines[1], out var until))
                return DateTimeOffset.UtcNow.ToUnixTimeSeconds() < until;
            return (DateTime.UtcNow - File.GetLastWriteTimeUtc(path)).TotalSeconds < 120;
        }
        catch
        {
            return false;
        }
    }

    async Task RefreshPanelStatus()
    {
        if (UsbPausedForCloudPush())
        {
            _status.Text = (string.IsNullOrEmpty(_panelPorts) ? "Panel connected." : $"Panel {_panelPorts}")
                + "  ·  Cloud: writing to panel…";
            RefreshQueueUi();
            return;
        }

        var script = ResolveConnectorScript("identity_status.py", "panel_status.py", "status_check.py");
        if (script == null)
        {
            RefreshQueueUi();
            return;
        }
        var wasReady = _panelReady;
        try
        {
            var psi = new ProcessStartInfo
            {
                FileName = "python",
                Arguments = $"\"{script}\"",
                WorkingDirectory = _root,
                UseShellExecute = false,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                CreateNoWindow = true,
            };
            psi.Environment["FENNSILL_ROOT"] = _root;
            using var proc = Process.Start(psi);
            if (proc == null) return;
            var stdout = await proc.StandardOutput.ReadToEndAsync();
            await proc.WaitForExitAsync();
            using var doc = JsonDocument.Parse(string.IsNullOrWhiteSpace(stdout) ? "{}" : stdout);
            _panelReady = doc.RootElement.TryGetProperty("ready", out var r) && r.GetBoolean();
            if (doc.RootElement.TryGetProperty("ports", out var ports) && ports.ValueKind == JsonValueKind.Array)
                _panelPorts = string.Join(", ", ports.EnumerateArray().Select(p => p.GetString()).Where(s => !string.IsNullOrEmpty(s)));
            else
                _panelPorts = "";
            if (doc.RootElement.TryGetProperty("device_id", out var did))
                _deviceId = did.GetString()?.Trim().ToUpperInvariant() ?? "";
            if (doc.RootElement.TryGetProperty("serial", out var ser))
                _serial = ser.GetString()?.Trim() ?? "";
            _panelTimer.Interval = _panelReady ? 12000 : 3000;
        }
        catch
        {
            _panelReady = false;
        }

        if (_panelReady && !wasReady)
            _ = Task.Run(RunClientSetupOnce);
        if (!_panelReady)
            _setupRanForThisPlug = false;

        var cloudLine = DescribeCloudCheckIn();
        if (_panelReady)
        {
            _readyBanner.ForeColor = Color.FromArgb(120, 200, 140);
            _readyBanner.Text = "FennSill panel connected";
            var port = string.IsNullOrEmpty(_panelPorts) ? "Panel connected." : $"Panel {_panelPorts}";
            _status.Text = port + "  ·  " + cloudLine;
        }
        else
        {
            _readyBanner.ForeColor = Color.FromArgb(232, 184, 74);
            _readyBanner.Text = "Waiting for panel…";
            var seen = string.IsNullOrEmpty(_panelPorts) ? "Waiting for panel." : $"Seen: {_panelPorts}";
            _status.Text = seen + "  ·  " + cloudLine;
        }
        ApplyIdentityUi();
        RefreshQueueUi();
    }

    static string DescribeCloudCheckIn()
    {
        try
        {
            var app = Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                "FennsillApp");
            var tokenPath = Path.Combine(app, "cloud_device_token.txt");
            if (!File.Exists(tokenPath) || string.IsNullOrWhiteSpace(File.ReadAllText(tokenPath)))
                return "Cloud: no device key — Mint on mcp.fennsill.com → Paste device key";

            var statusPath = Path.Combine(app, "cloud_agent_status.json");
            if (!File.Exists(statusPath))
                return "Cloud: agent starting…";

            var age = DateTime.UtcNow - File.GetLastWriteTimeUtc(statusPath);
            var json = File.ReadAllText(statusPath);
            using var doc = JsonDocument.Parse(string.IsNullOrWhiteSpace(json) ? "{}" : json);
            var root = doc.RootElement;
            var ok = root.TryGetProperty("ok", out var okEl) && okEl.ValueKind == JsonValueKind.True;
            var hb = root.TryGetProperty("heartbeat_status", out var hbEl) && hbEl.TryGetInt32(out var hbCode)
                ? hbCode
                : 0;
            string? did = null;
            if (root.TryGetProperty("heartbeat", out var hbObj) &&
                hbObj.ValueKind == JsonValueKind.Object &&
                hbObj.TryGetProperty("device_id", out var didEl))
                did = didEl.GetString();

            string holdExtra = "";
            if (root.TryGetProperty("holding_title", out var ht) &&
                ht.GetString() is { Length: > 0 } title)
            {
                holdExtra = $" · holding “{title}”";
            }

            if (ok && hb == 200 && age.TotalSeconds <= 90)
                return string.IsNullOrEmpty(did)
                    ? "Cloud: checked in" + holdExtra
                    : $"Cloud: checked in ({did})" + holdExtra;

            if (age.TotalSeconds > 90)
                return "Cloud: agent stale — check Windows service “FennSill Agent” is running";

            if (root.TryGetProperty("error", out var err) && err.GetString() is { Length: > 0 } errText)
                return "Cloud: " + errText;

            string? detail = null;
            if (root.TryGetProperty("heartbeat", out var hbPayload))
            {
                if (hbPayload.ValueKind == JsonValueKind.Object)
                {
                    if (hbPayload.TryGetProperty("error", out var e1)) detail = e1.GetString();
                    else if (hbPayload.TryGetProperty("message", out var e2)) detail = e2.GetString();
                    if (hbPayload.TryGetProperty("code", out var c1) && c1.GetString() is { Length: > 0 } errCode)
                        detail = string.IsNullOrEmpty(detail) ? errCode : $"{errCode}: {detail}";
                }
                else if (hbPayload.ValueKind == JsonValueKind.String)
                    detail = hbPayload.GetString();
            }

            var detailText = detail ?? "";
            var cfBlocked = root.TryGetProperty("cloudflare_block", out var cf) && cf.ValueKind == JsonValueKind.True;
            if (hb == 1010 || cfBlocked ||
                detailText.Contains("1010", StringComparison.OrdinalIgnoreCase) ||
                detailText.Contains("cloudflare", StringComparison.OrdinalIgnoreCase))
                return "Cloud: Cloudflare 1010 — install FennSill v0.1.13+, or whitelist /api/agent in Cloudflare";

            if (!string.IsNullOrWhiteSpace(detail))
                return $"Cloud: heartbeat {hb} — {detail}";

            if (hb == 403)
                return "Cloud: heartbeat 403 — wait/backoff, or remint device key if it never clears";
            return hb == 0 ? "Cloud: agent not reaching mcp.fennsill.com" : $"Cloud: heartbeat HTTP {hb}";
        }
        catch
        {
            return "Cloud: status unknown";
        }
    }

    void RunClientSetupOnce()
    {
        if (_setupRanForThisPlug) return;
        _setupRanForThisPlug = true;
        try
        {
            var bind = ResolveConnectorScript("device_bind_tool.py", "bind_device.py");
            if (bind != null)
            {
                var psiBind = new ProcessStartInfo
                {
                    FileName = "python",
                    Arguments = $"\"{bind}\"",
                    WorkingDirectory = _root,
                    UseShellExecute = false,
                    CreateNoWindow = true,
                };
                psiBind.Environment["FENNSILL_ROOT"] = _root;
                using var bindProc = Process.Start(psiBind);
                bindProc?.WaitForExit(45000);
            }
        }
        catch { /* bind optional until panel answers */ }

        var script = ResolveConnectorScript("install_clients.py");
        if (script == null) return;
        try
        {
            var psi = new ProcessStartInfo
            {
                FileName = "python",
                Arguments = $"\"{script}\"",
                WorkingDirectory = _root,
                UseShellExecute = false,
                CreateNoWindow = true,
            };
            psi.Environment["FENNSILL_ROOT"] = _root;
            using var proc = Process.Start(psi);
            proc?.WaitForExit(60000);
        }
        catch { /* optional */ }

        try
        {
            BeginInvoke(async () => await RefreshPanelStatus());
        }
        catch { /* form may be closing */ }
    }

    void PasteCloudDeviceKey()
    {
        string text;
        try { text = Clipboard.GetText()?.Trim() ?? ""; }
        catch { text = ""; }
        if (string.IsNullOrWhiteSpace(text))
        {
            MessageBox.Show(
                this,
                "Clipboard is empty.\n\nOn the account site: Mint device key → Copy → Paste device key here.\n" +
                "If your site is a LAN URL (not mcp.fennsill.com), also save that base URL to %LOCALAPPDATA%\\FennsillApp\\cloud_url.txt",
                "FennSill");
            return;
        }

        var maybeUrl = text.Split('\n', '\r')[0].Trim().TrimEnd('/');
        if (maybeUrl.StartsWith("http://", StringComparison.OrdinalIgnoreCase) ||
            maybeUrl.StartsWith("https://", StringComparison.OrdinalIgnoreCase))
        {
            if (maybeUrl.EndsWith("/mcp", StringComparison.OrdinalIgnoreCase))
                maybeUrl = maybeUrl[..^4].TrimEnd('/');
            try
            {
                var dir = Path.Combine(
                    Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                    "FennsillApp");
                Directory.CreateDirectory(dir);
                File.WriteAllText(Path.Combine(dir, "cloud_url.txt"), maybeUrl + Environment.NewLine);
            }
            catch (Exception ex)
            {
                MessageBox.Show(this, ex.Message, "Could not save cloud URL");
                return;
            }
            _status.Text = "Cloud URL saved — " + maybeUrl;
            MessageBox.Show(
                this,
                $"Cloud URL saved:\n{maybeUrl}\n\nThe FennSill Agent service will pick this up on its next poll.\n" +
                "Now copy the device key from the site and Paste device key again.",
                "FennSill",
                MessageBoxButtons.OK,
                MessageBoxIcon.Information);
            return;
        }

        if (text.StartsWith("Bearer ", StringComparison.OrdinalIgnoreCase))
            text = text[7..].Trim();
        if (text.Contains('<') || text.Length < 20)
        {
            MessageBox.Show(
                this,
                "That clipboard text does not look like a device key.\n\nMint the key on the account site, copy it, then try again.",
                "FennSill");
            return;
        }
        try
        {
            var dir = Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                "FennsillApp");
            Directory.CreateDirectory(dir);
            File.WriteAllText(Path.Combine(dir, "cloud_device_token.txt"), text + Environment.NewLine);
        }
        catch (Exception ex)
        {
            MessageBox.Show(this, ex.Message, "Could not save device key");
            return;
        }

        _status.Text = CloudAgentHealthy()
            ? "Cloud device key saved — agent should check in shortly…"
            : "Cloud device key saved — start/repair the FennSill Agent Windows service if status stays offline";
        MessageBox.Show(
            this,
            "Device key saved.\n\nKeep the panel plugged in. The FennSill Agent service delivers ChatGPT/Claude pages over USB.\n" +
            "Agent cloud = cloud_url.txt if set, otherwise https://mcp.fennsill.com",
            "FennSill",
            MessageBoxButtons.OK,
            MessageBoxIcon.Information);
    }

    protected override void OnFormClosing(FormClosingEventArgs e)
    {
        // Closing Desk drops the local play queue; Agent stops holding/advancing.
        try
        {
            var cleared = DisplayQueue.ClearAll(_root);
            var pending = cleared
                .Where(i =>
                    !string.IsNullOrWhiteSpace(i.JobId) &&
                    !string.Equals(i.Status, "showing", StringComparison.OrdinalIgnoreCase))
                .Select(i => DisplayQueue.CompleteCloudJobAsync(
                    i.JobId, false, "desk closed — queue cleared"))
                .ToArray();
            if (pending.Length > 0)
                Task.WaitAll(pending, TimeSpan.FromSeconds(3));
        }
        catch
        {
            /* best-effort */
        }
        base.OnFormClosing(e);
    }

    protected override void OnFormClosed(FormClosedEventArgs e)
    {
        _panelTimer.Stop();
        _queueTick.Stop();
        foreach (var img in _previewCache.Values)
            img.Dispose();
        _previewCache.Clear();
        base.OnFormClosed(e);
    }
}
