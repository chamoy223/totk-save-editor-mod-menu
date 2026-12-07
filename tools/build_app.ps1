# Builds "TotK Save Editor\TotK Save Editor.exe" (the desktop app) from tools\SaveEditorApp, plus a shortcut next to
# the game. Nothing from the game is compiled in: the app reads "Mod Menu\data\save_editor.json" at start-up (written
# by setup.bat / tools\prepare_data.ps1). Needs the .NET 8 SDK.
$ErrorActionPreference = 'Stop'
$game = Split-Path $PSScriptRoot
$out = "$game\TotK Save Editor"
if (Test-Path $out) { Remove-Item "$out\*" -Recurse -Force }
dotnet publish "$PSScriptRoot\SaveEditorApp\SaveEditorApp.csproj" -c Release -r win-x64 --self-contained false -p:DebugType=none -o $out
if ($LASTEXITCODE) { throw "build failed" }
$langSrc = "$PSScriptRoot\ModMenu\lang"
if (Test-Path $langSrc) {
    New-Item -ItemType Directory -Force "$game\Mod Menu\lang" | Out-Null
    Copy-Item "$langSrc\*.ini" "$game\Mod Menu\lang\" -Force
}
$sh = (New-Object -ComObject WScript.Shell).CreateShortcut("$game\TotK Save Editor.lnk")
$sh.TargetPath = "$out\TotK Save Editor.exe"; $sh.WorkingDirectory = $out; $sh.Save()
"built: $out\TotK Save Editor.exe"
