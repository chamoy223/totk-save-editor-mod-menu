#include "gamedata.h"
#include "gamecall.h"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <memory>
#include <unordered_map>
#include <vector>

#include "menu.h"

namespace GameData {

uint32_t Hash(const char* s) {
    const uint8_t* d = (const uint8_t*)s;
    uint32_t n = (uint32_t)strlen(s), h = 0, k;
    const uint32_t c1 = 0xcc9e2d51, c2 = 0x1b873593;
    uint32_t nb = n & ~3u;
    for (uint32_t i = 0; i < nb; i += 4) {
        memcpy(&k, d + i, 4);
        k *= c1; k = k << 15 | k >> 17; k *= c2; h ^= k; h = h << 13 | h >> 19; h = h * 5 + 0xe6546b64;
    }
    k = 0;
    switch (n & 3) {
        case 3: k ^= (uint32_t)d[nb + 2] << 16; [[fallthrough]];
        case 2: k ^= (uint32_t)d[nb + 1] << 8; [[fallthrough]];
        case 1: k ^= d[nb]; k *= c1; k = k << 15 | k >> 17; k *= c2; h ^= k;
    }
    h ^= n; h ^= h >> 16; h *= 0x85ebca6b; h ^= h >> 13; h *= 0xc2b2ae35; h ^= h >> 16;
    return h;
}

// True if [p, p+len) is committed, readable memory.
// VirtualQuery is slow on the game's big heap blocks: Windows works out the extent of the same-attribute range by
// walking its page tables, and Link's stats / stamina sit in a ~395 MB block where one call took ~730 us (vs ~10 us
// in small blocks). Infinite health plus the Cheats page made dozens of these a frame (fps 166 -> 55-65 with the menu
// open). So ranges found readable are remembered per thread for kReadableCacheMs; the game doesn't release these
// blocks while playing, and pointer chains are still read with SafeRead (ReadProcessMemory) where they can move.
static const unsigned long long kReadableCacheMs = 1000;
struct ReadableRange { uintptr_t lo, hi; unsigned long long until; };
static thread_local ReadableRange t_readable[8];
static thread_local unsigned t_readableNext;

static bool Readable(uintptr_t p, size_t len) {
    unsigned long long now = GetTickCount64();
    for (const ReadableRange& r : t_readable)
        if (now < r.until && p >= r.lo && p + len <= r.hi) return true;
    uintptr_t q = p;
    size_t left = len;
    while (left) {
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery((void*)q, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) || !mbi.Protect)
            return false;
        uintptr_t end = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
        if (q == p && end >= p + len)  // one range covers it all: remember that range
            t_readable[t_readableNext++ % 8] = {(uintptr_t)mbi.BaseAddress, end, now + kReadableCacheMs};
        size_t chunk = end - q < left ? end - q : left;
        q += chunk; left -= chunk;
    }
    return true;
}

// Calls `fn(bytes, address)` for each heap address at 8-byte steps starting `phase` bytes into each 8-byte word,
// with at least 24 readable bytes; stops at the first address fn accepts. Memory is copied in chunks with
// ReadProcessMemory, so a block the game frees during the scan is skipped instead of crashing (scans run on their
// own thread while the game keeps going).
template <class Fn> static uintptr_t ScanHeap(uintptr_t phase, Fn fn) {
    static thread_local std::unique_ptr<uint8_t[]> buf(new uint8_t[(1 << 20) + 32]);
    const size_t chunk = 1 << 20;
    for (uintptr_t p = 0x100000000; p < 0x400000000;) {
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery((void*)p, &mbi, sizeof mbi)) break;
        uintptr_t base = (uintptr_t)mbi.BaseAddress, end = base + mbi.RegionSize;
        if (mbi.State == MEM_COMMIT && (mbi.Protect & (PAGE_READWRITE | PAGE_READONLY)) && !(mbi.Protect & PAGE_GUARD))
            for (uintptr_t c = (base + 7) & ~7ull; c < end; c += chunk) {
                size_t len = end - c < chunk + 24 ? end - c : chunk + 24;
                SIZE_T got = 0;
                if (!ReadProcessMemory(GetCurrentProcess(), (void*)c, buf.get(), len, &got) || got < 24) continue;
                for (size_t o = phase; o + 24 <= got && o < chunk; o += 8)
                    if (fn(buf.get() + o, c + o)) return c + o;
            }
        p = end;
    }
    return 0;
}

static long long NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Something found by scanning the game's memory. Scans run on a background thread so a frame never waits for one;
// until a scan succeeds the value just isn't available. A failed scan is retried after kRetryMs.
struct Finder {
    std::atomic<uintptr_t> addr{0};
    std::atomic<bool> busy{false};
    std::atomic<long long> lastScan{-1000000};
};
static const long long kRetryMs = 8000;

static uintptr_t Use(Finder& f, bool (*valid)(uintptr_t), uintptr_t (*scan)(), const char* what) {
    uintptr_t a = f.addr.load();
    if (a && valid(a)) return a;
    if (a) { f.addr = 0; Log("%s moved, looking again", what); }
    long long now = NowMs();
    if (!f.busy && now - f.lastScan >= kRetryMs) {
        f.busy = true;
        f.lastScan = now;
        std::thread([&f, scan, what] {
            uintptr_t r = scan();
            Log("%s: %s 0x%llx", what, r ? "found at" : "not found,", (unsigned long long)r);
            f.addr = r;
            f.lastScan = NowMs();
            f.busy = false;
        }).detach();
    }
    return 0;
}

// ---------- Int game data table ----------
static const uint64_t kIntRecordType = 0x70039419a8;  // pointer at the start of every Int record (game code, fixed address)
static const uint32_t kIntRecord = 0x28, kIntValue = 0x1c;
static const uintptr_t kKnownIntTable = 0x1ae5d4f10;   // where the table was in every run so far (checked first)
static const uintptr_t kMapWindow = 0x40000;          // the key map sits in the bytes just before the table

static Finder g_table;
static std::atomic<uint32_t> g_count;
static std::mutex g_cacheLock;
static std::unordered_map<uint32_t, int32_t*> g_cache;
static char g_status[160] = "looking...";

