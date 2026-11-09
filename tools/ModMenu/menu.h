#pragma once
// The mod menu's contents, drawn with Dear ImGui by the layer (layer.cpp) inside the game's frame.

#include <string>

void Log(const char* fmt, ...);
std::wstring ModDir();  // the "Mod Menu" folder (where the DLL lives), ending in a backslash

// The map background for the Travel tab as an ImGui texture id (0 if missing): layer 0 = surface, 1 = Depths, 2 = sky.
// Loaded on first use from map_surface.bin / map_depths.bin / map_sky.bin (tools\build_map_image.ps1). Call only while
// drawing the menu.
unsigned long long MenuMapTexture(int layer, unsigned* w, unsigned* h);

// Colors, fonts and sizes; called once when ImGui is created. `screenHeight` scales the menu for the game's resolution.
void MenuSetupStyle(unsigned screenHeight);

// Draws the menu (when `open`) or the "menu loaded" notice (when `toast`). `seconds` = time since the overlay started.
void MenuDraw(bool open, bool toast, float seconds, unsigned width, unsigned height);

// Runs every frame, menu open or not: applies locked values.
void MenuTick();

// True once after B was pressed at the menu's top level: the layer closes the menu.
bool MenuTakeCloseRequest();

// True when an on-screen overlay (weapon durability in the pause menu) needs drawing with the menu closed.
bool MenuWantsHud();

// True when the layer should read the pause menu's tab bar from the screen (durability on the inventory slots).
bool MenuWantsScreenProbe();
// What the layer read: the open inventory tab's icon index (0 armor, 1 bows, 2 shields, 3 weapons, 4 materials, ...),
// -1 = not the inventory screen, -2 = reading the screen isn't possible.
void MenuSetInventoryTab(int tab);
