# Builds the ready-made download: dist\TotK-Mod-Menu-<version>.zip, unzipped by users into their game folder.
#   Mod Menu\              totk_mod_menu.dll, VK_LAYER_TOTK_mod_menu.json, check_update.exe (no data: setup makes it)
#   TotK Save Editor\      the published app (no data either)
#   tools\                 the data extraction scripts setup.bat runs, plus libzstd.dll and astcenc (with licences)
#   setup.bat, Play with mod menu.bat, README.md, LICENSE, THIRD_PARTY_NOTICES.md
# Builds both programs first (needs the build tools in tools\third_party and the .NET 8 SDK). Then it checks that no
# file in the zip contains names taken from the game, and stops if one does.
# -Docs: the folder with README.md, LICENSE and THIRD_PARTY_NOTICES.md (default: the game folder, where they sit when
# the repository's files are copied in).
param([string]$Version = (Get-Date -Format 'yyyy.MM.dd'), [string]$Docs = '')
$ErrorActionPreference = 'Stop'
$game = Split-Path $PSScriptRoot
$tp = "$PSScriptRoot\third_party"
$stage = "$game\dist\TotK-Mod-Menu-$Version"
$zip = "$stage.zip"

Write-Host 'Building the mod menu...' -ForegroundColor Cyan
& "$PSScriptRoot\ModMenu\build.ps1" | Select-Object -Last 1
if (Test-Path "$game\Mod Menu\totk_mod_menu.next.dll") { throw 'The game is running (the DLL is in use): close it and run this again.' }
Write-Host 'Building the save editor...' -ForegroundColor Cyan
$editorOut = "$game\dist\editor-build"
if (Test-Path $editorOut) { Remove-Item $editorOut -Recurse -Force }
dotnet publish "$PSScriptRoot\SaveEditorApp\SaveEditorApp.csproj" -c Release -r win-x64 --self-contained false -p:DebugType=none -o $editorOut | Select-Object -Last 1
if ($LASTEXITCODE) { throw 'save editor build failed' }

Write-Host "Staging $stage..." -ForegroundColor Cyan
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
if (Test-Path $zip) { Remove-Item $zip -Force }
$dirs = 'Mod Menu', 'TotK Save Editor', 'tools', 'tools\SaveEditorApp', 'tools\astcenc', 'tools\licenses'
foreach ($d in $dirs) { New-Item -ItemType Directory -Force "$stage\$d" | Out-Null }
foreach ($f in 'totk_mod_menu.dll', 'VK_LAYER_TOTK_mod_menu.json', 'check_update.exe') { Copy-Item "$game\Mod Menu\$f" "$stage\Mod Menu\" }
if (Test-Path "$game\Mod Menu\lang") { Copy-Item "$game\Mod Menu\lang" "$stage\Mod Menu\" -Recurse -Force }
Copy-Item "$editorOut\*" "$stage\TotK Save Editor\" -Recurse
foreach ($f in 'prepare_data.ps1', 'dump.ps1', 'dump_text.ps1', 'build_catalog.ps1', 'build_fuse_parts.ps1', 'build_enemy_equipment.ps1',
               'build_grabbable_objects.ps1', 'build_shrine_positions.ps1', 'build_map_image.ps1', 'build_menu_data.ps1',
               'TotkText.cs', 'Byml.cs', 'MapTiles.cs') { Copy-Item "$PSScriptRoot\$f" "$stage\tools\" }
Copy-Item "$PSScriptRoot\SaveEditorApp\make_data.ps1" "$stage\tools\SaveEditorApp\"
# Bundled helpers, so users need nothing else installed: zstd (BSD) from Git for Windows, astcenc (Apache-2.0), SSE2
# build (runs on any x64 CPU).
$zstd = @($env:TOTK_ZSTD_DLL, "$env:ProgramFiles\Git\mingw64\bin\libzstd.dll") | ? { $_ -and (Test-Path $_) } | Select-Object -First 1
if (-not $zstd) { throw 'libzstd.dll not found (install Git for Windows or set TOTK_ZSTD_DLL)' }
Copy-Item $zstd "$stage\tools\libzstd.dll"
Copy-Item "$tp\astcenc\bin\astcenc-sse2.exe" "$stage\tools\astcenc\"
Copy-Item "$env:ProgramFiles\Git\mingw64\share\licenses\zstd\LICENSE" "$stage\tools\licenses\zstd-LICENSE.txt"
Copy-Item (Get-ChildItem "$tp\ghidra\*\licenses\Apache_License_2.0.txt" | Select-Object -First 1).FullName "$stage\tools\licenses\astcenc-LICENSE-Apache-2.0.txt"
Copy-Item (Get-ChildItem "$tp\imgui\imgui-*\LICENSE.txt" | Select-Object -First 1).FullName "$stage\tools\licenses\imgui-LICENSE.txt"
foreach ($f in 'setup.bat', 'Play with mod menu.bat') { Copy-Item "$game\$f" $stage }
if (-not $Docs) { $Docs = $game }
foreach ($f in 'README.md', 'LICENSE', 'THIRD_PARTY_NOTICES.md') {
    if (-not (Test-Path "$Docs\$f")) { throw "$f not found in $Docs (pass -Docs <folder with the README>)" }
    Copy-Item "$Docs\$f" $stage
}

# No game data in the download: none of these names (one per table setup generates) may appear in any file.
$probes = "Hot-Footed Frog", "Traveler's Claymore", "Stakijat Lightroot", "Aerocuda", "Mount Agaat", "Mushroom Skewer",
          "Frozen Bass", "Royal Claymore", "Lookout Landing Skyview", '"names":{'
$hits = foreach ($f in Get-ChildItem $stage -Recurse -File) {
    $text = [Text.Encoding]::GetEncoding(28591).GetString([IO.File]::ReadAllBytes($f.FullName))  # byte-for-byte
    foreach ($p in $probes) { if ($text.Contains($p)) { "$($f.FullName.Substring($stage.Length + 1)): '$p'" } }
}
if ($hits) { $hits; throw 'Game data found in the release files (listed above); not zipping.' }
foreach ($d in 'Mod Menu\data', 'extracted') { if (Test-Path "$stage\$d") { throw "$d must not be in the release" } }

# Zipped by hand: Windows PowerShell's Compress-Archive writes "tools\x" entry names (backslashes), which the zip
# format doesn't allow and some unzip tools turn into odd file names.
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
$za = [IO.Compression.ZipFile]::Open($zip, 'Create')
try {
    foreach ($f in Get-ChildItem $stage -Recurse -File) {
        $name = $f.FullName.Substring($stage.Length + 1).Replace('\', '/')
        [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($za, $f.FullName, $name, 'Optimal')
    }
} finally { $za.Dispose() }
Remove-Item $editorOut -Recurse -Force
$n = (Get-ChildItem $stage -Recurse -File).Count
"release: $zip ({0:N1} MB, $n files; no game data found)" -f ((Get-Item $zip).Length / 1MB)
