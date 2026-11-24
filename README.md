# TotK mod menu + save editor

An in-game mod menu and a desktop save editor for the **PC recompile of The Legend of Zelda: Tears of the Kingdom**
([valentderah/totk-pc-recomp](https://github.com/valentderah/totk-pc-recomp)), game version **1.4.3**.

- **Mod menu**: an overlay you open in-game with the controller or keyboard. Cheats, movement, buffs, gear, items,
  spawning, fast travel, physics and more, all live while you play.
- **Save editor**: a Windows app for editing `progress.sav` files while the game is closed.

Single-player only. **No game files or data are included**: everything the tools need (item names, map positions,
map pictures) is extracted from your own copy of the game on your own PC.

> Not affiliated with or endorsed by Nintendo. You need your own legally obtained copy of the game.

---

## What the mod menu can do

| Page | Highlights |
|---|---|
| **Cheats** | Refill / infinite hearts, heart containers and yellow hearts, god mode; stamina wheels and infinite stamina; Zonai battery cells and infinite battery; rupees (set, +1,000, max, lock); item multiplier for pickups; infinite Ultrahand range; defeat nearby enemies (bosses too); weapon durability shown in the pause menu |
| **Movement** | Link speed multiplier, jump height, moon jump (jump again in mid-air), fly and noclip, carpet bombing while flying |
| **Buffs** | Give yourself any timed meal buff (and keep it running), create custom meals, add weapon perks (quick charge attacks, stronger flurry rush, …) to the weapon you're holding |
| **Gear** | Every weapon, bow and shield with its durability; repair, unbreakable mode |
| **Armory** | Add any weapon, bow, shield or armor piece; edit durability, bonuses and fuse durability of what you own; slot counts |
| **Items** | Add or remove materials and Zonai devices |
| **Spawn** | Monsters (with their usual gear), bosses (Depths versions that fight anywhere), creatures, weapons, materials, Zonai devices, objects; find the dragons |
| **Travel** | Map of shrines, towers and lightroots: teleport anywhere, unlock fast travel points, reveal the map, saved spots |
| **Physics** | Custom gravity, slow-mo / stop time, launch Link, ragdoll, recall on Link |
| **Settings** | Menu size, width, side, opacity, accent color, open-hold time; status info |

Ongoing cheats are remembered between sessions, with a notification when you load in.

## What the save editor can do

Rupees, hearts, stamina, battery; amounts in every pouch; add materials, Zonai devices, weapons, bows, shields and
armor; durability, bonuses and fuses; Korok seeds; Skyview Towers. It makes a backup before every save, refuses to save
while the game is running, and closes the open save when the game starts.

---

## Install

**You need:** Windows 10 or 11 (64-bit) and the TotK PC recompile with game version 1.4.3 (tested with port 0.3.1,
0.3.10, 0.3.13, 0.4.0, 0.4.1 and 0.5.0). The save editor also needs the [.NET 8 Desktop Runtime](https://dotnet.microsoft.com/download/dotnet/8.0)
(Windows offers to download it the first time you open the editor if it's missing). Nothing else.

1. **Back up your saves**: copy the `profile\save` folder from your game folder somewhere safe.
2. **Download** `TotK-Mod-Menu-<version>.zip` from the [Releases](../../releases) page, under **Assets** (not
   "Source code", which has no programs in it).
3. **Unzip it into your game folder**, the one with `totk.exe`, `romfs` and `profile` in it. You should end up with
   `setup.bat`, `Play with mod menu.bat`, `Mod Menu\`, `TotK Save Editor\` and `tools\` next to `totk.exe`.
4. **Double-click `setup.bat`** once. It reads the item, monster and map data from your copy of the game (about two
   minutes; it only reads the game's files) and makes a `TotK Save Editor` shortcut.

That's it. Run `setup.bat` again after a game update.

> Why the setup step? The tools need the game's item names, map positions and map pictures, and those belong to
> Nintendo, so they aren't in the download: `setup.bat` takes them from your own copy.

### Uninstall

Delete `Mod Menu\`, `TotK Save Editor\`, `tools\`, `extracted\`, `setup.bat`, `Play with mod menu.bat` and the
`TotK Save Editor` shortcut. The game and your saves aren't touched.

## Playing with the mod menu

Start the game with **`Play with mod menu.bat`** (or the save editor's **▶ Play with mod menu** button). Starting
`totk.exe` directly runs the plain game: the menu is a Vulkan layer that's only switched on for that launch.

| | Controller | Keyboard |
|---|---|---|
| Open / close | Hold crouch (left stick click); B closes | Insert or Home |
| Pages / tabs | L1 / R1, L2 / R2 | |
| Move, press, back | D-pad or left stick, A, B | Arrow keys, Space, Escape |

While the menu is open, the game gets no input.

## Good to know

- **Edit saves only while the game is closed**: the game overwrites the save when it saves. The editor enforces this.
- The game continues from your **newest** save. Edits to an older slot only show if you load that slot.
- Stables and villages are no-fighting zones: spawned monsters there won't attack.
- Spawning bosses outside their arenas can misbehave; save first.
- **Port updates:** the save editor's **Check for updates** button shows whether a newer PC port is out and checks
  that the mod menu fits your `totk.exe` (the same as running `Mod Menu\check_update.exe`, which you can also run
  yourself after updating). If anything looks wrong the menu switches its game-code
  features off by itself and says so at the top; everything else keeps working.
- Logs: `Mod Menu\totk_mod_menu.log` (the menu), `logs\totk.log` (the game).
- Menu settings, remembered cheats and saved teleport spots live in `Mod Menu\settings.ini`, `cheats.ini` and `spots.txt`.


---

## Building from source

For changing the code. The source files go into the game folder like the release does (`tools\…`, `setup.bat`,
`Play with mod menu.bat`).

**Tools**
- [Git for Windows](https://git-scm.com/download/win) (the data scripts use its `libzstd.dll`; or set `TOTK_ZSTD_DLL`
  to any 64-bit `libzstd.dll`) and the [.NET 8 SDK](https://dotnet.microsoft.com/download/dotnet/8.0).
- In `tools\third_party\` (create the folders):

  | Folder | What | Tested version |
  |---|---|---|
  | `llvm-mingw\llvm-mingw-*-ucrt-x86_64\` | [llvm-mingw](https://github.com/mstorsjo/llvm-mingw/releases), the C++ compiler (UCRT x86_64 build) | 20261020 |
  | `imgui\imgui-*\` | [Dear ImGui](https://github.com/ocornut/imgui/releases) source | 1.93.0 |
  | `vulkan-headers\Vulkan-Headers-*\` | [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers/tags) | vulkan-sdk-1.4.363.0 |
  | `astcenc\bin\astcenc-*.exe` | [ARM astcenc](https://github.com/ARM-software/astc-encoder/releases) (map backgrounds; optional) | 5.6.0 |

**Steps** (PowerShell, in the game folder)
```powershell
powershell -ExecutionPolicy Bypass -File tools\prepare_data.ps1    # game data, like setup.bat
powershell -ExecutionPolicy Bypass -File tools\ModMenu\build.ps1   # Mod Menu\totk_mod_menu.dll + check_update.exe
powershell -ExecutionPolicy Bypass -File tools\build_app.ps1       # TotK Save Editor\
powershell -ExecutionPolicy Bypass -File tools\make_release.ps1    # dist\TotK-Mod-Menu-<version>.zip
```
`make_release.ps1` builds both programs, bundles `libzstd.dll` and astcenc with their licences, checks that no file
in the zip contains game data, and zips it.

## How it works (short)

The game is a static recompile: Switch code compiled into `totk.exe`, guest memory mapped at the Switch addresses.
The mod menu is a Vulkan layer that draws Dear ImGui over the game's frames, reads and writes the game's live data
(the game data tables, Link's components, actors), and calls the game's own functions through the recompiler's
runtime (`rt_call`, on the game's main thread) for things like teleporting, spawning, ragdoll and buffs. Addresses are
for game version 1.4.3. The save editor reads and writes the save format directly (murmur3-hashed keys, typed sections).

## Licence

See [LICENSE](LICENSE). Third-party components: [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
