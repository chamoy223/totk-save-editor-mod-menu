#include "input.h"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <string>

#include "imgui.h"
#include "menu.h"

// SDL3 gamepad enums (SDL_gamepad.h).
enum { BTN_SOUTH, BTN_EAST, BTN_WEST, BTN_NORTH, BTN_BACK, BTN_GUIDE, BTN_START, BTN_LSTICK, BTN_RSTICK, BTN_LSHOULDER,
       BTN_RSHOULDER, BTN_DPAD_UP, BTN_DPAD_DOWN, BTN_DPAD_LEFT, BTN_DPAD_RIGHT, BTN_COUNT = 26 };
enum { AXIS_LEFTX, AXIS_LEFTY, AXIS_RIGHTX, AXIS_RIGHTY, AXIS_LTRIGGER, AXIS_RTRIGGER, AXIS_COUNT };

typedef bool (*GetButtonFn)(void* gamepad, int button);
typedef short (*GetAxisFn)(void* gamepad, int axis);
typedef bool (*GetSensorFn)(void* gamepad, int type, float* data, int count);

static GetButtonFn g_realButton;
static GetAxisFn g_realAxis;
static GetSensorFn g_realSensor;

static std::atomic<bool> g_blocked;      // the menu is open: the game gets no input at all
static std::atomic<bool> g_hideWhistle;  // D-pad Down kept from the game (ragdoll keybind)
static std::atomic<long long> g_pressBUntil{0};  // a B press the menu makes for the game (ragdoll: let go of a wall)
static std::atomic<bool> g_swallowB;  // B closed the menu: kept from the game until it's let go
static std::atomic<bool> g_gameBlocked;  // the menu is closed but Link mustn't act (ragdoll): no buttons, left stick
                                         // or keys; the camera (right stick, gyro, mouse) still works
static std::atomic<bool> g_buttons[BTN_COUNT];
static std::atomic<short> g_axes[AXIS_COUNT];
static std::atomic<bool> g_toggle;
// The menu opens and closes by holding crouch (left stick click; not remapped in totk.ini), so a tap still crouches.
static const int kToggleButton = BTN_LSTICK;
static std::atomic<long long> g_holdSince;  // ms timestamp the toggle button went down, 0 = up
static std::atomic<bool> g_holdFired;      // this hold already toggled the menu

static std::atomic<long long> g_holdMs{200};  // how long to hold it (Settings page: InputSetHoldMs)
void InputSetHoldMs(int ms) { g_holdMs = ms < 200 ? 200 : ms > 3000 ? 3000 : ms; }

