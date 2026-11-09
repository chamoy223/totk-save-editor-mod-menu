# Writes extracted\text_usen.tsv: every label of every US English MSBT (file, label, text).
$ErrorActionPreference = 'Stop'
$game = Split-Path $PSScriptRoot
Add-Type -Path "$PSScriptRoot\TotkText.cs"
[TotkText]::Init('C:\Program Files\Git\mingw64\bin\libzstd.dll')
$idx = [IO.File]::ReadAllText("$game\romfs\index.json")
function Get-RomfsFile($pattern) {
    $m = [regex]::Match($idx, '"path":\s*"(' + $pattern + ')",\s*"offset":\s*(\d+),\s*"size":\s*(\d+)')
    if (-not $m.Success) { throw "not in index: $pattern" }
    [TotkText]::ReadRomfs("$game\romfs\romfs.bin", [long]$m.Groups[2].Value, [int]$m.Groups[3].Value)
}
[TotkText]::LoadDicts((Get-RomfsFile 'Pack/ZsDic\.pack\.zs'))
$sarc = [TotkText]::Sarc([TotkText]::Zstd((Get-RomfsFile 'Mals/USen\.Product\.\d+\.sarc\.zs')))
$out = New-Object Collections.Generic.List[string]
foreach ($k in ($sarc.Keys | Sort-Object)) {
    if ($k -notlike '*.msbt') { continue }
    $msg = [TotkText]::Msbt($sarc[$k])
    foreach ($l in $msg.Keys) { $out.Add("$k`t$l`t$($msg[$l] -replace "[`r`n`t]", ' ')") }
}
[IO.File]::WriteAllLines("$game\extracted\text_usen.tsv", $out, [Text.UTF8Encoding]::new($false))
"labels: $($out.Count)"
