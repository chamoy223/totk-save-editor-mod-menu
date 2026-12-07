# Writes extracted\text_usen.tsv: every label of every MSBT in the selected game language (file, label, text).
param([string]$Lang = $env:TOTK_GAME_LANG)
$ErrorActionPreference = 'Stop'
if (-not $Lang) { $Lang = 'USen' }
$game = Split-Path $PSScriptRoot
Add-Type -Path "$PSScriptRoot\TotkText.cs"
[TotkText]::Init('C:\Program Files\Git\mingw64\bin\libzstd.dll')
$idx = [IO.File]::ReadAllText("$game\romfs\index.json")
function Try-RomfsFile($pattern) {
    $m = [regex]::Match($idx, '"path":\s*"(' + $pattern + ')",\s*"offset":\s*(\d+),\s*"size":\s*(\d+)')
    if (-not $m.Success) { return $null }
    [TotkText]::ReadRomfs("$game\romfs\romfs.bin", [long]$m.Groups[2].Value, [int]$m.Groups[3].Value)
}
function Get-RomfsFile($pattern) {
    $b = Try-RomfsFile $pattern
    if (-not $b) { throw "not in index: $pattern" }
    $b
}
[TotkText]::LoadDicts((Get-RomfsFile 'Pack/ZsDic\.pack\.zs'))
$sarcBytes = Try-RomfsFile "Mals/$([regex]::Escape($Lang))\.Product\.\d+\.sarc\.zs"
if (-not $sarcBytes -and $Lang -ne 'USen') {
    Write-Host "Language pack '$Lang' not found in romfs; falling back to USen." -ForegroundColor Yellow
    $sarcBytes = Get-RomfsFile 'Mals/USen\.Product\.\d+\.sarc\.zs'
} elseif (-not $sarcBytes) {
    $sarcBytes = Get-RomfsFile 'Mals/USen\.Product\.\d+\.sarc\.zs'
}
$sarc = [TotkText]::Sarc([TotkText]::Zstd($sarcBytes))
$out = New-Object Collections.Generic.List[string]
foreach ($k in ($sarc.Keys | Sort-Object)) {
    if ($k -notlike '*.msbt') { continue }
    $msg = [TotkText]::Msbt($sarc[$k])
    foreach ($l in $msg.Keys) { $out.Add("$k`t$l`t$($msg[$l] -replace "[`r`n`t]", ' ')") }
}
[IO.File]::WriteAllLines("$game\extracted\text_usen.tsv", $out, [Text.UTF8Encoding]::new($false))
"labels: $($out.Count)"