static long long NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Which pad button each Switch button is. The port maps by position with pad_layout = nintendo (A east, B south,
// X north, Y west) and by label with xbox (A south, B east, X west, Y north); with auto it picks per controller and
// logs "input: gamepad layout <name>" in logs\totk.log (the user's Xbox Series X pad: xbox). The mod used to assume
// nintendo, so on that pad jump / A / B / Y were all the wrong buttons. RefreshLayout (render thread) reads totk.ini's
// pad_layout and, for auto, the port's log, every 5 s; the hooks only read the cached answer.
enum { SW_A, SW_B, SW_X, SW_Y };
static const int kNintendoPad[4] = {BTN_EAST, BTN_SOUTH, BTN_NORTH, BTN_WEST};
static const int kXboxPad[4] = {BTN_SOUTH, BTN_EAST, BTN_WEST, BTN_NORTH};
static std::atomic<int> g_layout{-1};  // -1 not known yet (nintendo assumed), 0 nintendo, 1 xbox
static int Sw(int b) { return (g_layout == 1 ? kXboxPad : kNintendoPad)[b]; }

static std::string ReadShared(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    std::string s;
    LARGE_INTEGER size;
    if (GetFileSizeEx(h, &size) && size.QuadPart > 0 && size.QuadPart < (64 << 20)) {
        s.resize((size_t)size.QuadPart);
        DWORD got = 0;
        if (!ReadFile(h, s.data(), (DWORD)s.size(), &got, nullptr)) got = 0;
        s.resize(got);
    }
    CloseHandle(h);
    return s;
}

static int LayoutName(const std::string& s, size_t at) {
    if (s.compare(at, 7, "nintend") == 0) return 0;
    if (s.compare(at, 4, "xbox") == 0) return 1;
    return -1;
}

static void RefreshLayout() {
    static long long next;
    long long now = NowMs();
    if (now < next) return;
    next = now + 5000;
    wchar_t exe[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!n || n >= MAX_PATH) return;
    std::wstring dir(exe, n);
    dir.resize(dir.find_last_of(L"\\/") + 1);
    int layout = -1;
    // totk.ini: an explicit pad_layout wins (a line "pad_layout = xbox", not commented out).
    std::string ini = ReadShared(dir + L"totk.ini");
    for (size_t p = 0; (p = ini.find("pad_layout", p)) != std::string::npos; p += 10) {
        if (p > 0 && ini[p - 1] != '\n') continue;
        size_t v = ini.find_first_not_of(" \t=", p + 10);
        if (v != std::string::npos) layout = LayoutName(ini, v);
    }
    if (layout < 0) {  // auto: what the port chose for the connected pad
        std::string log = ReadShared(dir + L"logs\\totk.log");
        size_t p = log.rfind("gamepad layout ");
        if (p != std::string::npos) layout = LayoutName(log, p + 15);
    }
    if (layout >= 0 && layout != g_layout) {
        g_layout = layout;
        Log("input: pad layout %s (jump = %s button)", layout ? "xbox" : "nintendo", layout ? "left" : "top");
    }
}

// Moon jump: while the gate is on (menu: moon jump ticked and Link in the air), a jump press (Switch X, key Space)
// that starts then is hidden from the game for kAirHoldMs and reported as an air jump instead; held longer,
// the game gets it (a fresh press for the game, so the paraglider opens). Presses that began on the ground pass
// through untouched. Decided in the hooks, so the game can't see the press a frame before the menu does.
static std::atomic<bool> g_jumpGate, g_airJump;
static const long long kAirHoldMs = 300;
struct JumpGateState { bool prev, gated; long long since; };
static JumpGateState g_padJump, g_keyJump;

static std::atomic<long long> g_jumpReleaseAt{0};  // InputReleaseJump: hand the hidden press to the game now

static bool GateJump(JumpGateState& s, bool down) {
    if (down && !s.prev) {
        s.gated = g_jumpGate;
        s.since = NowMs();
        if (s.gated) g_airJump = true;
    }
    if (s.gated && g_jumpReleaseAt >= s.since) s.gated = false;
    if (!down) s.gated = false;
    s.prev = down;
    return down && !(s.gated && NowMs() - s.since < kAirHoldMs);
}

// The game asks for each button it cares about every frame; the menu watches the same answers.
static bool HookButton(void* pad, int button) {
    bool down = g_realButton(pad, button);
    if (button >= 0 && button < BTN_COUNT) g_buttons[button] = down;
    // Opening takes a hold (a tap is a crouch); while the menu is open the game gets no input, so a press closes it.
    if (button == kToggleButton) {
        long long now = NowMs();
        if (!down) { g_holdSince = 0; g_holdFired = false; }
        else if (!g_holdSince) {
            g_holdSince = now;
            if (g_blocked) { g_holdFired = true; g_toggle = true; }  // fired: holding on doesn't reopen it
        }
        else if (!g_holdFired && now - g_holdSince >= g_holdMs) { g_holdFired = true; g_toggle = true; }
    }
    if (!g_blocked && button == Sw(SW_B) && NowMs() < g_pressBUntil) return true;
    if (button == Sw(SW_B) && g_swallowB) {
        if (down) return false;
        g_swallowB = false;
    }
    if (g_blocked || g_gameBlocked) return false;
    if (button == BTN_DPAD_DOWN && g_hideWhistle) return false;  // the whistle is the ragdoll key
    if (button == Sw(SW_X)) return GateJump(g_padJump, down);
    return down;
}

static short HookAxis(void* pad, int axis) {
    short v = g_realAxis(pad, axis);
    if (axis >= 0 && axis < AXIS_COUNT) g_axes[axis] = v;
    if (g_blocked) return 0;
    if (g_gameBlocked && axis != AXIS_RIGHTX && axis != AXIS_RIGHTY) return 0;  // movement and triggers
    return v;
}

// Gyro aiming would still move the camera while the menu is open.
static bool HookSensor(void* pad, int type, float* data, int count) {
    bool ok = g_realSensor(pad, type, data, count);
    if (g_blocked && data) for (int i = 0; i < count; i++) data[i] = 0;
    return ok;
}

// Keyboard and mouse: totk.exe doesn't use SDL for them. It polls keys (and mouse buttons) with GetAsyncKeyState and
// reads mouse movement through raw input (GetRawInputData), neither of which passes through the window procedure, so
// those are blocked here too.
typedef SHORT(WINAPI* GetAsyncKeyStateFn)(int);
typedef UINT(WINAPI* GetRawInputDataFn)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
static GetAsyncKeyStateFn g_realAsyncKey;
static GetRawInputDataFn g_realRawInput;

static SHORT WINAPI HookGetAsyncKeyState(int vk) {
    SHORT r = g_realAsyncKey(vk);
    if (g_blocked || g_gameBlocked) return 0;
    if (vk == VK_SPACE) return GateJump(g_keyJump, (r & 0x8000) != 0) ? r : 0;
    return r;
}

static UINT WINAPI HookGetRawInputData(HRAWINPUT h, UINT cmd, LPVOID data, PUINT size, UINT headerSize) {
    UINT r = g_realRawInput(h, cmd, data, size, headerSize);
    // Keep the header (so the game's bookkeeping stays valid) but clear the movement / buttons / key that follow it.
    if (g_blocked && cmd == RID_INPUT && data && r != (UINT)-1 && r > sizeof(RAWINPUTHEADER))
        memset((uint8_t*)data + sizeof(RAWINPUTHEADER), 0, r - sizeof(RAWINPUTHEADER));
    return r;
}

// Points totk.exe's import slot for `name` (from `dll`) at `hook`. *original is set before the slot changes, since
// the game may call through it at once. Returns false if the import isn't there (or is already patched).
static bool PatchImport(const char* dll, const char* name, void* hook, void** original) {
    auto* base = (uint8_t*)GetModuleHandleW(nullptr);
    auto* dos = (IMAGE_DOS_HEADER*)base;
    auto* nt = (IMAGE_NT_HEADERS64*)(base + dos->e_lfanew);
    auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return false;
    for (auto* imp = (IMAGE_IMPORT_DESCRIPTOR*)(base + dir.VirtualAddress); imp->Name; imp++) {
        if (_stricmp((const char*)(base + imp->Name), dll) != 0) continue;
        auto* names = (IMAGE_THUNK_DATA64*)(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
        auto* slots = (IMAGE_THUNK_DATA64*)(base + imp->FirstThunk);
        for (; names->u1.AddressOfData; names++, slots++) {
            if (IMAGE_SNAP_BY_ORDINAL64(names->u1.Ordinal)) continue;
            auto* byName = (IMAGE_IMPORT_BY_NAME*)(base + names->u1.AddressOfData);
            if (strcmp((const char*)byName->Name, name) != 0) continue;
            if ((void*)slots->u1.Function == hook) return false;  // already patched
            *(void* volatile*)original = (void*)slots->u1.Function;
            std::atomic_thread_fence(std::memory_order_seq_cst);
            DWORD old;
            VirtualProtect(&slots->u1.Function, sizeof(void*), PAGE_READWRITE, &old);
            slots->u1.Function = (ULONGLONG)hook;
            VirtualProtect(&slots->u1.Function, sizeof(void*), old, &old);
            return true;
        }
    }
    return false;
}

void InputInstall() {
    static bool installed;
    if (installed) return;
    installed = true;
    bool axis = PatchImport("SDL3.dll", "SDL_GetGamepadAxis", (void*)&HookAxis, (void**)&g_realAxis);
    bool gyro = PatchImport("SDL3.dll", "SDL_GetGamepadSensorData", (void*)&HookSensor, (void**)&g_realSensor);
    bool button = PatchImport("SDL3.dll", "SDL_GetGamepadButton", (void*)&HookButton, (void**)&g_realButton);
    Log("controller hooks: button %s, axis %s, gyro %s", button ? "ok" : "MISSING", axis ? "ok" : "MISSING", gyro ? "ok" : "MISSING");
    bool keys = PatchImport("USER32.dll", "GetAsyncKeyState", (void*)&HookGetAsyncKeyState, (void**)&g_realAsyncKey);
    bool raw = PatchImport("USER32.dll", "GetRawInputData", (void*)&HookGetRawInputData, (void**)&g_realRawInput);
    Log("keyboard/mouse hooks: keys %s, raw input %s", keys ? "ok" : "MISSING", raw ? "ok" : "MISSING");
}

void InputSetBlocked(bool blocked) { g_blocked = blocked; }
void InputSetGameBlocked(bool blocked) { g_gameBlocked = blocked; }
void InputSetWhistleHidden(bool hidden) { g_hideWhistle = hidden; }
void InputPressB(int ms) { g_pressBUntil = NowMs() + ms; }
void InputSwallowB() { g_swallowB = true; }

void InputMoveStick(float* x, float* y) {
    *x = *y = 0;
    if (g_blocked) return;
    *x = g_axes[AXIS_LEFTX] / 32767.0f;
    *y = g_axes[AXIS_LEFTY] / 32767.0f;
    if (*x * *x + *y * *y > 0.04f) return;  // stick in use
    // Keyboard fallback (the game reads keys with GetAsyncKeyState too).
    if (!g_realAsyncKey) { *x = *y = 0; return; }
    auto down = [](int vk) { return (g_realAsyncKey(vk) & 0x8000) != 0; };
    *x = (down('D') ? 1.0f : 0.0f) - (down('A') ? 1.0f : 0.0f);
    *y = (down('S') ? 1.0f : 0.0f) - (down('W') ? 1.0f : 0.0f);
}

bool InputSprintHeld() {
    if (g_blocked) return false;
    // Sprint is the Switch's B (bottom button on nintendo layout, right on xbox; Sw), or Shift.
    return g_buttons[Sw(SW_B)] || (g_realAsyncKey && (g_realAsyncKey(VK_SHIFT) & 0x8000));
}

int InputRawAxis(int axis) { return axis >= 0 && axis < AXIS_COUNT ? g_axes[axis].load() : 0; }

float InputFlyVertical() {
    if (g_blocked) return 0;
    float up = g_axes[AXIS_RTRIGGER] / 32767.0f, down = g_axes[AXIS_LTRIGGER] / 32767.0f;
    if (up < 0.1f) up = 0;
    if (down < 0.1f) down = 0;
    if (g_realAsyncKey) {
        if (g_realAsyncKey(VK_SPACE) & 0x8000) up = 1;
        if (g_realAsyncKey(VK_CONTROL) & 0x8000) down = 1;
    }
    float v = up - down;
    return v < -1 ? -1 : v > 1 ? 1 : v;
}

bool InputAttackHeld() {
    if (g_blocked) return false;
    // Attack is the Switch's Y (left button on nintendo layout, top on xbox; Sw), or the left mouse button.
    return g_buttons[Sw(SW_Y)] || (g_realAsyncKey && (g_realAsyncKey(VK_LBUTTON) & 0x8000));
}

bool InputConfirmDown() {
    if (g_blocked) return false;
    // Switch A (right button on nintendo layout, bottom on xbox; Sw), or E (bind_A default).
    return g_buttons[Sw(SW_A)] || (g_realAsyncKey && (g_realAsyncKey('E') & 0x8000));
}

bool InputJumpDown() {
    RefreshLayout();  // render thread, every frame (TickJump); throttled to every 5 s
    if (g_blocked) return false;
    // Switch X (top button on nintendo layout, left on xbox; Sw), or Space (bind_X default).
    return g_buttons[Sw(SW_X)] || (g_realAsyncKey && (g_realAsyncKey(VK_SPACE) & 0x8000));
}

bool InputWhistleDown() {
    if (g_blocked) return false;
    return g_buttons[BTN_DPAD_DOWN];  // Switch DOWN = whistle (same on both pad layouts)
}

void InputSetJumpGate(bool on) { g_jumpGate = on; }
bool InputTakeAirJump() { return g_airJump.exchange(false); }
void InputReleaseJump() { g_jumpReleaseAt = NowMs(); }

bool InputFaceButtonDown() {
    if (g_blocked) return false;
    return g_buttons[BTN_SOUTH] || g_buttons[BTN_EAST] || g_buttons[BTN_WEST] || g_buttons[BTN_NORTH] ||
           (g_realAsyncKey && (g_realAsyncKey(VK_SPACE) & 0x8000));
}

bool InputTakeToggle() { return g_toggle.exchange(false); }

void InputFeedImGui() {
    ImGuiIO& io = ImGui::GetIO();
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    // ImGui's "Activate" is the bottom face button and "Cancel" the right one, matching A/B on this setup.
    static const struct { int btn; ImGuiKey key; } map[] = {
        {BTN_SOUTH, ImGuiKey_GamepadFaceDown}, {BTN_EAST, ImGuiKey_GamepadFaceRight}, {BTN_WEST, ImGuiKey_GamepadFaceLeft},
        {BTN_NORTH, ImGuiKey_GamepadFaceUp}, {BTN_BACK, ImGuiKey_GamepadBack}, {BTN_START, ImGuiKey_GamepadStart},
        {BTN_LSHOULDER, ImGuiKey_GamepadL1}, {BTN_RSHOULDER, ImGuiKey_GamepadR1}, {BTN_LSTICK, ImGuiKey_GamepadL3},
        {BTN_RSTICK, ImGuiKey_GamepadR3}};
    for (auto& m : map) io.AddKeyEvent(m.key, g_buttons[m.btn]);
    // The left stick moves between items like the D-pad (ImGui repeats a held direction); a push past half way counts.
    auto stick = [](int axis, bool positive) {
        float v = g_axes[axis] / 32767.0f;
        return positive ? v > 0.5f : v < -0.5f;
    };
    io.AddKeyEvent(ImGuiKey_GamepadDpadUp, g_buttons[BTN_DPAD_UP] || stick(AXIS_LEFTY, false));
    io.AddKeyEvent(ImGuiKey_GamepadDpadDown, g_buttons[BTN_DPAD_DOWN] || stick(AXIS_LEFTY, true));
    io.AddKeyEvent(ImGuiKey_GamepadDpadLeft, g_buttons[BTN_DPAD_LEFT] || stick(AXIS_LEFTX, false));
    io.AddKeyEvent(ImGuiKey_GamepadDpadRight, g_buttons[BTN_DPAD_RIGHT] || stick(AXIS_LEFTX, true));
    // ImGui scrolls with its "left stick" keys, so feed it the right stick there.
    auto analog = [&](ImGuiKey neg, ImGuiKey pos, int axis) {
        float v = g_axes[axis] / 32767.0f;
        const float dead = 0.25f;
        io.AddKeyAnalogEvent(neg, v < -dead, v < -dead ? (-v - dead) / (1 - dead) : 0);
        io.AddKeyAnalogEvent(pos, v > dead, v > dead ? (v - dead) / (1 - dead) : 0);
    };
    analog(ImGuiKey_GamepadLStickLeft, ImGuiKey_GamepadLStickRight, AXIS_RIGHTX);
    analog(ImGuiKey_GamepadLStickUp, ImGuiKey_GamepadLStickDown, AXIS_RIGHTY);
    float lt = g_axes[AXIS_LTRIGGER] / 32767.0f, rt = g_axes[AXIS_RTRIGGER] / 32767.0f;
    io.AddKeyAnalogEvent(ImGuiKey_GamepadL2, lt > 0.3f, lt);
    io.AddKeyAnalogEvent(ImGuiKey_GamepadR2, rt > 0.3f, rt);
}
