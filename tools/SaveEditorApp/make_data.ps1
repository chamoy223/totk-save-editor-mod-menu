# Writes "Mod Menu\data\save_editor.json" (the save editor reads it at start-up; nothing from the game is compiled into
# the app) from the files the extraction scripts put in extracted\. Run by tools\prepare_data.ps1 / setup.bat:
#   names      item_names.tsv            (tools\dump.ps1; PouchContent names, Attachment names as fallback)
#   catalog    pouch_catalog.json        (tools\build_catalog.ps1)
#   sharp      SharpInfo.json            (GameParameter/SharpInfo: which gear can roll which bonus)
#   fuseParts  fuse_parts.json           (tools\build_fuse_parts.ps1)
#   fuseMax    PouchActorInfo.json       (MaxRecordExtraLife per weapon)
$ErrorActionPreference = 'Stop'
$ex = Join-Path $PSScriptRoot '..\..\extracted'
function Read-Json($f) { [IO.File]::ReadAllText((Join-Path $ex $f)) }
function Quote($s) { '"' + ($s -replace '\\', '\\' -replace '"', '\"') + '"' }

$names = [ordered]@{}
foreach ($line in [IO.File]::ReadAllLines((Join-Path $ex 'item_names.tsv'))) { $f = $line.Split("`t"); if ($f.Count -ge 2) { $names[$f[0]] = $f[1] } }
$namesJson = '{' + (($names.Keys | % { (Quote $_) + ':' + (Quote $names[$_]) }) -join ',') + '}'

$sharp = Read-Json 'SharpInfo.json' | ConvertFrom-Json
function Ids($rows) { '[' + (($rows | % { Quote $_.ActorName }) -join ',') + ']' }
$sharpJson = '{"Weapon":' + (Ids $sharp.SharpInfoList) + ',"Bow":' + (Ids $sharp.SharpInfoBowList) + ',"Shield":' + (Ids $sharp.SharpInfoShieldList) +
    ',"NoLongThrow":' + (Ids ($sharp.SharpInfoList | ? { -not $_.LongThrow })) + ',"FiveWay":' + (Ids ($sharp.SharpInfoBowList | ? { $_.FiveWay })) + '}'

$pai = Read-Json 'PouchActorInfo.json' | ConvertFrom-Json
$fuseMax = '{' + ((($pai | ? { $_.MaxRecordExtraLife -ne $null -and $_.PouchCategory -eq 'Weapon' }) | Sort-Object __RowId | % { (Quote $_.__RowId) + ':' + $_.MaxRecordExtraLife }) -join ',') + '}'

$json = '{"names":' + $namesJson + ',"catalog":' + (Read-Json 'pouch_catalog.json') + ',"sharp":' + $sharpJson +
        ',"fuseParts":' + (Read-Json 'fuse_parts.json') + ',"fuseMax":' + $fuseMax + '}'
$null = $json | ConvertFrom-Json  # validate
$outDir = Join-Path $PSScriptRoot '..\..\Mod Menu\data'
New-Item -ItemType Directory -Force $outDir | Out-Null
[IO.File]::WriteAllText((Join-Path $outDir 'save_editor.json'), $json, [Text.UTF8Encoding]::new($false))
"  save_editor.json: $($json.Length) bytes"
