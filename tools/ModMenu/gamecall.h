#pragma once
#include <cstdint>

// Calling the game's own (recompiled) functions from the mod menu.
//
// totk.exe runs each lifted Switch function as a host function `void f_70xxxxxxxx(Cpu*)`, where Cpu (1 KB) holds the
// guest registers: u64 x[32] +0, sp +0x100, pc +0x108, ..., tpidr +0x118, thread +0x138, v[32] +0x200 (from the exe's
// DWARF). The runtime's `uint64_t rt_call(Cpu*, uint64_t guestFn, int n, ...)` runs a guest function with up to 8
// integer arguments in x0..x7 and returns x0, but it needs a real guest thread's Cpu, used on that thread.
//
// So the menu hooks `rt_svc(Cpu*, uint32_t imm, uint64_t pc)`, which every guest thread enters for each syscall, many
// times a frame: a queued job runs there with that thread's Cpu, and Call() runs guest code on a copy of it with the
// stack pointer on a private 4 MB stack (one per host thread), so neither the thread's registers nor its own guest
// stack are touched (worker stacks are small: borrowing them crashed fly mode).
namespace GameCall {

// Patches rt_svc, found with rt_call by name in totk.exe's COFF symbol table (so a rebuilt totk.exe from a newer port
// release still works if it keeps its symbols), falling back to the 0.3.1 build's addresses. False, nothing changed,
// if neither works or a safety check fails. Jobs only run once the first syscall shows the expected Cpu layout and
// the self-test call passed.
bool Install();

// Runs `job` once with the game's main thread's Cpu (host thread "guest main"), from a small queue. Only the main
// thread: creating actors from a worker crashed the engine, and a worker paused at a syscall may hold locks (running
// game code there deadlocked the game).
void RunOnMainThread(void (*job)(void* cpu));

// Calls the guest function at `guestFn` (a Switch address, main at 0x7000000000) with `n` (<= 8) arguments,
// from inside a job. Returns x0.
uint64_t Call(void* cpu, uint64_t guestFn, int n, const uint64_t* args);

// Same, with a float first argument in s0 (v0's low 32 bits; Cpu v[32] at +0x200) and up to 4 integer arguments.
uint64_t CallF(void* cpu, uint64_t guestFn, float f0, int n, const uint64_t* args);

// For calls with more than 8 arguments: x0..x7 = regs, then `stack` (8-byte slots) on the guest stack. Scratch(cpu)
// is the guest address of 0x800 bytes at the top of this thread's private call stack, free for the caller's own data
// (strings, structs, matrices) during a job; the callee's frames start 0x1000 below the top.
uint64_t Scratch(void* cpu);
uint64_t CallStack(void* cpu, uint64_t guestFn, const uint64_t regs[8], const uint64_t* stack, int nStack);

const char* Status();

// Update safety (gamecall.cpp, "Update safety"): game calls only run when the game is 1.4.3 (exefs\main build id),
// totk.exe has the symbols, the guest CPU layout checks out and a harmless self-test call returned the right value;
// each call's target must be one of totk.exe's f_70xxxxxxxx functions. A crash during the self-test is remembered
// (Mod Menu\game_calls_testing.txt) and keeps game calls off for that totk.exe. Problem() says why game calls are off
// (or that the main thread wasn't found), nullptr if nothing is wrong (or still being checked).
const char* Problem();
// True when the game is known to be 1.4.3 (exefs\main build id, or unreadable but the self-test passed). Features that
// read or write fixed addresses in the game's data (world speed, pause manager, physics object) check this first.
bool GameVersionOk();

// Offline check of a totk.exe for check_update.exe: prints OK / WARN / FAIL lines through `out`, returns the FAILs.
int CheckExe(const wchar_t* exePath, const wchar_t* modDir, void (*out)(const char* line));

// Addresses of the port's own host functions by name (COFF symbols of totk.exe, statics included). False, all
// nullptr, unless every name is found.
bool FindExeFunctions(const char* const names[], void* out[], int n);

}  // namespace GameCall
