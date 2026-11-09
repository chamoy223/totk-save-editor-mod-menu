# Builds extracted\enemy_equipment.tsv: for each enemy actor, the gear it is most often placed with in the map files
# (Banc/MainField and Banc/MinusField, Static and Dynamic), as "enemy <tab> slot <tab> item <tab> times seen", where
# slot is a Dynamic parameter name (EquipmentUser_Weapon, _Bow, _Shield). The mod menu's spawner passes the top item
# per slot, since a spawned enemy only gets the gear its placement parameters name.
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
$slots = 'EquipmentUser_Weapon', 'EquipmentUser_Bow', 'EquipmentUser_Shield'
$counts = @{}  # "enemy`tslot`titem" -> n
foreach ($f in $files) {
    $data = Get-RomfsFile $f
    if (-not $data) { continue }
    $j = [Byml]::ToJson([TotkText]::Zstd($data)) | ConvertFrom-Json
    foreach ($a in @($j.Actors | ? { $_.Gyaml -like 'Enemy_*' -and $_.Dynamic })) {
        foreach ($s in $slots) {
            $item = $a.Dynamic.$s
            if ($item) { $k = "$($a.Gyaml)`t$s`t$item"; $counts[$k] = 1 + [int]$counts[$k] }
        }
    }
}
$rows = $counts.GetEnumerator() | % { $e, $s, $i = $_.Key -split "`t"; [pscustomobject]@{ enemy = $e; slot = $s; item = $i; n = $_.Value } } |
    Sort-Object enemy, slot, @{ e = 'n'; Descending = $true }
$out = $rows | % { "{0}`t{1}`t{2}`t{3}" -f $_.enemy, $_.slot, $_.item, $_.n }
[IO.File]::WriteAllLines("$game\extracted\enemy_equipment.tsv", [string[]]$out, [Text.UTF8Encoding]::new($false))
"{0} files, {1} (enemy, slot, item) rows, {2} enemies" -f $files.Count, $out.Count, ($rows.enemy | Sort-Object -Unique).Count