static bool IsTableStart(uintptr_t p) {
    if (!Readable(p - kIntRecord, kIntRecord * 64 + kIntRecord)) return false;
    if (*(uint64_t*)(p - kIntRecord) == kIntRecordType) return false;  // not the first record
    for (int i = 0; i < 64; i++) if (*(uint64_t*)(p + i * kIntRecord) != kIntRecordType) return false;
    return true;
}

static bool TableStillThere(uintptr_t p) { return Readable(p, 8) && *(uint64_t*)p == kIntRecordType; }

static uintptr_t ScanTable() {
    uintptr_t found = IsTableStart(kKnownIntTable) ? kKnownIntTable
                    : ScanHeap(0, [](const uint8_t* b, uintptr_t q) { return *(const uint64_t*)b == kIntRecordType && IsTableStart(q); });
    if (!found) { snprintf(g_status, sizeof g_status, "Int table not found"); return 0; }
    uint32_t n = 0;
    while (Readable(found + (uintptr_t)n * kIntRecord, 8) && *(uint64_t*)(found + (uintptr_t)n * kIntRecord) == kIntRecordType) n++;
    g_count = n;
    { std::lock_guard<std::mutex> lk(g_cacheLock); g_cache.clear(); }
    snprintf(g_status, sizeof g_status, "Int table at 0x%llx, %u records", (unsigned long long)found, n);
    return found;
}

bool Ready() { return Use(g_table, TableStillThere, ScanTable, "game data table") != 0; }

int32_t* Int(const char* key) {
    uintptr_t table = Use(g_table, TableStillThere, ScanTable, "game data table");
    if (!table) return nullptr;
    uint32_t h = Hash(key);
    std::lock_guard<std::mutex> lk(g_cacheLock);
    if (auto it = g_cache.find(h); it != g_cache.end()) return it->second;
    uintptr_t from = table - kMapWindow;
    if (!Readable(from, kMapWindow)) return nullptr;
    int32_t* result = nullptr;
    for (uintptr_t e = table - 8; e >= from; e -= 8) {
        uint32_t eh = *(uint32_t*)e, idx = *(uint32_t*)(e + 4);
        if (eh == h && idx < g_count) { result = (int32_t*)(table + (uintptr_t)idx * kIntRecord + kIntValue); break; }
    }
    if (!result) Log("game data: key %s not found", key);
    g_cache[h] = result;
    return result;
}

static bool SafeWrite(uintptr_t p, const void* in, size_t len);
bool SetInt(const char* key, int32_t value) {
    int32_t* v = Int(key);
    return v && SafeWrite((uintptr_t)v, &value, 4) && SafeWrite((uintptr_t)(v + 1), &value, 4);  // value +0x1C, copy +0x20
}

// ---------- Link's live stats ----------
static const uint64_t kPlayerIntRecordType = 0x700368e850;
static Finder g_life;  // record of PlayerStatus.Life; the block's other records follow it

static bool IsLifeRecord(uintptr_t p) {
    static const uint32_t life = Hash("PlayerStatus.Life");
    return Readable(p, 16) && *(uint64_t*)p == kPlayerIntRecordType && *(uint32_t*)(p + 12) == life;
}

static uintptr_t ScanLife() {
    static const uint32_t life = Hash("PlayerStatus.Life");
    return ScanHeap(0, [](const uint8_t* b, uintptr_t) { return *(const uint64_t*)b == kPlayerIntRecordType && *(const uint32_t*)(b + 12) == life; });
}

int32_t* PlayerInt(const char* key) {
    uintptr_t rec = Use(g_life, IsLifeRecord, ScanLife, "player stats");
    if (!rec) return nullptr;
    uint32_t h = Hash(key);
    for (int i = 0; i < 8; i++) {  // the block: Life, MaxLife, ExtraLife, ...
        uintptr_t r = rec + i * 16;
        if (!Readable(r, 16) || *(uint64_t*)r != kPlayerIntRecordType) break;
        if (*(uint32_t*)(r + 12) == h) return (int32_t*)(r + 8);
    }
    return nullptr;
}

// ---------- Stamina ----------
static const uint32_t kStaminaKeys[4] = {0x6eecea3a, 0xf9212c74, 0x21044752, 0x19176d73};
static Finder g_stamina;  // start of the four-hash key list; the value follows it

static bool IsStaminaKeys(uintptr_t p) { return Readable(p, 20) && !memcmp((void*)p, kStaminaKeys, sizeof kStaminaKeys); }

static uintptr_t ScanStamina() {
    auto match = [](const uint8_t* b, uintptr_t) { return *(const uint32_t*)b == kStaminaKeys[0] && !memcmp(b, kStaminaKeys, sizeof kStaminaKeys); };
    uintptr_t r = ScanHeap(0, match);  // the list is 4-byte aligned: try both halves of each 8-byte word
    return r ? r : ScanHeap(4, match);
}

float* Stamina() {
    uintptr_t keys = Use(g_stamina, IsStaminaKeys, ScanStamina, "stamina");
    return keys ? (float*)(keys + 16) : nullptr;
}

// ---------- Zonai battery ----------
// Like stamina: Link's battery component lists the game data keys it syncs, four hashes in a row (PlayerStatus.Energy
// dc0cac64, MaxEnergy afd01d68, ExtraEnergy 1d31a0d0, 3a5cd515), then u32 1, a rate (150.0), a timestep, and three
// copies of the charge at keys +0x20 / +0x28 / +0x30 (1000 per cell). +0x28 is the live one: writing 6000 there pulled
// the other two along and the battery recharged from it (6064 -> 6971 in 1.5 s); writes to +0x20 / +0x30 were undone,
// and PlayerStatus.Energy in game data stayed at 12000 throughout (it's only refreshed now and then). Found once in
// the heap (0x17aa11f8c that run, 4-byte aligned), next to a position vector.
static const uint32_t kBatteryKeys[4] = {0xdc0cac64, 0xafd01d68, 0x1d31a0d0, 0x3a5cd515};
static Finder g_battery;

static bool IsBatteryKeys(uintptr_t p) { return Readable(p, 0x2c) && !memcmp((void*)p, kBatteryKeys, sizeof kBatteryKeys); }

