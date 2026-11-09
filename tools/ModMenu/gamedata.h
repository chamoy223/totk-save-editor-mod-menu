#pragma once
#include <cstdint>
#include <string>
#include <vector>

// Live game data (the values progress.sav is written from), read and written in the game's own memory.
//
// Int values live in one table of 0x28-byte records; each record starts with the same pointer into the game's code
// (kIntRecordType) and holds the value at +0x1C (and a second copy at +0x20 that the game keeps in step).
// A key's record number comes from an open-addressing map of 8-byte (murmur3 hash, record number) entries that sits
// just before the table. Found from the rupee count and checked against 5,516 of 5,518 Int values of a save.
//
// Writing a record changes the game for values the game keeps only here (rupees, flags). Player stats (hearts, max
// hearts, ...) are copied from Link's character every frame, so writes to those are undone at once.
namespace GameData {

// Link's live stats (current/max/yellow hearts). The Int table above only mirrors these; the game owns them in a small
// block of 16-byte records { u64 kPlayerIntRecordType, i32 value, u32 key hash }, found by scanning for the Life record.
int32_t* PlayerInt(const char* key);

// Link's current stamina (1000 per wheel, full = PlayerStatus.MaxStamina). The stamina component lists the game data
// keys it syncs, four hashes in a row (6eecea3a, MaxStamina f9212c74, ExtraStamina 21044752, 19176d73), and the
// current value is the float right after them. That sequence occurs once in the heap. Writing 500 there made the
// wheel refill smoothly back to 1000.
float* Stamina();

// Link's live Zonai battery charge (1000 per cell; full = PlayerStatus.MaxEnergy). Found like Stamina(): the battery
// component's key list (Energy dc0cac64, MaxEnergy afd01d68, ExtraEnergy 1d31a0d0, 3a5cd515), charge at +0x28.
// PlayerStatus.Energy in game data is only a copy refreshed now and then; writing it does nothing live.
float* Battery();

// Link's live meal buff (the game data PlayerStatus.CookBuff* keys are only copies). type = position in the cook-effect
// enum (0 None, 14 AttackUp, 27 AllSpeed, ...), time in frames (30 a second); frames2 is a copy kept alongside.
// *last (optional) = { type, level, full frames } of the last meal eaten. Found like Stamina() by its key list.
struct CookBuffState { int32_t type, level; float frames, frames2; };
CookBuffState* CookBuff(CookBuffState** last = nullptr);

// The Ultrahand / Autobuild settings object (floats; UltraHandMoveRangeFar at +0xd0, CancelFarRange at +0xbc, ...),
// or nullptr while a background lookup runs.
uint8_t* UltrahandParams();

// Durability of weapons, bows and shields that exist as actors (equipped ones, and ones lying around or held by
// enemies). Each has a life holder: u64 0x7003655b20, then three 16-byte records { u64 0x7003675670, i32 value }
// = current durability, max durability, fuse durability (used up first), and at +0x40 the owning actor, whose +0x18
// points to its name. The pouch's Life array is only a copy that's refreshed later. Found by hitting with a fused
// sword (only the fuse value dropped) and shooting a bow (39 -> 38 -> 37 of 45).
struct Gear {
    uintptr_t addr, owner;
    int32_t life, maxLife, extraLife;
    char name[48];
};
std::vector<Gear> GearList();                                       // rescans in the background every few seconds
bool SetGearLife(const Gear& g, int32_t life, int32_t extraLife);  // false if that holder is gone or reused

// True while the PauseMgr has a request of this pause type (murmur3 of its name, e.g. "GamePause" for the pause menu).
bool PauseActive(uint32_t type);  // type 0 = any pause (menus, loading, events)

// The inventory as the game holds it while playing (the lists progress.sav is written from). Array values live in two
// tables like the Int table: IntArray records of 0x40 bytes (code pointer 0x7003941A00) and Str64Array records of 0x90
// bytes (0x7003941F40), each with the count at +0x20/+0x70 and element pointers at +0x28/+0x78 (+0x38/+0x88: a copy).
// Str64 elements are 0x50 bytes with the text at +0xC. Writing a stored item's Life here repairs it: a Traveler's Sword
// set from 1 to 6 came out of the inventory at 6/6.
struct PouchItem {
    int slot;
    int32_t value;  // the requested column (Life for gear, StockNum for stacks)
    char name[64];
};
// Occupied slots of Pouch.<category> with Pouch.<category>.Content.<column>; *capacity = number of slots.
bool PouchList(const char* category, const char* column, std::vector<PouchItem>& out, int* capacity);
bool PouchGear(const char* category, std::vector<PouchItem>& out);  // "Weapon", "Bow" or "Shield"; Life column
bool SetPouchInt(const char* category, const char* column, int slot, int32_t value);
bool SetPouchLife(const char* category, int slot, int32_t life);
// Writing a name into the first empty slot plus its StockNum adds an item live: 10 Star Fragments written into the
// first empty Material slot showed in the inventory at once. An actor that isn't an inventory item (an enemy) shows as
// "MsgNotFound" and locks the pause menu, so only catalog items are offered.
bool SetPouchName(const char* category, int slot, const char* name);
// Any Str64Array element by key (e.g. Pouch.Food.Content.MaterialName, 5 per meal); both copies written.
bool SetStrArray(const char* key, int index, const char* text);
// Names in the occupied slots of Pouch.<category> (slots fill from 0); *capacity = number of slots.
bool PouchNames(const char* category, std::vector<std::string>& out, int* capacity);
// Any IntArray element, by key name, or by raw hash with key = nullptr (for the unnamed pouch columns, e.g. a weapon's
// 0x6796852b). E.g. Pouch.Weapon.ValidNum[0] = usable weapon slots.
bool GetIntArray(const char* key, uint32_t hash, int index, int32_t& value);
// EnumArray elements (murmur3 of the value's name), e.g. Pouch.Weapon.Content.Effect.Type = a weapon's bonus.
// 0x50-byte records starting with 0x7003941B80; data and copy both written.
bool GetEnumArray(const char* key, int index, uint32_t& value);
bool SetEnumArray(const char* key, int index, uint32_t value);
bool SetIntArray(const char* key, uint32_t hash, int index, int32_t value);

// Enum game data, value = murmur3 hash of the value's name. Records are 0x38 bytes starting with 0x7003941B28, value
// at +0x1C and copy at +0x20 (both written). E.g. DungeonState.DungeonNNN: Hidden, Appear, Open, Enter, Clear. Setting
// a visited shrine from Appear to Open live made it a fast travel destination on the map (tested with Jiosin Shrine).
bool GetEnum(const char* key, uint32_t& value);

// Float game data: 0x28-byte records starting with 0x7003941A68, value at +0x1C and copy at +0x20 (both written).
// E.g. PlayerStatus.MaxStamina (1000 per wheel), PlayerStatus.MaxEnergy.
bool GetFloat(const char* key, float& value);
bool SetFloat(const char* key, float value);
bool SetEnum(const char* key, uint32_t value);

// Bool game data: 0x18-byte records starting with 0x70039418E8, value byte at +0x16 and copy at +0x17 (both written).
// A never-visited shrine needs IsVisitLocation.DungeonNNN set as well as Open to show on the map (tested: Jochi-iu).
bool GetBool(const char* key, bool& value);
bool SetBool(const char* key, bool value);

// The world's time scale (1 = normal, bullet time = 0.05), or nullptr if it isn't where it was found. Lowering it slows
// everything, Link included (found by watching values that dropped during mid-air bow aims; tested in-game).
float* WorldSpeed();

// Link's live rigid bodies (up to max), found by the inline name "MainMatterRigidBody" of their body list. Moving them
// with the game's set-transform (guest 0x700025a450, x0 = body, x1 = 3x4 matrix) teleports Link (tested in-game).
int LinkBodies(uint64_t out[], int max);

// Link's actor proc (vtable 0x7003633078, named "Player"), found on the actor ring; 0 while a background lookup
// runs (call again next frame). His player component = *(*(proc + 0x228) + 0x3a8) (FUN_7100bd3698), which points back
// to the proc at +0x18; 0 if anything doesn't check out.
uintptr_t LinkProc();
// Live enemy procs (named Enemy_*, not *Bullet*, state 4-6) within `radius` of `pos` (position vec3 at proc + 0x2b4),
// from a walk of the actor ring. Blocking (a few hundred ms at worst): call it from a background thread.
std::vector<uintptr_t> EnemiesNear(const float pos[3], float radius);

// Reads / writes this process's memory without faulting on a freed or unmapped address (ReadProcessMemory /
// WriteProcessMemory on ourselves); false if any byte couldn't be copied.
bool ReadMem(uintptr_t p, void* out, size_t len);
bool WriteMem(uintptr_t p, const void* in, size_t len);

// The 128-bit perk set (WeaponParam SubType bits) of the melee weapon in Link's hands: the equipped weapon's actor
// nearest to him. nullptr while unknown (a background walk of the actor ring runs at most once a second).
// name / procOut (optional) get its actor name and proc.
uint64_t* HeldWeaponPerks(char* name = nullptr, size_t nameSize = 0, uintptr_t* procOut = nullptr);
uintptr_t LinkPlayerComponent();

// Link's position (x, y up, z; metres), from his main rigid body's matrix.
bool LinkPos(float out[3]);
// The camera's position: the object (code pointers 0x7003737b08 at +0, 0x7003738008 at +0x58, vector at +0x40) first
// taken for Link's position. It sits about 5 m behind and 2 m above him.
bool CameraPos(float out[3]);

uint32_t Hash(const char* key);       // murmur3 x86_32, seed 0
bool Ready();                         // finds the table on first use; false if it isn't there (yet)
int32_t* Int(const char* key);        // live value (read it; write with SetInt), or nullptr
// Writes an Int record's value (+0x1C) AND its copy (+0x20). The game saves from the copy: writing only the value
// changed the HUD but not the save (2026-11-09: +1,000 rupees showed 1,977, the save kept 977).
bool SetInt(const char* key, int32_t value);
const char* Status();                 // what the lookup found, for Settings > Info

}  // namespace GameData
