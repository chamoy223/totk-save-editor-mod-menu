using System.Diagnostics;
using System.Net.Http;
using System.Text.Json;

namespace SaveEditorApp;

// "Check for updates": (1) is a newer PC port out? (installed version from totk-install.json vs the port's latest
// GitHub release), and (2) does the mod menu still fit the installed totk.exe? (runs Mod Menu\check_update.exe, which
// checks the game version, the port functions the menu hooks, the game's own functions and the input imports).
sealed class UpdateCheckForm : Form
{
    const string PortRepo = "valentderah/totk-pc-recomp";
    static readonly HttpClient http = new() { Timeout = TimeSpan.FromSeconds(10) };

    readonly RichTextBox box = new()
    {
        Dock = DockStyle.Fill, ReadOnly = true, BorderStyle = BorderStyle.None, BackColor = Theme.Input,
        ForeColor = Theme.Text, Font = new Font("Consolas", 10f), DetectUrls = false, WordWrap = true,
    };
    readonly Button again, download;
    string releasePage = $"https://github.com/{PortRepo}/releases";
    readonly string? game = SaveStore.GameDir();

    public UpdateCheckForm()
    {
        Text = I18n.T("Check for updates");
        Font = Theme.Body;
        BackColor = Theme.Bg;
        ForeColor = Theme.Text;
        Size = new Size(860, 620);
        MinimumSize = new Size(600, 400);
        StartPosition = FormStartPosition.CenterParent;
        ShowInTaskbar = false;
        try { Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath); } catch { }

        var card = new Card { Dock = DockStyle.Fill };
        card.Controls.Add(box);
        Theme.DarkScroll(box);
        var body = new Panel { Dock = DockStyle.Fill, Padding = new Padding(20, 16, 20, 12) };
        body.Controls.Add(card);

        download = Theme.Button(I18n.T("Open download page"), () => Open(releasePage), primary: true);
        again = Theme.Button(I18n.T("Check again"), () => _ = Run());
        var bar = new FlowLayoutPanel { Dock = DockStyle.Bottom, Height = 52, FlowDirection = FlowDirection.RightToLeft, Padding = new Padding(20, 10, 12, 0), BackColor = Theme.Panel };
        bar.Controls.AddRange(new Control[] { Theme.Button(I18n.T("Close"), Close), again, download });