static uintptr_t ScanBattery() {
    auto match = [](const uint8_t* b, uintptr_t) { return *(const uint32_t*)b == kBatteryKeys[0] && !memcmp(b, kBatteryKeys, sizeof kBatteryKeys); };
    uintptr_t r = ScanHeap(0, match);
    return r ? r : ScanHeap(4, match);
}

float* Battery() {
    uintptr_t keys = Use(g_battery, IsBatteryKeys, ScanBattery, "battery");
    return keys ? (float*)(keys + 0x28) : nullptr;
}

// ---------- Meal buff ----------
// Like stamina: Link's meal-buff component lists the game data keys it syncs, three hashes in a row
// (PlayerStatus.CookBuff 9a88e165, CookBuffLv bd8f37d1, CookBuffTime c5fd29b8). The live buff sits 0x58 bytes before
// them: { i32 type (position in the cook-effect enum, 14 = AttackUp), i32 level, float frames left, float copy };
// keys - 0x14 holds { type, level, full frames } of the last meal eaten. Time is in frames (30 a second: a 30 min meal
// read 54000 and counted down ~30/s). Game data's CookBuff* are copies (a write there was put back at once); writes
// here held, game data and the HUD ("Attack Up 29:12") followed, type 0 removed the buff, and writing a new one from
// nothing showed "Speed Up 09:58" (tested 2026-11-08, 0x16105740c that run, right before Link's actor pointer).
static const uint32_t kCookBuffKeys[3] = {0x9a88e165, 0xbd8f37d1, 0xc5fd29b8};
static Finder g_cookBuff;

static bool IsCookBuffKeys(uintptr_t p) { return Readable(p - 0x58, 0x64) && !memcmp((void*)p, kCookBuffKeys, sizeof kCookBuffKeys); }

static uintptr_t ScanCookBuff() {
    auto match = [](const uint8_t* b, uintptr_t) { return *(const uint32_t*)b == kCookBuffKeys[0] && !memcmp(b, kCookBuffKeys, sizeof kCookBuffKeys); };
    uintptr_t r = ScanHeap(0, match);
    return r ? r : ScanHeap(4, match);
}

CookBuffState* CookBuff(CookBuffState** last) {
    uintptr_t keys = Use(g_cookBuff, IsCookBuffKeys, ScanCookBuff, "meal buff");
    if (!keys) return nullptr;
    if (last) *last = (CookBuffState*)(keys - 0x14);
    return (CookBuffState*)(keys - 0x58);
}

// ---------- Ultrahand / Autobuild parameters ----------
// One object (code pointer 0x7003694c88 at +0, 0x7002d027d8 at +8) holds the Ultrahand and Autobuild settings, loaded
// by FUN_7100bb5898 (names -> offsets: UltraHandMoveRangeFar +0xd0, Near +0xd8, Upper +0xdc, Lower +0xd4, Cancel
// Far/Back/Upper/Lower +0xbc/+0xb8/+0xcc/+0xc0, CancelNotice +0xc8, ...; defaults at 0x7002d0a1d0). Found once in the
// heap (0x363b016c0 that run); values written there from outside held.
static const uint64_t kUltrahandParamsType = 0x7003694c88;
static Finder g_ultrahand;

static bool IsUltrahandParams(uintptr_t p) {
    return Readable(p, 0x110) && *(uint64_t*)p == kUltrahandParamsType && *(uint64_t*)(p + 8) == 0x7002d027d8;
}

static uintptr_t ScanUltrahand() {
    return ScanHeap(0, [](const uint8_t* b, uintptr_t q) { return *(const uint64_t*)b == kUltrahandParamsType && IsUltrahandParams(q); });
}

uint8_t* UltrahandParams() { return (uint8_t*)Use(g_ultrahand, IsUltrahandParams, ScanUltrahand, "ultrahand params"); }

static bool SafeRead(uintptr_t p, void* out, size_t len) {
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), (void*)p, out, len, &got) && got == len;
}

static bool SafeWrite(uintptr_t p, const void* in, size_t len) {
    SIZE_T done = 0;
    return WriteProcessMemory(GetCurrentProcess(), (void*)p, in, len, &done) && done == len;
}

bool ReadMem(uintptr_t p, void* out, size_t len) { return SafeRead(p, out, len); }
bool WriteMem(uintptr_t p, const void* in, size_t len) { return SafeWrite(p, in, len); }

// ---------- Array game data (inventory lists) ----------
// Like the Int table: a run of fixed-size records that all start with the same code pointer, right after an
// open-addressing map of (hash, record number). Each record holds the element count and two pointers to the
// elements (current values, and a copy the game keeps in step).
struct ArrayTable {
    uint64_t type;
    uint32_t stride, countAt, dataAt, copyAt;
    Finder f;
    std::atomic<uint32_t> records{0};
    std::mutex lock;
    std::unordered_map<uint32_t, uint32_t> index;  // key hash -> record number (~0u = not in the map)
};
static ArrayTable g_intArrays{0x7003941a00, 0x40, 0x20, 0x28, 0x38};
static ArrayTable g_strArrays{0x7003941f40, 0x90, 0x70, 0x78, 0x88};  // Str64Array; elements are 0x50 bytes, text at +0xC
// Enum values: 0x38-byte records, default at +0x18, value at +0x1C, copy at +0x20 (each the murmur3 hash of the
// value's name). Not an array table, but found and looked up the same way.
static ArrayTable g_enums{0x7003941b28, 0x38, 0, 0, 0};
// Bool values: 0x18-byte records, value byte at +0x16 and copy at +0x17.
static ArrayTable g_bools{0x70039418e8, 0x18, 0, 0, 0};
// Float values: 0x28-byte records like the Int table's, default at +0x18, value at +0x1C, copy at +0x20. 56 records;
// that run at 0x18a873588, PlayerStatus.MaxEnergy = record 0x23, MaxStamina = 0x24.
static ArrayTable g_floats{0x7003941a68, 0x28, 0, 0, 0};
// EnumArray: 0x50-byte records, default +0x18, count +0x20, elements +0x28, copy +0x38, then the allowed values
// (count +0x40, list +0x48). That run at 0x18a89ed80; Pouch.Weapon.Content.Effect.Type = record 22 (40 elements, 12
// allowed values: None, AttackUp, ...).
static ArrayTable g_enumArrays{0x7003941b80, 0x50, 0x20, 0x28, 0x38};

