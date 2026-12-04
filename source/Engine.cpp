#include "Patch.h"
#include "EngineLayout.h"
#include "EngineIo.h"
#include "Legacy64.h"
#include "LegacySwitches.h"
#include "PeImage.h"
#include "Features.h"
#include "HangWatchdog.h"
#include "NoticePresentation.h"
#include <mmsystem.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <atomic>

#pragma comment(lib, "winmm.lib")

namespace {
const uintptr_t kPreferredBase = 0x400000;
struct Site {
    uintptr_t address;
    size_t length;
    BYTE original[8];
    BYTE current[8];
    unsigned capability;
    bool available;
};
struct RuntimeJournalEntry {
    bool active = false;
    bool expectedValid = false;
    uintptr_t address = 0;
    size_t length = 0;
    BYTE original[8] = {};
    BYTE expected[8] = {};
};
Site gSites[] = {
    {0x42D5B0, 4, {0x55, 0x8B, 0xEC, 0xE8}, {}, CapabilitySuperDialog, true},
    {0x4332A6, 4, {0x55, 0x8B, 0xEC, 0x6A}, {}, CapabilitySuperMapText, true},
    {0x422DBA, 3, {0x55, 0x8B, 0xEC}, {}, CapabilitySuperDelay, true},
    {0x429964, 5, {0xE8, 0x7C, 0x2B, 0x00, 0x00}, {}, CapabilitySuperR, true},
    {0x42C4E8, 5, {0xE8, 0xF3, 0x8B, 0x04, 0x00}, {}, CapabilitySuperS | CapabilityPhase, true},
    {0x413324, 1, {0x10}, {}, CapabilityInput, true},
    {0x42DB2C, 4, {0x55, 0x8B, 0xEC, 0x6A}, {}, CapabilityDialog3, true},
    {0x415B40, 2, {0xD1, 0xE0}, {}, CapabilityExtraDelay, true},
    {0x42C4EF, 2, {0x75, 0x07}, {}, CapabilitySuperS, true},
    {0x42C812, 2, {0xE8, 0x29}, {}, CapabilityDialogDisplay, true},
    {0x455CE5, 2, {0xE8, 0x56}, {}, CapabilityExtendedDisplay, true},
    {0x4416C6, 2, {0x6A, 0x04}, {}, CapabilityPreviewTick, true},
    {0x4250E6, 5, {}, {}, CapabilityNativeSuper, true}
};
const size_t kSiteCount = sizeof(gSites) / sizeof(gSites[0]);
const size_t kNativeRouteSite = EngineSiteCount;
EngineLayout DefaultLayout() {
    EngineLayout layout;
    layout.profile = EngineProfileId::Ccz66;
    layout.waitWrapper = 0x42C4E5;
    layout.nativeSiteMask = (1u << SiteDialog3)|(1u << SiteExtraDelay)|(1u << SiteWaitBranch)|
        (1u << SiteDialogDisplay)|(1u << SiteDialog)|(1u << SiteMapText)|(1u << SiteExtendedDisplay);
    const uintptr_t sites[EngineSiteCount] = {0x42D5B0,0x4332A6,0x422DBA,0x429964,0x42C4E8,
        0x413324,0x42DB2C,0x415B40,0x42C4EF,0x42C812,0x455CE5,0};
    memcpy(layout.sites, sites, sizeof(sites));
    layout.nativeStage = 0x4750E0;
    layout.nativeSuper = 0x4250E6;
    layout.nativeSuperCall = 0x4132E3;
    layout.nativeSuperState = 0x500ADB;
    layout.nativeSuperBusy = 0x500E0C;
    layout.deadline = 0x40C19D;
    layout.sleep = 0x411195;
    layout.pump = 0x47EAC4;
    layout.phase = 0x4B3D18;
    layout.speed = 0x500AD8;
    layout.phaseTable = 0x4750DC;
    layout.phaseCounter = 0x4750DF;
    for (size_t i = 0; i < EngineSiteCount; ++i)
        memcpy(layout.siteOriginal[i], gSites[i].original, sizeof(layout.siteOriginal[i]));
    const BYTE enabled[EngineSiteCount][8] = {
        {0xC2,0x0C,0,0xE8},{0xC2,0x10,0,0x6A},{0xC2,0x04,0},
        {0x90,0x90,0x90,0x90,0x90},{},{0x10},{0xC2,0x04,0,0x6A},
        {0xEB,0x06},{0xEB,0x07},{0xEB,0x1D},{0xEB,0xF5},{0x6A,0x00}
    };
    memcpy(layout.siteEnabled, enabled, sizeof(enabled));
    layout.capabilities = CapabilitySuperDialog|CapabilitySuperMapText|CapabilitySuperDelay|
        CapabilitySuperR|CapabilitySuperS|CapabilityPhase|CapabilityInput|CapabilityDialog3|
        CapabilityExtraDelay|CapabilityDialogDisplay|CapabilityExtendedDisplay|CapabilityNativeSuper;
    return layout;
}
EngineLayout gLayout = DefaultLayout();
RuntimeJournalEntry gSiteJournal[kSiteCount] = {};
RuntimeJournalEntry gPhaseJournal = {};
RuntimeJournalEntry gNativeStateJournal = {};
RuntimeJournalEntry gNativeBusyJournal = {};
bool gInitialized = false;
size_t gRuntimeImageSize = 0;
wchar_t gError[256] = {};
SRWLOCK gPhaseLock = SRWLOCK_INIT;
struct PhaseState {
    bool enabled;
    bool flags[3];
    int values[3];
    int counters[3];
};
PhaseState gPhase = {};
BYTE gPhaseOriginal[4] = {};
BYTE gPhaseCurrent[3] = {};
bool gPhaseDataAvailable = false;
BOOL (WINAPI* gRealCounter)(LARGE_INTEGER*) = nullptr;
ULONGLONG (WINAPI* gRealTick64)() = nullptr;
LONGLONG gRealFrequency = 0;
void (WINAPI* gRealSleep)(DWORD) = nullptr;
bool gUseQpc = false;
void* gSuperThunk = nullptr;
void* gSuperTarget = nullptr;
void* gPhaseTarget = nullptr;
void* gNativeTarget = nullptr;
void (__cdecl* gNativeToggleHandler)() = nullptr;
bool gNativeDataAvailable = false;
bool gSuperR = false;
bool gSuperS = false;
bool gPhaseInstalled = false;
// True while at least one 6.4 legacy switch is active, so the last apply that
// turns everything off still writes the native bytes back.
bool gLegacyApplied = false;
thread_local volatile LONG gSuperBusy = 0;
thread_local bool gSuperScheduled = false;
thread_local ULONGLONG gSuperLast = 0;
#ifdef XA66_TEST
int gFailWrite = -1;
int gWriteCount = 0;
ULONGLONG (WINAPI* gTestSuperClock)() = nullptr;
void (WINAPI* gTestSuperSleep)(DWORD) = nullptr;
bool (__cdecl* gTestSuperPump)() = nullptr;
// Existing deterministic harnesses keep mapped images in std::vector storage.
// Production and the strict runtime harness require executable live pages.
bool gTestSyntheticDataImage = false;
bool gTestDirectPointers = false;
struct SyntheticImageCopy {
    BYTE* bytes = nullptr;
    ~SyntheticImageCopy() { if (bytes) VirtualFree(bytes, 0, MEM_RELEASE); }
    bool Capture(const BYTE* source, std::wstring& error) {
        IMAGE_DOS_HEADER dos = {};
        IMAGE_NT_HEADERS32 nt = {};
        const uintptr_t origin = reinterpret_cast<uintptr_t>(source);
        if (!ReadRuntimeMemory(source, &dos, sizeof(dos), error) ||
            dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < sizeof(dos) ||
            dos.e_lfanew > 0x100000 || static_cast<uintptr_t>(dos.e_lfanew) > UINTPTR_MAX - origin ||
            !ReadRuntimeMemory(reinterpret_cast<const void*>(origin + dos.e_lfanew), &nt, sizeof(nt), error) ||
            nt.Signature != IMAGE_NT_SIGNATURE || nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC ||
            !nt.OptionalHeader.SizeOfImage || nt.OptionalHeader.SizeOfImage > kMaximumPeAnalysisImage) return false;
        bytes = static_cast<BYTE*>(VirtualAlloc(nullptr, nt.OptionalHeader.SizeOfImage,
            MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        return bytes && ReadRuntimeMemory(source, bytes, nt.OptionalHeader.SizeOfImage, error);
    }
};
#endif

extern "C" int __cdecl SuperYieldBridge();
extern "C" int __cdecl LegacyPhaseBridge();
extern "C" void __cdecl NativeToggleBridge();

void SetError(const wchar_t* text) {
    wcsncpy_s(gError, text, _TRUNCATE);
}

void SetErrorIfEmpty(const wchar_t* text) {
    if (!gError[0]) SetError(text);
}

bool WriteMemory(uintptr_t address, const BYTE* bytes, size_t length);

BYTE* At(uintptr_t address) {
    return reinterpret_cast<BYTE*>(gGameBase + address - kPreferredBase);
}

bool ReadBytes(uintptr_t address, void* destination, size_t length) {
#ifdef XA66_TEST
    if (gTestDirectPointers) {
        std::wstring error;
        return ReadRuntimeMemory(reinterpret_cast<const void*>(address), destination, length, error);
    }
#endif
    if (address < kPreferredBase || !gGameBase) return false;
    const uintptr_t rva = address - kPreferredBase;
    if ((gRuntimeImageSize && (rva > gRuntimeImageSize || length > gRuntimeImageSize - rva)) ||
        rva > UINTPTR_MAX - gGameBase) return false;
    std::wstring error;
    return ReadRuntimeMemory(reinterpret_cast<const void*>(gGameBase + rva), destination, length, error);
}

bool LiveRange(uintptr_t address, size_t length, bool executable) {
    if (address < kPreferredBase || !gGameBase) return false;
    const uintptr_t rva = address - kPreferredBase;
    if ((gRuntimeImageSize && (rva > gRuntimeImageSize || length > gRuntimeImageSize - rva)) ||
        rva > UINTPTR_MAX - gGameBase) return false;
#ifdef XA66_TEST
    executable = executable && !gTestSyntheticDataImage;
#endif
    std::wstring error;
    return ValidateRuntimeMemory(reinterpret_cast<const void*>(gGameBase + rva), length, executable, error);
}

bool MatchBytes(uintptr_t address, const BYTE* expected, size_t length) {
    BYTE actual[16] = {};
    return length <= sizeof(actual) && ReadBytes(address, actual, length) &&
        memcmp(actual, expected, length) == 0;
}

void StartJournal(RuntimeJournalEntry& entry, uintptr_t address, size_t length,
    const BYTE* original) {
    entry = RuntimeJournalEntry();
    if (!address || !length || length > sizeof(entry.original) || !original) return;
    entry.active = true;
    entry.expectedValid = true;
    entry.address = address;
    entry.length = length;
    memcpy(entry.original, original, length);
    memcpy(entry.expected, original, length);
}

void JournalExpected(RuntimeJournalEntry& entry, const BYTE* expected) {
    if (!entry.active || !expected) return;
    memcpy(entry.expected, expected, entry.length);
    entry.expectedValid = true;
}

bool RestoreMemoryJournal(RuntimeJournalEntry& entry, const wchar_t* label,
    size_t ownedLength = SIZE_MAX) {
    if (!entry.active || !entry.expectedValid || !entry.address) return true;
    BYTE actual[8] = {};
    if (!ReadBytes(entry.address, actual, entry.length)) {
        SetError(label);
        return false;
    }
    if (ownedLength == SIZE_MAX) ownedLength = entry.length;
    if (ownedLength > entry.length ||
        (memcmp(actual, entry.expected, ownedLength) != 0 &&
         memcmp(actual, entry.original, ownedLength) != 0)) {
        SetError(label);
        return false;
    }
    if (memcmp(actual, entry.original, entry.length) == 0) {
        JournalExpected(entry, entry.original);
        return true;
    }
    if (!WriteMemory(entry.address, entry.original, entry.length)) {
        SetError(label);
        return false;
    }
    JournalExpected(entry, entry.original);
    return true;
}

void BytesToText(const BYTE* bytes, size_t length, wchar_t* text, size_t capacity) {
    if (!text || !capacity) return;
    text[0] = 0;
    size_t used = 0;
    for (size_t i = 0; i < length && used + 3 < capacity; ++i) {
        const int written = swprintf_s(text + used, capacity - used,
            i ? L" %02X" : L"%02X", static_cast<unsigned>(bytes[i]));
        if (written <= 0) break;
        used += static_cast<size_t>(written);
    }
}

void SetSiteMismatch(const wchar_t* prefix, const Site& site, const BYTE* expected) {
    BYTE actual[8] = {};
    wchar_t expectedText[32] = {};
    wchar_t actualText[32] = {};
    BytesToText(expected, site.length, expectedText, sizeof(expectedText) / sizeof(expectedText[0]));
    if (ReadBytes(site.address, actual, site.length))
        BytesToText(actual, site.length, actualText, sizeof(actualText) / sizeof(actualText[0]));
    else
        wcscpy_s(actualText, L"<unreadable>");
    swprintf_s(gError, L"%ls（地址 0x%08X，期望 [%ls]，实际 [%ls]）",
        prefix, static_cast<unsigned>(site.address), expectedText, actualText);
}

bool WriteProtectedBytes(uintptr_t address, const BYTE* bytes, size_t length, bool executable) {
    // Site writes stay within eight bytes; the legacy compatibility module may
    // write whole code blocks (up to a few hundred bytes) through this helper.
    if (!bytes || !length || length > 512 || !LiveRange(address, length, executable)) return false;
    BYTE* location = At(address);
    struct Segment { BYTE* address; size_t length; DWORD protection; } segments[8] = {};
    size_t count = 0, offset = 0;
    bool prepared = true;
    while (offset < length && count < ARRAYSIZE(segments)) {
        MEMORY_BASIC_INFORMATION region = {};
        const uintptr_t at = reinterpret_cast<uintptr_t>(location + offset);
        if (!VirtualQuery(location + offset, &region, sizeof(region))) { prepared = false; break; }
        const uintptr_t origin = reinterpret_cast<uintptr_t>(region.BaseAddress);
        if (region.RegionSize > UINTPTR_MAX - origin || origin + region.RegionSize <= at) {
            prepared = false;
            break;
        }
        const size_t available = static_cast<size_t>(origin + region.RegionSize - at);
        const size_t part = length - offset < available ? length - offset : available;
        Segment& segment = segments[count];
        segment.address = location + offset;
        segment.length = part;
        const DWORD executeBits = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
        const DWORD protection = executable || (region.Protect & executeBits) ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE;
        if (!VirtualProtect(segment.address, part, protection, &segment.protection)) { prepared = false; break; }
        ++count;
        offset += part;
    }
    prepared = prepared && offset == length;
    bool written = false;
    if (prepared) {
        __try {
            memcpy(location, bytes, length);
            written = true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            written = false;
        }
    }
    const bool flushed = !written || FlushInstructionCache(GetCurrentProcess(), location, length) != 0;
    bool restored = true;
    while (count) {
        const Segment& segment = segments[--count];
        DWORD ignored = 0;
        restored = VirtualProtect(segment.address, segment.length, segment.protection, &ignored) != 0 && restored;
    }
    return prepared && written && flushed && restored;
}

bool WriteSite(const Site& site, const BYTE* bytes, bool rollback = false) {
    if (!site.length || site.length > sizeof(site.original)) return false;
#ifdef XA66_TEST
    if (!rollback && gFailWrite >= 0 && gWriteCount++ == gFailWrite) return false;
#else
    (void)rollback;
#endif
    return WriteProtectedBytes(site.address, bytes, site.length, true);
}

bool WriteMemory(uintptr_t address, const BYTE* bytes, size_t length) {
    return WriteProtectedBytes(address, bytes, length, false);
}

bool RestoreSiteJournals() {
    // Check every site before writing any of them.  A third-party patch that
    // changed one site therefore cannot leave earlier sites half-restored.
    BYTE previousActual[kSiteCount][8] = {};
    for (size_t i = 0; i < kSiteCount; ++i) {
        RuntimeJournalEntry& entry = gSiteJournal[i];
        if (!entry.active || !entry.expectedValid || !entry.address) continue;
        if (!ReadBytes(entry.address, previousActual[i], entry.length) ||
            (memcmp(previousActual[i], entry.expected, entry.length) != 0 &&
             memcmp(previousActual[i], entry.original, entry.length) != 0)) {
            SetError(L"运行时恢复冲突：目标指令已被其它补丁修改，未覆盖现有字节。");
            return false;
        }
    }
    size_t restored[ARRAYSIZE(gSiteJournal)] = {};
    size_t count = 0;
    for (size_t i = 0; i < kSiteCount; ++i) {
        RuntimeJournalEntry& entry = gSiteJournal[i];
        if (!entry.active || !entry.expectedValid ||
            memcmp(previousActual[i], entry.original, entry.length) == 0) continue;
        if (!WriteSite(gSites[i], entry.original)) {
            // A failed write can have copied bytes before protection/cache
            // restoration failed. Include that site in the rollback as well.
            bool rolledBack = WriteSite(gSites[i], previousActual[i], true);
            for (size_t j = 0; j < count; ++j) {
                const bool okay = WriteSite(gSites[restored[j]], previousActual[restored[j]], true);
                rolledBack = okay && rolledBack;
            }
            SetError(rolledBack ? L"运行时恢复写入失败，未完成恢复。" :
                L"运行时恢复和回滚均失败，请重启游戏后重试。");
            return false;
        }
        restored[count++] = i;
    }
    // Commit journal state only after the entire instruction transaction has
    // succeeded. A retry after rollback must still expect the installed bytes.
    for (size_t i = 0; i < kSiteCount; ++i) {
        RuntimeJournalEntry& entry = gSiteJournal[i];
        if (!entry.active || !entry.expectedValid) continue;
        JournalExpected(entry, entry.original);
        memcpy(gSites[i].current, entry.original, entry.length);
    }
    return true;
}

bool Rel32Reachable(uintptr_t instruction, uintptr_t target) {
    const int64_t displacement = static_cast<int64_t>(target) -
        static_cast<int64_t>(instruction + 5);
    return displacement >= INT32_MIN && displacement <= INT32_MAX;
}

void* AllocateNearThunk(uintptr_t instruction, uintptr_t target) {
    if (Rel32Reachable(instruction, target)) return reinterpret_cast<void*>(target);
    const uintptr_t granularity = 0x10000;
    const uintptr_t center = instruction & ~(granularity - 1);
    for (uintptr_t distance = 0; distance <= 0x7F000000; distance += granularity) {
        const uintptr_t hints[] = {
            center + distance,
            center >= distance ? center - distance : 0
        };
        for (uintptr_t hint : hints) {
            if (!hint) continue;
            BYTE* thunk = static_cast<BYTE*>(VirtualAlloc(reinterpret_cast<void*>(hint), 16,
                MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
            if (!thunk || !Rel32Reachable(instruction, reinterpret_cast<uintptr_t>(thunk))) {
                if (thunk) VirtualFree(thunk, 0, MEM_RELEASE);
                continue;
            }
            thunk[0] = 0xB8;
            const uint32_t absolute = static_cast<uint32_t>(target);
            memcpy(thunk + 1, &absolute, sizeof(absolute));
            thunk[5] = 0xFF;
            thunk[6] = 0xE0;
            FlushInstructionCache(GetCurrentProcess(), thunk, 7);
            return thunk;
        }
    }
    return nullptr;
}

bool SuperCallBytes(BYTE* bytes, uintptr_t instruction) {
    const uintptr_t bridge = reinterpret_cast<uintptr_t>(&SuperYieldBridge);
    if (!gSuperTarget) {
        gSuperTarget = AllocateNearThunk(instruction, bridge);
        if (!gSuperTarget) return false;
    }
    if (!Rel32Reachable(instruction, reinterpret_cast<uintptr_t>(gSuperTarget))) return false;
    bytes[0] = 0xE8;
    const int32_t displacement = static_cast<int32_t>(reinterpret_cast<uintptr_t>(gSuperTarget) -
        (instruction + 5));
    memcpy(bytes + 1, &displacement, sizeof(displacement));
    return true;
}

bool PhaseCallBytes(BYTE* bytes, uintptr_t instruction) {
    const uintptr_t bridge = reinterpret_cast<uintptr_t>(&LegacyPhaseBridge);
    if (!gPhaseTarget) {
        gPhaseTarget = AllocateNearThunk(instruction, bridge);
        if (!gPhaseTarget) return false;
    }
    if (!Rel32Reachable(instruction, reinterpret_cast<uintptr_t>(gPhaseTarget))) return false;
    bytes[0] = 0xE8;
    const int32_t displacement = static_cast<int32_t>(reinterpret_cast<uintptr_t>(gPhaseTarget) -
        (instruction + 5));
    memcpy(bytes + 1, &displacement, sizeof(displacement));
    return true;
}

bool NativeJumpBytes(BYTE* bytes, uintptr_t instruction) {
    const uintptr_t bridge = reinterpret_cast<uintptr_t>(&NativeToggleBridge);
    if (!gNativeTarget) {
        gNativeTarget = AllocateNearThunk(instruction, bridge);
        if (!gNativeTarget) return false;
    }
    if (!Rel32Reachable(instruction, reinterpret_cast<uintptr_t>(gNativeTarget))) return false;
    bytes[0] = 0xE9;
    const int32_t displacement = static_cast<int32_t>(reinterpret_cast<uintptr_t>(gNativeTarget) -
        (instruction + 5));
    memcpy(bytes + 1, &displacement, sizeof(displacement));
    return true;
}

extern "C" void __cdecl NativeToggleBridge() {
    if (gNativeToggleHandler) gNativeToggleHandler();
}

ULONGLONG SuperClock() {
#ifdef XA66_TEST
    if (gTestSuperClock) return gTestSuperClock();
#endif
    if (gUseQpc && gRealCounter && gRealFrequency > 0) {
        LARGE_INTEGER value = {};
        if (gRealCounter(&value)) {
            const ULONGLONG seconds = static_cast<ULONGLONG>(value.QuadPart / gRealFrequency);
            const LONGLONG remainder = value.QuadPart % gRealFrequency;
            // Keep the conversion integer-only.  This function runs from the
            // presentation wait bridge; converting the remainder through a
            // double needlessly enters the floating-point pipeline and can
            // round the four-millisecond throttle boundary differently on
            // different CPUs.
            return seconds * 1000000ULL +
                static_cast<ULONGLONG>(remainder) * 1000000ULL /
                static_cast<ULONGLONG>(gRealFrequency);
        }
    }
    return gRealTick64 ? gRealTick64() * 1000ULL : static_cast<ULONGLONG>(GetTickCount()) * 1000ULL;
}

void SuperSleep(DWORD delay) {
#ifdef XA66_TEST
    if (gTestSuperSleep) { gTestSuperSleep(delay); return; }
#endif
    gRealSleep(delay);
}

bool SuperPump() {
#ifdef XA66_TEST
    if (gTestSuperPump) return gTestSuperPump();
#endif
    MSG message = {};
    // Leave WM_QUIT queued for the application's outer message loop.
    if (!PeekMessageA(&message, nullptr, 0, 0, PM_NOREMOVE) || message.message == WM_QUIT) return false;
    reinterpret_cast<void (__cdecl*)()>(At(gLayout.pump))();
    return true;
}

int KnownWaitCallerKind(uintptr_t caller) {
    for (size_t i = 0; i < gLayout.waitCallerCount; ++i)
        if (gLayout.waitCallers[i] == caller) return gLayout.waitKinds[i];
    return -1;
}

int CallTimerFunction(uintptr_t address, uintptr_t context) {
    if (gLayout.stageUsesThis)
        return reinterpret_cast<int (__thiscall*)(void*)>(At(address))(reinterpret_cast<void*>(context));
    return reinterpret_cast<int (__cdecl*)()>(At(address))();
}

int NativeStageCall(uintptr_t context) {
    return CallTimerFunction(gLayout.nativeStage, context);
}

static int LegacyStageDelay(int value, int& counter) {
    if (value > 50) return value - 50;
    ++counter;
    const int delay = counter < value ? 1 : 0;
    if (counter >= 50) counter -= 50;
    return delay;
}

void (*gRuntimeLog)(const wchar_t*, const std::wstring&) = nullptr;
std::atomic<unsigned> gPhaseTraceBits[8] = {};
std::atomic<unsigned> gPhaseSettingsBits = 0;

void TracePhaseOnce(BYTE rawPhase, int mappedPhase) {
    const unsigned word = rawPhase >> 5;
    const unsigned bit = 1u << (rawPhase & 31);
    if (gPhaseTraceBits[word].fetch_or(bit) & bit) return;
    if (!gRuntimeLog) return;
    BYTE scene = 0xFF;
    if (gLayout.sceneState) ReadBytes(gLayout.sceneState, &scene, sizeof(scene));
    const unsigned flags = gPhaseSettingsBits.load(std::memory_order_relaxed);
    wchar_t detail[160] = {};
    swprintf_s(detail, L"raw=%u mapped=%d scene=%u phaseEnabled=%d superEnabled=%d",
        static_cast<unsigned>(rawPhase), mappedPhase, static_cast<unsigned>(scene),
        (flags & 1u) ? 1 : 0, (flags & 2u) ? 1 : 0);
    gRuntimeLog(L"phase-sample", detail);
}

// First-hit-per-(caller, decision) trace for the super wait bridge. A release
// user can reproduce one battle and see exactly which callers still fall back
// to native timing and why, without flooding the log on the hot path.
struct SuperSampleEntry {
    uintptr_t caller;
    unsigned char code;
};
SuperSampleEntry gSuperSamples[256] = {};
unsigned gSuperSampleCount = 0;
thread_local uintptr_t gSuperSampleLastCaller = 0;
thread_local unsigned char gSuperSampleLastCode = 0xFF;

void TraceSuperDecision(uintptr_t caller, int kind, int camp, unsigned char code,
    const wchar_t* decision) {
    // The hang watchdog keeps every decision, not only the first one per caller,
    // so a report ends with the waits that led into the freeze.
    BYTE scene = 0xFF;
    if (gLayout.sceneState) ReadBytes(gLayout.sceneState, &scene, sizeof(scene));
    HangWatchdogRecord(caller, kind, camp, static_cast<int>(scene), code);
    if (!gRuntimeLog) return;
    if (caller == gSuperSampleLastCaller && code == gSuperSampleLastCode) return;
    for (unsigned i = 0; i < gSuperSampleCount; ++i)
        if (gSuperSamples[i].caller == caller && gSuperSamples[i].code == code) {
            gSuperSampleLastCaller = caller;
            gSuperSampleLastCode = code;
            return;
        }
    if (gSuperSampleCount >= ARRAYSIZE(gSuperSamples)) return;
    gSuperSamples[gSuperSampleCount].caller = caller;
    gSuperSamples[gSuperSampleCount].code = code;
    ++gSuperSampleCount;
    gSuperSampleLastCaller = caller;
    gSuperSampleLastCode = code;
    wchar_t detail[192] = {};
    swprintf_s(detail, L"caller=%08X kind=%d camp=%d scene=%u decision=%ls",
        static_cast<unsigned>(caller), kind, camp, static_cast<unsigned>(scene), decision);
    gRuntimeLog(L"super-sample", detail);
}

int __cdecl LegacyPhaseHelper(uintptr_t context) {
    HangWatchdogTick();
    if (!gPhaseInstalled || !gPhaseDataAvailable || !gLayout.speed || !gLayout.phase ||
        (!gLayout.phaseOwnedByPatch && (!gLayout.phaseTable || !gLayout.phaseCounter)) ||
        !gLayout.sleep) return NativeStageCall(context);

    BYTE rawPhase = 0;
    BYTE value = 0;
    BYTE counter = 0;
    if (!ReadBytes(gLayout.phase, &rawPhase, sizeof(rawPhase)))
        return NativeStageCall(context);
    const int phase = EffectivePhaseIndex(rawPhase);
    TracePhaseOnce(rawPhase, phase);
    if (phase < 0) return NativeStageCall(context);

    if (gLayout.phaseOwnedByPatch) {
        AcquireSRWLockExclusive(&gPhaseLock);
        if (!gPhase.enabled) {
            ReleaseSRWLockExclusive(&gPhaseLock);
            return NativeStageCall(context);
        }
        const int selected = gPhase.flags[phase] ? gPhase.values[phase] : 50;
        const int delay = LegacyStageDelay(selected, gPhase.counters[phase]);
        ReleaseSRWLockExclusive(&gPhaseLock);
        reinterpret_cast<void (__stdcall*)(DWORD)>(At(gLayout.sleep))(static_cast<DWORD>(delay));
        // Proxy-owned 6.4 pacing replaces the native deadline path. Calling
        // it here would mix two timers and duplicate a frame wait.
        return 1;
    }
    WORD speed = 0;
    if (!ReadBytes(gLayout.phaseTable + phase, &value, sizeof(value)) ||
        !ReadBytes(gLayout.speed, &speed, sizeof(speed)) ||
        !ReadBytes(gLayout.phaseCounter, &counter, sizeof(counter))) return NativeStageCall(context);

    int delay = 0;
    if (value > 50) {
        delay = static_cast<int>(value) - 50;
    } else {
        ++counter;
        delay = counter < value ? 1 : 0;
        if (counter >= 50) counter = static_cast<BYTE>(counter - 50);
        bool wroteCounter = false;
        __try {
            *At(gLayout.phaseCounter) = counter;
            wroteCounter = true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            wroteCounter = false;
        }
        if (!wroteCounter) return NativeStageCall(context);
    }
    reinterpret_cast<void (__stdcall*)(DWORD)>(At(gLayout.sleep))(static_cast<DWORD>(delay));
    if ((speed & 0xFF) == 0 && gLayout.deadline)
        CallTimerFunction(gLayout.deadline, context);
    return 1;
}

__declspec(naked) int __cdecl LegacyPhaseBridge() {
    __asm {
        push ecx
        call LegacyPhaseHelper
        add esp, 4
        ret
    }
}

constexpr int kGenericPresentationKind = 0xFF;

int __cdecl SuperYieldWithContext(uintptr_t caller, uintptr_t context) {
    // The wrapper repeats this call while it returns zero. Merely returning
    // zero for an unknown wait would remove the native completion test and
    // keep the wrapper pumping forever. Preserve that test and its timer ABI.
    HangWatchdogTick();
    const int kind = KnownWaitCallerKind(caller);
    if (!gSuperS || kind < 0) {
        TraceSuperDecision(caller, kind, -1, gSuperS ? 0 : 1,
            gSuperS ? L"native:unknown" : L"native:disabled");
        return NativeStageCall(context);
    }
#ifndef XA66_TEST
    if (!SuperWaitKindAllowed(kind)) {
        TraceSuperDecision(caller, kind, -1, 2, L"native:kind");
        return NativeStageCall(context);
    }
    BYTE rawCamp = 0xFF;
    if (!gLayout.phase || !ReadBytes(gLayout.phase, &rawCamp, sizeof(rawCamp))) {
        TraceSuperDecision(caller, kind, -1, 3, L"native:phase");
        return NativeStageCall(context);
    }
    const int camp = EffectivePhaseIndex(rawCamp);
    TracePhaseOnce(rawCamp, camp);
    if (camp < 0 || !SuperCampAllowed(static_cast<BYTE>(camp))) {
        TraceSuperDecision(caller, kind, camp, 4, L"native:camp");
        return NativeStageCall(context);
    }
#else
    const int camp = -1;
#endif
    if (InterlockedCompareExchange(&gSuperBusy, 1, 0) != 0) {
        TraceSuperDecision(caller, kind, camp, 5, L"skip:busy");
        return 1;
    }
    // One clock sample is enough for the throttle.  The previous code took a
    // second QPC sample after pumping; that doubled the cost of this hot
    // presentation path and could make a long pump appear to have no
    // throttle interval at all.
    const ULONGLONG now = SuperClock();
    if (gSuperScheduled && now >= gSuperLast && now - gSuperLast < 4000) {
        InterlockedExchange(&gSuperBusy, 0);
        TraceSuperDecision(caller, kind, camp, 6, L"skip:throttled");
        return 1;
    }
    TraceSuperDecision(caller, kind, camp, 7, L"skip");
    // Keep the native wrapper's completion check and give the window one small
    // scheduling opportunity. This skips intermediate attack frames without
    // starving resource, BUFF and repaint callbacks.
    __try {
        SuperSleep(0);
        // Generic 0xFF comes from the unclassified 6.4 callers spread over
        // AI, attack, strategy and menu code. Pumping window messages there
        // lets repeated clicks re-enter game logic from deep frames, so this
        // path only yields the CPU. The six known animation kinds keep their
        // established Sleep(0) + single pump behavior.
        if (kind != kGenericPresentationKind) SuperPump();
    } __finally {
        InterlockedExchange(&gSuperBusy, 0);
    }
    gSuperLast = now;
    gSuperScheduled = true;
    return 1;
}

__declspec(naked) int __cdecl SuperYieldBridge() {
    __asm {
        mov eax, [esp + 8]
        push ecx
        push eax
        call SuperYieldWithContext
        add esp, 8
        ret
    }
}

uintptr_t CallTarget(uintptr_t instruction) {
    BYTE bytes[5] = {};
    int32_t displacement = 0;
    if (!ReadBytes(instruction, bytes, sizeof(bytes)) || bytes[0] != 0xE8) return 0;
    memcpy(&displacement, bytes + 1, sizeof(displacement));
    return static_cast<uint32_t>(instruction + 5 + displacement);
}

bool NormalizeNativeToggleLayout() {
    size_t indices[EngineSiteCount] = {};
    size_t count = 0;
    for (size_t i = 0; i < EngineSiteCount; ++i)
        if (gLayout.nativeSiteMask & (1u << i)) indices[count++] = i;
    bool allOriginal = true;
    bool allEnabled = true;
    for (size_t i = 0; i < count; ++i) {
        const Site& site = gSites[indices[i]];
        allOriginal = allOriginal && MatchBytes(site.address, site.original, site.length);
        allEnabled = allEnabled && MatchBytes(site.address, gLayout.siteEnabled[indices[i]], site.length);
    }
    if (!allOriginal && !allEnabled) {
        SetError(L"原生超级加速站点处于未知或不完整状态；已停用相关子项，阶段、齿轮和其它已验证功能仍可使用。");
        for (size_t i = 0; i < count; ++i) gSites[indices[i]].available = false;
        gSites[kNativeRouteSite].available = false;
        return true;
    }
    if (allEnabled) {
        bool changed[ARRAYSIZE(indices)] = {};
        for (size_t i = 0; i < count; ++i) {
            Site& site = gSites[indices[i]];
            if (!WriteSite(site, site.original)) {
                for (size_t j = 0; j < i; ++j)
                    if (changed[j]) WriteSite(gSites[indices[j]], gLayout.siteEnabled[indices[j]], true);
                SetSiteMismatch(L"无法把 原生超级加速恢复为关闭状态", site, gLayout.siteEnabled[indices[i]]);
                return false;
            }
            changed[i] = true;
        }
    }
    if (gLayout.nativeSuperState && gLayout.nativeSuperBusy) {
        const BYTE zero = 0;
        if (!WriteMemory(gLayout.nativeSuperState, &zero, 1) ||
            !WriteMemory(gLayout.nativeSuperBusy, &zero, 1)) {
            SetError(L"无法初始化 原生超级加速状态字节，已停止接管 Z 键。");
            gSites[kNativeRouteSite].available = false;
            return true;
        }
        gNativeDataAvailable = true;
    }
    return true;
}

bool InitializeSites(bool resolveLayout, uintptr_t virtualBase = 0,
    bool allowVersionFallback = false, EngineProfileId fallbackProfile = EngineProfileId::Unknown) {
    gInitialized = false;
    gRuntimeImageSize = 0;
    gPhaseDataAvailable = false;
    gNativeDataAvailable = false;
    for (size_t i = 0; i < kSiteCount; ++i) gSiteJournal[i] = RuntimeJournalEntry();
    gPhaseJournal = RuntimeJournalEntry();
    gNativeStateJournal = RuntimeJournalEntry();
    gNativeBusyJournal = RuntimeJournalEntry();
    gError[0] = 0;
    if (!gGameBase) {
        SetError(L"\u65e0\u6cd5\u5b9a\u4f4d\u6e38\u620f\u4e3b\u7a0b\u5e8f\u3002");
        return false;
    }
    if (resolveLayout) {
        EngineLayout layout;
        RuntimeImageView snapshot;
        std::wstring readError;
        const BYTE* captureBase = reinterpret_cast<const BYTE*>(gGameBase);
#ifdef XA66_TEST
        // The legacy deterministic fixtures use std::vector rather than an
        // independent module allocation. Copy those bounded test images into
        // a dedicated allocation before using the production snapshot reader;
        // the live source and byte journal still refer to the fixture itself.
        SyntheticImageCopy syntheticImage;
        if (gTestSyntheticDataImage) {
            if (!syntheticImage.Capture(captureBase, readError)) {
                SetError(L"无法捕获测试映像，未修改引擎。" );
                return false;
            }
            captureBase = syntheticImage.bytes;
        }
#endif
        if (!snapshot.Capture(captureBase, 0, readError)) {
            SetError(L"无法安全捕获游戏运行时映像，未修改引擎。" );
            return false;
        }
        const BYTE* image = snapshot.Data();
        gRuntimeImageSize = snapshot.Size();
        const uintptr_t operandBase = virtualBase ? virtualBase : gGameBase;
        EngineAnalysisSource analysisSource = EngineAnalysisSource::Runtime;
#ifdef XA66_TEST
        if (gTestSyntheticDataImage) analysisSource = EngineAnalysisSource::Disk;
#endif
        bool resolved = ResolveEngineLayout(image, layout, operandBase, analysisSource, gGameBase) &&
            layout.plan.status == EnginePlanStatus::AutoVerified;
        if (!resolved && allowVersionFallback) {
            resolved = ResolveVersionEngineLayout(image, snapshot.Size(),
                fallbackProfile == EngineProfileId::Unknown ? CompiledEngineProfile() : fallbackProfile,
                layout, operandBase);
        }
        if (!resolved) {
            SetError(L"未能定位并验证此基底的加速函数。" );
            return false;
        }
        const auto validateSite = [&](const EngineSitePlan& site, bool executable) {
            if (!site.present) return !site.required;
            return LiveRange(site.legacyAddress, site.length, executable) &&
                MatchBytes(site.legacyAddress, site.original, site.length);
        };
        bool liveVerified = true;
        for (const auto& site : layout.plan.sites) liveVerified = validateSite(site, true) && liveVerified;
        const EngineSitePlan* dataSites[] = {&layout.plan.nativeState, &layout.plan.nativeBusy,
            &layout.plan.phaseTable, &layout.plan.phaseValue, &layout.plan.speedValue, &layout.plan.timerContext};
        for (const auto* site : dataSites) liveVerified = validateSite(*site, false) && liveVerified;
        liveVerified = validateSite(layout.plan.nativeRoute, true) && liveVerified;
        const uintptr_t dependencies[] = {layout.waitWrapper, layout.nativeStage, layout.deadline, layout.sleep, layout.pump};
        for (const uintptr_t address : dependencies)
            if (address && !LiveRange(address, 1, true)) liveVerified = false;
        if (!liveVerified) {
            SetError(L"运行时站点页面不可读/不可执行或原始字节已变化，未提交加速钩子。" );
            return false;
        }
        layout.plan.loadedBase = gGameBase;
        layout.plan.runtimeValidated = true;
#ifndef XA66_TEST
        if (layout.profile != CompiledEngineProfile()) {
            SetError(L"游戏引擎与补丁版本不匹配，请重新运行加速补丁安装器。");
            return false;
        }
#endif
        gLayout = layout;
        bool siteLengthOkay = true;
        for (size_t i = 0; i < EngineSiteCount; ++i) {
            gSites[i].address = layout.sites[i];
            gSites[i].length = layout.siteLength[i];
            if (gSites[i].length > sizeof(gSites[i].original)) siteLengthOkay = false;
            memcpy(gSites[i].original, layout.siteOriginal[i], sizeof(gSites[i].original));
            gSites[i].available = layout.sites[i] != 0 && gSites[i].length != 0 &&
                (layout.capabilities & gSites[i].capability) != 0;
        }
        if (!siteLengthOkay) {
            SetError(L"加速站点长度超出提交缓冲，未提交加速钩子。");
            return false;
        }
        gSites[kNativeRouteSite].address = layout.nativeSuper;
        gSites[kNativeRouteSite].available = layout.nativeSuper != 0 &&
            (layout.capabilities & CapabilityNativeSuper) != 0;
        // The notice hooks own the system prompts that bypass the 0x42D5B0
        // dialogue router (scene name, obtained items, chapter title). This
        // mirrors the 1.2.x wiring; preparation never writes game bytes.
#ifndef XA66_TEST
        if (layout.profile != EngineProfileId::Ccz64 &&
            !PrepareNoticePresentation(gLayout, gGameBase, virtualBase) && gRuntimeLog)
            gRuntimeLog(L"notice-ready", L"prepared=0 native=1");
#endif
    }
    const bool versionSelected = gLayout.plan.status == EnginePlanStatus::VersionSelected;
    HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    gRealCounter = reinterpret_cast<decltype(gRealCounter)>(GetProcAddress(kernel, "QueryPerformanceCounter"));
    const auto frequency = reinterpret_cast<BOOL (WINAPI*)(LARGE_INTEGER*)>(
        GetProcAddress(kernel, "QueryPerformanceFrequency"));
    LARGE_INTEGER ticks = {};
    if (frequency && frequency(&ticks)) gRealFrequency = ticks.QuadPart;
    gRealSleep = reinterpret_cast<decltype(gRealSleep)>(GetProcAddress(kernel, "Sleep"));
    gRealTick64 = reinterpret_cast<decltype(gRealTick64)>(GetProcAddress(kernel, "GetTickCount64"));
    gUseQpc = gRealCounter && gRealFrequency > 0;
    if (!gRealSleep) { SetError(L"\u65e0\u6cd5\u83b7\u53d6\u7cfb\u7edf Sleep \u51fd\u6570\u3002"); return false; }
    const BYTE shiftContext[] = {0x83, 0xF8, 0x10, 0x75, 0x0F};
    const BYTE branchTail[] = {0x07};
    // 6.4 folds the wait branch into the eight-byte wait call, so the trailing
    // short-jump displacement lives directly behind it at 0x42C4F0.
    const bool waitFolded = gLayout.profile == EngineProfileId::Ccz64 ||
        gLayout.profile == EngineProfileId::Ccz65;
    const uintptr_t branchTailAddress = waitFolded ?
        gSites[SiteWaitCall].address + 8 : gSites[SiteWaitBranch].address + 1;
    if (!resolveLayout && (!MatchBytes(gSites[SiteInputModifier].address - 2, shiftContext, sizeof(shiftContext)) ||
        !MatchBytes(branchTailAddress, branchTail, sizeof(branchTail)))) {
        SetError(L"\u8f93\u5165\u6216\u7b49\u5f85\u6307\u4ee4\u5df2\u88ab\u5176\u4ed6\u8865\u4e01\u6539\u53d8\uff0c\u5df2\u505c\u6b62\u52a0\u901f\u4fee\u6539\u3002");
        return false;
    }
    if (gSites[SiteWaitCall].available) {
        // 1.7.2: 6.5 applies S as an eight-byte in-place block, so the site is
        // judged by instruction shape instead of the CALL target.  A drifted
        // target only warns; a broken shape still disables the site.
        const uintptr_t waitAddress = gSites[SiteWaitCall].address;
        BYTE waitShape[8] = {};
        const bool shaped = ReadBytes(waitAddress, waitShape, sizeof(waitShape)) &&
            waitShape[0] == 0xE8 && waitShape[5] == 0x85 && waitShape[6] == 0xC0 &&
            waitShape[7] == 0x75;
        BYTE landing[2] = {};
        const bool landingOk = ReadBytes(waitAddress + 8, landing, 1) && landing[0] == 0x07 &&
            ReadBytes(waitAddress + 0x10, landing, sizeof(landing)) &&
            landing[0] == 0x5D && landing[1] == 0xC3;
        const uintptr_t liveTarget = shaped ? CallTarget(waitAddress) : 0;
        if (gLayout.profile == EngineProfileId::Ccz65) {
            if (shaped && landingOk) {
                gLayout.waitCallTarget = liveTarget ? liveTarget : gLayout.nativeStage;
                if (liveTarget && liveTarget != gLayout.nativeStage && gRuntimeLog) {
                    wchar_t line[160] = {};
                    swprintf_s(line, L"addr=%08X live=%08X expected=%08X action=nop",
                        static_cast<unsigned>(waitAddress), static_cast<unsigned>(liveTarget),
                        static_cast<unsigned>(gLayout.nativeStage));
                    gRuntimeLog(L"wait-target", line);
                }
                ReadBytes(waitAddress, gSites[SiteWaitCall].original,
                    gSites[SiteWaitCall].length);
            } else {
                if (gRuntimeLog) {
                    wchar_t line[200] = {};
                    swprintf_s(line, L"addr=%08X shape=%02X%02X%02X%02X%02X%02X%02X%02X landing=%02X action=disable",
                        static_cast<unsigned>(waitAddress), waitShape[0], waitShape[1], waitShape[2],
                        waitShape[3], waitShape[4], waitShape[5], waitShape[6], waitShape[7],
                        static_cast<unsigned>(landing[0]));
                    gRuntimeLog(L"wait-shape", line);
                }
                gSites[SiteWaitCall].available = false;
            }
        } else if (!versionSelected && liveTarget != gLayout.nativeStage) {
            SetSiteMismatch(L"公共等待调用目标无效，已停用阶段和超级 S", gSites[SiteWaitCall],
                gSites[SiteWaitCall].original);
            gSites[SiteWaitCall].available = false;
        } else {
            gLayout.waitCallTarget = liveTarget ? liveTarget : gLayout.nativeStage;
            ReadBytes(waitAddress, gSites[SiteWaitCall].original,
                gSites[SiteWaitCall].length);
        }
    }
    if (gSites[SiteRWait].available) {
        if (!versionSelected && CallTarget(gSites[SiteRWait].address) != gLayout.waitWrapper) {
            gSites[SiteRWait].available = false;
        } else ReadBytes(gSites[SiteRWait].address, gSites[SiteRWait].original,
            gSites[SiteRWait].length);
    }
    if (gSites[kNativeRouteSite].available &&
        !ReadBytes(gSites[kNativeRouteSite].address, gSites[kNativeRouteSite].original,
            gSites[kNativeRouteSite].length))
        gSites[kNativeRouteSite].available = false;
    if (versionSelected) {
        // A confirmed version template captures the current bytes verbatim.
        // Do not normalize native toggle bytes or zero the live state before
        // the restoration journal has a chance to preserve them.
        BYTE state = 0, busy = 0;
        gNativeDataAvailable = gLayout.nativeSuperState && gLayout.nativeSuperBusy &&
            ReadBytes(gLayout.nativeSuperState, &state, 1) &&
            ReadBytes(gLayout.nativeSuperBusy, &busy, 1);
    } else if (!NormalizeNativeToggleLayout()) return false;
    for (size_t i = 0; i < kSiteCount; ++i) {
        if (!gSites[i].available) continue;
        if (i == SiteWaitCall || i == SiteRWait || i == kNativeRouteSite) {
            memcpy(gSites[i].current, gSites[i].original, gSites[i].length);
            continue;
        }
        if (resolveLayout && !versionSelected && i == SiteInputModifier) {
            BYTE modifier = 0;
            if (!ReadBytes(gSites[i].address, &modifier, 1) ||
                (modifier != VK_SHIFT && modifier != VK_CONTROL)) {
                gSites[i].available = false;
                continue;
            }
            gSites[i].original[0] = modifier;
        }
        if (!versionSelected && !MatchBytes(gSites[i].address, gSites[i].original, gSites[i].length)) {
            SetSiteMismatch(L"\u6307\u4ee4\u6821\u9a8c\u5931\u8d25\uff0c\u5df2\u505c\u7528\u8be5\u529f\u80fd", gSites[i], gSites[i].original);
            gSites[i].available = false;
            continue;
        }
        if (!ReadBytes(gSites[i].address, gSites[i].original, gSites[i].length)) {
            swprintf_s(gError, L"\u65e0\u6cd5\u8bfb\u53d6\u52a0\u901f\u51fd\u6570\u539f\u59cb\u6307\u4ee4\uff080x%08X\uff09\u3002",
                static_cast<unsigned>(gSites[i].address));
            return false;
        }
        memcpy(gSites[i].current, gSites[i].original, gSites[i].length);
    }
    for (size_t i = 0; i < kSiteCount; ++i) {
        if (gSites[i].available)
            StartJournal(gSiteJournal[i], gSites[i].address, gSites[i].length, gSites[i].original);
    }
    gPhaseDataAvailable = false;
    if ((gLayout.capabilities & CapabilityPhase) && gLayout.phaseOwnedByPatch &&
        gLayout.phase && gLayout.speed && gLayout.sleep && gLayout.nativeStage) {
        // 6.4 has no native phase table. Its parameters and counters belong
        // to the proxy, so only the wait CALL participates in the byte journal.
        gPhaseDataAvailable = true;
    } else if (gLayout.phaseTable && gLayout.phaseCounter && gLayout.phase && gLayout.speed &&
        gLayout.sleep && gLayout.nativeStage &&
        ReadBytes(gLayout.phaseTable, gPhaseOriginal, 4)) {
        memcpy(gPhaseCurrent, gPhaseOriginal, 3);
        gPhaseDataAvailable = true;
        StartJournal(gPhaseJournal, gLayout.phaseTable, sizeof(gPhaseOriginal), gPhaseOriginal);
    }
    if (gNativeDataAvailable) {
        BYTE state = 0, busy = 0;
        if (ReadBytes(gLayout.nativeSuperState, &state, 1) &&
            ReadBytes(gLayout.nativeSuperBusy, &busy, 1)) {
            StartJournal(gNativeStateJournal, gLayout.nativeSuperState, 1, &state);
            StartJournal(gNativeBusyJournal, gLayout.nativeSuperBusy, 1, &busy);
        } else {
            gNativeDataAvailable = false;
        }
    }
    AcquireSRWLockExclusive(&gPhaseLock);
    gPhase = {};
    ReleaseSRWLockExclusive(&gPhaseLock);
    InterlockedExchange(&gSuperBusy, 0);
    gSuperScheduled = false;
    gSuperLast = 0;
    gPhaseInstalled = false;
    // 6.4 only: capture the legacy compatibility ranges (upstream
    // optimization()/routine() sites) before any settings are applied.  A
    // failure disables those switches but keeps the acceleration sites usable.
    if (gLayout.profile == EngineProfileId::Ccz64) {
        if (!Legacy64Initialize() && gRuntimeLog) gRuntimeLog(L"legacy-init", Legacy64Error());
    } else if (gLayout.profile == EngineProfileId::Ccz65 ||
               gLayout.profile == EngineProfileId::Ccz66) {
        if (!LegacySwitchesInitialize() && gRuntimeLog)
            gRuntimeLog(L"legacy-init", LegacySwitchesError());
    }
    if (gRuntimeLog) {
        wchar_t waitLine[256] = {};
        swprintf_s(waitLine,
            L"profile=%d site=%08X len=%u target=%08X native=%08X capS=%d capPhase=%d phase=%08X phaseTable=%08X callers=%u",
            static_cast<int>(gLayout.profile),
            static_cast<unsigned>(gSites[SiteWaitCall].address),
            static_cast<unsigned>(gSites[SiteWaitCall].length),
            static_cast<unsigned>(gLayout.waitCallTarget),
            static_cast<unsigned>(gLayout.nativeStage),
            (gLayout.capabilities & CapabilitySuperS) ? 1 : 0,
            (gLayout.capabilities & CapabilityPhase) ? 1 : 0,
            static_cast<unsigned>(gLayout.phase),
            static_cast<unsigned>(gLayout.phaseTable),
            static_cast<unsigned>(gLayout.waitCallerCount));
        gRuntimeLog(L"wait-layout", waitLine);
    }
    gInitialized = true;
    StartHangWatchdog();
    return true;
}

bool ApplyBytes(const BYTE desired[kSiteCount][8]) {
    for (size_t i = 0; i < kSiteCount; ++i) {
        if (!gSites[i].available) continue;
        if (!MatchBytes(gSites[i].address, gSites[i].current, gSites[i].length)) {
            SetSiteMismatch(L"\u52a0\u901f\u6307\u4ee4\u53d1\u751f\u51b2\u7a81\uff0c\u672c\u6b21\u8bbe\u7f6e\u672a\u751f\u6548", gSites[i], gSites[i].current);
            return false;
        }
    }
    bool changed[kSiteCount] = {};
    for (size_t i = 0; i < kSiteCount; ++i) {
        if (!gSites[i].available) continue;
        if (memcmp(desired[i], gSites[i].current, gSites[i].length) == 0) continue;
        changed[i] = true;
        if (!WriteSite(gSites[i], desired[i])) {
            bool rolledBack = true;
            for (size_t j = 0; j <= i; ++j) {
                if (changed[j]) {
                    const bool okay = WriteSite(gSites[j], gSites[j].current, true);
                    if (okay) JournalExpected(gSiteJournal[j], gSites[j].current);
                    rolledBack = okay && rolledBack;
                }
            }
            SetError(rolledBack ? L"\u65e0\u6cd5\u5199\u5165\u52a0\u901f\u6307\u4ee4\uff0c\u672c\u6b21\u4fee\u6539\u5df2\u56de\u9000\u3002" :
                L"\u52a0\u901f\u6307\u4ee4\u5199\u5165\u548c\u56de\u9000\u5931\u8d25\uff0c\u8bf7\u91cd\u65b0\u542f\u52a8\u6e38\u620f\u3002");
            return false;
        }
        JournalExpected(gSiteJournal[i], desired[i]);
    }
    for (size_t i = 0; i < kSiteCount; ++i) memcpy(gSites[i].current, desired[i], gSites[i].length);
    return true;
}
}

// Shared IO surface for the legacy (6.4) byte-patch module.  Both wrappers use
// the same runtime memory validation and page-protection handling as the
// acceleration sites.
bool EngineReadRange(uintptr_t address, void* buffer, size_t length) {
    if (!buffer || !length) return false;
    return ReadBytes(address, buffer, length);
}

bool EngineWriteProtectedRange(uintptr_t address, const void* bytes, size_t length, bool executable) {
    if (!bytes || !length) return false;
    return WriteProtectedBytes(address, static_cast<const BYTE*>(bytes), length, executable);
}

bool EngineLegacyOptDefaults(int& healthBar, int& merit) {
    const EngineProfileId profile = gInitialized ? gLayout.profile : CompiledEngineProfile();
    if (profile == EngineProfileId::Ccz64) return Legacy64ReadEngineOptDefaults(healthBar, merit);
    return LegacySwitchesReadEngineOptDefaults(healthBar, merit);
}

void SetRuntimeLog(void (*log)(const wchar_t*, const std::wstring&)) {
    gRuntimeLog = log;
}

int EffectivePhaseIndexForProfileScene(BYTE rawPhase, unsigned profile, bool battleScene) {
    if (profile == static_cast<unsigned>(EngineProfileId::Ccz64)) {
        // 6.4 keeps a single phase byte for every scene. Outside battle it
        // may hold menu/map leftovers, so only the battle scene may be
        // aliased; otherwise the proxy would intercept unrelated waits.
        if (!battleScene) return -1;
        if (rawPhase == 3) return 2;      // 仅战斗中的敌军阶段别名
        return rawPhase < 3 ? rawPhase : -1;
    }
    return rawPhase < 3 ? rawPhase : -1;
}

bool BattleSceneConfirmed() {
    if (gLayout.profile != EngineProfileId::Ccz64) return true;
    if (!gLayout.sceneState) return true; // 场景地址未解析时保留旧行为
    BYTE scene = 0xFF;
    return ReadBytes(gLayout.sceneState, &scene, sizeof(scene)) && scene == 3;
}

int EffectivePhaseIndexForProfile(BYTE rawPhase, unsigned profile) {
    // Scene-agnostic view kept for diagnostics and the existing test hook.
    return EffectivePhaseIndexForProfileScene(rawPhase, profile, true);
}

int EffectivePhaseIndex(BYTE rawPhase) {
    return EffectivePhaseIndexForProfileScene(
        rawPhase, static_cast<unsigned>(gLayout.profile), BattleSceneConfirmed());
}

bool SuperWaitKindAllowed(int kind) {
    if (kind == 0xFF) {
        for (bool enabled : gFeatureSettings.animationKinds) if (enabled) return true;
        return false;
    }
    return kind >= 0 && kind < static_cast<int>(AnimationKind::Count) &&
        gFeatureSettings.animationKinds[kind];
}

bool SuperCampAllowed(BYTE camp) {
    return camp < 3 && gFeatureSettings.animationCamps[camp];
}

int EngineTestEffectivePhaseIndex(BYTE rawPhase, unsigned profile) {
    return EffectivePhaseIndexForProfile(rawPhase, profile);
}

int EngineTestEffectivePhaseIndexScene(BYTE rawPhase, unsigned profile, bool battleScene) {
    return EffectivePhaseIndexForProfileScene(rawPhase, profile, battleScene);
}

bool EngineTestSuperWaitKindAllowed(int kind) {
    return SuperWaitKindAllowed(kind);
}

bool EngineTestSuperCampAllowed(BYTE camp) {
    return SuperCampAllowed(camp);
}

int StageDelay(int value, int& counter) {
    if (value > 50) return value - 50;
    ++counter;
    const int delay = counter < value ? 1 : 0;
    if (counter >= 50) counter -= 50;
    return delay;
}

bool InitializeEngine(bool allowVersionFallback) {
    if (gInitialized) return true;
    return InitializeSites(true, 0, allowVersionFallback);
}

int CurrentGamePhase() {
    BYTE phase = 0;
    if (!gInitialized || !gLayout.phase || !ReadBytes(gLayout.phase, &phase, sizeof(phase)))
        return -1;
    const int mapped = EffectivePhaseIndex(phase);
    TracePhaseOnce(phase, mapped);
    return mapped;
}

bool ApplyEngineState(const Settings& settings) {
    if (!gInitialized) return false;
    // 6.4 no longer installs the wait bridges, so the settings commit doubles
    // as a liveness beat for the hang watchdog.
    HangWatchdogTick(gMainWindow);
    gError[0] = 0;
    gPhaseSettingsBits.store((settings.phaseEnabled ? 1u : 0u) |
        (settings.superEnabled ? 2u : 0u), std::memory_order_relaxed);
    if (settings.superEnabled && settings.phaseEnabled) {
        SetError(L"\u8d85\u7ea7\u52a0\u901f\u4e0e\u9636\u6bb5\u52a0\u901f\u4e0d\u80fd\u540c\u65f6\u5f00\u542f\u3002");
        return false;
    }
    for (int phase = 0; phase < 3; ++phase) {
        if (settings.phase[phase] < 0 || settings.phase[phase] > 200) {
            SetError(L"\u9636\u6bb5\u52a0\u901f\u53c2\u6570\u5fc5\u987b\u5728 0 \u81f3 200 \u4e4b\u95f4\u3002");
            return false;
        }
    }
    const bool is64 = gLayout.profile == EngineProfileId::Ccz64;
    BYTE desired[kSiteCount][8] = {};
    for (size_t i = 0; i < kSiteCount; ++i) memcpy(desired[i], gSites[i].original, gSites[i].length);
    bool nativeRouteInstalled = false;
    if (gSites[kNativeRouteSite].available && NativeJumpBytes(desired[kNativeRouteSite],
        reinterpret_cast<uintptr_t>(At(gSites[kNativeRouteSite].address))))
        nativeRouteInstalled = true;
    bool superSInstalled = false;
    // 6.4 keeps the phase/timer state upstream-style: injected code at
    // 0x4750DB plus the value table, never the proxy's gPhase counters.
    bool phaseUnavailable = settings.phaseEnabled &&
        !(is64 ? Legacy64StageAvailable() : gPhaseDataAvailable);
    const bool dialogReady = gSites[SiteDialog].available &&
        (is64 || ((!gLayout.dialog3Applicable || gSites[SiteDialog3].available) &&
            gSites[SiteDialogDisplay].available));
    const bool mapReady = gSites[SiteMapText].available &&
        (is64 || gSites[SiteDialogDisplay].available);
    const bool delayReady = gSites[SiteDelay].available && (is64 || gSites[SiteExtraDelay].available);
    const bool rReady = gSites[SiteRWait].available;
    // 6.4/6.5 apply S as an in-place block: no caller whitelist, no extended
    // display hook and no capability bit is required.  6.6 keeps the bridge.
    const bool sReady = gSites[SiteWaitCall].available &&
        (is64 || gLayout.profile == EngineProfileId::Ccz65 ||
            (gSites[SiteExtendedDisplay].available &&
                (gLayout.capabilities & CapabilitySuperS) != 0));
    if (settings.superEnabled) {
        if (settings.superFlags[0] && dialogReady) {
            memcpy(desired[SiteDialog], gLayout.siteEnabled[SiteDialog], gSites[SiteDialog].length);
            if (gLayout.dialog3Applicable)
                memcpy(desired[SiteDialog3], gLayout.siteEnabled[SiteDialog3], gSites[SiteDialog3].length);
        }
        if (settings.superFlags[1] && mapReady) {
            memcpy(desired[SiteMapText], gLayout.siteEnabled[SiteMapText], gSites[SiteMapText].length);
        }
        if ((settings.superFlags[0] && dialogReady) || (settings.superFlags[1] && mapReady)) {
            memcpy(desired[SiteDialogDisplay], gLayout.siteEnabled[SiteDialogDisplay],
                gSites[SiteDialogDisplay].length);
        }
        if (settings.superFlags[2] && delayReady) {
            memcpy(desired[SiteDelay], gLayout.siteEnabled[SiteDelay], gSites[SiteDelay].length);
            memcpy(desired[SiteExtraDelay], gLayout.siteEnabled[SiteExtraDelay], gSites[SiteExtraDelay].length);
        }
        if (settings.superFlags[3] && rReady)
            memset(desired[SiteRWait], 0x90, gSites[SiteRWait].length);
        if (settings.superFlags[4] && sReady) {
            if (is64) {
                // Upstream writes the eight-byte NOP block in place; no bridge
                // and no extended-display hook are involved.
                memcpy(desired[SiteWaitCall], gLayout.siteEnabled[SiteWaitCall],
                    gSites[SiteWaitCall].length);
                superSInstalled = true;
            } else if (gLayout.profile == EngineProfileId::Ccz65) {
                // Same eight-byte block as 6.4, split across two disjoint sites:
                // seven NOPs here and the branch site's EB 07 at 0x42C4EF.
                memcpy(desired[SiteWaitCall], gLayout.siteEnabled[SiteWaitCall],
                    gSites[SiteWaitCall].length);
                if (gSites[SiteWaitBranch].available) {
                    memcpy(desired[SiteWaitBranch], gLayout.siteEnabled[SiteWaitBranch],
                        gSites[SiteWaitBranch].length);
                }
                superSInstalled = true;
                if (gSites[SiteExtendedDisplay].available) {
                    desired[SiteExtendedDisplay][0] = 0xEB;
                    desired[SiteExtendedDisplay][1] = gLayout.siteEnabled[SiteExtendedDisplay][1];
                }
            } else if (
                SuperCallBytes(desired[SiteWaitCall],
                reinterpret_cast<uintptr_t>(At(gSites[SiteWaitCall].address)))) {
                superSInstalled = true;
                desired[SiteExtendedDisplay][0] = 0xEB;
                desired[SiteExtendedDisplay][1] = gLayout.siteEnabled[SiteExtendedDisplay][1];
            }
        }
        // 6.4 range preview: each of its two frames waits four ticks. Dropping
        // the count to zero keeps the count-based loop native; it returns at
        // once instead of spinning, so the wait bridge is not involved.
        if (!is64 && settings.superFlags[4] && gSites[SitePreviewTick].available)
            memcpy(desired[SitePreviewTick], gLayout.siteEnabled[SitePreviewTick],
                gSites[SitePreviewTick].length);
    }
    bool phaseInstalled = false;
    if (settings.phaseEnabled && gSites[SiteWaitCall].available) {
        if (is64) {
            if (!Legacy64StageAvailable()) {
                phaseUnavailable = true;
                SetErrorIfEmpty(L"阶段加速旧版兼容范围无法定位，已停用阶段加速。");
            } else {
                // Upstream rewrites only the call displacement at 0x42C4E9 and
                // leaves the E8 opcode and the check/jump tail untouched.
                const uintptr_t redirect = 0x4750DB - (gSites[SiteWaitCall].address + 5);
                desired[SiteWaitCall][0] = 0xE8;
                for (int byte = 0; byte < 4; ++byte)
                    desired[SiteWaitCall][1 + byte] =
                        static_cast<BYTE>((redirect >> (8 * byte)) & 0xFF);
                phaseInstalled = true;
            }
        } else if (gPhaseDataAvailable) {
            if (!PhaseCallBytes(desired[SiteWaitCall],
                reinterpret_cast<uintptr_t>(At(gSites[SiteWaitCall].address)))) {
                phaseUnavailable = true;
                SetErrorIfEmpty(L"阶段加速跳板无法安装，已停用阶段加速。请检查游戏模块与补丁 DLL 的地址距离。");
            } else {
                phaseInstalled = true;
            }
        }
    }
    if (gSites[SiteInputModifier].available) {
        // 6.4 never writes a restore byte when the switch is off (upstream
        // quirk), so the original byte simply stays in place.
        if (!is64 || settings.shiftKey)
            desired[SiteInputModifier][0] = settings.shiftKey ? 0x10 : 0x11;
    }
    // 6.4 legacy compatibility: stage values/code plus the 19+2+13 upstream
    // switches, applied as one transaction ahead of the acceleration sites so
    // the injected code exists before the call is redirected.  With every
    // legacy switch off the module is only run once more to write the native
    // bytes back, which keeps "all off" byte-identical to the untouched engine.
    const bool is65or66 = gLayout.profile == EngineProfileId::Ccz65 ||
        gLayout.profile == EngineProfileId::Ccz66;
    bool anyOptRou = false;
    for (bool value : settings.optCheck) anyOptRou = anyOptRou || value;
    for (bool value : settings.rouCheck) anyOptRou = anyOptRou || value;
    // 6.4 also owns the stage code; 6.5/6.6 hand the phase to the engine sites.
    const bool anyLegacySwitch = is64 ? (anyOptRou || settings.phaseEnabled) : anyOptRou;
    if (is64 && (anyLegacySwitch || gLegacyApplied)) {
        const bool applied = Legacy64ApplyAll(settings);
        if (applied) gLegacyApplied = anyLegacySwitch;
        // A skipped range or a relocated 集气 layout is a non-fatal warning:
        // the message surfaces once without discarding the applied settings.
        if (!gError[0] && Legacy64Error()[0]) SetError(Legacy64Error());
    } else if (is65or66 && (anyOptRou || gLegacyApplied)) {
        const bool applied = LegacySwitchesApply(settings);
        if (applied) gLegacyApplied = anyOptRou;
        if (!gError[0] && LegacySwitchesError()[0]) SetError(LegacySwitchesError());
    }

    BYTE oldPhase[4] = {};
    BYTE newPhase[4] = {};
    const bool phaseWrite = settings.phaseEnabled && phaseInstalled;
    if (settings.phaseEnabled && !gSites[SiteWaitCall].available)
        SetErrorIfEmpty(L"阶段加速等待站点不可用，已停用阶段加速。");
    if (phaseUnavailable) SetErrorIfEmpty(L"阶段加速原生阶段表无法定位，已停用阶段加速。");
    const bool nativePhaseData = gPhaseDataAvailable && !gLayout.phaseOwnedByPatch;
    if (nativePhaseData) {
        if (!ReadBytes(gLayout.phaseTable, oldPhase, sizeof(oldPhase))) {
            SetError(L"无法读取阶段表当前值，已停用阶段加速。");
            return false;
        }
        if (phaseWrite) {
            for (int phase = 0; phase < 3; ++phase)
                newPhase[phase] = settings.phaseFlags[phase] ? static_cast<BYTE>(settings.phase[phase]) : 50;
            newPhase[3] = 0;
        } else memcpy(newPhase, gPhaseOriginal, sizeof(newPhase));
    }
    const bool phaseChanged = nativePhaseData && memcmp(oldPhase, newPhase, sizeof(newPhase)) != 0;
    BYTE oldNativeState = 0;
    BYTE oldNativeBusy = 0;
    const BYTE busy = 1;
    if (gNativeDataAvailable &&
        (!ReadBytes(gLayout.nativeSuperState, &oldNativeState, 1) ||
         !ReadBytes(gLayout.nativeSuperBusy, &oldNativeBusy, 1) ||
         !WriteMemory(gLayout.nativeSuperBusy, &busy, 1))) {
        SetError(L"无法锁定 原生超级加速状态，本次设置未生效。");
        return false;
    }
    if (phaseChanged && !WriteMemory(gLayout.phaseTable, newPhase, sizeof(newPhase))) {
        if (gNativeDataAvailable) WriteMemory(gLayout.nativeSuperBusy, &oldNativeBusy, 1);
        SetError(L"阶段参数写入失败，已回滚本次设置。");
        return false;
    }
    if (phaseChanged) JournalExpected(gPhaseJournal, newPhase);
    BYTE previous[kSiteCount][8] = {};
    for (size_t i = 0; i < kSiteCount; ++i) memcpy(previous[i], gSites[i].current, gSites[i].length);
    if (!ApplyBytes(desired)) {
        // Keep the legacy switch ranges in step with the site rollback.
        if (is64) Legacy64UndoLastApply();
        else if (is65or66) LegacySwitchesUndoLastApply();
        if (phaseChanged && WriteMemory(gLayout.phaseTable, oldPhase, sizeof(oldPhase)))
            JournalExpected(gPhaseJournal, oldPhase);
        if (gNativeDataAvailable && WriteMemory(gLayout.nativeSuperBusy, &oldNativeBusy, 1))
            JournalExpected(gNativeBusyJournal, &oldNativeBusy);
        return false;
    }
    if (gNativeDataAvailable) {
        const BYTE state = settings.superEnabled ? 1 : 0;
        const BYTE unlocked = 0;
        if (!WriteMemory(gLayout.nativeSuperState, &state, 1) ||
            !WriteMemory(gLayout.nativeSuperBusy, &unlocked, 1)) {
            ApplyBytes(previous);
            if (is64) Legacy64UndoLastApply();
            else if (is65or66) LegacySwitchesUndoLastApply();
            if (phaseChanged && WriteMemory(gLayout.phaseTable, oldPhase, sizeof(oldPhase)))
                JournalExpected(gPhaseJournal, oldPhase);
            if (WriteMemory(gLayout.nativeSuperState, &oldNativeState, 1))
                JournalExpected(gNativeStateJournal, &oldNativeState);
            if (WriteMemory(gLayout.nativeSuperBusy, &oldNativeBusy, 1))
                JournalExpected(gNativeBusyJournal, &oldNativeBusy);
            SetError(L"原生超级加速状态同步失败，本次设置已回滚。");
            return false;
        }
        JournalExpected(gNativeStateJournal, &state);
        JournalExpected(gNativeBusyJournal, &unlocked);
    }
    if (nativePhaseData) memcpy(gPhaseCurrent, newPhase, 3);
    if (!nativeRouteInstalled && (gLayout.capabilities & CapabilityNativeSuper))
        SetErrorIfEmpty(L"原生 Z 键入口接管失败；已停用原生快捷键兜底，其它可用功能保持不变。");
    if (settings.superEnabled && settings.superFlags[0] && !dialogReady)
        SetErrorIfEmpty(L"超级加速对白功能定位失败，已停用该子项。");
    if (settings.superEnabled && settings.superFlags[1] && !mapReady)
        SetErrorIfEmpty(L"超级加速地图文字功能定位失败，已停用该子项。");
    if (settings.superEnabled && settings.superFlags[2] && !delayReady)
        SetErrorIfEmpty(L"超级加速延时指令功能定位失败，已停用该子项。");
    if (settings.superEnabled && settings.superFlags[3] && !rReady)
        SetErrorIfEmpty(L"超级加速 R 动作功能定位失败，已停用该子项。");
    if (settings.superEnabled && settings.superFlags[4] && !superSInstalled)
        SetErrorIfEmpty(L"超级加速 S 调度跳板无法安装，已停用超级 S；其它超级功能保持可用。");
    gSuperR = settings.superEnabled && settings.superFlags[3] && rReady;
    gSuperS = settings.superEnabled && settings.superFlags[4] && superSInstalled;
    gPhaseInstalled = phaseInstalled;
    gSuperScheduled = false;
    gSuperLast = 0;
    AcquireSRWLockExclusive(&gPhaseLock);
    gPhase.enabled = phaseInstalled && !phaseUnavailable;
    for (int phase = 0; phase < 3; ++phase) {
        if (gPhase.values[phase] != settings.phase[phase] ||
            gPhase.flags[phase] != settings.phaseFlags[phase] || !phaseInstalled)
            gPhase.counters[phase] = 0;
        gPhase.flags[phase] = settings.phaseFlags[phase];
        gPhase.values[phase] = settings.phase[phase];
    }
    ReleaseSRWLockExclusive(&gPhaseLock);
    static std::atomic<bool> phaseStateLogged{false};
    if (settings.phaseEnabled && !phaseStateLogged.exchange(true) && gRuntimeLog) {
        wchar_t detail[220] = {};
        swprintf_s(detail, L"enabled=1 installed=%d available=%d unavailable=%d",
            phaseInstalled ? 1 : 0, gPhaseDataAvailable ? 1 : 0, phaseUnavailable ? 1 : 0);
        gRuntimeLog(L"phase-state", detail);
    }
    // Scene names, obtained items and chapter titles bypass the 0x42D5B0
    // dialogue router, so only the notice hooks can omit them. A configure
    // failure (busy game thread or foreign edit) is non-fatal: the
    // acceleration state stays applied and the next change retries.
#ifndef XA66_TEST
    // 6.4 does not own the system-prompt hooks: the upstream patch only turns
    // the dialogue router into a return, so the notice layer stays untouched.
    const bool nextNotice = !is64 && settings.superEnabled && settings.superFlags[0];
    if (!is64) {
        if (!ConfigureNoticePresentation(nextNotice, false)) {
            static std::atomic<bool> noticeFailureLogged{false};
            if (!noticeFailureLogged.exchange(true) && gRuntimeLog)
                gRuntimeLog(L"notice-pending", nextNotice ? L"enable=1" : L"enable=0");
        } else {
            static std::atomic<bool> noticeReadyLogged{false};
            if (!noticeReadyLogged.exchange(true) && gRuntimeLog) {
                wchar_t detail[96] = {};
                swprintf_s(detail, L"installed=%d cancelDialog=%d", nextNotice ? 1 : 0, nextNotice ? 1 : 0);
                gRuntimeLog(L"notice-ready", detail);
            }
        }
    }
#endif
    return true;
}

void RestoreEngine() {
    if (!gInitialized) return;
    SetError(L"");
    // Notice hooks must be removed before their target bytes are restored,
    // otherwise a stale jump could point at a partially restored prologue.
#ifndef XA66_TEST
    if (gLayout.profile != EngineProfileId::Ccz64 && !RestoreNoticePresentation() && gRuntimeLog) {
        wchar_t detail[96] = {};
        swprintf_s(detail, L"recovery=%d", NoticePresentationRecoveryPending() ? 1 : 0);
        gRuntimeLog(L"notice-restore", detail);
    }
#endif
    bool restored = RestoreSiteJournals();
    if (!restored) return;
    // Acceleration sites are back to their native bytes first, then the legacy
    // 6.4 ranges (injected code, value tables) are restored.
    if (gLayout.profile == EngineProfileId::Ccz64) Legacy64Restore();
    else if (gLayout.profile == EngineProfileId::Ccz65 ||
             gLayout.profile == EngineProfileId::Ccz66) LegacySwitchesRestore();
    gLegacyApplied = false;
    // The first three phase bytes are settings owned by this patch; the fourth
    // is the game's live counter. Native state/busy are also live game fields.
    // Restore their snapshots without treating normal game updates as conflicts.
    restored = RestoreMemoryJournal(gPhaseJournal,
        L"运行时恢复冲突：阶段表已被其它补丁修改，未覆盖现有字节。", 3) && restored;
    restored = RestoreMemoryJournal(gNativeStateJournal,
        L"运行时恢复失败：无法恢复原生加速状态。", 0) && restored;
    restored = RestoreMemoryJournal(gNativeBusyJournal,
        L"运行时恢复失败：无法恢复原生加速忙标志。", 0) && restored;
    if (restored && gPhaseDataAvailable) memcpy(gPhaseCurrent, gPhaseOriginal, 3);
    gPhaseInstalled = false;
    StopHangWatchdog();
    if (restored) {
        AcquireSRWLockExclusive(&gPhaseLock);
        gPhase = {};
        ReleaseSRWLockExclusive(&gPhaseLock);
    }
}

const EnginePatchPlan& RuntimeEnginePatchPlan() {
    return gLayout.plan;
}

const wchar_t* EngineError() {
    return gError;
}

void SetNativeToggleHandler(void (__cdecl* handler)()) {
    gNativeToggleHandler = handler;
}

#ifdef XA66_TEST
bool EngineTestWriteCode(uintptr_t address, const BYTE* bytes, size_t length) {
    return WriteProtectedBytes(address, bytes, length, true);
}
bool EngineTestInitialize() { gTestSyntheticDataImage = true; return InitializeSites(false); }
bool EngineTestInitializeImage(uintptr_t virtualBase) {
    gTestSyntheticDataImage = true;
    return InitializeSites(true, virtualBase);
}
bool EngineTestInitializeRuntimeImage(uintptr_t virtualBase) {
    gTestSyntheticDataImage = false;
    return InitializeSites(true, virtualBase);
}
bool EngineTestInitializeVersionImage(uintptr_t virtualBase, EngineProfileId profile) {
    gTestSyntheticDataImage = true;
    return InitializeSites(true, virtualBase, true, profile);
}
bool EngineTestOwnedPhaseState(int phase, int& value, int& counter) {
    if (!gLayout.phaseOwnedByPatch || !gPhaseInstalled || !gPhase.enabled || phase < 0 || phase >= 3) return false;
    value = gPhase.flags[phase] ? gPhase.values[phase] : 50;
    counter = gPhase.counters[phase];
    return true;
}
void EngineTestFailWrite(int index) { gFailWrite = index; gWriteCount = 0; }
int EngineTestSuperCaller(uintptr_t caller) { return SuperYieldWithContext(caller, 0); }
void EngineTestSuperWhitelist(uintptr_t caller, int kind) {
    for (bool& value : gFeatureSettings.animationCamps) value = true;
    for (bool& value : gFeatureSettings.animationKinds) value = true;
    gLayout.waitCallerCount = caller ? 1 : 0;
    gLayout.waitCallers[0] = caller;
    gLayout.waitKinds[0] = static_cast<unsigned char>(kind);
    gSuperS = caller != 0;
}
void EngineTestSuperCallbacks(ULONGLONG (WINAPI* clock)(), void (WINAPI* sleep)(DWORD),
    bool (__cdecl* pump)()) {
    gTestSuperClock = clock;
    gTestSuperSleep = sleep;
    gTestSuperPump = pump;
    InterlockedExchange(&gSuperBusy, 0);
    gSuperScheduled = false;
    gSuperLast = 0;
}
// Exercise the actual assembly bridge with functions that require an ECX
// context. This catches an ABI regression that offline byte tests cannot.
void WINAPI EngineTestNoSleep(DWORD) {}
int EngineTestTimerABI(bool usesThis, uintptr_t stage, uintptr_t deadline, uintptr_t context,
    bool nativeFallback) {
    const EngineLayout savedLayout = gLayout;
    const uintptr_t savedBase = gGameBase;
    const bool savedInstalled = gPhaseInstalled;
    const bool savedAvailable = gPhaseDataAvailable;
    const bool savedDirectPointers = gTestDirectPointers;
    WORD speed = 0;
    BYTE phase = 0;
    BYTE table[4] = {60,60,60,0};
    gGameBase = kPreferredBase;
    gTestDirectPointers = true;
    gLayout = EngineLayout();
    gLayout.stageUsesThis = usesThis;
    gLayout.nativeStage = stage;
    gLayout.deadline = deadline;
    gLayout.sleep = reinterpret_cast<uintptr_t>(&EngineTestNoSleep);
    gLayout.speed = reinterpret_cast<uintptr_t>(&speed);
    gLayout.phase = reinterpret_cast<uintptr_t>(&phase);
    gLayout.phaseTable = reinterpret_cast<uintptr_t>(table);
    gLayout.phaseCounter = reinterpret_cast<uintptr_t>(table + 3);
    gPhaseDataAvailable = true;
    gPhaseInstalled = !nativeFallback;
    int result = 0;
    __asm {
        mov ecx, context
        call LegacyPhaseBridge
        mov result, eax
    }
    gLayout = savedLayout;
    gGameBase = savedBase;
    gPhaseInstalled = savedInstalled;
    gPhaseDataAvailable = savedAvailable;
    gTestDirectPointers = savedDirectPointers;
    return result;
}
int EngineTestSuperWaitABI(bool usesThis, uintptr_t stage, uintptr_t context, uintptr_t caller,
    bool enabled, bool known, int& polls) {
    const EngineLayout savedLayout = gLayout;
    const uintptr_t savedBase = gGameBase;
    const bool savedSuperS = gSuperS;
    gGameBase = kPreferredBase;
    gLayout = EngineLayout();
    gLayout.stageUsesThis = usesThis;
    gLayout.nativeStage = stage;
    gLayout.waitCallerCount = known ? 1 : 0;
    gLayout.waitCallers[0] = caller;
    gLayout.waitKinds[0] = static_cast<unsigned char>(AnimationKind::Physical);
    gSuperS = enabled;
    polls = 0;
    int result = 0;
    // Reproduce the wrapper's saved EBP and caller-return positions, then
    // execute its actual zero/retry and nonzero/complete contract.
    while (!result && polls < 8) {
        ++polls;
        __asm {
            mov ecx, context
            push caller
            push ebp
            call SuperYieldBridge
            add esp, 8
            mov result, eax
        }
    }
    gLayout = savedLayout;
    gGameBase = savedBase;
    gSuperS = savedSuperS;
    return result;
}
ULONGLONG EngineTestRealClock() {
    auto saved = gTestSuperClock;
    gTestSuperClock = nullptr;
    const ULONGLONG value = SuperClock();
    gTestSuperClock = saved;
    return value;
}
#endif