        Controls.Add(body);
        Controls.Add(bar);
        HandleCreated += (_, _) => Theme.DarkTitleBar(this);
        Shown += (_, _) => _ = Run();
    }

    void Line(string text, Color? color = null, bool bold = false)
    {
        box.SelectionStart = box.TextLength;
        box.SelectionColor = color ?? Theme.Text;
        box.SelectionFont = bold ? new Font(box.Font, FontStyle.Bold) : box.Font;
        box.AppendText(text + "\n");
    }

    static void Open(string url)
    {
        try { Process.Start(new ProcessStartInfo(url) { UseShellExecute = true }); } catch { }
    }

    async Task Run()
    {
        again.Enabled = false;
        box.Clear();
        if (game == null) { Line(I18n.T("Couldn't find totk.exe in the folders above the app."), Theme.Warn); again.Enabled = true; return; }

        Line(I18n.T("PC port (the recompile)"), Theme.Accent, bold: true);
        string? installed = InstalledPort();
        Line(I18n.Tf("  Installed: {0}", installed ?? I18n.T("unknown (no totk-install.json)")));
        var latest = Placeholder(I18n.T("  Latest:    checking GitHub…"));
        var (tag, date, url, error) = await LatestPort();
        Replace(latest, error != null ? I18n.Tf("  Latest:    couldn't check ({0})", error)
                                      : I18n.Tf("  Latest:    {0}, released {1}", tag!.TrimStart('v'), date.ToString("MMM d, yyyy")));
        if (url != null) releasePage = url;
        if (error == null && installed != null)
        {
            if (Newer(tag!, installed))
            {
                Line(I18n.Tf("  A new version is out. Download TotK-Setup-{0}-windows.zip (\"Open download page\"),", tag!.TrimStart('v')), Theme.Warn);
                Line(I18n.T("  close the game and run its installer on your game folder. It keeps your game files, saves and"), Theme.Warn);
                Line(I18n.T("  totk.ini. Then click \"Check again\" to see if the mod menu works with it."), Theme.Warn);
            }
            else Line(I18n.T("  Up to date."), Theme.Accent);
        }

        Line("");
        Line(I18n.T("Mod menu with this totk.exe"), Theme.Accent, bold: true);
        string tool = Path.Combine(game, "Mod Menu", "check_update.exe");
        if (!File.Exists(tool)) Line(I18n.T("  Mod Menu\\check_update.exe wasn't found."), Theme.Warn);
        else
        {
            var checking = Placeholder(I18n.T("  Checking…"));
            var (output, exit) = await Task.Run(() => RunCheck(tool, Path.Combine(game, "totk.exe")));
            Replace(checking, null);
            var lines = output.Replace("\r", "").Split('\n').Select(l => l.TrimEnd())
                              .Where(l => !l.StartsWith("Checking ")).SkipWhile(l => l.Length == 0);
            foreach (var l in lines)
            {
                Color c = l.Contains("FAIL") || l.StartsWith("PROBLEMS") ? Color.FromArgb(240, 110, 100)
                        : l.Contains("WARN") ? Theme.Warn
                        : l.TrimStart().StartsWith("OK") || l.StartsWith("All checks") ? Theme.Accent
                        : l.TrimStart().StartsWith("(") ? Theme.Muted : Theme.Text;
                Line("  " + l, c);
            }
            if (exit < 0) Line(I18n.T("  The check didn't finish."), Theme.Warn);
        }
        box.SelectionStart = 0;
        box.ScrollToCaret();
        again.Enabled = true;
        ActiveControl = again;  // keeps the text box's caret out of sight
    }

    // A muted "working…" line, replaced by Replace once the result is in (null removes the line).
    (int start, int length) Placeholder(string text)
    {
        int start = box.Text.Length;  // Text counts a line break as one character, like Select (TextLength doesn't)
        Line(text, Theme.Muted);
        return (start, box.Text.Length - start);
    }

    void Replace((int start, int length) p, string? text)
    {
        box.ReadOnly = false;  // a read-only box ignores SelectedText = "" (so the line stayed)
        box.Select(p.start, p.length);
        box.SelectionColor = Theme.Text;
        box.SelectionFont = box.Font;
        if (text == null) box.SelectedText = ""; else box.SelectedText = text + "\n";
        box.ReadOnly = true;
    }

    string? InstalledPort()
    {
        try
        {
            using var doc = JsonDocument.Parse(File.ReadAllText(Path.Combine(game!, "totk-install.json")));
            return doc.RootElement.GetProperty("release").GetString();
        }
        catch { return null; }
    }

    // The port's latest release (no account needed: GitHub's public API).
    static async Task<(string? tag, DateTime date, string? url, string? error)> LatestPort()
    {
        try
        {
            using var req = new HttpRequestMessage(HttpMethod.Get, $"https://api.github.com/repos/{PortRepo}/releases/latest");
            req.Headers.UserAgent.ParseAdd("TotK-Save-Editor");
            req.Headers.Accept.ParseAdd("application/vnd.github+json");
            using var res = await http.SendAsync(req);
            if (!res.IsSuccessStatusCode) return (null, default, null, "GitHub answered " + (int)res.StatusCode);
            using var doc = JsonDocument.Parse(await res.Content.ReadAsStringAsync());
            var r = doc.RootElement;
            return (r.GetProperty("tag_name").GetString(), r.GetProperty("published_at").GetDateTime().ToLocalTime(),
                    r.GetProperty("html_url").GetString(), null);
        }
        catch (TaskCanceledException) { return (null, default, null, "no answer from GitHub"); }
        catch (Exception e) { return (null, default, null, e.Message); }
    }

    // "v0.4.0" vs "0.3.13+ae30a61": compares the numbers only.
    static bool Newer(string tag, string installed)
    {
        static Version? V(string s)
        {
            s = s.Trim().TrimStart('v', 'V');
            int cut = s.IndexOfAny(new[] { '+', '-', ' ' });
            if (cut >= 0) s = s[..cut];
            return Version.TryParse(s, out var v) ? v : null;
        }
        var a = V(tag); var b = V(installed);
        return a != null && b != null && a > b;
    }

    static (string output, int exit) RunCheck(string tool, string exe)
    {
        try
        {
            var psi = new ProcessStartInfo(tool, $"\"{exe}\"")
            {
                UseShellExecute = false, RedirectStandardOutput = true, RedirectStandardError = true, CreateNoWindow = true,
                WorkingDirectory = Path.GetDirectoryName(tool)!,
            };
            using var p = Process.Start(psi)!;
            var outTask = p.StandardOutput.ReadToEndAsync();
            var errTask = p.StandardError.ReadToEndAsync();
            if (!p.WaitForExit(60000)) { try { p.Kill(); } catch { } return (outTask.IsCompleted ? outTask.Result : "", -1); }
            return (outTask.Result + errTask.Result, p.ExitCode);
        }
        catch (Exception e) { return (I18n.Tf("FAIL couldn't run check_update.exe: {0}", e.Message), 1); }
    }
}