static bool IsRunStart(uintptr_t p, uint64_t type, uint32_t stride) {
    if (!Readable(p - stride, stride * 17)) return false;
    if (*(uint64_t*)(p - stride) == type) return false;
    for (int i = 0; i < 16; i++) if (*(uint64_t*)(p + i * stride) != type) return false;
    return true;
}

template <ArrayTable& T> static bool ArrStillThere(uintptr_t p) { return Readable(p, 8) && *(uint64_t*)p == T.type; }

template <ArrayTable& T> static uintptr_t ScanArr() {
    uintptr_t found = ScanHeap(0, [](const uint8_t* b, uintptr_t q) { return *(const uint64_t*)b == T.type && IsRunStart(q, T.type, T.stride); });
    if (!found) return 0;
    uint32_t n = 0;
    while (Readable(found + (uintptr_t)n * T.stride, 8) && *(uint64_t*)(found + (uintptr_t)n * T.stride) == T.type) n++;
    T.records = n;
    std::lock_guard<std::mutex> lk(T.lock);
    T.index.clear();
    return found;
}

struct ArrayRef { uintptr_t data, copy; uint32_t count; };

// Address of the record for `key` (or, with key = nullptr, for hash `h`) in table T, or 0.
template <ArrayTable& T> static uintptr_t Record(const char* key, uint32_t h = 0) {
    const char* what = T.type == g_intArrays.type ? "IntArray table" : T.type == g_strArrays.type ? "Str64Array table"
                     : T.type == g_enums.type ? "Enum table" : T.type == g_floats.type ? "Float table"
                     : T.type == g_enumArrays.type ? "EnumArray table" : "Bool table";
    uintptr_t table = Use(T.f, ArrStillThere<T>, ScanArr<T>, what);
    if (!table) return 0;
    char hashName[16];
    if (key) h = Hash(key);
    else { snprintf(hashName, sizeof hashName, "0x%08x", h); key = hashName; }
    uint32_t idx;
    {
        std::lock_guard<std::mutex> lk(T.lock);
        auto it = T.index.find(h);
        if (it != T.index.end()) idx = it->second;
        else {
            idx = ~0u;
            uintptr_t from = table - kMapWindow;
            if (!Readable(from, kMapWindow)) return 0;
            for (uintptr_t e = table - 8; e >= from; e -= 8)
                if (*(uint32_t*)e == h && *(uint32_t*)(e + 4) < T.records) { idx = *(uint32_t*)(e + 4); break; }
            if (idx == ~0u) Log("game data: %s not found", key);
            T.index[h] = idx;
        }
    }
    return idx == ~0u ? 0 : table + (uintptr_t)idx * T.stride;
}

template <ArrayTable& T> static bool Arr(const char* key, ArrayRef& out, uint32_t h = 0) {
    uintptr_t rec = Record<T>(key, h);
    uint8_t r[0x90];
    if (!rec || !SafeRead(rec, r, T.stride) || *(uint64_t*)r != T.type) return false;
    out.count = *(uint32_t*)(r + T.countAt);
    out.data = *(uint64_t*)(r + T.dataAt);
    out.copy = *(uint64_t*)(r + T.copyAt);
    return out.count > 0 && out.count <= 4096;
}

bool GetFloat(const char* key, float& value) {
    uintptr_t rec = Record<g_floats>(key);
    uint8_t r[0x28];
    if (!rec || !SafeRead(rec, r, sizeof r) || *(uint64_t*)r != g_floats.type) return false;
    memcpy(&value, r + 0x1c, 4);
    return true;
}

bool SetFloat(const char* key, float value) {
    uintptr_t rec = Record<g_floats>(key);
    uint64_t type = 0;
    if (!rec || !SafeRead(rec, &type, 8) || type != g_floats.type) return false;
    return SafeWrite(rec + 0x1c, &value, 4) && SafeWrite(rec + 0x20, &value, 4);
}

bool GetEnum(const char* key, uint32_t& value) {
    uintptr_t rec = Record<g_enums>(key);
    uint8_t r[0x38];
    if (!rec || !SafeRead(rec, r, sizeof r) || *(uint64_t*)r != g_enums.type) return false;
    value = *(uint32_t*)(r + 0x1c);
    return true;
}

bool SetEnum(const char* key, uint32_t value) {
    uintptr_t rec = Record<g_enums>(key);
    uint64_t type = 0;
    if (!rec || !SafeRead(rec, &type, 8) || type != g_enums.type) return false;
    return SafeWrite(rec + 0x1c, &value, 4) && SafeWrite(rec + 0x20, &value, 4);
}

bool GetBool(const char* key, bool& value) {
    uintptr_t rec = Record<g_bools>(key);
    uint8_t r[0x18];
    if (!rec || !SafeRead(rec, r, sizeof r) || *(uint64_t*)r != g_bools.type) return false;
    value = r[0x16] != 0;
    return true;
}

bool SetBool(const char* key, bool value) {
    uintptr_t rec = Record<g_bools>(key);
    uint64_t type = 0;
    uint8_t v[2] = {(uint8_t)value, (uint8_t)value};
    if (!rec || !SafeRead(rec, &type, 8) || type != g_bools.type) return false;
    return SafeWrite(rec + 0x16, v, 2);
}

bool PouchList(const char* category, const char* column, std::vector<PouchItem>& out, int* capacity) {
    char key[64];
    ArrayRef names, col;
    snprintf(key, sizeof key, "Pouch.%s.Content.Name", category);
    if (!Arr<g_strArrays>(key, names)) return false;
    snprintf(key, sizeof key, "Pouch.%s.Content.%s", category, column);
    if (!Arr<g_intArrays>(key, col) || col.count != names.count) return false;
    std::vector<int32_t> values(col.count);
    if (!SafeRead(col.data, values.data(), col.count * 4)) return false;
    if (capacity) *capacity = (int)names.count;
    out.clear();
    for (uint32_t i = 0; i < names.count; i++) {
        PouchItem it{};
        it.slot = (int)i;
        if (!SafeRead(names.data + (uintptr_t)i * 0x50 + 0xc, it.name, sizeof it.name - 1)) return false;
        if (!it.name[0]) break;  // slots fill from 0
        it.value = values[i];
        out.push_back(it);
    }
    return true;
}

