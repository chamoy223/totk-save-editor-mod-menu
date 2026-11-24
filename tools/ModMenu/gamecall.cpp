#include "gamecall.h"

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "menu.h"

namespace GameCall {

// rt_svc and rt_call are found by name in totk.exe's COFF symbol table (FindExeSymbols), so a rebuilt totk.exe (a
// new port release) still works as long as it keeps its symbols and these functions' signatures. Fallback for the
// port 0.3.1 build this was written against: these RVAs, used only if rt_svc's first 14 bytes match
// (push r14; push rsi; push rdi; push rbx; sub rsp,0x28; mov rdi,r8; mov ebx,edx).
static const uintptr_t kRtSvc031 = 0xe28a2a0, kRtCall031 = 0xe2220b0;
static const uint8_t kPrologue031[14] = {0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x83, 0xec, 0x28, 0x4c, 0x89, 0xc7, 0x89, 0xd3};
static const size_t kCpuSize = 1024, kCpuSp = 0x100;

// rt_svc(Cpu*, u32 imm, u64 pc); a fourth register argument is passed through too, in case a later build adds one.
typedef void (*SvcFn)(void* cpu, uint64_t imm, uint64_t pc, uint64_t extra);
typedef uint64_t (*RtCallFn)(void* cpu, uint64_t fn, int n, ...);

static SvcFn g_original;  // trampoline: the 14 copied bytes, then a jump back into rt_svc
static RtCallFn g_rtCall;
static thread_local bool t_busy;  // guest code run by a job makes syscalls of its own
static char g_status[160] = "not installed";

// ---------- Update safety ----------
// What can change under the menu, and what guards it:
//  - a new port release rebuilds totk.exe: rt_svc / rt_call move (found by symbol), the Cpu layout or rt_call's
//    behaviour could change (CheckLayout + the self-test call below), the lifter could split or merge functions (every
//    call's target must be an f_70xxxxxxxx symbol of this totk.exe, KnownFn), the main thread could be renamed (logged).
//  - a new game version (exefs\main) moves every game address: the NSO build id must be 1.4.3's (GameVersionOk).
//  - anything else: a crash during the self-test leaves game_calls_testing.txt behind, and the next start keeps game
//    calls off for that totk.exe instead of crashing again. An empty "no_game_calls" file turns them off by hand.
// Game calls run only when every check passed; the menu shows the reason otherwise (Problem()).
static const uint8_t kBuildId143[20] = {0x27, 0x71, 0x78, 0xb7, 0xdb, 0xa1, 0xb6, 0xd4, 0x94, 0x9a,
                                        0x84, 0x77, 0x8d, 0x4a, 0xbc, 0x58, 0xb3, 0x1b, 0x34, 0xf5};
// Self-test: the getName of AI node OneshotWarpToTargetPosAndRot returns its name string (pure, no side effects).
static const uint64_t kTestFn = 0x70025a76a0, kTestResult = 0x7002ceee0d;
static const char kTestText[] = "OneshotWarpToTargetPosAndRot";

static std::vector<uint64_t> g_guestFns;  // sorted guest addresses of this totk.exe's f_70xxxxxxxx symbols
static std::atomic<int> g_selfTest{0};    // 0 not run, 1 passed, -1 failed (game calls off)
static std::atomic<bool> g_testClaimed;
static bool g_testUnverified;             // this totk.exe hasn't passed before: the test is guarded by a marker file
static std::string g_exeId;               // size + PE timestamp + checksum, for the marker files
static char g_problem[200];               // why game calls are off ("" = nothing wrong found)
static std::atomic<int> g_version{0};    // GameVersion(): 1 = 1.4.3, 0 = not readable, -1 = different
static std::atomic<bool> g_mainSeen;
static double g_mainWaitSince;

static void SetProblem(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_problem, sizeof g_problem, fmt, ap);
    va_end(ap);
    Log("gamecall: GAME CALLS OFF: %s", g_problem);
}

static std::wstring MarkerPath(const wchar_t* name) { return ModDir() + name; }

static std::string ReadSmallFile(const std::wstring& path) {
    std::string s;
    if (FILE* f = _wfopen(path.c_str(), L"rb")) {
        char buf[256];
        size_t n = fread(buf, 1, sizeof buf, f);
        s.assign(buf, n);
        fclose(f);
    }
    return s;
}

static void WriteSmallFile(const std::wstring& path, const std::string& s) {
    if (FILE* f = _wfopen(path.c_str(), L"wb")) { fwrite(s.data(), 1, s.size(), f); fclose(f); }
}

static bool KnownFn(uint64_t fn) {
    if (g_guestFns.empty()) return true;  // no symbol table (0.3.1 fallback): nothing to check against
    if (std::binary_search(g_guestFns.begin(), g_guestFns.end(), fn)) return true;
    static std::atomic<int> logged;
    if (logged.fetch_add(1) < 16) Log("gamecall: 0x%llx isn't a function in this totk.exe; call skipped", (unsigned long long)fn);
    return false;
}

