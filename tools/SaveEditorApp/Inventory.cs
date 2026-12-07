namespace SaveEditorApp;

// Inventory, bonuses, fuses and towers on top of SaveFile. Pouches are parallel arrays indexed by slot, packed from
// slot 0; empty slots have name "" and -1 in int columns. The keys were confirmed by diffing saves made in-game.
static class Inventory
{
    const string P = "Pouch.";
    public static readonly uint None = Murmur.Hash("None");

    public static string NameKey(string p) => P + p + ".Content.Name";
    public static string LifeKey(string p) => P + p + ".Content.Life";
    static string Valid(string p) => P + p + ".ValidNum";

    public static readonly string[] StackPouches = { "Material", "SpecialParts", "KeyItem", "Arrow", "Food" };
    public static readonly string[] GearPouches = { "Weapon", "Bow", "Shield" };
    public static readonly Dictionary<string, string> Titles = new()
    {
        ["Material"] = "Materials", ["SpecialParts"] = "Zonai devices", ["KeyItem"] = "Key items", ["Arrow"] = "Arrows",
        ["Food"] = "Meals", ["Weapon"] = "Weapons", ["Bow"] = "Bows", ["Shield"] = "Shields", ["Armor"] = "Armor",
    };

    public static Key CountKey(string p) => p == "SpecialParts" ? 0x60d16ab0u : P + p + ".Content.StockNum";

    public static readonly Dictionary<string, Key[]> GearCols = new()
    {
        ["Weapon"] = new Key[] { NameKey("Weapon"), LifeKey("Weapon"), P + "Weapon.Content.ExtraLife", P + "Weapon.Content.RecordExtraLife",
            0x6796852bu, 0x80707cadu, P + "Weapon.Content.Effect.Type", P + "Weapon.Content.Effect.Value" },
        ["Bow"] = new Key[] { NameKey("Bow"), LifeKey("Bow"), P + "Bow.Content.Effect.Type", P + "Bow.Content.Effect.Value" },
        ["Shield"] = new Key[] { NameKey("Shield"), LifeKey("Shield"), P + "Shield.Content.ExtraLife", P + "Shield.Content.Effect.Type",
            P + "Shield.Content.Effect.Value", 0x7a20968bu, 0xc95833d9u },
    };

    // Columns of a fresh, unfused, bonus-free item as the game writes them (null = full durability).
    static readonly Dictionary<string, (Key Key, object? Value)[]> Fresh = new()
    {
        ["Weapon"] = new (Key, object?)[] { (LifeKey("Weapon"), null), (P + "Weapon.Content.ExtraLife", 0), (P + "Weapon.Content.RecordExtraLife", -1),
            (0x6796852bu, 0), (0x80707cadu, ""), (P + "Weapon.Content.Effect.Type", None), (P + "Weapon.Content.Effect.Value", 0) },
        ["Bow"] = new (Key, object?)[] { (LifeKey("Bow"), null), (P + "Bow.Content.Effect.Type", None), (P + "Bow.Content.Effect.Value", 0) },
        ["Shield"] = new (Key, object?)[] { (LifeKey("Shield"), null), (P + "Shield.Content.ExtraLife", 0), (P + "Shield.Content.Effect.Type", None),
            (P + "Shield.Content.Effect.Value", 0), (0x7a20968bu, -1), (0xc95833d9u, "") },
    };

    // Story items: no bonuses, fuses or removing.
    public static readonly HashSet<string> Keep = new() { "Weapon_Sword_070", "Weapon_Sword_070_Broken" };

    // ---------- Slots ----------
    public static List<(int Slot, string Id)>? Items(SaveFile s, string p)
    {
        var k = NameKey(p);
        if (!s.Has(k)) return null;
        var list = new List<(int, string)>();
        for (int i = 0, n = s.Len(k); i < n; i++) { var id = s.GetS(k, i); if (id != "") list.Add((i, id)); }
        return list;
    }

    static int LastUsed(SaveFile s, string p)
    {
        var k = NameKey(p);
        int last = -1;
        for (int i = 0, n = s.Len(k); i < n; i++) if (s.GetS(k, i) != "") last = i;
        return last;
    }

    // Usable slots: the whole array, or for gear the Hestu upgrades (ValidNum element 0).
    public static int Capacity(SaveFile s, string p)
    {
        int n = s.Len(NameKey(p));
        return s.Has(Valid(p)) ? Math.Min(n, s.GetI(Valid(p), 0)) : n;
    }

    public static int FirstEmpty(SaveFile s, string p) { int j = LastUsed(s, p) + 1; return j < Capacity(s, p) ? j : -1; }

    // ---------- Adding ----------
    public static string? AddStack(SaveFile s, string p, string id, int count)
    {
        if (Items(s, p)!.Any(x => x.Id == id)) return I18n.T("Already in your inventory. Edit its amount instead.");
        int j = FirstEmpty(s, p);
        if (j < 0) return I18n.T("That pouch is full.");
        s.SetS(NameKey(p), j, id);
        s.SetI(CountKey(p), j, Math.Clamp(count, 1, 999));
        return null;
    }

