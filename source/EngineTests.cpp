#include "Patch.h"
#include <stdio.h>
#include <string.h>

#include "Features.h"

int EngineTestTimerABI(bool usesThis, uintptr_t stage, uintptr_t deadline, uintptr_t context, bool fallback, int ownedPhase = -1, BYTE scene = 3);
int EngineTestLastDelay();
int EngineTestSuperWaitABI(bool usesThis, uintptr_t stage, uintptr_t context, uintptr_t caller,
    bool enabled, bool known, int& polls);
int EngineTestSuperCaller(uintptr_t caller);
int EngineTestEffectivePhaseIndex(BYTE rawPhase, unsigned profile);
int EngineTestEffectivePhaseIndexScene(BYTE rawPhase, unsigned profile, bool battleScene);
bool EngineTestSuperWaitKindAllowed(int kind);
bool EngineTestSuperCampAllowed(BYTE camp);
void EngineTestSuperWhitelist(uintptr_t caller, int kind);
void EngineTestSuperCallbacks(ULONGLONG (WINAPI* clock)(), void (WINAPI* sleep)(DWORD),
    bool (__cdecl* pump)());
bool EngineTestWriteCode(uintptr_t address, const BYTE* bytes, size_t length);

HMODULE gInstance = nullptr;
uintptr_t gGameBase = 0;

namespace {
int failures = 0;
uintptr_t timerObserved = 0;
int timerStageCalls = 0;
int timerDeadlineCalls = 0;
__declspec(naked) int ThisStage() {
    __asm {
        inc timerStageCalls
        mov timerObserved, ecx
        mov eax, [ecx]
        ret
    }
}
__declspec(naked) int ThisDeadline() {
    __asm {
        inc timerDeadlineCalls
        mov timerObserved, ecx
        mov eax, [ecx]
        ret
    }
}
int __cdecl CdeclStage() { ++timerStageCalls; return 321; }
int __cdecl CdeclDeadline() { ++timerDeadlineCalls; return 1; }
__declspec(naked) int ThisWaitStage() {
    __asm {
        inc timerStageCalls
        mov timerObserved, ecx
        xor eax, eax
        cmp timerStageCalls, 2
        jb waiting
        mov eax, [ecx]
    waiting:
        ret
    }
}
int __cdecl CdeclWaitStage() { return ++timerStageCalls >= 2 ? 321 : 0; }

ULONGLONG testClock = 10000;
int clockCalls = 0;
int sleepCalls = 0;
int pumpCalls = 0;
bool recursiveResult = false;
ULONGLONG WINAPI TestClock() { ++clockCalls; return testClock; }
void WINAPI TestSleep(DWORD value) { if (value == 0) ++sleepCalls; }
bool __cdecl TestPump() {
    ++pumpCalls;
    recursiveResult = EngineTestSuperCaller(0x12345678) == 1;
    return true;
}
void Check(bool condition, const char* name) {
    printf("%s %s\n", condition ? "PASS" : "FAIL", name);
    if (!condition) ++failures;
}

int NativeStageReference(WORD speed, BYTE phase, const BYTE table[3], BYTE& counter,
    int& sleepValue, bool& deadlineCalled) {
    const BYTE mode = static_cast<BYTE>(speed & 0xFF);
    int delay = 0;
    int selected = mode ? ((speed >> 8) ? (speed >> 8) + 1 : 1) : 0;
    if (selected == 1) {
        const BYTE value = table[phase < 3 ? phase : 0];
        if (value > 50) delay = value - 50;
        else {
            ++counter;
            delay = counter < value ? 1 : 0;
            if (counter >= 50) counter = static_cast<BYTE>(counter - 50);
        }
    } else if (selected >= 2 && selected <= 4) {
        delay = selected * 4 + 1;
    }
    sleepValue = delay;
    deadlineCalled = selected < 2;
    return 1;
}

int LegacyStageReference(WORD speed, BYTE phase, const BYTE table[3], BYTE& counter,
    int& sleepValue, bool& deadlineCalled) {
    const BYTE value = table[phase < 3 ? phase : 0];
    if (value > 50) sleepValue = value - 50;
    else {
        ++counter;
        sleepValue = counter < value ? 1 : 0;
        if (counter >= 50) counter = static_cast<BYTE>(counter - 50);
    }
    deadlineCalled = (speed & 0xFF) == 0;
    return 1;
}
}

