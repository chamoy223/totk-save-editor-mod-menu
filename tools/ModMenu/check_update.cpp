// check_update.exe: after updating the port (running a new installer on the game folder), checks the new totk.exe
// for everything the mod menu relies on, without starting the game. Built by build.ps1 into "Mod Menu".
// Usage: check_update.exe [path\to\totk.exe]   (default: ..\totk.exe next to the Mod Menu folder)
#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <string>

#include "gamecall.h"

// gamecall.cpp logs through these (the DLL's versions live in layer.cpp / menu.cpp).
void Log(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char buf[512];
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    printf("      (%s)\n", buf);
}

static std::wstring g_dir;
std::wstring ModDir() { return g_dir; }

static void Print(const char* line) { printf("%s\n", line); }

int wmain(int argc, wchar_t** argv) {
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    g_dir = self;
    g_dir = g_dir.substr(0, g_dir.find_last_of(L"\\/") + 1);
    std::wstring exe = argc > 1 ? argv[1] : g_dir + L"..\\totk.exe";
    printf("Checking %ls for the mod menu\n\n", exe.c_str());
    int fails = GameCall::CheckExe(exe.c_str(), g_dir.c_str(), Print);
    printf("\n%s\n", fails ? "PROBLEMS FOUND: the menu will switch game calls off by itself (and say why at the top of the menu)."
                           : "All checks passed. The first start with the menu runs one guarded self-test, then everything is on.");
    bool interactive = argc <= 1;
    if (interactive) { printf("\nPress Enter to close."); getchar(); }
    return fails ? 1 : 0;
}
