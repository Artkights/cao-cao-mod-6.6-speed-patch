#pragma once

#include "Patch.h"
#include "EngineProfile.h"

// 6.4 profile only: byte-for-byte replication of the upstream (Puluomiyuhun)
// v0.61 patch's fixed-site writes for stage_speed()/optimization()/routine().
//
// The upstream patch wrote these ranges with WriteProcessMemory in the game
// process.  This module reproduces the same addresses, the same bytes and the
// same quirks (partial restores, "always write" value sites, the version byte
// store) while keeping a journal/restore baseline of its own.
//
// The shared wait call at 0x42C4E8 and the input-modifier byte at 0x413324 are
// owned by the engine site table, so this module never touches them.
//
// All entry points are no-ops for the 6.5/6.6 builds.

// Captures the restoration baseline for every legacy range.  Must run once
// after the engine layout has been resolved.  Initialization itself never
// writes game bytes.
bool Legacy64Initialize();

// Operands the injected stage stub has to carry.  The upstream v0.61 patch
// hard-coded the stock 6.4 values (speed variable 0x500F53, "delayed sleep"
// 0x4298E7, wait probe 0x42C476); MOD engines that rebuilt the wait helper
// moved all three, and calling the stale targets returns into the pushed
// arguments (0/1) - an immediate access violation.  EngineLayout already
// resolves and signature-checks the real ones, so they are handed in here and
// the stub is generated instead of copied.
void Legacy64SetStageOperands(uintptr_t speed, uintptr_t sleep, uintptr_t deadline,
    uintptr_t phase);
void Legacy64ClearStageOperands();

// True when the injected stage code (0x4750DB) and the stage value table
// (0x475200) were captured successfully AND the stub operands are known.
bool Legacy64StageAvailable();

// Single transactional entry used by ApplyEngineState: stage values/code (when
// the phase switch is on), the 19 optimisation switches and the 13 routine
// switches are composed together and committed once.  Ranges modified by
// another patch are skipped and reported through Legacy64Error().
bool Legacy64ApplyAll(const Settings& settings);

// True when the settings actually ask for one of the switches this module (or
// the 6.5/6.6 LegacySwitches module) consumes.  optCheck[4] is the native
// ctrl/shift switch written through the input-modifier site and optCheck[6] is
// unused, so neither may make the legacy module run.
bool LegacySwitchRequested(const Settings& settings);

// Rolls the most recent apply back to the bytes it replaced (used when the
// acceleration-site commit fails and the proxy must stay unchanged).
void Legacy64UndoLastApply();

// Individual entries kept for focused tests; each is its own transaction.
bool Legacy64ApplyStage(const Settings& settings);
bool Legacy64ApplyOptimize(const Settings& settings);
bool Legacy64ApplyRoutine(const Settings& settings);

// Restores every captured legacy range (used by RestoreEngine).
void Legacy64Restore();

const wchar_t* Legacy64Error();

// The upstream Init() read the current engine values for the two numeric
// optimization fields; used as the fallback when the config lines are absent.
bool Legacy64ReadEngineOptDefaults(int& healthBar, int& merit);

#ifdef XA66_TEST
void Legacy64TestFailWrite(int index);
int Legacy64TestWriteCount();
#endif
