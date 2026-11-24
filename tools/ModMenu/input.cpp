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

// Remapped buttons (2026-11-21, user swapped jump and attack in the port's Controls tab and the jump height slider
// stopped working): totk.ini's bind_a / bind_b / bind_x / bind_y lines replace a Switch button's defaults, pad and
// keyboard, with comma separated pad:<name> / key:<name> entries (pad:default / key:default = that part's default,
// none = nothing). Each Switch button is kept as a set of pad buttons (bit per SDL button) and up to 4 keys.
static const int kDefaultKey[4] = {'E', VK_SHIFT, VK_SPACE, VK_LBUTTON};
static std::atomic<uint32_t> g_swPad[4] = {1u << BTN_EAST, 1u << BTN_SOUTH, 1u << BTN_NORTH, 1u << BTN_WEST};
static std::atomic<int> g_swKey[4][4] = {{'E'}, {VK_SHIFT}, {VK_SPACE}, {VK_LBUTTON}};
static bool SwIs(int b, int button) { return button >= 0 && button < 32 && (g_swPad[b] >> button & 1); }
static bool SwPadDown(int b) {
    uint32_t m = g_swPad[b];
    for (int i = 0; i < BTN_COUNT && i < 32; i++) if (m >> i & 1 && g_buttons[i]) return true;
    return false;
}
static int SwFirstPad(int b) {  // the pad button to fake a press on (InputPressB)
    uint32_t m = g_swPad[b];
    for (int i = 0; i < 32; i++) if (m >> i & 1) return i;
    return -1;
}
static bool SwIsKey(int b, int vk) {
    for (auto& k : g_swKey[b]) if (k && k == vk) return true;
    return false;
}
typedef SHORT(WINAPI* GetAsyncKeyStateFn)(int);
static GetAsyncKeyStateFn g_realAsyncKey;
static bool SwKeyDown(int b) {
    if (!g_realAsyncKey) return false;
    for (auto& k : g_swKey[b]) if (k && (g_realAsyncKey(k) & 0x8000)) return true;
    return false;
}
static bool SwDown(int b) { return SwPadDown(b) || SwKeyDown(b); }

static int PadButtonByName(const std::string& n) {
    static const struct { const char* name; int btn; } names[] = {
        {"south", BTN_SOUTH}, {"east", BTN_EAST}, {"west", BTN_WEST}, {"north", BTN_NORTH}, {"back", BTN_BACK},
        {"start", BTN_START}, {"lstick", BTN_LSTICK}, {"rstick", BTN_RSTICK}, {"l", BTN_LSHOULDER},
        {"r", BTN_RSHOULDER}, {"dpad_up", BTN_DPAD_UP}, {"dpad_down", BTN_DPAD_DOWN}, {"dpad_left", BTN_DPAD_LEFT},
        {"dpad_right", BTN_DPAD_RIGHT}};
    for (auto& e : names) if (n == e.name) return e.btn;
    return -1;  // zl / zr are triggers (axes): not watched here
}

static int KeyByName(const std::string& n) {
    if (n.size() == 1 && isalnum((unsigned char)n[0])) return toupper((unsigned char)n[0]);
    static const struct { const char* name; int vk; } names[] = {
        {"space", VK_SPACE}, {"lshift", VK_SHIFT}, {"rshift", VK_SHIFT}, {"shift", VK_SHIFT}, {"lctrl", VK_CONTROL},
        {"rctrl", VK_CONTROL}, {"ctrl", VK_CONTROL}, {"lalt", VK_MENU}, {"ralt", VK_MENU}, {"alt", VK_MENU},
        {"tab", VK_TAB}, {"enter", VK_RETURN}, {"return", VK_RETURN}, {"escape", VK_ESCAPE}, {"backspace", VK_BACK},
        {"mouse_l", VK_LBUTTON}, {"mouse_r", VK_RBUTTON}, {"mouse_m", VK_MBUTTON}, {"mouse_x1", VK_XBUTTON1},
        {"mouse_x2", VK_XBUTTON2}, {"up", VK_UP}, {"down", VK_DOWN}, {"left", VK_LEFT}, {"right", VK_RIGHT}};
    for (auto& e : names) if (n == e.name) return e.vk;
    if (n.size() >= 2 && (n[0] == 'f') && isdigit((unsigned char)n[1])) { int f = atoi(n.c_str() + 1); if (f >= 1 && f <= 12) return VK_F1 + f - 1; }
    return 0;
}

