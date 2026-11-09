# Third-party components

**In the release download** (licence texts in `tools\licenses\`):

| Component | Used for | Licence |
|---|---|---|
| [Dear ImGui](https://github.com/ocornut/imgui) (Omar Cornut and contributors) | The mod menu's interface, compiled into `totk_mod_menu.dll` (core + Win32 and Vulkan backends) | MIT (`imgui-LICENSE.txt`) |
| [Zstandard](https://github.com/facebook/zstd) (`tools\libzstd.dll`, from Git for Windows) | Decompressing the game's files during setup | BSD-3-Clause (`zstd-LICENSE.txt`) |
| [ARM astcenc](https://github.com/ARM-software/astc-encoder) 5.6.0 (`tools\astcenc\astcenc-sse2.exe`) | Decoding the game's map textures during setup | Apache-2.0 (`astcenc-LICENSE-Apache-2.0.txt`) |

**Used to build it** (not included in this repository; see the README):

| Component | Used for | Licence |
|---|---|---|
| [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) (The Khronos Group) | Vulkan API declarations for the layer | Apache-2.0 (and MIT for some files) |
| [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) (Martin Storsjö) | Compiler toolchain (the DLL links its static C++ runtime) | Apache-2.0 with LLVM exceptions / MinGW-w64 licences |
| [.NET 8](https://dotnet.microsoft.com/) / Windows Forms | The save editor | MIT |

The Legend of Zelda: Tears of the Kingdom and its contents are © Nintendo. Neither this repository nor the release
download contains game files or data; `setup.bat` extracts what the tools need from the user's own copy.