bool PouchGear(const char* category, std::vector<PouchItem>& out) { return PouchList(category, "Life", out, nullptr); }

bool SetPouchInt(const char* category, const char* column, int slot, int32_t value) {
    char key[64];
    ArrayRef a;
    snprintf(key, sizeof key, "Pouch.%s.Content.%s", category, column);
    if (!Arr<g_intArrays>(key, a) || slot < 0 || (uint32_t)slot >= a.count) return false;
    return SafeWrite(a.data + slot * 4, &value, 4) && SafeWrite(a.copy + slot * 4, &value, 4);
}

bool SetPouchLife(const char* category, int slot, int32_t life) { return SetPouchInt(category, "Life", slot, life); }

bool PouchNames(const char* category, std::vector<std::string>& out, int* capacity) {
    char key[64];
    ArrayRef names;
    snprintf(key, sizeof key, "Pouch.%s.Content.Name", category);
    if (!Arr<g_strArrays>(key, names)) return false;
    if (capacity) *capacity = (int)names.count;
    out.clear();
    for (uint32_t i = 0; i < names.count; i++) {
        char name[65] = {};
        if (!SafeRead(names.data + (uintptr_t)i * 0x50 + 0xc, name, 64)) return false;
        if (!name[0]) break;  // slots fill from 0
        out.push_back(name);
    }
    return true;
}

bool GetEnumArray(const char* key, int index, uint32_t& value) {
    ArrayRef a;
    if (!Arr<g_enumArrays>(key, a) || index < 0 || (uint32_t)index >= a.count) return false;
    return SafeRead(a.data + index * 4, &value, 4);
}

bool SetEnumArray(const char* key, int index, uint32_t value) {
    ArrayRef a;
    if (!Arr<g_enumArrays>(key, a) || index < 0 || (uint32_t)index >= a.count) return false;
    return SafeWrite(a.data + index * 4, &value, 4) && SafeWrite(a.copy + index * 4, &value, 4);
}

bool GetIntArray(const char* key, uint32_t hash, int index, int32_t& value) {
    ArrayRef a;
    if (!Arr<g_intArrays>(key, a, hash) || index < 0 || (uint32_t)index >= a.count) return false;
    return SafeRead(a.data + index * 4, &value, 4);
}

bool SetIntArray(const char* key, uint32_t hash, int index, int32_t value) {
    ArrayRef a;
    if (!Arr<g_intArrays>(key, a, hash) || index < 0 || (uint32_t)index >= a.count) return false;
    return SafeWrite(a.data + index * 4, &value, 4) && SafeWrite(a.copy + index * 4, &value, 4);
}

bool SetPouchName(const char* category, int slot, const char* name) {
    char key[64], buf[64] = {};
    ArrayRef a;
    snprintf(key, sizeof key, "Pouch.%s.Content.Name", category);
    if (!Arr<g_strArrays>(key, a) || slot < 0 || (uint32_t)slot >= a.count) return false;
    strncpy(buf, name, sizeof buf - 1);
    uintptr_t off = (uintptr_t)slot * 0x50 + 0xc;
    return SafeWrite(a.data + off, buf, sizeof buf) && SafeWrite(a.copy + off, buf, sizeof buf);
}

bool SetStrArray(const char* key, int index, const char* text) {
    char buf[64] = {};
    ArrayRef a;
    if (!Arr<g_strArrays>(key, a) || index < 0 || (uint32_t)index >= a.count) return false;
    strncpy(buf, text, sizeof buf - 1);
    uintptr_t off = (uintptr_t)index * 0x50 + 0xc;
    return SafeWrite(a.data + off, buf, sizeof buf) && SafeWrite(a.copy + off, buf, sizeof buf);
}

// ---------- The actor ring ----------
static const uint64_t kProcType = 0x7003633078;  // actor procs: name pointer +0x18, state +0x24, components +0x228
// Every actor (vtable kActorType, at proc + 8) is on one ring through its node at +0x10 (prev) / +0x18 (next), and
// points back to its proc at +0xF0. A walk around the ring (~4,500 nodes, ~1,100 with procs) replaces a scan of the
// whole heap (3.2 GB, which cost frame rate when repeated every few seconds). The start node comes from the first proc
// a heap scan meets (the scan stops there), and is dropped when a walk doesn't come back round to it.
static const uint64_t kActorType = 0x70039012f8;
static std::atomic<uintptr_t> g_ringStart{0};

static uintptr_t FindRingStart() {
    uintptr_t proc = ScanHeap(0, [](const uint8_t* b, uintptr_t q) {
        uintptr_t actor = 0;
        uint64_t vt = 0;
        return *(const uint64_t*)b == kProcType && SafeRead(q + 8, &actor, 8) && SafeRead(actor, &vt, 8) && vt == kActorType;
    });
    uintptr_t actor = 0;
    return proc && SafeRead(proc + 8, &actor, 8) ? actor + 0x10 : 0;
}

// Calls fn(proc) for every actor's proc; false if the ring couldn't be walked all the way round.
template <class Fn> static bool WalkActors(Fn fn) {
    uintptr_t start = g_ringStart;
    if (!start) start = g_ringStart = FindRingStart();
    if (!start) return false;
    uintptr_t node = start;
    for (int steps = 0; steps < 100000; steps++) {
        uintptr_t next = 0;
        if (!SafeRead(node + 0x18, &next, 8) || !next) break;
        if (next == start) return true;
        uint64_t vt = 0;
        uintptr_t proc = 0;
        if (SafeRead(next - 0x10, &vt, 8) && vt == kActorType && SafeRead(next - 0x10 + 0xf0, &proc, 8) && proc) fn(proc);
        node = next;
    }
    g_ringStart = 0;  // broken or not a ring from here: find a fresh start next time
    return false;
}