// Thread survey: the first time each host thread makes a guest syscall, log its name and guest thread pointer, so the
// game's main thread can be told apart from workers (creating actors on a worker crashed: a null read inside the engine).
// The survey found ~50 host threads: one named "guest main" (the game's main thread), the rest "guest".
static thread_local bool t_seen, t_isMain;
static std::atomic<int> g_threadsLogged;
// Jobs run only on the main thread, from a small queue (2026-11-08). Before, jobs for any game thread (fly movement, Link
// speed, teleport) ran on whichever worker made the next syscall, possibly in the middle of its own work with locks held;
// with Fly + carpet bombs that deadlocked the game (snapshot: a fly job's game call waiting on a lock in
// f_700025a91c while the main thread's bomb job waited inside romfs_open). One slot also meant a new job replaced a
// pending one; now each distinct job waits its turn (same function queued twice = once).
static std::mutex g_queueLock;
static void (*g_queue[32])(void*);
static std::atomic<int> g_queued{0};

// The Cpu layout (sp +0x100, guest thread +0x138) comes from the 0.3.1 build's DWARF. Before any job runs, the first
// syscall checks it still looks right: pc is a guest code address, and sp points at writable memory (guest addresses
// are host addresses). 1 = ok, -1 = jobs stay off.
static std::atomic<int> g_layout{0};

static bool Writable(uint64_t a) {
    MEMORY_BASIC_INFORMATION mi;
    if (!a || !VirtualQuery((void*)a, &mi, sizeof mi) || mi.State != MEM_COMMIT) return false;
    return (mi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) && !(mi.Protect & PAGE_GUARD);
}

static void CheckLayout(void* cpu, uint64_t pc) {
    uint64_t sp = *(uint64_t*)((uint8_t*)cpu + kCpuSp);
    uint64_t cpuPc = *(uint64_t*)((uint8_t*)cpu + 0x108), tpidr = *(uint64_t*)((uint8_t*)cpu + 0x118);
    // pc arrives as an argument and should also be in the Cpu (+0x108) as a guest code address; tpidr (+0x118) is the
    // guest thread's TLS pointer, which a real thread always has.
    bool inCode = pc >= 0x7000000000ull && pc < 0x7100000000ull;
    bool ok = inCode && Writable(sp - 8) && *(void**)((uint8_t*)cpu + 0x138) && tpidr && Writable(tpidr) &&
              cpuPc >= 0x7000000000ull && cpuPc < 0x7100000000ull;
    int expected = 0;
    if (g_layout.compare_exchange_strong(expected, ok ? 1 : -1)) {
        if (!ok) SetProblem("this totk.exe's guest CPU layout looks different (pc %llx / %llx, sp %llx, tpidr %llx)",
                            (unsigned long long)pc, (unsigned long long)cpuPc, (unsigned long long)sp, (unsigned long long)tpidr);
        Log("gamecall: Cpu layout %s (pc %llx, sp %llx)", ok ? "ok" : "DIFFERENT, game calls are off", (unsigned long long)pc,
            (unsigned long long)sp);
    }
}

static void NoteThread(void* cpu, uint32_t imm) {
    t_seen = true;
    char name[128] = "?";
    PWSTR desc = nullptr;
    if (SUCCEEDED(GetThreadDescription(GetCurrentThread(), &desc)) && desc) {
        WideCharToMultiByte(CP_UTF8, 0, desc, -1, name, sizeof name, nullptr, nullptr);
        LocalFree(desc);
    }
    t_isMain = !strcmp(name, "guest main");
    if (t_isMain) g_mainSeen = true;
    if (t_isMain || g_threadsLogged.fetch_add(1) < 4)
        Log("gamecall: thread %lu \"%s\" guest thread %p, first svc 0x%x", GetCurrentThreadId(), name,
            *(void**)((uint8_t*)cpu + 0x138), imm);
}

// One harmless call before any job: if rt_call's behaviour or the game's code changed, this is where it shows. A
// totk.exe that hasn't passed before gets a marker file first; if the game dies inside the test, the marker is still
// there next start and Install() keeps game calls off for that totk.exe (no crash loop).
static thread_local bool t_testing;
static void RunSelfTest(void* cpu) {
    std::wstring testing = MarkerPath(L"game_calls_testing.txt");
    if (g_testUnverified) WriteSmallFile(testing, g_exeId);
    t_busy = t_testing = true;
    uint64_t r = Call(cpu, kTestFn, 0, nullptr);
    t_busy = t_testing = false;
    // r is only dereferenced when it's the expected address (module data, always mapped).
    bool ok = r == kTestResult && !memcmp((const void*)r, kTestText, sizeof kTestText);
    if (ok) {
        if (g_testUnverified) WriteSmallFile(MarkerPath(L"game_calls_verified.txt"), g_exeId);
        Log("gamecall: self-test passed%s", g_testUnverified ? " (first time for this totk.exe; recorded)" : "");
        g_selfTest = 1;
    } else {
        SetProblem("the self-test call returned 0x%llx instead of 0x%llx", (unsigned long long)r, (unsigned long long)kTestResult);
        g_selfTest = -1;
    }
    DeleteFileW(testing.c_str());
}