int main() {
    SYSTEM_INFO system = {};
    GetSystemInfo(&system);
    const size_t pageBytes = system.dwPageSize;
    BYTE* pages = static_cast<BYTE*>(VirtualAlloc(nullptr, pageBytes * 2,
        MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    bool pageRestoration = pages != nullptr;
    if (pages) {
        DWORD previous = 0;
        pageRestoration = VirtualProtect(pages, pageBytes, PAGE_EXECUTE_READ, &previous) != 0;
        const BYTE patch[] = {0x90, 0x90, 0xEB, 0x00};
        gGameBase = reinterpret_cast<uintptr_t>(pages);
        pageRestoration = EngineTestWriteCode(0x400000 + pageBytes - 2, patch, sizeof(patch)) && pageRestoration;
        MEMORY_BASIC_INFORMATION first = {}, second = {};
        pageRestoration = VirtualQuery(pages, &first, sizeof(first)) &&
            VirtualQuery(pages + pageBytes, &second, sizeof(second)) && pageRestoration;
        pageRestoration = pageRestoration && first.Protect == PAGE_EXECUTE_READ &&
            second.Protect == PAGE_EXECUTE_READWRITE &&
            memcmp(pages + pageBytes - 2, patch, sizeof(patch)) == 0;
        VirtualFree(pages, 0, MEM_RELEASE);
        gGameBase = 0;
    }
    Check(pageRestoration, "cross-page runtime writes restore each original page permission independently");
    int timerValue = 0x1234;
    const uintptr_t timerContext = reinterpret_cast<uintptr_t>(&timerValue);
    Check(EngineTestTimerABI(true, reinterpret_cast<uintptr_t>(&ThisStage),
        reinterpret_cast<uintptr_t>(&ThisDeadline), timerContext, true) == timerValue &&
        timerObserved == timerContext && timerStageCalls == 1 && timerDeadlineCalls == 0,
        "6.5 phase bridge preserves ECX for the native-stage fallback");
    Check(EngineTestTimerABI(true, reinterpret_cast<uintptr_t>(&ThisStage),
        reinterpret_cast<uintptr_t>(&ThisDeadline), timerContext, false) == 1 &&
        timerObserved == timerContext && timerStageCalls == 1 && timerDeadlineCalls == 1,
        "6.5 phase bridge supplies the timer object to deadline polling");
    Check(EngineTestTimerABI(false, reinterpret_cast<uintptr_t>(&CdeclStage),
        reinterpret_cast<uintptr_t>(&CdeclDeadline), 0, true) == 321 && timerStageCalls == 2,
        "6.6 native-stage fallback keeps its original cdecl ABI");
    Check(EngineTestTimerABI(false, reinterpret_cast<uintptr_t>(&CdeclStage),
        reinterpret_cast<uintptr_t>(&CdeclDeadline), 0, false) == 1 && timerDeadlineCalls == 2,
        "6.6 phase deadline polling keeps its original cdecl ABI");
    bool guarded = true;
    for (int scene = 2; scene <= 3; ++scene) {
        for (int raw = 0; raw <= 255; ++raw) {
            const bool native = scene != 3 || raw > 3;
            const int beforeDeadline = timerDeadlineCalls, beforeStage = timerStageCalls;
            const int result = EngineTestTimerABI(true, reinterpret_cast<uintptr_t>(&ThisStage),
                reinterpret_cast<uintptr_t>(&ThisDeadline), timerContext, false, raw, static_cast<BYTE>(scene));
            guarded &= result == (native ? timerValue : 1) && timerObserved == timerContext &&
                timerStageCalls == beforeStage + (native ? 1 : 0) &&
                timerDeadlineCalls == beforeDeadline + (native ? 0 : 1) &&
                EngineTestLastDelay() == (native ? -1 : raw == 0 ? 10 : raw == 1 ? 30 : 12);
        }
    }
    Check(guarded, "6.4 live bridge checks all 256 phase bytes in battle and outside, including ECX and deadline");
    int polls = 0;
    timerStageCalls = 0;
    Check(EngineTestSuperWaitABI(true, reinterpret_cast<uintptr_t>(&ThisWaitStage), timerContext,
        0x87654321, true, false, polls) == timerValue && polls == 2 && timerStageCalls == 2 &&
        timerObserved == timerContext,
        "6.5 unknown super caller retries the native ECX timer and eventually completes");
    timerStageCalls = 0;
    Check(EngineTestSuperWaitABI(false, reinterpret_cast<uintptr_t>(&CdeclWaitStage), 0,
        0x87654321, true, false, polls) == 321 && polls == 2 && timerStageCalls == 2,
        "6.6 unknown super caller retries the native cdecl timer and eventually completes");
    timerStageCalls = 0;
    Check(EngineTestSuperWaitABI(true, reinterpret_cast<uintptr_t>(&ThisWaitStage), timerContext,
        0x12345678, false, true, polls) == timerValue && polls == 2 && timerStageCalls == 2 &&
        timerObserved == timerContext,
        "disabled super S preserves native waiting for an otherwise classified caller");
    bool pacing = true;
    const int values[] = {0, 1, 2, 25, 49, 50};
    for (int value : values) {
        int counter = 0;
        int total = 0;
        for (int i = 0; i < 50; ++i) total += StageDelay(value, counter);
        const int wanted = value ? value - 1 : 0;
        pacing = pacing && total == wanted && counter == 0;
    }
    Check(pacing, "native shared-counter pacing matches 6.6 for values 0..50");

    bool exhaustive = true;
    for (int value = 0; value <= 255; ++value) {
        for (int seed = 0; seed <= 255; ++seed) {
            int next = seed;
            const int tick = (seed >= 50 ? 0 : seed) + 1;
            const int expected = value > 50 ? value - 50 : (tick < value ? 1 : 0);
            exhaustive &= StageDelay(value, next) == expected &&
                next == (value > 50 ? seed : tick % 50);
        }
    }
    Check(exhaustive, "all 65536 pacing inputs preserve fixed delays and recover invalid counters");
    int counter = 49;
    Check(StageDelay(50, counter) == 0 && counter == 0 &&
        StageDelay(50, counter) == 1 && counter == 1,
        "value 50 produces one Sleep(0) at the 50-call rollover");

    const BYTE table[3] = {60, 60, 60};
    BYTE nativeCounter = 0;
    int sleepValue = -1;
    bool deadline = false;
    NativeStageReference(0x0001, 0, table, nativeCounter, sleepValue, deadline);
    Check(sleepValue == 10 && deadline, "0x0001 reads the phase table and keeps deadline polling");
    NativeStageReference(0x0000, 0, table, nativeCounter, sleepValue, deadline);
    Check(sleepValue == 0 && deadline, "0x0000 keeps native deadline polling with Sleep(0)");
    NativeStageReference(0x0101, 0, table, nativeCounter, sleepValue, deadline);
    Check(sleepValue == 9 && !deadline, "0x0101 uses the native fixed-rate branch");
    NativeStageReference(0x0201, 0, table, nativeCounter, sleepValue, deadline);
    Check(sleepValue == 13 && !deadline, "0x0201 uses the native fixed-rate branch");
    NativeStageReference(0x0301, 0, table, nativeCounter, sleepValue, deadline);
    Check(sleepValue == 17 && !deadline, "0x0301 uses the native fixed-rate branch");

    LegacyStageReference(0x0000, 0, table, nativeCounter, sleepValue, deadline);
    Check(sleepValue == 10 && deadline, "legacy mode 0 reads the phase table and polls the deadline");
    LegacyStageReference(0x0001, 0, table, nativeCounter, sleepValue, deadline);
    Check(sleepValue == 10 && !deadline, "legacy mode 1 reads the phase table");
    LegacyStageReference(0x0101, 0, table, nativeCounter, sleepValue, deadline);
    Check(sleepValue == 10 && !deadline, "legacy numeric speed 2 keeps the phase table");
    LegacyStageReference(0x0201, 0, table, nativeCounter, sleepValue, deadline);
    Check(sleepValue == 10 && !deadline, "legacy numeric speed 3 keeps the phase table");
    LegacyStageReference(0x0301, 0, table, nativeCounter, sleepValue, deadline);
    Check(sleepValue == 10 && !deadline, "legacy numeric speed 4 keeps the phase table");
    BYTE legacyCounter = 0;
    const BYTE legacyFast[3] = {70, 60, 60};
    LegacyStageReference(0x0101, 0, legacyFast, legacyCounter, sleepValue, deadline);
    Check(sleepValue == 20, "legacy phase value 70 produces a 20 ms wait");

    BYTE independent[3] = {60, 61, 62};
    nativeCounter = 0;
    NativeStageReference(0x0001, 2, independent, nativeCounter, sleepValue, deadline);
    Check(sleepValue == 12, "phase 2 uses its independent table byte");
    int counterForZero = 0;
    bool zeroAlways = true;
    for (int i = 0; i < 200; ++i) zeroAlways = zeroAlways && StageDelay(0, counterForZero) == 0;
    Check(zeroAlways, "phase value zero never sleeps for one millisecond");
    EngineTestSuperWhitelist(0x12345678, static_cast<int>(AnimationKind::Physical));
    EngineTestSuperCallbacks(TestClock, TestSleep, TestPump);
    Check(EngineTestSuperCaller(0x12345678) == 1 && sleepCalls == 1 && pumpCalls == 1 && recursiveResult,
        "known S presentation wait yields once and recursion completes without looping");
    Check(clockCalls == 1, "known S presentation wait samples the clock once");
    Check(EngineTestSuperCaller(0x12345678) == 1 && sleepCalls == 1 && pumpCalls == 1,
        "four-millisecond throttle suppresses duplicate scheduling work");
    Check(clockCalls == 2, "throttled S presentation wait samples the clock once");
    testClock += 4000;
    Check(EngineTestSuperCaller(0x12345678) == 1 && sleepCalls == 2 && pumpCalls == 2,
        "known long-running presentation receives another bounded yield after four milliseconds");
    Check(clockCalls == 3, "long-running S presentation wait keeps one clock sample");

    // Generic 6.4 presentation waits must never dispatch window messages from
    // deep AI/animation frames; known animation kinds keep their single pump.
    EngineTestSuperWhitelist(0x12345678, 0xFF);
    EngineTestSuperCallbacks(TestClock, TestSleep, TestPump);
    sleepCalls = pumpCalls = 0;
    testClock += 4000;
    Check(EngineTestSuperCaller(0x12345678) == 1 && sleepCalls == 1 && pumpCalls == 0,
        "generic presentation wait only yields the CPU without pumping messages");
    EngineTestSuperWhitelist(0x12345678, static_cast<int>(AnimationKind::Physical));
    EngineTestSuperCallbacks(TestClock, TestSleep, TestPump);
    sleepCalls = pumpCalls = 0;
    testClock += 4000;
    Check(EngineTestSuperCaller(0x12345678) == 1 && sleepCalls == 1 && pumpCalls == 1,
        "known animation kind still pumps exactly one message after a generic wait");

    Check(EngineTestEffectivePhaseIndex(3, 64) == 2 && EngineTestEffectivePhaseIndex(4, 64) == -1,
        "scene-agnostic 6.4 mapping follows the in-battle table");
    Check(EngineTestEffectivePhaseIndexScene(0, 64, true) == 0 &&
        EngineTestEffectivePhaseIndexScene(1, 64, true) == 1 &&
        EngineTestEffectivePhaseIndexScene(2, 64, true) == 2 &&
        EngineTestEffectivePhaseIndexScene(3, 64, true) == 2 &&
        EngineTestEffectivePhaseIndexScene(4, 64, true) == -1,
        "6.4 maps only the in-battle phase 3 to the enemy index");
    Check(EngineTestEffectivePhaseIndexScene(0, 64, false) == -1 &&
        EngineTestEffectivePhaseIndexScene(2, 64, false) == -1 &&
        EngineTestEffectivePhaseIndexScene(3, 64, false) == -1,
        "6.4 rejects every phase outside the battle scene");
    Check(EngineTestEffectivePhaseIndexScene(0, 65, true) == 0 &&
        EngineTestEffectivePhaseIndexScene(0, 65, false) == 0 &&
        EngineTestEffectivePhaseIndexScene(2, 66, true) == 2 &&
        EngineTestEffectivePhaseIndexScene(3, 65, true) == -1 &&
        EngineTestEffectivePhaseIndexScene(3, 66, false) == -1,
        "6.5 and 6.6 keep rejecting phase 3 regardless of scene");

    FeatureSettings savedSettings = gFeatureSettings;
    for (bool& enabled : gFeatureSettings.animationKinds) enabled = false;
    Check(!EngineTestSuperWaitKindAllowed(0xFF) && !EngineTestSuperWaitKindAllowed(0),
        "generic presentation is disabled when every animation kind is off");
    for (size_t kind = 0; kind < static_cast<size_t>(AnimationKind::Count); ++kind) {
        for (bool& enabled : gFeatureSettings.animationKinds) enabled = false;
        gFeatureSettings.animationKinds[kind] = true;
        Check(EngineTestSuperWaitKindAllowed(static_cast<int>(kind)) &&
            EngineTestSuperWaitKindAllowed(0xFF) &&
            !EngineTestSuperWaitKindAllowed(-1) &&
            !EngineTestSuperWaitKindAllowed(static_cast<int>(AnimationKind::Count)),
            "generic presentation follows any enabled animation kind");
    }
    gFeatureSettings.animationCamps[0] = true;
    gFeatureSettings.animationCamps[1] = false;
    gFeatureSettings.animationCamps[2] = true;
    Check(EngineTestSuperCampAllowed(0) && !EngineTestSuperCampAllowed(1) &&
        EngineTestSuperCampAllowed(2) && !EngineTestSuperCampAllowed(3),
        "camp gate keeps the three phase flags and rejects unknown phases");
    gFeatureSettings = savedSettings;

    printf("Engine verification: %d failures\n", failures);
    return failures ? 1 : 0;
}