// Fills the sets from the layout, then applies totk.ini's bind_ lines; logs when the result changes.
static void ApplyBinds(const std::string& ini, int layout) {
    static const char letters[4] = {'a', 'b', 'x', 'y'};
    std::string summary;
    for (int b = 0; b < 4; b++) {
        uint32_t pad = 1u << (layout == 1 ? kXboxPad : kNintendoPad)[b];
        int keys[4] = {kDefaultKey[b], 0, 0, 0};
        for (size_t p = 0; (p = ini.find("bind_", p)) != std::string::npos; p += 5) {
            if (p > 0 && ini[p - 1] != '\n') continue;  // commented out or mid-line
            if (p + 6 > ini.size() || tolower((unsigned char)ini[p + 5]) != letters[b]) continue;
            size_t eq = ini.find_first_not_of(" \t", p + 6);
            if (eq == std::string::npos || ini[eq] != '=') continue;  // e.g. bind_back
            size_t end = ini.find('\n', eq);
            std::string val = ini.substr(eq + 1, end == std::string::npos ? std::string::npos : end - eq - 1);
            pad = 0;
            int nk = 0;
            for (int i = 0; i < 4; i++) keys[i] = 0;
            size_t s = 0;
            while (s < val.size()) {
                size_t c = val.find(',', s);
                std::string e = val.substr(s, c == std::string::npos ? std::string::npos : c - s);
                s = c == std::string::npos ? val.size() : c + 1;
                e.erase(0, e.find_first_not_of(" \t\r"));
                e.erase(e.find_last_not_of(" \t\r") + 1);
                for (char& ch : e) ch = (char)tolower((unsigned char)ch);
                if (e == "pad:default") pad |= 1u << (layout == 1 ? kXboxPad : kNintendoPad)[b];
                else if (!e.compare(0, 4, "pad:")) { int btn = PadButtonByName(e.substr(4)); if (btn >= 0) pad |= 1u << btn; }
                else if (e == "key:default") { if (nk < 4) keys[nk++] = kDefaultKey[b]; }
                else if (!e.compare(0, 4, "key:")) { int vk = KeyByName(e.substr(4)); if (vk && nk < 4) keys[nk++] = vk; }
            }
        }
        g_swPad[b] = pad;
        for (int i = 0; i < 4; i++) g_swKey[b][i] = keys[i];
        char t[48];
        snprintf(t, sizeof t, "%s%c pads %x key %x", b ? ", " : "", toupper(letters[b]), pad, keys[0]);
        summary += t;
    }
    static std::string last;
    if (summary != last) { last = summary; Log("input: buttons %s (bit = SDL button: 0 south, 1 east, 2 west, 3 north)", summary.c_str()); }
}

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
        Log("input: pad layout %s", layout ? "xbox" : "nintendo");
    }
    ApplyBinds(ini, g_layout == 1 ? 1 : 0);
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
    if (!g_blocked && button == SwFirstPad(SW_B) && NowMs() < g_pressBUntil) return true;
    if (SwIs(SW_B, button) && g_swallowB) {
        if (down) return false;
        g_swallowB = false;
    }
    if (g_blocked || g_gameBlocked) return false;
    if (button == BTN_DPAD_DOWN && g_hideWhistle) return false;  // the whistle is the ragdoll key
    if (SwIs(SW_X, button)) return GateJump(g_padJump, down);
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
typedef UINT(WINAPI* GetRawInputDataFn)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
static GetRawInputDataFn g_realRawInput;

static SHORT WINAPI HookGetAsyncKeyState(int vk) {
    SHORT r = g_realAsyncKey(vk);
    if (g_blocked || g_gameBlocked) return 0;
    if (SwIsKey(SW_X, vk)) return GateJump(g_keyJump, (r & 0x8000) != 0) ? r : 0;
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
bool PatchImport(const char* dll, const char* name, void* hook, void** original) {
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
    // Sprint is the Switch's B (bottom button on nintendo layout, right on xbox, or as remapped), or its key (Shift).
    return SwDown(SW_B);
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
    // Attack is the Switch's Y (left button on nintendo layout, top on xbox, or as remapped), or its key (left mouse).
    return SwDown(SW_Y);
}

bool InputConfirmDown() {
    if (g_blocked) return false;
    // Switch A (right button on nintendo layout, bottom on xbox, or as remapped), or its key (E).
    return SwDown(SW_A);
}

bool InputJumpDown() {
    RefreshLayout();  // render thread, every frame (TickJump); throttled to every 5 s
    if (g_blocked) return false;
    // Switch X (top button on nintendo layout, left on xbox, or as remapped), or its key (Space).
    return SwDown(SW_X);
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