static void Hook(void* cpu, uint64_t imm, uint64_t pc, uint64_t extra) {
    if (!t_seen) {
        NoteThread(cpu, (uint32_t)imm);
        if (!g_layout.load(std::memory_order_relaxed)) CheckLayout(cpu, pc);
    }
    if (g_layout.load(std::memory_order_relaxed) != 1) { g_original(cpu, imm, pc, extra); return; }
    int test = g_selfTest.load(std::memory_order_relaxed);
    if (test == 0 && !t_busy && !g_testClaimed.exchange(true)) { RunSelfTest(cpu); test = g_selfTest.load(); }
    if (test != 1) { g_original(cpu, imm, pc, extra); return; }
    if (t_isMain && !t_busy && g_queued.load(std::memory_order_relaxed) > 0) {
        void (*jobs[32])(void*);
        int n;
        {
            std::lock_guard<std::mutex> lk(g_queueLock);
            n = g_queued.load();
            memcpy(jobs, g_queue, n * sizeof jobs[0]);
            g_queued = 0;
        }
        t_busy = true;
        for (int i = 0; i < n; i++) jobs[i](cpu);
        t_busy = false;
    }
    g_original(cpu, imm, pc, extra);
}

// mov rax-free absolute jump: jmp [rip+0] followed by the target.
static void WriteJump(uint8_t* at, const void* target) {
    at[0] = 0xff; at[1] = 0x25; memset(at + 2, 0, 4);
    memcpy(at + 6, &target, 8);
}

// Length of the x64 instruction at p, or 0 if it can't be moved into a trampoline as is: anything rip-relative or
// relative (calls, jumps, branches), returns, and encodings this small decoder doesn't know. Enough for compiler
// prologues (push, mov, lea, sub/add rsp, stores to the stack, movaps spills).
static size_t InsnLen(const uint8_t* p) {
    const uint8_t* s = p;
    bool opsize = false, rexW = false;
    while (*p == 0x66 || *p == 0xf2 || *p == 0xf3) { if (*p == 0x66) opsize = true; p++; }
    if ((*p & 0xf0) == 0x40) { rexW = (*p & 8) != 0; p++; }
    uint8_t op = *p++;
    // ModRM (+ SIB + displacement) after the opcode; 0 if rip-relative.
    auto modrm = [&p]() -> bool {
        uint8_t m = *p++, mod = m >> 6, rm = m & 7;
        if (mod == 3) return true;
        if (rm == 4) {  // SIB
            uint8_t sib = *p++;
            if (mod == 0 && (sib & 7) == 5) p += 4;
        } else if (mod == 0 && rm == 5) {
            return false;  // [rip + disp32]
        }
        p += mod == 1 ? 1 : mod == 2 ? 4 : 0;
        return true;
    };
    size_t imm32 = opsize ? 2 : 4;
    if (op == 0x0f) {
        uint8_t op2 = *p++;
        bool plain = op2 == 0x1f || op2 == 0x10 || op2 == 0x11 || op2 == 0x28 || op2 == 0x29 || op2 == 0x57 || op2 == 0xaf ||
                     op2 == 0xb6 || op2 == 0xb7 || op2 == 0xbe || op2 == 0xbf || (op2 >= 0x40 && op2 <= 0x4f) ||
                     op2 == 0x6f || op2 == 0x7f || op2 == 0xd6 || op2 == 0x6e || op2 == 0x7e;
        if (!plain || !modrm()) return 0;
        return p - s;
    }
    if (op < 0x40 && (op & 7) < 4) { if (!modrm()) return 0; return p - s; }  // add/or/adc/sbb/and/sub/xor/cmp r/m
    if (op < 0x40 && (op & 7) == 4) return p - s + 1;                         // ... al, imm8
    if (op < 0x40 && (op & 7) == 5) return p - s + imm32;                     // ... eax, imm32
    if (op >= 0x50 && op <= 0x5f) return p - s;                               // push / pop
    if (op == 0x90) return p - s;
    if (op == 0x6a) return p - s + 1;
    if (op == 0x68) return p - s + 4;
    if (op == 0xa8) return p - s + 1;
    if (op == 0xa9) return p - s + imm32;
    if (op >= 0xb0 && op <= 0xb7) return p - s + 1;
    if (op >= 0xb8 && op <= 0xbf) return p - s + (rexW ? 8 : imm32);
    if (op == 0x63 || (op >= 0x84 && op <= 0x8b) || op == 0x8d || op == 0xd1 || op == 0xd3) {
        if (!modrm()) return 0;
        return p - s;
    }
    if (op == 0x80 || op == 0x83 || op == 0xc0 || op == 0xc1 || op == 0xc6 || op == 0x6b) {
        if (!modrm()) return 0;
        return p - s + 1;
    }
    if (op == 0x81 || op == 0xc7 || op == 0x69) {
        if (!modrm()) return 0;
        return p - s + imm32;
    }
    if (op == 0xf6 || op == 0xf7) {  // test has an immediate (/0, /1); not/neg/mul/div don't
        uint8_t reg = (*p >> 3) & 7;
        if (!modrm()) return 0;
        return p - s + (reg < 2 ? (op == 0xf6 ? 1 : imm32) : 0);
    }
    return 0;  // calls, jumps, branches, ret, int3, VEX, ... : not moved
}

