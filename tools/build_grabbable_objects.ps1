# Builds extracted\grabbable_objects.tsv: shrine/dungeon objects (DgnObj_*) that Ultrahand can grab, as
# "actor <tab> fusable (1/0) <tab> times placed in shrines". An actor counts as grabbable when its pack has a dynamic
# rigid body (Phive "...Dynamic...") and an Ultrahand target sensor (a Phive sensor param whose name ends in "_Tgt"):
# e.g. DgnObj_Zonau_Fan_A_01 and DgnObj_Float_A_01 have both, while the fixed shrine propeller
# DgnObj_Small_PropellerAndWind_A_02 is kinematic. Placement counts come from the shrine maps (Banc/SmallDungeon).
$ErrorActionPreference = 'Stop'
$game = Split-Path $PSScriptRoot
Add-Type -Path "$PSScriptRoot\TotkText.cs"; Add-Type -Path "$PSScriptRoot\Byml.cs"
[TotkText]::Init('C:\Program Files\Git\mingw64\bin\libzstd.dll')
$idx = [IO.File]::ReadAllText("$game\romfs\index.json")
$entries = @{}
foreach ($m in [regex]::Matches($idx, '"path":\s*"([^"]+)",\s*"offset":\s*(\d+),\s*"size":\s*(\d+)')) { $entries[$m.Groups[1].Value] = $m }
function Get-RomfsFile($path) {
    $m = $entries[$path]
    if (-not $m) { return $null }
    [TotkText]::ReadRomfs("$game\romfs\romfs.bin", [long]$m.Groups[2].Value, [int]$m.Groups[3].Value)
}
[TotkText]::LoadDicts((Get-RomfsFile 'Pack/ZsDic.pack.zs'))

# How often each actor is placed in shrines.
$placed = @{}
foreach ($f in ($entries.Keys | ? { $_ -like 'Banc/SmallDungeon/*.bcett.byml.zs' })) {
    $j = [Byml]::ToJson([TotkText]::Zstd((Get-RomfsFile $f))) | ConvertFrom-Json
    foreach ($a in @($j.Actors)) { if ($a.Gyaml) { $placed[$a.Gyaml] = 1 + [int]$placed[$a.Gyaml] } }
}
$rows = foreach ($p in ($entries.Keys | ? { $_ -match '^Pack/Actor/(DgnObj_[^/]+)\.pack\.zs$' } | Sort-Object)) {
    $id = $p -replace '^Pack/Actor/', '' -replace '\.pack\.zs$', ''
    $files = [TotkText]::Sarc([TotkText]::Zstd((Get-RomfsFile $p))).Keys
    $dynamic = @($files | ? { $_ -like 'Phive/*' -and $_ -match 'Dynamic' }).Count -gt 0
    $target = @($files | ? { $_ -like 'Phive/*Sensor*' -and $_ -match '_Tgt\.' }).Count -gt 0
    if ($dynamic -and $target) {
        $fusable = if (@($files | ? { $_ -like 'Component/AttachmentParam/*' }).Count) { 1 } else { 0 }
        "{0}`t{1}`t{2}" -f $id, $fusable, [int]$placed[$id]
    }
}
[IO.File]::WriteAllLines("$game\extracted\grabbable_objects.tsv", [string[]]$rows, [Text.UTF8Encoding]::new($false))
"{0} grabbable DgnObj actors ({1} placed in shrines)" -f $rows.Count, @($rows | ? { ($_ -split "`t")[2] -ne '0' }).Count
