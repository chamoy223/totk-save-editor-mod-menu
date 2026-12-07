# Extracts everything the mod menu and the save editor need out of YOUR copy of the game (romfs\romfs.bin +
# romfs\index.json in the game folder). Nothing taken from the game ships with this project: item / gear / monster /
# place names, map positions and the map pictures are all made here, on your PC. setup.bat runs this.
#
# Writes extracted\ (intermediate files), "Mod Menu\data\" (the tables the mod menu and the save editor read) and
# "Mod Menu\map_*.bin" (Travel page map backgrounds; skipped with -SkipMaps or when astcenc isn't found).
# Read-only on the game's files. Takes a few minutes.
# zstd: tools\libzstd.dll (bundled in the release), else TOTK_ZSTD_DLL, else Git for Windows' copy.
# astcenc: tools\astcenc\ (bundled in the release), else tools\third_party\astcenc\bin\.
param([switch]$SkipMaps, [string]$Lang = '')
$ErrorActionPreference = 'Stop'
$game = Split-Path $PSScriptRoot

if (-not $Lang) { $Lang = $env:TOTK_GAME_LANG }
if (-not $Lang) {
    $settings = "$game\Mod Menu\settings.ini"
    if (Test-Path $settings) {
        $m = [regex]::Match((Get-Content $settings -Raw -Encoding UTF8), '(?m)^lang=([^\r\n]+)')
        if ($m.Success) {
            $uiLang = $m.Groups[1].Value.Trim()
            foreach ($dir in "$game\Mod Menu\lang", "$PSScriptRoot\ModMenu\lang") {
                $ini = Join-Path $dir "$uiLang.ini"
                if (Test-Path $ini) {
                    $gm = [regex]::Match((Get-Content $ini -Raw -Encoding UTF8), '(?m)^_game_lang=([^\r\n]+)')
                    if ($gm.Success) { $Lang = $gm.Groups[1].Value.Trim(); break }
                }
            }
        }
    }
}
if (-not $Lang) { $Lang = 'USen' }
$env:TOTK_GAME_LANG = $Lang
Write-Host "Game text language: $Lang" -ForegroundColor Cyan
if (-not (Test-Path "$game\romfs\romfs.bin") -or -not (Test-Path "$game\romfs\index.json")) {
    throw "romfs\romfs.bin and romfs\index.json weren't found in $game. Put this project's files in the game folder (the one with totk.exe)."
}
New-Item -ItemType Directory -Force "$game\extracted" | Out-Null
if (Test-Path "$PSScriptRoot\libzstd.dll") { $env:TOTK_ZSTD_DLL = "$PSScriptRoot\libzstd.dll" }  # the steps' TotkText.Init falls back to it

# Order matters: later steps read what earlier ones wrote.
$steps = @(
    @{ script = 'dump.ps1';                    what = 'item names, pouch table, bonus table' },
    @{ script = 'dump_text.ps1';               what = "all game text ($Lang)" },
    @{ script = 'build_catalog.ps1';           what = 'addable items per pouch, gear durability' },
    @{ script = 'build_fuse_parts.ps1';        what = 'fusable parts' },
    @{ script = 'build_enemy_equipment.ps1';   what = "monsters' usual gear" },
    @{ script = 'build_grabbable_objects.ps1'; what = 'shrine objects Ultrahand can grab' },
    @{ script = 'build_shrine_positions.ps1';  what = 'shrines, towers, lightroots, named places' },
    @{ script = 'build_menu_data.ps1';         what = "the mod menu's tables (Mod Menu\data)" },
    @{ script = 'SaveEditorApp\make_data.ps1'; what = "the save editor's data (Mod Menu\data\save_editor.json)" }
)
# Each step runs in its own PowerShell: the scripts compile helper types (TotkText, Byml, MapTiles) that one session
# can't load twice in different combinations.
function Run-Step($script) {
    & powershell -NoProfile -ExecutionPolicy Bypass -File "$PSScriptRoot\$script"
    if ($LASTEXITCODE) { throw "$script failed (exit code $LASTEXITCODE); see the messages above" }
}
$total = $steps.Count + 1
$i = 0
foreach ($s in $steps) {
    $i++
    Write-Host ("[{0}/{1}] {2}" -f $i, $total, $s.what) -ForegroundColor Cyan
    Run-Step $s.script
}

Write-Host ("[{0}/{0}] map backgrounds" -f $total) -ForegroundColor Cyan
$astcenc = @("$PSScriptRoot\astcenc\astcenc-sse2.exe", "$PSScriptRoot\third_party\astcenc\bin\astcenc-avx2.exe",
             "$PSScriptRoot\third_party\astcenc\bin\astcenc-sse2.exe") | ? { Test-Path $_ } | Select-Object -First 1
if ($SkipMaps) { Write-Host '  skipped (-SkipMaps): the Travel map shows without a background' -ForegroundColor Yellow }
elseif (-not $astcenc) { Write-Host '  skipped: astcenc not found (see README); the Travel map shows without a background' -ForegroundColor Yellow }
else { $env:TOTK_ASTCENC = $astcenc; Run-Step 'build_map_image.ps1' }

# A shortcut to the save editor next to the game (the release ships the app in "TotK Save Editor\").
$editor = "$game\TotK Save Editor\TotK Save Editor.exe"
if (Test-Path $editor) {
    $sh = (New-Object -ComObject WScript.Shell).CreateShortcut("$game\TotK Save Editor.lnk")
    $sh.TargetPath = $editor; $sh.WorkingDirectory = Split-Path $editor; $sh.Save()
}
Write-Host 'Done.' -ForegroundColor Green
