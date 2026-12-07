using System.Diagnostics;

namespace SaveEditorApp;

// Finds the game's save folder, lists slots, reads saves and writes them safely.
sealed class SaveStore
{
    public string? Root { get; private set; } // profile\save\<32 hex>

    public record Slot(string Label, string Path, DateTime Modified);

    public static bool GameRunning() => Process.GetProcessesByName("totk").Length > 0;

    // The save folder: profile\save\<32 hex> next to the game. Looks upward from the app's folder (it lives in the game
    // folder), then in Downloads\totk. TOTK_SAVE_ROOT overrides it (for testing on a copy).
    public void FindRoot()
    {
        var forced = Environment.GetEnvironmentVariable("TOTK_SAVE_ROOT");
        if (!string.IsNullOrEmpty(forced) && HasSlots(forced)) { Root = forced; return; }
        var starts = new List<string>();
        for (var d = new DirectoryInfo(AppContext.BaseDirectory); d != null; d = d.Parent) starts.Add(d.FullName);
        starts.Add(System.IO.Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), "Downloads", "totk"));
        foreach (var s in starts)
        {
            var save = System.IO.Path.Combine(s, "profile", "save");
            if (!Directory.Exists(save)) continue;
            var ids = Directory.GetDirectories(save).Where(d => System.IO.Path.GetFileName(d).Length == 32 && HasSlots(d)).ToList();
            if (ids.Count > 0) { Root = ids.OrderByDescending(Directory.GetLastWriteTimeUtc).First(); return; }
        }
    }

    public static bool HasSlots(string dir) =>
        Directory.Exists(dir) && Directory.GetDirectories(dir, "slot_*").Any(d => File.Exists(System.IO.Path.Combine(d, "progress.sav")));

    public bool SetRoot(string dir)
    {
        if (!HasSlots(dir)) return false;
        Root = dir;
        return true;
    }

    // Slots, newest first.
    public List<Slot> Slots()
    {
        if (Root == null) return new();
        return Directory.GetDirectories(Root, "slot_*")
            .Select(d => System.IO.Path.Combine(d, "progress.sav"))
            .Where(File.Exists)
            .Select(f => new Slot(System.IO.Path.GetFileName(System.IO.Path.GetDirectoryName(f))!, f, File.GetLastWriteTime(f)))
            .OrderByDescending(x => x.Modified).ToList();
    }

    public static byte[] Read(Slot slot) => File.ReadAllBytes(slot.Path);

    // ---------- Starting the game ----------
    // The game folder: the one holding totk.exe, looked for upward from the app's folder.
    public static string? GameDir()
    {
        for (var d = new DirectoryInfo(AppContext.BaseDirectory); d != null; d = d.Parent)
            if (File.Exists(System.IO.Path.Combine(d.FullName, "totk.exe"))) return d.FullName;
        return null;
    }

    // Starts totk.exe with the mod menu Vulkan layer ("Mod Menu" folder) enabled for this run only. Returns an error or null.
    public static string? StartWithModMenu()
    {
        var game = GameDir();
        if (game == null) return I18n.T("Couldn't find totk.exe in the folders above the app.");
        var layer = System.IO.Path.Combine(game, "Mod Menu");
        if (!File.Exists(System.IO.Path.Combine(layer, "VK_LAYER_TOTK_mod_menu.json")) || !File.Exists(System.IO.Path.Combine(layer, "totk_mod_menu.dll")))
            return I18n.T(@"The mod menu isn't built yet (totk\Mod Menu\totk_mod_menu.dll). Run tools\ModMenu\build.ps1.");
        if (GameRunning()) return I18n.T("The game is already running. Close it first, then start it from here.");
        // A build made while the game was running waits next to the DLL in use.
        var next = System.IO.Path.Combine(layer, "totk_mod_menu.next.dll");
        if (File.Exists(next)) File.Move(next, System.IO.Path.Combine(layer, "totk_mod_menu.dll"), overwrite: true);
        var psi = new ProcessStartInfo(System.IO.Path.Combine(game, "totk.exe")) { WorkingDirectory = game, UseShellExecute = false };
        psi.Environment["VK_ADD_LAYER_PATH"] = layer;
        // Vulkan loaders older than 1.3.234 (late 2022, old GPU drivers) don't read VK_ADD_LAYER_PATH, only VK_LAYER_PATH.
        psi.Environment["VK_LAYER_PATH"] = layer;
        psi.Environment["VK_INSTANCE_LAYERS"] = "VK_LAYER_TOTK_mod_menu";
        psi.Environment["VK_LOADER_LAYERS_ENABLE"] = "VK_LAYER_TOTK_mod_menu";
        var p = Process.Start(psi);
        // The app is in front (its button was just clicked), so it may pass the right to take the foreground on to the
        // game; the mod menu brings the game window forward once it appears.
        if (p != null) AllowSetForegroundWindow(p.Id);
        return null;
    }

    [System.Runtime.InteropServices.DllImport("user32.dll")]
    static extern bool AllowSetForegroundWindow(int processId);

    // Backs up the current file, writes the new bytes to a temporary file and moves it over the save. The move replaces
    // the directory entry instead of writing into the old file, so the game's hard-linked backups keep the old content.
    // Returns the backup's file name.
    public static string Write(Slot slot, byte[] bytes)
    {
        if (GameRunning()) throw new InvalidOperationException(I18n.T("The game is running. Close it first: it overwrites the save when it saves."));
        var dir = System.IO.Path.GetDirectoryName(slot.Path)!;
        var ts = DateTime.Now.ToString("yyyyMMdd-HHmmss");
        var backup = "progress.sav.bak-" + ts;
        File.Copy(slot.Path, System.IO.Path.Combine(dir, backup), overwrite: false);
        var tmp = System.IO.Path.Combine(dir, "progress.sav.tmp-" + ts);
        File.WriteAllBytes(tmp, bytes);
        File.Move(tmp, slot.Path, overwrite: true);
        return backup;
    }
}
