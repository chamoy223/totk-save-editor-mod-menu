# Builds the mod menu Vulkan layer into "totk\Mod Menu\" (totk_mod_menu.dll + VK_LAYER_TOTK_mod_menu.json) with the
# portable llvm-mingw compiler in tools\third_party. The game loads it when started by "Play with mod menu" in the app.
$ErrorActionPreference = 'Stop'
$tp = Join-Path $PSScriptRoot '..\third_party'
$cxx = (Get-ChildItem "$tp\llvm-mingw\*\bin\clang++.exe" | Select -First 1).FullName
$imgui = (Get-ChildItem "$tp\imgui\imgui-*" -Directory | Select -First 1).FullName
$vk = (Get-ChildItem "$tp\vulkan-headers\Vulkan-Headers-*" -Directory | Select -First 1).FullName
$out = Join-Path $PSScriptRoot '..\..\Mod Menu'
New-Item -ItemType Directory -Force $out | Out-Null
$src = @("$PSScriptRoot\layer.cpp", "$PSScriptRoot\menu.cpp", "$PSScriptRoot\i18n.cpp", "$PSScriptRoot\gamedata.cpp", "$PSScriptRoot\input.cpp", "$PSScriptRoot\gamecall.cpp",
         "$imgui\imgui.cpp", "$imgui\imgui_draw.cpp", "$imgui\imgui_tables.cpp", "$imgui\imgui_widgets.cpp",
         "$imgui\backends\imgui_impl_vulkan.cpp", "$imgui\backends\imgui_impl_win32.cpp")
# While the game runs, its copy of the DLL is locked: build next to it, and the launcher swaps it in at the next start.
$dll = "$out\totk_mod_menu.dll"
$locked = $false
if (Test-Path $dll) { try { [IO.File]::Open($dll, 'Open', 'ReadWrite', 'None').Close() } catch { $locked = $true } }
$target = if ($locked) { "$out\totk_mod_menu.next.dll" } else { $dll }
# A direct build supersedes any pending .next.dll (the launcher would otherwise swap that older build back in).
if (-not $locked) { Remove-Item "$out\totk_mod_menu.next.dll" -ErrorAction SilentlyContinue }
$args = @('-std=c++20', '-O2', '-shared', '-static', '-s', '-municode',
          '-DVK_NO_PROTOTYPES', '-DIMGUI_IMPL_VULKAN_NO_PROTOTYPES', '-DVK_USE_PLATFORM_WIN32_KHR', '-DWIN32_LEAN_AND_MEAN', '-DNOMINMAX', '-DIMGUI_IMPL_WIN32_DISABLE_GAMEPAD',
          "-I$imgui", "-I$imgui\backends", "-I$vk\include",
          '-o', $target) + $src + @('-limm32', '-ldwmapi', '-lgdi32', '-luser32')
# The item / gear / monster / place tables aren't compiled in: tools\build_menu_data.ps1 (run by prepare_data.ps1 or
# setup.bat) writes them to "Mod Menu\data\" from your own game files, and the menu reads them at start-up.
$ErrorActionPreference = 'Continue'  # compiler warnings go to stderr
& $cxx @args 2>&1 | % { "$_" }
$ErrorActionPreference = 'Stop'
if ($LASTEXITCODE) { throw "build failed" }
# check_update.exe: checks a new totk.exe (after a port update) for what the menu needs, without starting the game.
$ErrorActionPreference = 'Continue'
& $cxx -std=c++20 -O2 -static -s -municode -DWIN32_LEAN_AND_MEAN -DNOMINMAX -o "$out\check_update.exe" "$PSScriptRoot\check_update.cpp" "$PSScriptRoot\gamecall.cpp" 2>&1 | % { "$_" }
$ErrorActionPreference = 'Stop'
if ($LASTEXITCODE) { throw "check_update build failed" }
$manifest = @'
{
  "file_format_version": "1.2.0",
  "layer": {
    "name": "VK_LAYER_TOTK_mod_menu",
    "type": "GLOBAL",
    "library_path": ".\\totk_mod_menu.dll",
    "api_version": "1.4.363",
    "implementation_version": "1",
    "description": "TotK mod menu overlay",
    "functions": { "vkNegotiateLoaderLayerInterfaceVersion": "vkNegotiateLoaderLayerInterfaceVersion" }
  }
}
'@
[IO.File]::WriteAllText("$out\VK_LAYER_TOTK_mod_menu.json", $manifest, [Text.UTF8Encoding]::new($false))
if (Test-Path "$PSScriptRoot\lang") {
    New-Item -ItemType Directory -Force "$out\lang" | Out-Null
    Copy-Item "$PSScriptRoot\lang\*.ini" "$out\lang\" -Force
}
if ($locked) { "built: $target (the game is using the current DLL; it's swapped in at the next 'Play with mod menu')" }
else { "built: $target" }