std::vector<uintptr_t> EnemiesNear(const float pos[3], float radius) {
    std::vector<uintptr_t> out;
    float r2 = radius * radius;
    WalkActors([&](uintptr_t proc) {
        uint64_t vt = 0;
        uintptr_t name = 0;
        uint32_t state = 0;
        char n[48] = {};
        float p[3];
        if (!SafeRead(proc, &vt, 8) || vt != kProcType || !SafeRead(proc + 0x18, &name, 8) || !name) return;
        if (!SafeRead(name, n, sizeof n - 1) || strncmp(n, "Enemy_", 6) || strstr(n, "Bullet")) return;
        if (!SafeRead(proc + 0x24, &state, 4) || state < 4 || state > 6) return;  // live (4 awake, 5 asleep, 6)
        if (!SafeRead(proc + 0x2b4, p, sizeof p)) return;
        float dx = p[0] - pos[0], dy = p[1] - pos[1], dz = p[2] - pos[2];
        if (dx * dx + dy * dy + dz * dz <= r2) out.push_back(proc);
    });
    return out;
}

// Link's actor proc: the one named "Player". Cached and re-checked on every call; when it's missing, a walk of the
// actor ring runs on a background thread (the first walk may need a heap scan for its start), at most every 2 s.
static std::atomic<uintptr_t> g_linkProc{0};
static std::atomic<bool> g_linkProcBusy{false};
static std::atomic<long long> g_linkProcLast{-100000};

static bool IsLinkProc(uintptr_t p) {
    uint64_t vt = 0;
    uintptr_t name = 0;
    char n[8] = {};
    return p && SafeRead(p, &vt, 8) && vt == kProcType && SafeRead(p + 0x18, &name, 8) && name && SafeRead(name, n, 7) &&
           !strcmp(n, "Player");
}

uintptr_t LinkProc() {
    uintptr_t p = g_linkProc;
    if (IsLinkProc(p)) return p;
    if (!g_linkProcBusy && NowMs() - g_linkProcLast >= 2000) {
        g_linkProcBusy = true;
        g_linkProcLast = NowMs();
        std::thread([] {
            uintptr_t found = 0;
            WalkActors([&found](uintptr_t proc) { if (!found && IsLinkProc(proc)) found = proc; });
            if (found && found != g_linkProc) Log("Link's actor: %llx", (unsigned long long)found);
            g_linkProc = found;
            g_linkProcBusy = false;
        }).detach();
    }
    return 0;
}

uintptr_t LinkPlayerComponent() {
    uintptr_t proc = LinkProc(), comps = 0, player = 0;
    if (!proc || !SafeRead(proc + 0x228, &comps, 8) || !comps || !SafeRead(comps + 0x3a8, &player, 8)) return 0;
    uintptr_t back = 0;  // the player component points back to its actor at +0x18
    return player && SafeRead(player + 0x18, &back, 8) && back == proc ? player : 0;
}

// ---------- Held weapon's perks ----------
// Each weapon's WeaponParam SubType list ("ChargeSpeedUp", "DecreaseChargeAttackStamina", ...) is kept on the weapon
// actor as a 128-bit set: weapon component = *(components + 0x208), an object with vtable 0x7003633db8 at +0x458 and
// the bits at +0x498 (bit = position in the sead enum at Ghidra 0x7103652e00: Rod 0, ..., ChargeSpeedUp 53, ...).
// Found live 2026-11-09: a Strong Zonaite Longsword's set was exactly bits 48 / 73 / 80 (its ZonauEnergyEfficiencyUp,
// ZonauDamageUp, BluntWithAnyAttachment). Bits written there from outside stayed. Two actors had that name: the one in
// Link's hands (at his position) and an inventory copy at the world origin, so the held one = the equipped weapon's
// name (Pouch.Weapon.EquipIndex) nearest to Link, within 3 m.
static const uint64_t kWeaponPerkObj = 0x7003633db8;
static std::atomic<uintptr_t> g_heldWeapon{0};
static std::atomic<bool> g_heldBusy{false};
static std::atomic<long long> g_heldLast{-100000};

// A melee weapon actor (sword, claymore, spear): what can carry the perks. Bows, shields, quivers and sheaths can't.
static bool IsMeleeName(const char* n) {
    return !strncmp(n, "Weapon_Sword_", 13) || !strncmp(n, "Weapon_Lsword_", 14) || !strncmp(n, "Weapon_Spear_", 13);
}

// `want` empty = any melee weapon; `got` (64 bytes) receives the actor's name.
static bool ProcNear(uintptr_t proc, const char* want, const float link[3], float* dist2, char* got = nullptr) {
    uint64_t vt = 0;
    uintptr_t name = 0;
    uint32_t state = 0;
    char n[64] = {};
    float p[3];
    if (!SafeRead(proc, &vt, 8) || vt != kProcType || !SafeRead(proc + 0x18, &name, 8) || !name) return false;
    if (!SafeRead(name, n, sizeof n - 1) || (want[0] ? strcmp(n, want) != 0 : !IsMeleeName(n))) return false;
    if (got) memcpy(got, n, sizeof n);
    if (!SafeRead(proc + 0x24, &state, 4) || state < 4 || state > 6 || !SafeRead(proc + 0x2b4, p, sizeof p)) return false;
    float dx = p[0] - link[0], dy = p[1] - link[1], dz = p[2] - link[2];
    *dist2 = dx * dx + dy * dy + dz * dz;
    return *dist2 <= 9.0f;
}

static uint64_t* PerkBits(uintptr_t proc) {
    uintptr_t comps = 0, weapon = 0;
    uint64_t vt = 0;
    if (!SafeRead(proc + 0x228, &comps, 8) || !comps || !SafeRead(comps + 0x208, &weapon, 8) || !weapon) return nullptr;
    if (!SafeRead(weapon + 0x458, &vt, 8) || vt != kWeaponPerkObj || !Readable(weapon + 0x498, 16)) return nullptr;
    return (uint64_t*)(weapon + 0x498);
}

