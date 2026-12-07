using System.Text.Json;

namespace SaveEditorApp;

// Tables made from the user's own game files: "Mod Menu\data\save_editor.json" in the game folder, written at setup by
// tools\SaveEditorApp\make_data.ps1 (run by setup.bat / prepare_data.ps1). Nothing from the game is compiled into the
// app. Without the file the tables are empty (names show as IDs, nothing can be added) and Missing says so.
static class GameData
{
    public static readonly Dictionary<string, string> Names = new();              // item ID -> English name
    public static readonly Dictionary<string, Dictionary<string, int>> Catalog = new(); // pouch -> addable ID -> full durability (gear) or 1
    public static readonly Dictionary<string, List<string>> Sharp = new();          // which gear can roll which bonus (GameParameter/SharpInfo)
    public static readonly Dictionary<string, string> FuseParts = new();          // fusable actor -> name
    public static readonly Dictionary<string, int> FuseMax = new();               // weapon -> most extra durability a fuse adds
    public static readonly string? Missing;                                      // why the tables are empty, or null

    static GameData()
    {
        var path = FindFile();
        if (path == null)
        {
            Missing = I18n.T("The item data wasn't found. Run setup.bat in the game folder once (it reads the item names from " +
                      "your copy of the game); until then item names show as IDs and nothing can be added.");
            return;
        }
        try
        {
            using var doc = JsonDocument.Parse(File.ReadAllBytes(path));
            var r = doc.RootElement;
            Names = r.GetProperty("names").Deserialize<Dictionary<string, string>>()!;
            Catalog = r.GetProperty("catalog").Deserialize<Dictionary<string, Dictionary<string, int>>>()!;
            Sharp = r.GetProperty("sharp").Deserialize<Dictionary<string, List<string>>>()!;
            FuseParts = r.GetProperty("fuseParts").Deserialize<Dictionary<string, string>>()!;
            FuseMax = r.GetProperty("fuseMax").Deserialize<Dictionary<string, int>>()!;
        }
        catch (Exception ex)
        {
            Missing = I18n.Tf("The item data ({0}) couldn't be read: {1}. Run setup.bat in the game folder again.", path, ex.Message);
        }
    }

    // The game folder's "Mod Menu\data\save_editor.json", else a data.json next to the app (handy for testing).
    static string? FindFile()
    {
        if (SaveStore.GameDir() is string game)
        {
            var f = Path.Combine(game, "Mod Menu", "data", "save_editor.json");
            if (File.Exists(f)) return f;
        }
        var local = Path.Combine(AppContext.BaseDirectory, "data.json");
        return File.Exists(local) ? local : null;
    }

    public static string Name(string id) => Names.TryGetValue(id, out var n) ? n : id;
    public static bool CanRoll(string list, string id) => Sharp.TryGetValue(list, out var l) && l.Contains(id);
}
