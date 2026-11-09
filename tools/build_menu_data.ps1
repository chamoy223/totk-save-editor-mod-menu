# Writes the mod menu's tables into "Mod Menu\data\" as tab-separated files (UTF-8, one row per line), from the files
# the other extraction scripts put in extracted\. The menu reads them when the game starts, so nothing taken from the
# game is compiled into totk_mod_menu.dll. Run by prepare_data.ps1 (after build_shrine_positions.ps1).
#   weapon_names.tsv   id, name, full durability                       (Gear page, durability overlay)
#   items.tsv          id, name, pouch (Material / SpecialParts)        (Items page, Spawn > Materials / Other items)
#   spawn_food.tsv     id, name                                         (Spawn > Other items: roasted / frozen food)
#   meals.tsv          id, name                                         (Buffs > Meal creator)
#   gear.tsv           id, name, kind, durability, attack/guard/defense, stars, part   (Armory, Spawn > Weapons)
#   mobs.tsv           id, name, group, usual weapon, bow, shield       (Spawn)
#   places.tsv         name, x, y, z, kind (1 = Skyview Tower)          (Travel hints)
#   travel_points.tsv  kind (0 shrine, 1 tower, 2 lightroot), id, name, x, y, z   (Travel)
$ErrorActionPreference = 'Stop'
$game = Split-Path $PSScriptRoot
$ex = "$game\extracted"
$out = "$game\Mod Menu\data"
New-Item -ItemType Directory -Force $out | Out-Null
$inv = [Globalization.CultureInfo]::InvariantCulture
function Clean($s) { ($s -replace "[`t`r`n]", ' ') -replace [char]0x2019, "'" }  # the menu font has Latin-1 glyphs only
function Num($v, $fmt) { ([double]$v).ToString($fmt, $inv) }
function Write-Table($name, $rows) {
    [IO.File]::WriteAllText("$out\$name", ((@($rows) -join "`n") + "`n"), [Text.UTF8Encoding]::new($false))
    "  {0}: {1} rows" -f $name, @($rows).Count
}

$catalog = Get-Content "$ex\pouch_catalog.json" -Raw | ConvertFrom-Json
$itemNames = @{}
$nameLines = Get-Content "$ex\item_names.tsv" -Encoding UTF8
foreach ($l in $nameLines) { $id, $name = $l -split "`t", 2; $itemNames[$id] = $name }

# Weapons, bows and shields: English name and full durability (MaxLife, from pouch_catalog.json).
$maxLife = @{}
foreach ($cat in 'Weapon', 'Bow', 'Shield') { $catalog.$cat.PSObject.Properties | % { $maxLife[$_.Name] = $_.Value } }
Write-Table 'weapon_names.tsv' ($nameLines | ? { $_ -like 'Weapon_*' } | % {
    $id, $name = $_ -split "`t", 2
    $max = if ($maxLife.ContainsKey($id)) { $maxLife[$id] } else { 0 }
    "$id`t$(Clean $name)`t$max"
})

# Stackable items the Items page can add (materials and Zonai devices).
Write-Table 'items.tsv' $(foreach ($cat in 'Material', 'SpecialParts') {
    $catalog.$cat.PSObject.Properties | ? { $itemNames.ContainsKey($_.Name) } | % { "$($_.Name)`t$(Clean $itemNames[$_.Name])`t$cat" }
})

# Roasted and frozen food (world pickups; kept out of items.tsv so the Items page never writes food into the food
# pouch, which has more columns).
Write-Table 'spawn_food.tsv' ($nameLines | ? { $_ -match '^Item_(Roast|RoastFish|Chilled|ChilledFish)_\d+\t' } | % {
    $id, $name = $_ -split "`t", 2; "$id`t$(Clean $name)"
})

# Every cooked dish / elixir (Item_Cook_*) for the meal creator.
Write-Table 'meals.tsv' ($nameLines | ? { $_ -match '^Item_Cook_\w+\t' } | % { $id, $name = $_ -split "`t", 2; "$id`t$(Clean $name)" })

# Gear the Armory can add: weapons, bows, shields (full durability, attack / guard = EquipmentPerformance) and armor
# (defense, upgrade stars = ArmorRank - 1, body part 1 head / 2 body / 3 legs). The Master Sword is left out.
$pai = @{}
(Get-Content "$ex\PouchActorInfo.json" -Raw | ConvertFrom-Json) | % { $pai[$_.__RowId] = $_ }
Write-Table 'gear.tsv' $(foreach ($cat in 'Weapon', 'Bow', 'Shield', 'Armor') {
    $kind = @{ Weapon = 0; Bow = 1; Shield = 2; Armor = 3 }[$cat]
    $catalog.$cat.PSObject.Properties | ? { $itemNames.ContainsKey($_.Name) -and $_.Name -notlike 'Weapon_Sword_070*' } | % {
        $row = $pai[$_.Name]
        $power = if ($row -and $row.EquipmentPerformance) { $row.EquipmentPerformance } else { 0 }
        $stars = if ($cat -eq 'Armor' -and $row -and $row.ArmorRank) { [Math]::Max(0, $row.ArmorRank - 1) } else { 0 }
        $part = if ($_.Name -match '_(Head|Upper|Lower)$') { @{ Head = 1; Upper = 2; Lower = 3 }[$Matches[1]] } else { 0 }
        $life = if ($cat -eq 'Armor') { 0 } else { $_.Value }
        "$($_.Name)`t$(Clean $itemNames[$_.Name])`t$kind`t$life`t$power`t$stars`t$part"
    }
})

