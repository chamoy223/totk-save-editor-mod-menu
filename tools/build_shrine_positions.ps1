# Builds, from the map files (Banc/MainField and Banc/MinusField, Static and Dynamic):
#   extracted\travel_points.tsv  kind, id, x, y, z, how: where fast travel puts Link for every shrine (DungeonNNN),
#                                Skyview Tower (TowerNN) and lightroot (CheckPointNNN)
#   extracted\places.tsv         id, x, y, z, name: every named place (LocationMarker / LocationArea actors)
# A travel point is a DgnObj_WarpPoint_* actor. Shrines: the nearest one (within 30 m) to an actor tagged
# Dynamic.DungeonIndexStr (the entrance); checked against Kyononis Shrine, -206.0 126.4 -451.9. Towers: the nearest one
# to the actor tagged Dynamic.TowerNo (FldObj_Cannon_A_01); Lookout Landing's is at -293.2 130.9 -137.2. Lightroots:
# the warp point is itself tagged Dynamic.CheckPointNo. With no warp point nearby, the tagged actor's position is used
# (how = "anchor"; the menu lifts those 1 m).
$ErrorActionPreference = 'Stop'
$game = Split-Path $PSScriptRoot
Add-Type -Path "$PSScriptRoot\TotkText.cs"; Add-Type -Path "$PSScriptRoot\Byml.cs"
[TotkText]::Init('C:\Program Files\Git\mingw64\bin\libzstd.dll')
$idx = [IO.File]::ReadAllText("$game\romfs\index.json")
function Get-RomfsFile($path) {
    $m = [regex]::Match($idx, '"path":\s*"(' + [regex]::Escape($path) + ')",\s*"offset":\s*(\d+),\s*"size":\s*(\d+)')
    if (-not $m.Success) { return $null }
    [TotkText]::ReadRomfs("$game\romfs\romfs.bin", [long]$m.Groups[2].Value, [int]$m.Groups[3].Value)
}
[TotkText]::LoadDicts((Get-RomfsFile 'Pack/ZsDic.pack.zs'))
$files = [regex]::Matches($idx, '"path":\s*"(Banc/(MainField|MinusField)/[^"]+_(Static|Dynamic)\.bcett\.byml\.zs)"') | % { $_.Groups[1].Value } | Sort-Object -Unique
$points = @{}  # id -> row
$places = @{}

function Nearest($actor, $warps) {
    $best = $null; $bestD = 30.0
    foreach ($w in $warps) {
        $dx = $w.Translate[0] - $actor.Translate[0]; $dy = $w.Translate[1] - $actor.Translate[1]; $dz = $w.Translate[2] - $actor.Translate[2]
        $d = [Math]::Sqrt($dx * $dx + $dy * $dy + $dz * $dz)
        if ($d -lt $bestD) { $bestD = $d; $best = $w }
    }
    $best
}
function Add($kind, $id, $p, $how) {
    if (-not $points.ContainsKey($id)) { $points[$id] = "{0}`t{1}`t{2:F2}`t{3:F2}`t{4:F2}`t{5}" -f $kind, $id, $p[0], $p[1], $p[2], $how }
}

foreach ($f in $files) {
    $data = Get-RomfsFile $f
    if (-not $data) { continue }
    $j = [Byml]::ToJson([TotkText]::Zstd($data)) | ConvertFrom-Json
    $actors = @($j.Actors | ? { $_.Translate })
    foreach ($m in ($actors | ? { ($_.Gyaml -eq 'LocationMarker' -or $_.Gyaml -eq 'LocationArea') -and $_.Dynamic.Location })) {
        $loc = $m.Dynamic.Location
        if (-not $places.ContainsKey($loc)) { $places[$loc] = "{0}`t{1:F1}`t{2:F1}`t{3:F1}" -f $loc, $m.Translate[0], $m.Translate[1], $m.Translate[2] }
    }
    $warps = @($actors | ? { $_.Gyaml -like 'DgnObj_WarpPoint*' })
    foreach ($a in ($actors | ? { $_.Dynamic.DungeonIndexStr })) {
        $w = Nearest $a $warps
        if ($w) { Add 'shrine' $a.Dynamic.DungeonIndexStr $w.Translate 'warp' } elseif (-not $points.ContainsKey($a.Dynamic.DungeonIndexStr)) { $points["?" + $a.Dynamic.DungeonIndexStr] = $a }
    }
    foreach ($a in ($actors | ? { $_.Dynamic.TowerNo })) {
        $w = Nearest $a $warps
        if ($w) { Add 'tower' $a.Dynamic.TowerNo $w.Translate 'warp' } elseif (-not $points.ContainsKey($a.Dynamic.TowerNo)) { $points["?" + $a.Dynamic.TowerNo] = $a }
    }
    foreach ($w in ($warps | ? { $_.Dynamic.CheckPointNo })) { Add 'lightroot' $w.Dynamic.CheckPointNo $w.Translate 'warp' }
}
# Anchors without a warp point anywhere nearby.
foreach ($k in @($points.Keys | ? { $_.StartsWith('?') })) {
    $a = $points[$k]; $points.Remove($k)
    $id = $k.Substring(1)
    $kind = if ($id -like 'Tower*') { 'tower' } else { 'shrine' }
    Add $kind $id $a.Translate 'anchor'
}
$rows = $points.Keys | Sort-Object | % { $points[$_] }
[IO.File]::WriteAllLines((Join-Path $game 'extracted\travel_points.tsv'), $rows)
foreach ($kind in 'shrine', 'tower', 'lightroot') {
    $r = @($rows | ? { $_.StartsWith("$kind`t") })
    "{0}: {1} ({2} without a warp point)" -f $kind, $r.Count, @($r | ? { $_.EndsWith("`tanchor") }).Count
}

# Named places with English names (LocationMsg/Location.msbt), for the menu's "near ..." hints and map labels.
$names = @{}
Get-Content (Join-Path $game 'extracted\text_usen.tsv') -Encoding UTF8 | ? { $_ -like "LocationMsg/Location.msbt`t*" } | % { $f = $_ -split "`t"; $names[$f[1]] = $f[2] }
$prow = $places.Keys | Sort-Object | ? { $names.ContainsKey($_) } | % { $places[$_] + "`t" + $names[$_] }
[IO.File]::WriteAllLines((Join-Path $game 'extracted\places.tsv'), $prow, [Text.UTF8Encoding]::new($false))
"files: $($files.Count), named places: $(@($prow).Count)"
