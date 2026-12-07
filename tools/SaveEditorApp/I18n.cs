using System.Text;

namespace SaveEditorApp;

static class I18n
{
    public record LangInfo(string Code, string Name);

    public static readonly List<LangInfo> Languages = new() { new("en", "English") };
    public static string CurrentCode { get; private set; } = "en";

    static readonly Dictionary<string, string> Map = new();
    static readonly Dictionary<string, string> Files = new(StringComparer.OrdinalIgnoreCase);

    static I18n()
    {
        var dir = FindLangDir();
        if (dir != null)
        {
            foreach (var f in Directory.GetFiles(dir, "*.ini").OrderBy(x => x, StringComparer.OrdinalIgnoreCase))
            {
                var code = Path.GetFileNameWithoutExtension(f);
                if (string.IsNullOrWhiteSpace(code) || code.Equals("en", StringComparison.OrdinalIgnoreCase)) continue;
                var name = ReadMetaName(f) ?? code;
                Languages.Add(new(code, name));
                Files[code] = f;
            }
        }
        var saved = ReadSavedLang();
        if (!string.IsNullOrEmpty(saved)) SetLang(saved, save: false);
    }

    static string? FindLangDir()
    {
        var candidates = new List<string>();
        if (SaveStore.GameDir() is string game)
            candidates.Add(Path.Combine(game, "Mod Menu", "lang"));
        candidates.Add(Path.Combine(AppContext.BaseDirectory, "..", "Mod Menu", "lang"));
        candidates.Add(Path.Combine(AppContext.BaseDirectory, "lang"));
        candidates.Add(Path.Combine(AppContext.BaseDirectory, "..", "tools", "ModMenu", "lang"));
        foreach (var d in candidates)
        {
            try
            {
                var full = Path.GetFullPath(d);
                if (Directory.Exists(full)) return full;
            }
            catch { }
        }
        return null;
    }

    static string? SettingsPath()
    {
        if (SaveStore.GameDir() is string game)
            return Path.Combine(game, "Mod Menu", "settings.ini");
        try
        {
            var modDir = Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, "..", "Mod Menu"));
            if (Directory.Exists(modDir)) return Path.Combine(modDir, "settings.ini");
        }
        catch { }
        return null;
    }

    static string? ReadMetaName(string path)
    {
        try
        {
            foreach (var raw in File.ReadLines(path, Encoding.UTF8))
            {
                var line = raw.TrimStart('\uFEFF').Trim();
                if (line.Length == 0 || line[0] == '#' || line[0] == ';') continue;
                int eq = line.IndexOf('=');
                if (eq <= 0) continue;
                var k = line[..eq].Trim();
                if (k == "_name") return Unescape(line[(eq + 1)..].Trim());
            }
        }
        catch { }
        return null;
    }

    static string? ReadSavedLang()
    {
        var path = SettingsPath();
        if (path == null || !File.Exists(path)) return null;
        try
        {
            foreach (var raw in File.ReadLines(path, Encoding.UTF8))
            {
                var line = raw.Trim();
                int eq = line.IndexOf('=');
                if (eq <= 0) continue;
                if (line[..eq].Trim() == "lang") return line[(eq + 1)..].Trim();
            }
        }
        catch { }
        return null;
    }

    static void SaveLang(string code)
    {
        var path = SettingsPath();
        if (path == null) return;
        try
        {
            Directory.CreateDirectory(Path.GetDirectoryName(path)!);
            var lines = File.Exists(path) ? File.ReadAllLines(path, Encoding.UTF8).ToList() : new List<string>();
            bool replaced = false;
            for (int i = 0; i < lines.Count; i++)
            {
                int eq = lines[i].IndexOf('=');
                if (eq > 0 && lines[i][..eq].Trim() == "lang")
                {
                    lines[i] = "lang=" + code;
                    replaced = true;
                    break;
                }
            }
            if (!replaced) lines.Add("lang=" + code);
            File.WriteAllLines(path, lines, new UTF8Encoding(false));
        }
        catch { }
    }

    public static void SetLang(string code, bool save = true)
    {
        Map.Clear();
        if (string.IsNullOrEmpty(code) || !Files.TryGetValue(code, out var path) || !File.Exists(path))
        {
            CurrentCode = "en";
            if (save) SaveLang("en");
            return;
        }
        try
        {
            foreach (var raw in File.ReadLines(path, Encoding.UTF8))
            {
                var line = raw.TrimStart('\uFEFF');
                var trimmed = line.Trim();
                if (trimmed.Length == 0 || trimmed[0] == '#' || trimmed[0] == ';') continue;
                int eq = line.IndexOf('=');
                if (eq <= 0) continue;
                var k = Unescape(line[..eq]);
                if (k.StartsWith("_")) continue;
                var v = Unescape(line[(eq + 1)..]);
                if (v.Length > 0) Map[k] = v;
            }
            CurrentCode = code;
        }
        catch
        {
            Map.Clear();
            CurrentCode = "en";
        }
        if (save) SaveLang(CurrentCode);
    }

    static string Unescape(string s) => s.Replace("\\n", "\n").Replace("\\\\", "\\");

    public static string T(string en) => Map.TryGetValue(en, out var v) ? v : en;
    public static string Tf(string enFmt, params object[] args) => string.Format(T(enFmt), args);
}