// The equipped weapon's name, when Pouch.Weapon.EquipIndex says (it read -1 in a 2026-11-21 save while Link had
// Weapon_Sword_108 on his back, which kept the perks from ever finding his weapon); otherwise "" = the nearest melee
// weapon within 3 m of Link.
uint64_t* HeldWeaponPerks(char* name, size_t nameSize, uintptr_t* procOut) {
    uintptr_t link = LinkProc();
    if (!link) return nullptr;
    int32_t slot = -1;
    std::vector<std::string> names;
    std::string want;
    if (GetIntArray("Pouch.Weapon.EquipIndex", 0, 0, slot) && slot >= 0 && PouchNames("Weapon", names, nullptr) &&
        slot < (int)names.size())
        want = names[slot];
    float lp[3], d2;
    if (!SafeRead(link + 0x2b4, lp, sizeof lp)) return nullptr;
    uintptr_t p = g_heldWeapon;
    char got[64] = {};
    if (p && ProcNear(p, want.c_str(), lp, &d2, got)) {
        if (name) snprintf(name, nameSize, "%s", got);
        if (procOut) *procOut = p;
        return PerkBits(p);
    }
    if (!g_heldBusy && NowMs() - g_heldLast >= 1000) {
        g_heldBusy = true;
        g_heldLast = NowMs();
        std::thread([want, l0 = lp[0], l1 = lp[1], l2 = lp[2]] {
            float link[3] = {l0, l1, l2}, best = 1e9f, d;
            uintptr_t found = 0;
            char n[64] = {}, foundName[64] = {};
            WalkActors([&](uintptr_t proc) {
                if (ProcNear(proc, want.c_str(), link, &d, n) && d < best && PerkBits(proc)) { best = d; found = proc; memcpy(foundName, n, sizeof n); }
            });
            if (found && found != g_heldWeapon)
                Log("held weapon: %s, actor %llx%s", foundName, (unsigned long long)found, want.empty() ? " (nearest; no equip index)" : "");
            g_heldWeapon = found;
            g_heldBusy = false;
        }).detach();
    }
    return nullptr;
}

// ---------- Gear durability ----------
static const uint64_t kLifeHolder = 0x7003655b20, kLifeRecord = 0x7003675670;
static const long long kGearRescanMs = 2000;  // a walk of the actor ring (cheap); weapons come and go as you swap them

// Reads the life holder at p; true if it is one and its actor is named Weapon_* (weapons, bows and shields).
static bool ReadGear(uintptr_t p, Gear& g) {
    uint8_t b[0x48];
    if (!SafeRead(p, b, sizeof b)) return false;
    if (*(uint64_t*)b != kLifeHolder || *(uint64_t*)(b + 0x08) != kLifeRecord || *(uint64_t*)(b + 0x18) != kLifeRecord ||
        *(uint64_t*)(b + 0x28) != kLifeRecord)
        return false;
    uintptr_t owner = *(uint64_t*)(b + 0x40), name = 0;
    memset(g.name, 0, sizeof g.name);
    if (!SafeRead(owner + 0x18, &name, 8) || !SafeRead(name, g.name, 8) || memcmp(g.name, "Weapon_", 7)) return false;
    SafeRead(name, g.name, sizeof g.name - 1);  // may stop short at a page end; the prefix is already checked
    g.name[sizeof g.name - 1] = 0;
    g.addr = p;
    g.owner = owner;
    g.life = *(int32_t*)(b + 0x10);
    g.maxLife = *(int32_t*)(b + 0x20);
    g.extraLife = *(int32_t*)(b + 0x30);
    return true;
}

static std::mutex g_gearLock;
static std::vector<uintptr_t> g_gear;
static std::atomic<bool> g_gearBusy{false};
static std::atomic<long long> g_gearLast{-1000000};

std::vector<Gear> GearList() {
    if (!g_gearBusy && NowMs() - g_gearLast >= kGearRescanMs) {
        g_gearBusy = true;
        g_gearLast = NowMs();
        std::thread([] {
            // Each weapon actor's life holder, the way the game reaches it: life component = *(components + 0x2f8),
            // holder = *(life + 0x1830) - 8 (the "current" record is the holder's first one; checked on 3 weapons).
            std::vector<uintptr_t> found;
            WalkActors([&found](uintptr_t proc) {
                uintptr_t name = 0, comp = 0, life = 0, cur = 0;
                char prefix[8] = {};
                if (!SafeRead(proc + 0x18, &name, 8) || !SafeRead(name, prefix, 7) || memcmp(prefix, "Weapon_", 7)) return;
                if (!SafeRead(proc + 0x228, &comp, 8) || !comp || !SafeRead(comp + 0x2f8, &life, 8) || !life) return;
                if (!SafeRead(life + 0x1830, &cur, 8) || !cur) return;
                Gear g;
                if (ReadGear(cur - 8, g)) found.push_back(cur - 8);
            });
            static size_t lastCount = (size_t)-1;
            if (found.size() != lastCount) { Log("gear: %u weapons/bows/shields with durability", (unsigned)found.size()); lastCount = found.size(); }
            { std::lock_guard<std::mutex> lk(g_gearLock); g_gear = std::move(found); }
            g_gearLast = NowMs();
            g_gearBusy = false;
        }).detach();
    }
    std::vector<uintptr_t> addrs;
    { std::lock_guard<std::mutex> lk(g_gearLock); addrs = g_gear; }
    std::vector<Gear> out;
    for (uintptr_t a : addrs) { Gear g; if (ReadGear(a, g)) out.push_back(g); }
    return out;
}

bool SetGearLife(const Gear& g, int32_t life, int32_t extraLife) {
    Gear now;
    if (!ReadGear(g.addr, now) || now.owner != g.owner) return false;  // gone or reused since it was read
    return SafeWrite(g.addr + 0x10, &life, 4) && SafeWrite(g.addr + 0x30, &extraLife, 4);
}

// ---------- Pause ----------
// PauseMgr = *(0x7003add388) (FUN_71009a8a7c, behind the AI node OneShotPauseMgrRequestPause): u32 count +0, entries
// +8, 0x20 bytes each, sorted by pause type (murmur3 of its name) at +8, request count at +0x1c. Names from the
// Sequence/*.ainb scripts: GamePause 0xba597383, PreGamePause, PostGamePause, LoadingPause 0x0eafe200, ...
static const uintptr_t kPauseMgrPtr = 0x7003add388;