// Redirects the host function at fn to hook with a 14-byte absolute jump; the instructions it covers (whole ones,
// checked by InsnLen) move to a trampoline that *original points at, set before the patch goes live (the hook may run
// at once). Returns false, changing nothing, if they can't be moved.
static bool PatchFunction(uint8_t* fn, void* hook, void** original, size_t* coveredOut) {
    size_t len = 0;
    while (len < 14) {
        size_t n = InsnLen(fn + len);
        if (!n) return false;
        len += n;
    }
    if (len > 32) return false;
    auto* tramp = (uint8_t*)VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tramp) return false;
    memcpy(tramp, fn, len);
    WriteJump(tramp + len, fn + len);
    // The hook may run the moment the patch is live, so it must already be able to reach the original.
    *(void* volatile*)original = tramp;
    std::atomic_thread_fence(std::memory_order_seq_cst);

    // Threads may be inside the function right now. Park new arrivals on a 2-byte self-jump, give anyone
    // mid-prologue a moment to leave it, then write the jump body and finally its first two bytes.
    uint8_t patch[14];
    WriteJump(patch, hook);
    DWORD old;
    VirtualProtect(fn, len, PAGE_EXECUTE_READWRITE, &old);
    static const uint16_t spin = 0xfeeb;  // jmp $
    reinterpret_cast<std::atomic<uint16_t>*>(fn)->store(spin);
    FlushInstructionCache(GetCurrentProcess(), fn, 2);
    Sleep(5);
    memcpy(fn + 2, patch + 2, sizeof patch - 2);
    memset(fn + sizeof patch, 0xcc, len - sizeof patch);  // never reached: the jump leaves first
    FlushInstructionCache(GetCurrentProcess(), fn, len);
    uint16_t head;
    memcpy(&head, patch, 2);
    reinterpret_cast<std::atomic<uint16_t>*>(fn)->store(head);
    FlushInstructionCache(GetCurrentProcess(), fn, len);
    VirtualProtect(fn, len, old, &old);
    if (coveredOut) *coveredOut = len;
    return true;
}

