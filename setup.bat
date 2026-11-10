@echo off
rem One-time setup for the TotK mod menu and save editor: reads the item, monster and map data they need out of your
rem own copy of the game (romfs) into "Mod Menu\data" and the map pictures, then makes a shortcut for the save editor.
rem Run it again after a game update. It only reads the game's files.
cd /d "%~dp0"
title TotK mod menu setup
if not exist "totk.exe" (
    echo These files must be in the game folder: the one with totk.exe, romfs and profile.
    echo Copy everything from the download into that folder, then run setup.bat again.
    pause
    exit /b 1
)
if not exist "Mod Menu\totk_mod_menu.dll" (
    echo "Mod Menu\totk_mod_menu.dll" is missing. This is probably GitHub's "Source code" download, which has no
    echo programs in it. On the Releases page, download TotK-Mod-Menu-^<version^>.zip from the Assets list instead,
    echo unzip it into this folder and run setup.bat again.
    pause
    exit /b 1
)
echo Reading the game data. This takes a few minutes...
echo.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\prepare_data.ps1" %*
if errorlevel 1 (
    echo.
    echo Setup failed: see the message above.
    pause
    exit /b 1
)
echo.
echo All set.
echo   Play with the mod menu: double-click "Play with mod menu.bat"
echo   (in game: hold the left stick in, or press Insert, to open the menu)
echo   Save editor: "TotK Save Editor" shortcut (close the game before saving)
echo.
pause
