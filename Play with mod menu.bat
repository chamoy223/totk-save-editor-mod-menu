@echo off
rem Starts the game with the mod menu overlay (Mod Menu\VK_LAYER_TOTK_mod_menu.json). Press Insert in-game to open it.
cd /d "%~dp0"
rem A mod menu build made while the game was running waits as totk_mod_menu.next.dll.
if exist "Mod Menu\totk_mod_menu.next.dll" move /y "Mod Menu\totk_mod_menu.next.dll" "Mod Menu\totk_mod_menu.dll" >nul
set "VK_ADD_LAYER_PATH=%~dp0Mod Menu"
rem Vulkan loaders older than 1.3.234 (late 2022, old GPU drivers) only read VK_LAYER_PATH.
set "VK_LAYER_PATH=%~dp0Mod Menu"
set "VK_INSTANCE_LAYERS=VK_LAYER_TOTK_mod_menu"
set "VK_LOADER_LAYERS_ENABLE=VK_LAYER_TOTK_mod_menu"
start "" "%~dp0totk.exe"
