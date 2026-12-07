param([string]$Lang = $env:TOTK_GAME_LANG)
$ErrorActionPreference = 'Stop'
if (-not $Lang) { $Lang = 'USen' }
$scratch = Join-Path (Split-Path $PSScriptRoot) "extracted"   # outputs go here; TotkText.cs sits next to this script
$game = Split-Path $PSScriptRoot   # the game folder (tools\ sits inside it)
Add-Type -Path "$PSScriptRoot\TotkText.cs"
[TotkText]::Init('C:\Program Files\Git\mingw64\bin\libzstd.dll')

$idx = [IO.File]::ReadAllText("$game\romfs\index.json")
function Try-GetEntry($pattern) {
    $m = [regex]::Match($idx, '"path":\s*"(' + $pattern + ')",\s*"offset":\s*(\d+),\s*"size":\s*(\d+)')
    if (-not $m.Success) { return $null }
    [pscustomobject]@{ Path = $m.Groups[1].Value; Off = [long]$m.Groups[2].Value; Size = [int]$m.Groups[3].Value }
}
function Get-Entry($pattern) {
    $e = Try-GetEntry $pattern
    if (-not $e) { throw "not in index: $pattern" }
    $e
}
function Read-Entry($e) { [TotkText]::ReadRomfs("$game\romfs\romfs.bin", $e.Off, $e.Size) }

$dic = Get-Entry 'Pack/ZsDic\.pack\.zs'
[TotkText]::LoadDicts((Read-Entry $dic))

$usen = Try-GetEntry "Mals/$([regex]::Escape($Lang))\.Product\.\d+\.sarc\.zs"
if (-not $usen -and $Lang -ne 'USen') {
    Write-Host "Language pack '$Lang' not found in romfs; falling back to USen." -ForegroundColor Yellow
    $usen = Get-Entry 'Mals/USen\.Product\.\d+\.sarc\.zs'
} elseif (-not $usen) {
    $usen = Get-Entry 'Mals/USen\.Product\.\d+\.sarc\.zs'
}
"text archive: $($usen.Path)"
$sarc = [TotkText]::Sarc([TotkText]::Zstd((Read-Entry $usen)))
$out = New-Object Collections.Generic.List[string]
foreach ($k in ($sarc.Keys | Sort-Object)) {
    if ($k -notlike 'ActorMsg/*.msbt') { continue }
    $file = [IO.Path]::GetFileNameWithoutExtension($k)
    $msg = [TotkText]::Msbt($sarc[$k])
    foreach ($l in $msg.Keys) { $out.Add("$file`t$l`t$($msg[$l] -replace "[`r`n`t]", ' ')") }
}
[IO.File]::WriteAllLines("$scratch\actormsg.tsv", $out, [Text.UTF8Encoding]::new($false))
"actormsg lines: $($out.Count), msbt files: $(($sarc.Keys | ? { $_ -like 'ActorMsg/*' }).Count)"

$pai = Get-Entry 'RSDB/PouchActorInfo\.Product\.\d+\.rstbl\.byml\.zs'
[IO.File]::WriteAllBytes("$scratch\PouchActorInfo.byml", [TotkText]::Zstd((Read-Entry $pai)))
"pouch info: $($pai.Path)"

# The same table as JSON (PouchActorInfo.json: build.ps1 and the save editor's make_data.ps1 read it).
Add-Type -Path "$PSScriptRoot\Byml.cs"
[IO.File]::WriteAllText("$scratch\PouchActorInfo.json", [Byml]::ToJson([IO.File]::ReadAllBytes("$scratch\PouchActorInfo.byml")))

# English item names (item_names.tsv, "id <tab> name", sorted by id): ActorMsg/PouchContent.msbt <id>_Name labels,
# plus ActorMsg/Attachment.msbt <id>_Name for parts that are only ever fused (1,434 ids in 1.4.3).
$pouch = @{}; $attach = @{}
foreach ($line in $out) {
    $p = $line -split "`t", 3
    if ($p[1] -notlike '*_Name') { continue }
    $id = $p[1].Substring(0, $p[1].Length - 5)
    if ($p[0] -eq 'PouchContent') { $pouch[$id] = $p[2] } elseif ($p[0] -eq 'Attachment') { $attach[$id] = $p[2] }
}
foreach ($k in $attach.Keys) { if (-not $pouch.ContainsKey($k)) { $pouch[$k] = $attach[$k] } }
$ids = [string[]]$pouch.Keys
[Array]::Sort($ids, [StringComparer]::Ordinal)
[IO.File]::WriteAllText("$scratch\item_names.tsv", (($ids | % { "$_`t$($pouch[$_])" }) -join "`n") + "`n", [Text.UTF8Encoding]::new($false))
"item names: $($ids.Count)"

# Which gear can roll bonuses and their ranges (SharpInfo.json, for the save editor's bonus picker).
$sharp = Get-Entry 'GameParameter/SharpInfo/Default\.game__weapon__SharpInfoTable\.bgyml'
[IO.File]::WriteAllText("$scratch\SharpInfo.json", [Byml]::ToJson((Read-Entry $sharp)))
"bonus table: $($sharp.Path)"
