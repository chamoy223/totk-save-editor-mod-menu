# Builds extracted\fuse_parts.json: actors that can be fused, as {id: display name}.
# Candidates are the actors with an <id>_Adjective label in ActorMsg/Attachment.msbt (the word the game puts in front of a
# fused weapon's name), all materials, and a few world objects; kept only if their actor pack has a Component/AttachmentParam file.
# Run tools\dump_text.ps1 and tools\build_catalog.ps1 first.
$ErrorActionPreference = 'Stop'
$game = Split-Path $PSScriptRoot
$out = Join-Path $game 'extracted'
Add-Type -Path "$PSScriptRoot\TotkText.cs"
[TotkText]::Init('C:\Program Files\Git\mingw64\bin\libzstd.dll')
$idx = [IO.File]::ReadAllText("$game\romfs\index.json")
function Get-RomfsFile($pattern) {
    $m = [regex]::Match($idx, '"path":\s*"(' + $pattern + ')",\s*"offset":\s*(\d+),\s*"size":\s*(\d+)')
    if (-not $m.Success) { return $null }
    [TotkText]::ReadRomfs("$game\romfs\romfs.bin", [long]$m.Groups[2].Value, [int]$m.Groups[3].Value)
}
[TotkText]::LoadDicts((Get-RomfsFile 'Pack/ZsDic\.pack\.zs'))

$adj = @{}; $name = @{}; $pouch = @{}
foreach ($line in [IO.File]::ReadAllLines("$out\text_usen.tsv")) {
    $f = $line.Split("`t")
    if ($f[0] -eq 'ActorMsg/Attachment.msbt') {
        if ($f[1] -match '^(.+)_Adjective$') { $adj[$Matches[1]] = $f[2] }
        elseif ($f[1] -match '^(.+)_Name$') { $name[$Matches[1]] = $f[2] }
    } elseif ($f[0] -eq 'ActorMsg/PouchContent.msbt' -and $f[1] -match '^(.+)_Name$') { $pouch[$Matches[1]] = $f[2] }
}
# Parts that use a shared CommonName (no Adjective of their own): every material, plus world objects seen fused in real saves.
$seen = @{ 'AsbObj_RockParts_C_S_01' = 'Rock'; 'AsbObj_SharpRock_A_S_01' = 'Sharp Rock'; 'DgnObj_Train_A_01' = 'Mine Cart' }
$cat = [IO.File]::ReadAllText("$out\pouch_catalog.json")
$mats = [regex]::Matches([regex]::Match($cat, '"Material":\{([^}]*)\}').Groups[1].Value, '"([^"]+)"') | % { $_.Groups[1].Value }
$res = [ordered]@{}; $skipped = @()
foreach ($id in (@($adj.Keys) + $mats + @($seen.Keys) | Sort-Object -Unique)) {
    $pack = Get-RomfsFile "Pack/Actor/$([regex]::Escape($id))\.pack\.zs"
    if (-not $pack) { $skipped += "$id (no pack)"; continue }
    $sarc = [TotkText]::Sarc([TotkText]::Zstd($pack))
    if (-not ($sarc.Keys | ? { $_ -like 'Component/AttachmentParam/*' })) { $skipped += "$id (no AttachmentParam)"; continue }
    $label = if ($pouch[$id]) { $pouch[$id] } elseif ($name[$id]) { $name[$id] } elseif ($adj[$id]) { $adj[$id] -replace '-', ' ' } else { $seen[$id] }
    $res[$id] = $label
}
$json = '{' + (($res.Keys | % { '"{0}":"{1}"' -f $_, ($res[$_] -replace '\\', '\\' -replace '"', '\"') }) -join ',') + '}'
[IO.File]::WriteAllText("$out\fuse_parts.json", $json, [Text.UTF8Encoding]::new($false))
"fusable: $($res.Count); skipped: $($skipped.Count)"
if ($skipped.Count) { $skipped -join ', ' }