    public static string? AddGear(SaveFile s, string p, string id)
    {
        int j = FirstEmpty(s, p);
        if (j < 0) return FullMessage(s, p);
        s.SetS(NameKey(p), j, id);
        foreach (var (k, v) in Fresh[p]) s.SetAny(k, j, v ?? GameData.Catalog[p][id]);
        return null;
    }

    public static string? AddArmor(SaveFile s, string id)
    {
        if (Items(s, "Armor")!.Any(x => x.Id == id)) return I18n.T("You already have this piece.");
        int j = FirstEmpty(s, "Armor");
        if (j < 0) return I18n.T("The armor pouch is full.");
        s.SetS(NameKey("Armor"), j, id);
        return null;
    }

    public static string? Duplicate(SaveFile s, string p, int i)
    {
        int j = FirstEmpty(s, p);
        if (j < 0) return FullMessage(s, p);
        foreach (var k in GearCols[p]) s.SetAny(k, j, s.GetAny(k, i));
        return null;
    }

    public static string FullMessage(SaveFile s, string p) =>
        I18n.Tf("All {0} unlocked {1} slots are in use. Hestu can give you more.", Capacity(s, p), I18n.T(Titles[p]).ToLower());

    // ---------- Removing ----------
    // Removing slot i shifts every column of later slots up and fixes Pouch.<p>.EquipIndex. Unnamed size-matched
    // columns are included so they stay aligned. Key items, meals and arrows aren't removable.
    static readonly Dictionary<string, Key[]> RemoveCols = new()
    {
        ["Material"] = new Key[] { NameKey("Material"), P + "Material.Content.StockNum", 0xb532a540u, 0xe50dcb79u },
        ["SpecialParts"] = new Key[] { NameKey("SpecialParts"), 0x60d16ab0u, 0x3bdba89cu },
        ["Weapon"] = GearCols["Weapon"], ["Bow"] = GearCols["Bow"], ["Shield"] = GearCols["Shield"],
    };

    public static bool CanRemove(string p, string id) => (RemoveCols.ContainsKey(p) || p == "Armor") && !Keep.Contains(id);

    public static void RemoveAt(SaveFile s, string p, int i)
    {
        int last = LastUsed(s, p);
        foreach (var k in RemoveCols[p].Where(s.Has))
        {
            for (int j = i; j < last; j++) s.SetAny(k, j, s.GetAny(k, j + 1));
            int t = s.Type(k);
            s.SetAny(k, last, t == SaveFile.S64Arr ? "" : t == SaveFile.EnumArr ? None : -1);
        }
        var eq = P + p + ".EquipIndex";
        if (s.Has(eq))
            for (int j = 0; j < s.Len(eq); j++)
            {
                int v = s.GetI(eq, j);
                if (v == i) s.SetI(eq, j, -1); else if (v > i) s.SetI(eq, j, v - 1);
            }
    }

    // Armor equip slots aren't named in GameDataList. These IntArray[2] keys held the worn pieces' slot indexes in a
    // save (unconfirmed), so removing armor never renumbers them: the last piece moves into the freed slot, and slots
    // they point at are left alone.
    static readonly uint[] ArmorEquip = { 0x632017b5, 0x94ce9bbf, 0xc88d0a1e, 0x35ebdbb6 };

    public static string? RemoveArmor(SaveFile s, int i)
    {
        var k = NameKey("Armor");
        int last = LastUsed(s, "Armor");
        var worn = new HashSet<int>();
        foreach (var h in ArmorEquip.Where(h => s.Has(h)))
            for (int j = 0; j < s.Len(h); j++) worn.Add(s.GetI(h, j));
        if (worn.Contains(i)) return I18n.T("This piece looks like it's being worn. Take it off in-game and save, then remove it.");
        if (last != i && worn.Contains(last)) return I18n.T("Can't remove this one while you're wearing the last piece in the list. Take that piece off in-game and save, then try again.");
        if (last != i) s.SetS(k, i, s.GetS(k, last));
        s.SetS(k, last, "");
        return null;
    }

    // ---------- Bonuses ----------
    // Effect.Type is murmur3 of the bonus name; Effect.Value is the amount. The game rolls 3-5, or 6-10 for yellow (+).
    // A game-made 5-Shot Burst bow stored 5; the other special bonuses' values are guesses (marked *).
    public record Effect(string Name, string Label, int Default, Func<string, bool>? Allowed = null);

    public static readonly Dictionary<string, Effect[]> Effects = new()
    {
        ["Weapon"] = new Effect[] {
            new("AttackUp", "Attack Up", 5), new("AttackUpPlus", "Attack Up+ (yellow)", 10),
            new("DurabilityUp", "Durability Up", 5), new("DurabilityUpPlus", "Durability Up+ (yellow)", 10),
            new("FinishBlow", "Critical/finishing blow *", 1, id => GameData.CanRoll("Weapon", id)),
            new("LongThrow", "Long Throw *", 1, id => GameData.CanRoll("Weapon", id) && !GameData.CanRoll("NoLongThrow", id)) },
        ["Bow"] = new Effect[] {
            new("AttackUp", "Attack Up", 5), new("AttackUpPlus", "Attack Up+ (yellow)", 10),
            new("DurabilityUp", "Durability Up", 5), new("DurabilityUpPlus", "Durability Up+ (yellow)", 10),
            new("RapidFire", "Quick Shot *", 1, id => GameData.CanRoll("Bow", id)),
            new("FiveWay", "5-Shot Burst", 5, id => GameData.CanRoll("FiveWay", id)) },
        ["Shield"] = new Effect[] {
            new("GuardUp", "Guard Up", 5), new("GuardUpPlus", "Guard Up+ (yellow)", 10),
            new("DurabilityUp", "Durability Up", 5), new("DurabilityUpPlus", "Durability Up+ (yellow)", 10) },
    };

