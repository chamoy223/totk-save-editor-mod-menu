# Builds extracted\pouch_catalog.json: the items the save editor may add, per pouch.
# An item is listed only when RSDB/PouchActorInfo puts it in that pouch AND it has an English
# inventory name (bundles, NPC-owned copies and world-only actors have none).
# Gear also gets its MaxLife (full durability) from its actor pack's LifeParameters.
# Run tools\dump.ps1 first (it writes extracted\actormsg.tsv and extracted\PouchActorInfo.byml).
$ErrorActionPreference = 'Stop'
$game = Split-Path $PSScriptRoot
$out = Join-Path $game 'extracted'
Add-Type -Path "$PSScriptRoot\TotkText.cs"; Add-Type -Path "$PSScriptRoot\Byml.cs"
[TotkText]::Init('C:\Program Files\Git\mingw64\bin\libzstd.dll')

$idx = [IO.File]::ReadAllText("$game\romfs\index.json")
function Get-RomfsFile($pattern) {
    $m = [regex]::Match($idx, '"path":\s*"(' + $pattern + ')",\s*"offset":\s*(\d+),\s*"size":\s*(\d+)')
    if (-not $m.Success) { return $null }
    [TotkText]::ReadRomfs("$game\romfs\romfs.bin", [long]$m.Groups[2].Value, [int]$m.Groups[3].Value)
}
[TotkText]::LoadDicts((Get-RomfsFile 'Pack/ZsDic\.pack\.zs'))

$names = @{}
foreach ($line in [IO.File]::ReadAllLines("$out\actormsg.tsv")) {
    $f = $line.Split("`t")
    if ($f[0] -eq 'PouchContent' -and $f[1] -match '^(.+)_Name$') { $names[$Matches[1]] = $f[2] }
}
$rows = [Byml]::ToJson([IO.File]::ReadAllBytes("$out\PouchActorInfo.byml")) | ConvertFrom-Json

$stack = 'Material', 'SpecialParts'
# Story items: adding these by hand can break quest state.
$exclude = 'Weapon_Sword_070', 'Weapon_Sword_070_Broken'
$gear = 'Weapon', 'Bow', 'Shield'
$cat = [ordered]@{}
foreach ($c in $stack + $gear + 'Armor') { $cat[$c] = [ordered]@{} }
$skipped = New-Object Collections.Generic.List[string]
foreach ($r in ($rows | Sort-Object __RowId)) {
    $c = $r.PouchCategory; $id = $r.__RowId
    if (-not $c -or -not $cat.Contains($c) -or -not $names[$id] -or $exclude -contains $id) { continue }
    if ($gear -contains $c) {
        $pack = Get-RomfsFile "Pack/Actor/$id\.pack\.zs"
        if (-not $pack) { $skipped.Add("$id (no actor pack)"); continue }
        $sarc = [TotkText]::Sarc([TotkText]::Zstd($pack))
        $life = $null
        foreach ($k in $sarc.Keys) {
            if ($k -like 'Life/LifeParameters/*') {
                $m = [regex]::Match([Byml]::ToJson($sarc[$k]), '"MaxLife":(-?\d+)')
                if ($m.Success) { $life = [int]$m.Groups[1].Value }
            }
        }
        if ($life -eq $null -or $life -le 0) { $skipped.Add("$id (no MaxLife)"); continue }
        $cat[$c][$id] = $life
    } else {
        $cat[$c][$id] = 1
    }
}
$json = ($cat.Keys | % { $c = $_; "`"$c`":{" + (($cat[$c].Keys | % { "`"$_`":$($cat[$c][$_])" }) -join ',') + '}' }) -join ",`n"
[IO.File]::WriteAllText("$out\pouch_catalog.json", "{`n$json`n}", [Text.UTF8Encoding]::new($false))
foreach ($c in $cat.Keys) { "{0,-13} {1}" -f $c, $cat[$c].Count }
if ($skipped.Count) { "skipped: " + ($skipped -join ', ') }