# Spawn page: every Enemy_* / Animal_* actor with a Hyrule Compendium name (group 0 monster, 1 boss, 2 creature), the
# Depths versions of the temple bosses (they fight anywhere; the arena versions stay idle outside their temples), each
# monster's usual gear (most common in the map files), then fusable world objects (3 Zonai devices, 4 other objects,
# plus the fuse-only monster parts) and shrine objects Ultrahand can grab (5).
$mobs = Import-Csv "$ex\actormsg.tsv" -Delimiter "`t" -Header file, label, text -Encoding UTF8 |
    ? { $_.file -eq 'PictureBook' -and $_.label -match '^(Enemy|Animal)_.*_Name$' } | % {
        $id = $_.label -replace '_Name$', ''
        $group = if ($id -like 'Animal_*') { 2 } elseif ($id -match '^Enemy_(Ganondorf|PhantomGanon|Dragon_|Drake_|DungeonBoss_|MiddleBoss_|Sandworm)') { 1 } else { 0 }
        [pscustomobject]@{ id = $id; name = (Clean $_.text); group = $group }
    } | Sort-Object group, name -Unique
$mobs = @($mobs) + @($mobs | ? { $_.id -in 'Enemy_DungeonBoss_Rito', 'Enemy_DungeonBoss_Goron', 'Enemy_DungeonBoss_Zora', 'Enemy_DungeonBoss_Gerudo' } | % {
    [pscustomobject]@{ id = "$($_.id)_Underground"; name = "$($_.name) (Depths version, fights anywhere)"; group = 1 }
}) | Sort-Object group, name
$usual = @{}
if (Test-Path "$ex\enemy_equipment.tsv") {
    Get-Content "$ex\enemy_equipment.tsv" -Encoding UTF8 | % { $e, $s, $i, $n = $_ -split "`t"; if (-not $usual.ContainsKey("$e/$s")) { $usual["$e/$s"] = $i } }
}
$mobRows = @($mobs | % {
    $g = foreach ($s in 'Weapon', 'Bow', 'Shield') { $usual["$($_.id)/EquipmentUser_$s"] }
    "$($_.id)`t$($_.name)`t$($_.group)`t$($g[0])`t$($g[1])`t$($g[2])"
})
$fuse = Get-Content "$ex\fuse_parts.json" -Raw -Encoding UTF8 | ConvertFrom-Json
$inPouch = @{}
foreach ($c in $catalog.PSObject.Properties) { $c.Value.PSObject.Properties.Name | % { $inPouch[$_] = 1 } }
$mobRows += @($fuse.PSObject.Properties | ? { $_.Name -notmatch '^(Item_|Weapon_)' -or ($_.Name -like 'Item_Enemy_*' -and -not $inPouch[$_.Name]) } | % {
    [pscustomobject]@{ id = $_.Name; name = (Clean $_.Value); group = if ($_.Name -like 'SpObj_*') { 3 } else { 4 } }
} | Sort-Object group, name, id | % { "$($_.id)`t$($_.name)`t$($_.group)`t`t`t" })
if (Test-Path "$ex\grabbable_objects.tsv") {
    $mobRows += @(Get-Content "$ex\grabbable_objects.tsv" -Encoding UTF8 | % { $id, $fus, $n = $_ -split "`t"; [pscustomobject]@{ id = $id; n = [int]$n } } |
        ? { $_.n -gt 0 -and -not $fuse.($_.id) } | % {
            $name = ($_.id -replace '^DgnObj_', '' -replace '^Small_', '') -creplace '([a-z])([A-Z])', '$1 $2' -replace '_', ' '
            [pscustomobject]@{ id = $_.id; name = $name }
        } | Sort-Object name | % { "$($_.id)`t$($_.name)`t5`t`t`t" })
}
Write-Table 'mobs.tsv' $mobRows

# Named places for the Travel page's "near ..." hints; shrines and lightroots themselves, cave interiors, wells and
# castle rooms are left out.
Write-Table 'places.tsv' (Get-Content "$ex\places.tsv" -Encoding UTF8 | % {
    $f = $_ -split "`t"
    if ($f[0] -match '^(Dungeon\d|CheckPoint\d|Cave_|Well|HyruleCastle_Room)') { return }
    $kind = if ($f[0] -match '^Tower\d+$') { 1 } else { 0 }
    "$(Clean $f[4])`t$(Num $f[1] 'F1')`t$(Num $f[2] 'F1')`t$(Num $f[3] 'F1')`t$kind"
})

# Travel points with their English names (LocationMsg/Location.msbt) and arrival points; a point taken from its anchor
# actor instead of a warp point is lifted 1 m.
$locNames = @{}
Get-Content "$ex\text_usen.tsv" -Encoding UTF8 | ? { $_ -like "LocationMsg/Location.msbt`t*" } | % { $f = $_ -split "`t"; $locNames[$f[1]] = $f[2] }
$kinds = @{ shrine = 0; tower = 1; lightroot = 2 }
Write-Table 'travel_points.tsv' (Get-Content "$ex\travel_points.tsv" | % {
    $f = $_ -split "`t"
    $lift = if ($f[5] -eq 'anchor') { 1.0 } else { 0.0 }
    $name = if ($locNames.ContainsKey($f[1])) { $locNames[$f[1]] } else { $f[1] }
    "$($kinds[$f[0]])`t$($f[1])`t$(Clean $name)`t$(Num $f[2] 'F2')`t$(Num ([double]$f[3] + $lift) 'F2')`t$(Num $f[4] 'F2')"
})