    static readonly string[] EffectNames = { "None", "AttackUp", "AttackUpPlus", "DurabilityUp", "DurabilityUpPlus", "FinishBlow",
        "LongThrow", "RapidFire", "ThreeWayZoom", "FiveWay", "GuardUp", "GuardUpPlus" };
    static readonly Dictionary<uint, string> EffectByHash = EffectNames.ToDictionary(Murmur.Hash);

    static string TypeKey(string p) => P + p + ".Content.Effect.Type";
    static string ValueKey(string p) => P + p + ".Content.Effect.Value";

    // Current bonus: its name ("None" for none, or "0x…" if unrecognized) and amount.
    public static (string Name, int Value) GetEffect(SaveFile s, string p, int i)
    {
        uint h = s.GetU(TypeKey(p), i);
        return (EffectByHash.TryGetValue(h, out var n) ? n : $"0x{h:x8}", s.GetI(ValueKey(p), i));
    }

    public static void SetEffect(SaveFile s, string p, int i, string name, int? value = null)
    {
        s.SetU(TypeKey(p), i, Murmur.Hash(name));
        var def = name == "None" ? 0 : Effects[p].FirstOrDefault(e => e.Name == name)?.Default ?? 1;
        s.SetI(ValueKey(p), i, value ?? def);
    }

    public static void SetEffectValue(SaveFile s, string p, int i, int value) => s.SetI(ValueKey(p), i, value);

    // ---------- Fuses ----------
    // Weapons: part in 0x80707cad, extra durability the fuse added in RecordExtraLife (0..MaxRecordExtraLife; -1 unfused)
    // and what's left of it in ExtraLife. Shields: part in 0xc95833d9, no durability bonus. Bows can't be fused.
    public static bool CanFuse(string p) => p is "Weapon" or "Shield";
    static Key FusePart(string p) => p == "Weapon" ? 0x80707cadu : 0xc95833d9u;
    const string ExtraLife = P + "Weapon.Content.ExtraLife", RecordExtraLife = P + "Weapon.Content.RecordExtraLife";

    public static string GetFuse(SaveFile s, string p, int i) => s.GetS(FusePart(p), i);
    public static int GetFuseLife(SaveFile s, int i) => s.GetI(ExtraLife, i);
    public static int FuseCap(string weaponId) => GameData.FuseMax.TryGetValue(weaponId, out var m) ? m : 0;

    public static void SetFuse(SaveFile s, string p, int i, string part, string itemId)
    {
        string cur = GetFuse(s, p, i);
        s.SetS(FusePart(p), i, part);
        if (p != "Weapon") return;
        if (part == "") { s.SetI(ExtraLife, i, 0); s.SetI(RecordExtraLife, i, -1); }
        else if (cur == "") { int cap = FuseCap(itemId); s.SetI(ExtraLife, i, cap); s.SetI(RecordExtraLife, i, cap); }
    }

    public static void SetFuseLife(SaveFile s, int i, int v) { s.SetI(ExtraLife, i, v); s.SetI(RecordExtraLife, i, v); }

    // ---------- Skyview Towers ----------
    // Internally "Cannon" TowerNN. Activating Lookout Landing in-game set exactly these three Bools.
    public static readonly string[] Towers = { "Lookout Landing", "Lindor's Brow", "Pikida Stonegrove", "Eldin Canyon", "Ulri Mountain",
        "Sahasra Slope", "Upland Zorana", "Hyrule Field", "Gerudo Canyon", "Gerudo Highlands", "Rabella Wetlands", "Thyphlo Ruins",
        "Popla Foothills", "Mount Lanayru", "Rospro Pass" };

    static string[] TowerKeys(int n) { var t = "Tower" + n.ToString("00"); return new[] { "IsActivateCannon." + t, "IsOpenCannon." + t, "IsVisitLocation." + t }; }
    public static bool HasTowers(SaveFile s) => s.Has(TowerKeys(1)[0]);
    public static bool TowerOn(SaveFile s, int n) => s.GetInt(TowerKeys(n)[0]) == 1;

    // Turning a tower off clears activated/open but keeps it discovered.
    public static void SetTower(SaveFile s, int n, bool on)
    {
        var k = TowerKeys(n);
        s.SetInt(k[0], on ? 1 : 0);
        s.SetInt(k[1], on ? 1 : 0);
        if (on && s.Has(k[2])) s.SetInt(k[2], 1);
    }
}