// totk.exe read from its file (the loader doesn't map the symbol table): headers, sections, any range by RVA.
struct ExeFile {
    HANDLE f = INVALID_HANDLE_VALUE;
    IMAGE_NT_HEADERS64 nt{};
    std::vector<IMAGE_SECTION_HEADER> sections;
    uint64_t size = 0;
    ~ExeFile() { if (f != INVALID_HANDLE_VALUE) CloseHandle(f); }
    bool At(uint64_t off, void* buf, DWORD len) const {
        LARGE_INTEGER li; li.QuadPart = (LONGLONG)off;
        DWORD got = 0;
        return SetFilePointerEx(f, li, nullptr, FILE_BEGIN) && ReadFile(f, buf, len, &got, nullptr) && got == len;
    }
    bool Open(const wchar_t* path) {
        f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (f == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER li;
        if (GetFileSizeEx(f, &li)) size = (uint64_t)li.QuadPart;
        IMAGE_DOS_HEADER dos;
        if (!At(0, &dos, sizeof dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || !At(dos.e_lfanew, &nt, sizeof nt) ||
            nt.Signature != IMAGE_NT_SIGNATURE || nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64)
            return false;
        sections.resize(nt.FileHeader.NumberOfSections);
        uint64_t secOff = dos.e_lfanew + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) + nt.FileHeader.SizeOfOptionalHeader;
        return At(secOff, sections.data(), (DWORD)(sections.size() * sizeof(IMAGE_SECTION_HEADER)));
    }
    bool Rva(uint32_t rva, void* buf, DWORD len) const {
        for (const auto& s : sections)
            if (rva >= s.VirtualAddress && rva + len <= s.VirtualAddress + s.SizeOfRawData)
                return At(s.PointerToRawData + (rva - s.VirtualAddress), buf, len);
        return false;
    }
    std::string Id() const {  // changes with every build: size, link timestamp, checksum
        char id[64];
        snprintf(id, sizeof id, "%llx-%08lx-%08lx", (unsigned long long)size, (unsigned long)nt.FileHeader.TimeDateStamp,
                 (unsigned long)nt.OptionalHeader.CheckSum);
        return id;
    }
};

// RVAs of functions by name, from totk.exe's COFF symbol table: 18-byte records at FileHeader.PointerToSymbolTable
// (names of 8 bytes or less inline, longer ones as an offset into the string table that follows), Value relative to
// the 1-based section's VirtualAddress. 0.3.1's table has ~309,000 symbols, one f_70xxxxxxxx per lifted game function
// plus the runtime's own (rt_svc, rt_call, ...). With guestFns, every f_70xxxxxxxx's guest address is collected too.
static bool FindExeSymbols(const ExeFile& exe, const char* const names[], uintptr_t rvas[], int n,
                           std::vector<uint64_t>* guestFns = nullptr) {
    for (int i = 0; i < n; i++) rvas[i] = 0;
    DWORD symOff = exe.nt.FileHeader.PointerToSymbolTable, count = exe.nt.FileHeader.NumberOfSymbols;
    int nSections = (int)exe.sections.size();
    if (!symOff || !count) { Log("gamecall: totk.exe has no symbol table"); return false; }
    uint64_t symBytes = (uint64_t)count * 18;
    uint32_t strSize = 0;
    std::vector<uint8_t> table;
    bool ok = symBytes < (256u << 20) && exe.At(symOff + symBytes, &strSize, 4) && strSize >= 4 && strSize < (256u << 20);
    if (ok) {
        table.resize(symBytes + strSize);
        ok = exe.At(symOff, table.data(), (DWORD)table.size());
    }
    if (!ok) { Log("gamecall: couldn't read totk.exe's symbol table"); return false; }
    const char* strings = (const char*)table.data() + symBytes;
    int found = 0;
    for (DWORD i = 0; i < count && (found < n || guestFns); i++) {
        const uint8_t* s = table.data() + (uint64_t)i * 18;
        uint8_t aux = s[17];
        int16_t sec;
        uint32_t value;
        memcpy(&sec, s + 12, 2);
        memcpy(&value, s + 8, 4);
        if (sec > 0 && sec <= nSections) {
            char shortName[9] = {};
            const char* name;
            uint32_t zero, off;
            memcpy(&zero, s, 4);
            memcpy(&off, s + 4, 4);
            if (zero == 0) name = off < strSize ? strings + off : "";
            else { memcpy(shortName, s, 8); name = shortName; }
            if (guestFns && name[0] == 'f' && name[1] == '_' && name[2] == '7' && name[3] == '0' && strlen(name) == 12)
                guestFns->push_back(strtoull(name + 2, nullptr, 16));
            for (int k = 0; k < n; k++)
                if (!rvas[k] && !strcmp(name, names[k])) { rvas[k] = exe.sections[sec - 1].VirtualAddress + value; found++; }
        }
        i += aux;
    }
    if (guestFns) {
        std::sort(guestFns->begin(), guestFns->end());
        guestFns->erase(std::unique(guestFns->begin(), guestFns->end()), guestFns->end());
    }
    return found == n;
}

bool FindExeFunctions(const char* const names[], void* out[], int n) {
    std::vector<uintptr_t> rva(n);
    wchar_t path[MAX_PATH];
    auto* base = (uint8_t*)GetModuleHandleW(nullptr);
    ExeFile exe;
    bool ok = GetModuleFileNameW(nullptr, path, MAX_PATH) && exe.Open(path) && FindExeSymbols(exe, names, rva.data(), n);
    for (int i = 0; i < n; i++) out[i] = ok ? base + rva[i] : nullptr;
    return ok;
}

// The game version: exefs\main (next to totk.exe) is the Switch binary the port lifted; its NSO header holds the
// module's build id at +0x40. 1 = 1.4.3, 0 = not readable (not checked), -1 = a different game version.
static int GameVersion(const wchar_t* exePath, char* idHex) {
    std::wstring p = exePath;
    p = p.substr(0, p.find_last_of(L"\\/") + 1) + L"exefs\\main";
    uint8_t h[0x60] = {};
    FILE* f = _wfopen(p.c_str(), L"rb");
    bool read = f && fread(h, 1, sizeof h, f) == sizeof h;
    if (f) fclose(f);
    if (!read || memcmp(h, "NSO0", 4) != 0) return 0;
    for (int i = 0; i < 20; i++) sprintf(idHex + i * 2, "%02x", h[0x40 + i]);
    return memcmp(h + 0x40, kBuildId143, sizeof kBuildId143) == 0 ? 1 : -1;
}

bool Install() {
    if (g_original) return true;
    auto* base = (uint8_t*)GetModuleHandleW(nullptr);
    wchar_t path[MAX_PATH];
    if (!GetModuleFileNameW(nullptr, path, MAX_PATH)) path[0] = 0;
    char buildId[48] = "";
    int version = GameVersion(path, buildId);
    g_version = version;
    if (GetFileAttributesW(MarkerPath(L"no_game_calls").c_str()) != INVALID_FILE_ATTRIBUTES) {
        snprintf(g_status, sizeof g_status, "off (Mod Menu\\no_game_calls exists)");
        SetProblem("turned off by the no_game_calls file in the Mod Menu folder");
        return false;
    }
    if (version < 0) {
        snprintf(g_status, sizeof g_status, "not hooked: the game isn't version 1.4.3");
        SetProblem("exefs\\main is a different game version (build id %s); every game address would be wrong", buildId);
        return false;
    }
    if (version == 0) Log("gamecall: exefs\\main not readable, game version not checked (the self-test still is)");

    static const char* const kNames[2] = {"rt_svc", "rt_call"};
    uintptr_t rva[2];
    ExeFile exe;
    bool opened = path[0] && exe.Open(path);
    bool bySymbol = opened && FindExeSymbols(exe, kNames, rva, 2, &g_guestFns);
    g_exeId = opened ? exe.Id() : "unknown";
    if (!bySymbol) {
        g_guestFns.clear();
        // No symbols: only the 0.3.1 build's known addresses, and only if rt_svc starts as it did there.
        if (memcmp(base + kRtSvc031, kPrologue031, sizeof kPrologue031) != 0) {
            snprintf(g_status, sizeof g_status, "rt_svc / rt_call not found in this totk.exe; not hooked");
            SetProblem("this totk.exe has no rt_svc / rt_call symbols");
            return false;
        }
        rva[0] = kRtSvc031;
        rva[1] = kRtCall031;
    } else if (!std::binary_search(g_guestFns.begin(), g_guestFns.end(), kTestFn)) {
        snprintf(g_status, sizeof g_status, "not hooked: the game's functions aren't where they were");
        SetProblem("totk.exe has no f_%llx (%zu game functions found); the lifted code changed", (unsigned long long)kTestFn,
                   g_guestFns.size());
        return false;
    }

    // Crash breaker: a self-test that was still running when the game last closed means it took the game down.
    std::string verified = ReadSmallFile(MarkerPath(L"game_calls_verified.txt"));
    std::string testing = ReadSmallFile(MarkerPath(L"game_calls_testing.txt"));
    g_testUnverified = verified != g_exeId;
    Log("gamecall: totk.exe %s (%s), game build id %s, %zu game functions", g_exeId.c_str(),
        g_testUnverified ? "new: self-test guarded by a marker file" : "passed before", buildId[0] ? buildId : "not read",
        g_guestFns.size());
    if (testing == g_exeId) {
        snprintf(g_status, sizeof g_status, "not hooked: the self-test crashed the game last time");
        SetProblem("the game closed during the self-test last time with this totk.exe. Delete Mod Menu\\game_calls_testing.txt "
                   "to try again");
        return false;
    }

    uint8_t* svc = base + rva[0];
    Log("gamecall: rt_svc at totk+0x%llx, rt_call at totk+0x%llx (%s); rt_svc starts %02x %02x %02x %02x %02x %02x %02x %02x "
        "%02x %02x %02x %02x %02x %02x %02x %02x", (unsigned long long)rva[0], (unsigned long long)rva[1],
        bySymbol ? "by symbol" : "0.3.1 addresses", svc[0], svc[1], svc[2], svc[3], svc[4], svc[5], svc[6], svc[7], svc[8],
        svc[9], svc[10], svc[11], svc[12], svc[13], svc[14], svc[15]);
    g_rtCall = (RtCallFn)(base + rva[1]);
    size_t covered = 0;
    if (!PatchFunction(svc, (void*)&Hook, (void**)&g_original, &covered)) {
        g_rtCall = nullptr;
        snprintf(g_status, sizeof g_status, "rt_svc starts with code the hook can't move; not hooked");
        SetProblem("rt_svc starts with code the hook can't move");
        return false;
    }
    snprintf(g_status, sizeof g_status, "hooked rt_svc at %p", svc);
    Log("gamecall: %s (%zu bytes moved)", g_status, covered);
    return true;
}

// Offline check of a totk.exe (tools\ModMenu\check_update.cpp → Mod Menu\check_update.exe), for after a port update:
// everything Install() relies on, read from the file, without starting the game. Each line starts with OK / WARN /
// FAIL; returns the number of FAILs.
int CheckExe(const wchar_t* exePath, const wchar_t* modDir, void (*out)(const char*)) {
    char line[400];
    int fails = 0;
    auto say = [&](const char* level, const char* fmt, ...) {
        va_list ap;
        va_start(ap, fmt);
        int n = snprintf(line, sizeof line, "%-5s", level);
        vsnprintf(line + n, sizeof line - n, fmt, ap);
        va_end(ap);
        if (!strcmp(level, "FAIL")) fails++;
        out(line);
    };
    ExeFile exe;
    if (!exe.Open(exePath)) { say("FAIL", "can't read %ls as a 64-bit Windows program", exePath); return fails; }
    std::string id = exe.Id();
    char rel[64] = "";
    {   // totk-install.json's "release" (the port version), for the report only
        std::wstring p = exePath;
        p = p.substr(0, p.find_last_of(L"\\/") + 1) + L"totk-install.json";
        if (FILE* f = _wfopen(p.c_str(), L"rb")) {
            char buf[4096] = {};
            fread(buf, 1, sizeof buf - 1, f);
            fclose(f);
            if (const char* r = strstr(buf, "\"release\"")) if ((r = strchr(r + 9, '"'))) sscanf(r + 1, "%63[^\"]", rel);
        }
    }
    say("OK", "totk.exe %s, port %s", id.c_str(), rel[0] ? rel : "(totk-install.json not read)");
    char buildId[48] = "";
    int version = GameVersion(exePath, buildId);
    if (version > 0) say("OK", "game version 1.4.3 (exefs\\main build id %s)", buildId);
    else if (version < 0) say("FAIL", "exefs\\main is a different game version (build id %s): every game address in the menu is for 1.4.3", buildId);
    else say("WARN", "exefs\\main not readable: game version not checked (the in-game self-test still checks it)");

    static const char* const kNames[] = {"rt_svc", "rt_call", "gfx_cfg_fullscreen", "toggle_fullscreen"};
    uintptr_t rva[4];
    std::vector<uint64_t> fns;
    FindExeSymbols(exe, kNames, rva, 4, &fns);
    if (rva[0] && rva[1]) say("OK", "rt_svc at +0x%llx, rt_call at +0x%llx (found by symbol)", (unsigned long long)rva[0], (unsigned long long)rva[1]);
    else say("FAIL", "rt_svc / rt_call symbols missing: the menu can't call game code (teleport, spawning, fly, ...)");
    if (rva[0]) {
        uint8_t code[48] = {};
        size_t len = 0;
        if (exe.Rva((uint32_t)rva[0], code, sizeof code))
            while (len < 14) { size_t k = InsnLen(code + len); if (!k) { len = 0; break; } len += k; }
        if (len >= 14 && len <= 32) say("OK", "rt_svc's first %zu bytes can be moved for the hook", len);
        else say("FAIL", "rt_svc starts with code the hook can't move (%02x %02x %02x %02x %02x %02x %02x %02x ...)",
                 code[0], code[1], code[2], code[3], code[4], code[5], code[6], code[7]);
    }
    if (fns.empty()) say("FAIL", "no f_70xxxxxxxx game function symbols");
    else if (!std::binary_search(fns.begin(), fns.end(), kTestFn))
        say("FAIL", "%zu game functions, but not the self-test's f_%llx: the lifted code changed", fns.size(), (unsigned long long)kTestFn);
    else say("OK", "%zu game functions, self-test function present", fns.size());
    if (rva[2] && rva[3]) say("OK", "fullscreen-at-start fix: gfx_cfg_fullscreen / toggle_fullscreen present");
    else say("WARN", "gfx_cfg_fullscreen / toggle_fullscreen missing: the fullscreen-at-start fix stays off (harmless)");

    // Imports the input hooks and the present hook (menu drawn before recorders like Medal copy the frame) patch.
    struct Want { const char* dll; const char* fn; bool found; } want[] = {
        {"SDL3.dll", "SDL_GetGamepadButton", false}, {"SDL3.dll", "SDL_GetGamepadAxis", false},
        {"SDL3.dll", "SDL_GetGamepadSensorData", false}, {"USER32.dll", "GetAsyncKeyState", false},
        {"USER32.dll", "GetRawInputData", false}, {"vulkan-1.dll", "vkQueuePresentKHR", false}};
    const auto& dir = exe.nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    for (uint32_t d = dir.VirtualAddress; dir.VirtualAddress; d += sizeof(IMAGE_IMPORT_DESCRIPTOR)) {
        IMAGE_IMPORT_DESCRIPTOR imp;
        if (!exe.Rva(d, &imp, sizeof imp) || !imp.Name) break;
        char dll[64] = {};
        exe.Rva(imp.Name, dll, sizeof dll - 1);
        for (uint32_t t = imp.OriginalFirstThunk ? imp.OriginalFirstThunk : imp.FirstThunk;; t += 8) {
            uint64_t thunk = 0;
            if (!exe.Rva(t, &thunk, 8) || !thunk) break;
            if (thunk >> 63) continue;
            char name[64] = {};
            exe.Rva((uint32_t)thunk + 2, name, sizeof name - 1);
            for (auto& w : want) if (!_stricmp(dll, w.dll) && !strcmp(name, w.fn)) w.found = true;
        }
    }
    for (auto& w : want) {
        bool present = !strcmp(w.fn, "vkQueuePresentKHR");
        if (w.found) say("OK", "imports %s!%s (%s)", w.dll, w.fn, present ? "present hook" : "input hooks");
        else if (present) say("WARN", "doesn't import %s!%s: the menu is drawn the old way (recorders like Medal won't show it)", w.dll, w.fn);
        else say("WARN", "doesn't import %s!%s: that input hook stays off (the menu still opens with Insert / Home)", w.dll, w.fn);
    }

    std::wstring dirW = modDir;
    auto read = [&](const wchar_t* name) {
        std::string s;
        if (FILE* f = _wfopen((dirW + name).c_str(), L"rb")) { char b[256]; s.assign(b, fread(b, 1, sizeof b, f)); fclose(f); }
        return s;
    };
    if (read(L"game_calls_testing.txt") == id)
        say("FAIL", "the in-game self-test crashed with this totk.exe last time (delete game_calls_testing.txt to retry)");
    else if (read(L"game_calls_verified.txt") == id) say("OK", "this totk.exe already passed the in-game self-test");
    else say("OK", "new totk.exe: the first start runs a guarded self-test before any game call (see the menu's Settings > Info)");
    return fails;
}

void RunOnMainThread(void (*job)(void*)) {
    if (!g_mainSeen && !g_mainWaitSince) g_mainWaitSince = GetTickCount64() / 1000.0;
    std::lock_guard<std::mutex> lk(g_queueLock);
    int n = g_queued.load();
    for (int i = 0; i < n; i++) if (g_queue[i] == job) return;
    if (n < 32) { g_queue[n] = job; g_queued = n + 1; }
}
// Kept for the callers: game-thread jobs now run on the main thread too (see g_queue).

bool GameVersionOk() { return g_version.load() == 1 || (g_version.load() == 0 && g_selfTest.load() == 1); }

// Game calls may run: hooked, layout and self-test passed.
static bool Ready() { return g_rtCall && g_layout.load() == 1 && g_selfTest.load() == 1; }

const char* Problem() {
    if (g_problem[0]) return g_problem;
    // Main-thread jobs (spawning, fly, ragdoll, ...) need the host thread the port names "guest main". If a later port
    // renames it they would wait forever; better to say so than to guess another thread (a worker crashed the engine).
    if (g_mainWaitSince && !g_mainSeen && GetTickCount64() / 1000.0 - g_mainWaitSince > 10) {
        static bool logged;
        if (!logged) { logged = true; Log("gamecall: no thread named \"guest main\" has made a syscall; main-thread jobs can't run"); }
        return "the game's main thread wasn't found (no \"guest main\" thread): spawning, fly and ragdoll can't run";
    }
    return nullptr;
}

// Our calls run on a guest stack of their own, one per host thread, instead of below the paused thread's frames:
// worker threads have small guest stacks, and starting 0x1000 below a worker's sp ran off its bottom (crash
// 2026-11-04: fly mode's move call on a worker in ReceiveLightMessageQueue wrote at sp - 0x1020, access violation in
// f_700083e58c). Guest addresses are host addresses, so any read-write memory serves. Layout, from the top:
//   [top - kScratchSize, top)  Scratch(): the caller's data (strings, structs, stand-in nodes)
//   [top - kCalleeGap ...]     stack arguments (CallStack), then the callee's own frames below.
// 4 MB: 256 KB was too little for actor creation. Spawning a bomb from fly mode overflowed it every time (three
// crashes "writing 0x…c248" just below the block, reported in the paused main loop's frames since the crash was
// inside our call), so actor creation needs well over 256 KB of guest stack.
static const uint64_t kOwnStackSize = 0x400000, kScratchSize = 0x800, kCalleeGap = 0x1000;

static uint64_t OwnStackTop() {
    static thread_local uint8_t* mem;
    if (!mem) mem = (uint8_t*)VirtualAlloc(nullptr, kOwnStackSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    return mem ? ((uint64_t)(mem + kOwnStackSize) & ~0xfull) : 0;
}

// The Cpu copy a call runs on: the paused thread's registers (tpidr etc.) with sp on our own stack. Null if no stack.
static uint8_t* CallCpu(void* cpu) {
    alignas(16) static thread_local uint8_t copy[kCpuSize];
    uint64_t top = OwnStackTop();
    if (!top) return nullptr;
    memcpy(copy, cpu, kCpuSize);
    *(uint64_t*)(copy + kCpuSp) = top - kCalleeGap;
    return copy;
}

// Every call: game calls are on (or this is the self-test) and the target is a function of this totk.exe.
static bool MayCall(uint64_t fn) { return (Ready() || t_testing) && KnownFn(fn); }

uint64_t Call(void* cpu, uint64_t fn, int n, const uint64_t* a) {
    if (!g_rtCall || n < 0 || n > 8 || !MayCall(fn)) return 0;
    uint8_t* copy = CallCpu(cpu);
    if (!copy) return 0;
    switch (n) {
        case 0: return g_rtCall(copy, fn, 0);
        case 1: return g_rtCall(copy, fn, 1, a[0]);
        case 2: return g_rtCall(copy, fn, 2, a[0], a[1]);
        case 3: return g_rtCall(copy, fn, 3, a[0], a[1], a[2]);
        case 4: return g_rtCall(copy, fn, 4, a[0], a[1], a[2], a[3]);
        case 5: return g_rtCall(copy, fn, 5, a[0], a[1], a[2], a[3], a[4]);
        case 6: return g_rtCall(copy, fn, 6, a[0], a[1], a[2], a[3], a[4], a[5]);
        case 7: return g_rtCall(copy, fn, 7, a[0], a[1], a[2], a[3], a[4], a[5], a[6]);
        default: return g_rtCall(copy, fn, 8, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
    }
}

uint64_t CallF(void* cpu, uint64_t fn, float f0, int n, const uint64_t* a) {
    if (!g_rtCall || n < 0 || n > 4 || !MayCall(fn)) return 0;
    uint8_t* copy = CallCpu(cpu);
    if (!copy) return 0;
    memset(copy + 0x200, 0, 16);  // v0 = (f0, 0, 0, 0): s0 is the first float argument (AAPCS64)
    memcpy(copy + 0x200, &f0, 4);
    switch (n) {
        case 0: return g_rtCall(copy, fn, 0);
        case 1: return g_rtCall(copy, fn, 1, a[0]);
        case 2: return g_rtCall(copy, fn, 2, a[0], a[1]);
        case 3: return g_rtCall(copy, fn, 3, a[0], a[1], a[2]);
        default: return g_rtCall(copy, fn, 4, a[0], a[1], a[2], a[3]);
    }
}

uint64_t Scratch(void*) {
    uint64_t top = OwnStackTop();
    return top ? top - kScratchSize : 0;
}

uint64_t CallStack(void* cpu, uint64_t fn, const uint64_t regs[8], const uint64_t* stack, int nStack) {
    if (!g_rtCall || nStack < 0 || nStack > 32 || !MayCall(fn)) return 0;
    uint8_t* copy = CallCpu(cpu);
    if (!copy) return 0;
    uint64_t sp = *(uint64_t*)(copy + kCpuSp);
    // AAPCS64: arguments after x0..x7 go in 8-byte slots from [sp] upward (bytes and ints included).
    if (nStack) memcpy((void*)sp, stack, nStack * 8);
    return g_rtCall(copy, fn, 8, regs[0], regs[1], regs[2], regs[3], regs[4], regs[5], regs[6], regs[7]);
}

const char* Status() {
    static char s[400];
    const char* test = g_selfTest.load() == 1 ? "self-test passed" : g_selfTest.load() < 0 ? "self-test FAILED" : "self-test pending";
    snprintf(s, sizeof s, "%s; %s; %zu game functions checked against totk.exe's symbols", g_status, test, g_guestFns.size());
    return s;
}

}  // namespace GameCall
