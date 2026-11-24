#pragma once
// Controller support. totk.exe reads the controller through SDL3 (SDL_GetGamepadButton / SDL_GetGamepadAxis /
// SDL_GetGamepadSensorData, polled every frame). Input wraps those imports in the game's import table: it records what
// the controller is doing for the menu, and while the menu is open the game sees nothing pressed.

// Patches totk.exe's SDL3 imports; safe to call more than once.
void InputInstall();
// Points totk.exe's import slot for `name` (from `dll`) at `hook`; *original gets the old target first. False if the
// import isn't there or is already patched.
bool PatchImport(const char* dll, const char* name, void* hook, void** original);

// Set by the layer when the menu opens or closes; while true the game gets neutral controller input.
void InputSetBlocked(bool blocked);

// True once each time the crouch button (left stick click) has been held for the toggle time.
bool InputTakeToggle();

// Sends the controller state to ImGui for menu navigation (call between frames, on the render thread).
void InputFeedImGui();

// What the game sees from the controller right now (neutral while the menu is open): the left stick in -1..1 (x right,
// y down, SDL's convention), with WASD as a fallback, and whether sprint (the bottom face button, or Shift) is held.
void InputMoveStick(float* x, float* y);
bool InputSprintHeld();
// While true (menu closed), the game gets no buttons, left stick, triggers or keys, but the camera (right stick, gyro,
// mouse) still works and holding crouch still opens the menu. For the ragdoll, so Link can't crouch, attack or run.
void InputSetGameBlocked(bool blocked);
// Keeps the whistle button (D-pad Down) from the game while the ragdoll keybind uses it.
void InputSetWhistleHidden(bool hidden);
// How long crouch (left stick click) must be held to open / close the menu, in ms (200..3000, default 200).
void InputSetHoldMs(int ms);
// Makes the game see Switch B held for `ms` milliseconds (B lets go of a wall while climbing), even while its input is
// blocked; not while the menu is open.
void InputPressB(int ms);
// Keeps Switch B from the game until it's released (B just closed the menu).
void InputSwallowB();
// True while the player holds a face button (A/B/X/Y on the pad) or Space, as the game sees them; false while the menu
// has the input. Used to hand a scripted flight back to the player (jump / paraglider).
bool InputFaceButtonDown();
// The Switch's A as the player presses it (pad button per the port's layout, or E); false while the menu is open.
bool InputConfirmDown();
// The jump button as the player presses it (Switch X: top button on nintendo layout, left on xbox; or Space), read like InputConfirmDown.
bool InputJumpDown();
// The whistle button (D-pad Down) as the player presses it, even while the game's input is blocked (ragdoll); false
// while the menu is open.
bool InputWhistleDown();
// Moon jump: while the gate is on, a jump press that starts then is kept from the game for 0.3 s (held longer, the game
// gets it: paraglider) and InputTakeAirJump() returns true once for it.
void InputSetJumpGate(bool on);
bool InputTakeAirJump();
// The air jump didn't take (he was on the ground after all): the hidden press goes to the game now, as a fresh press.
void InputReleaseJump();
// The attack button as the player presses it (Switch Y per the port's layout, or left mouse button), read
// even while the game's input is blocked (fly mode); false while the menu is open.
bool InputAttackHeld();
// Fly mode's up / down, -1..1: right trigger or Space up, left trigger or Ctrl down (0 while the menu is open).
float InputFlyVertical();
// The last value the game read for an SDL gamepad axis (0-3 sticks, 4 left trigger, 5 right trigger), for logs.
int InputRawAxis(int axis);
