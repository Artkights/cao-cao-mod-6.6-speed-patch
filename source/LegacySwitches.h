#pragma once

#include "Patch.h"
#include "EngineProfile.h"

// 6.5 / 6.6 only: the upstream (Puluomiyuhun v0.61) optimization()/routine()
// switches, re-hosted on the addresses that actually exist in those builds.
//
// The 1.6.0 release replicated the 6.4 profile byte-for-byte (Legacy64.cpp,
// 43 journalled ranges).  The 6.5/6.6 builds keep the *same* option array at
// 0x501A65 and the same label table at 0x4BEEC0, so the switches can be
// re-hosted as small per-site writes instead of code patches.  Several hosts
// moved or were rewritten, and those items are reported as unavailable
// ("仅 6.4 生效") rather than guessed.
//
// All entry points are no-ops for the 6.4 build.

// Captures the restoration baseline for every 6.5/6.6 site.  Read-only.
bool LegacySwitchesInitialize();

// Applies the optimization/routine switches for the compiled profile.
bool LegacySwitchesApply(const Settings& settings);

// Rolls the most recent apply back to the bytes it replaced (used when the
// acceleration-site commit fails and the proxy must stay unchanged).
void LegacySwitchesUndoLastApply();

// Restores every captured site (used by RestoreEngine).
void LegacySwitchesRestore();

const wchar_t* LegacySwitchesError();

// Reads the engine's current merit value.  The immediate lives at 0x44D52F
// (`6A 32` = push 0x32); 0x44D52E is the opcode in every build and must never
// be written.  The health-bar ratio has no variable on 6.5/6.6.
bool LegacySwitchesReadEngineOptDefaults(int& healthBar, int& merit);

#ifdef XA66_TEST
void LegacySwitchesTestFailWrite(int index);
int LegacySwitchesTestWriteCount();
#endif