bool PauseActive(uint32_t type) {
    uintptr_t mgr = 0, entries = 0;
    uint32_t count = 0;
    if (!GameCall::GameVersionOk()) return false;  // fixed addresses below are 1.4.3's
    if (!SafeRead(kPauseMgrPtr, &mgr, 8) || !mgr || !SafeRead(mgr, &count, 4) || !count || count > 256 ||
        !SafeRead(mgr + 8, &entries, 8) || !entries)
        return false;
    static uint8_t buf[256 * 0x20];
    if (!SafeRead(entries, buf, count * 0x20)) return false;
    // Log the set of active pauses when it changes (to confirm which one the pause menu uses).
    static std::string lastActive;
    std::string active;
    bool on = false;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t id = *(uint32_t*)(buf + i * 0x20 + 8);
        int32_t n = *(int32_t*)(buf + i * 0x20 + 0x1c);
        if (n > 0) { char t[24]; snprintf(t, sizeof t, " %08x:%d", id, n); active += t; }
        if ((id == type || type == 0) && n > 0) on = true;  // type 0: any pause
    }
    if (active != lastActive) { Log("pause: active%s", active.empty() ? " none" : active.c_str()); lastActive = active; }
    return on;
}

// ---------- World speed ----------
// The game's world time scale (bullet time sets it to 0.05). The main module's data holds a pointer at 0x7003ada848 to
// an object whose float at +0xB0 is the scale, followed by more (scale, 0x7FC00000) pairs every 8 bytes that only
// change animation and camera speed. Movement, Link's included, follows the world scale.
static const uintptr_t kWorldSpeedPtr = 0x7003ada848, kWorldSpeedOff = 0xb0;

float* WorldSpeed() {
    uintptr_t base = 0;
    uint32_t pair[2];
    if (!GameCall::GameVersionOk()) return nullptr;  // a fixed address in 1.4.3's data
    if (!SafeRead(kWorldSpeedPtr, &base, 8) || !base || !SafeRead(base + kWorldSpeedOff, pair, 8)) return nullptr;
    float v, next;
    memcpy(&v, pair, 4);
    memcpy(&next, pair + 1, 4);
    // Not the layout seen: leave it alone. The float after the scale is NaN normally but a number while the scale is
    // held below 1 (requiring NaN made the lookup fail every other frame in slow-mo, so the Time panel flickered
    // between the speed and "not found" and the game's 1.0 came back in between).
    if (!(v >= 0.0f && v <= 10.0f) || !(pair[1] == 0x7fc00000 || (next >= 0.0f && next <= 10.0f))) return nullptr;
    return (float*)(base + kWorldSpeedOff);
}

// ---------- Link's rigid bodies ----------
// Link's physics bodies sit in a body-list object (code pointer 0x700392ae70 at +0) whose name, stored inline at
// +0x180, is "MainMatterRigidBody"; of 56 such objects only Link's had a name. The list is at +0x18 with its count at
// +0x10; entries are rigid bodies (code pointer 0x700392af88) with their last-set 3x4 matrix (row-major, translation
// in [3], [7], [11]) at +0x98. Link's live bodies are the ones sharing entry 0's translation; the rest are idle (zero).
static const uint64_t kBodyList = 0x700392ae70, kRigidBody = 0x700392af88;
static const char kLinkBodyName[] = "MainMatterRigidBody";
static Finder g_bodies;

static bool IsLinkBodyList(uintptr_t p) {
    uint8_t b[0x1a0];
    return SafeRead(p, b, sizeof b) && *(uint64_t*)b == kBodyList && !memcmp(b + 0x180, kLinkBodyName, sizeof kLinkBodyName);
}

static uintptr_t ScanLinkBodies() {
    return ScanHeap(0, [](const uint8_t* b, uintptr_t q) { return *(const uint64_t*)b == kBodyList && IsLinkBodyList(q); });
}

int LinkBodies(uint64_t out[], int max) {
    uintptr_t list = Use(g_bodies, IsLinkBodyList, ScanLinkBodies, "Link's rigid bodies");
    uint64_t arr = 0;
    uint32_t count = 0;
    if (!list || !SafeRead(list + 0x10, &count, 4) || !SafeRead(list + 0x18, &arr, 8) || !count || count > 16) return 0;
    uint64_t entries[16];
    if (!SafeRead(arr, entries, count * 8)) return 0;
    float first[12];
    int n = 0;
    for (uint32_t i = 0; i < count && n < max; i++) {
        uint64_t vt = 0;
        float m[12];
        if (!SafeRead(entries[i], &vt, 8) || vt != kRigidBody || !SafeRead(entries[i] + 0x98, m, sizeof m)) continue;
        if (i == 0) memcpy(first, m, sizeof m);
        float dx = m[3] - first[3], dy = m[7] - first[7], dz = m[11] - first[11];
        if (dx * dx + dy * dy + dz * dz < 0.25f) out[n++] = entries[i];
    }
    return n;
}

// ---------- Link's position ----------
// One object holds a copy of Link's position (x, y up, z) at +0x40, with the code pointer 0x7003737b08 at +0 and
// 0x7003738008 at +0x58. That pair was unique in the heap (found from a copy of the position seen during a climb scan).
static const uint64_t kPosObj = 0x7003737b08, kPosObj2 = 0x7003738008;
static Finder g_pos;

static bool IsPosObj(uintptr_t p) { return Readable(p, 0x60) && *(uint64_t*)p == kPosObj && *(uint64_t*)(p + 0x58) == kPosObj2; }
static uintptr_t ScanPos() {
    return ScanHeap(0, [](const uint8_t* b, uintptr_t q) { return *(const uint64_t*)b == kPosObj && IsPosObj(q); });
}

bool CameraPos(float out[3]) {
    uintptr_t p = Use(g_pos, IsPosObj, ScanPos, "camera position");
    return p && SafeRead(p + 0x40, out, 12);
}

// Link himself: the translation of his main rigid body's matrix (+0x98, row-major 3x4). The object above turned out to
// be the camera (about 5 m behind and 2 m above him); teleporting to it put Link where the camera had been.
bool LinkPos(float out[3]) {
    uint64_t body;
    float m[12];
    if (LinkBodies(&body, 1) < 1 || !SafeRead(body + 0x98, m, sizeof m)) return false;
    out[0] = m[3]; out[1] = m[7]; out[2] = m[11];
    return true;
}

const char* Status() { return g_status; }

}  // namespace GameData
