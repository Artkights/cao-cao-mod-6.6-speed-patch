#pragma once
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define _WIN32_WINNT 0x0601
#include <windows.h>
#include <commctrl.h>
#include <stdint.h>
#include <math.h>
#include <string>

void SetRuntimeLog(void (*log)(const wchar_t*, const std::wstring&));
// 1.7.1: 运行期提示统一走这里，只写 diagnostics\runtime.log，不再弹窗。
void NotifySilent(const wchar_t* event, const std::wstring& detail);
int EffectivePhaseIndex(BYTE rawPhase);
bool SuperWaitKindAllowed(int kind);
bool SuperCampAllowed(BYTE camp);

struct Settings {
    bool superEnabled = false;
    bool superFlags[5] = {true, true, true, true, true};
    bool phaseEnabled = false;
    bool phaseFlags[3] = {true, true, true};
    bool wheelEnabled = false;
    int phase[3] = {60, 60, 60};
    int wheelStep = 5;
    bool gearEnabled = false;
    int gearRaw = 0;
    bool shiftKey = true;
    WORD hotkeys[9] = {'Z', 'X', 'V', 'W', 'Q', 0, 0, 0, 0};
    // 6.4 legacy optimisation()/routine() switches.  They are only consumed by
    // the 6.4 profile and mirror the upstream v0.61 config line order.
    bool optCheck[19] = {};
    int optEdit[2] = {100, 50};
    bool rouCheck[13] = {};
};

extern Settings gSettings;
extern HMODULE gInstance;
extern uintptr_t gGameBase;
extern HWND gMainWindow;
extern HWND gDialog;

bool InitializeEngine(bool allowVersionFallback = false);
bool ApplyEngineState(const Settings& settings);
void RestoreEngine();
void SetNativeToggleHandler(void (__cdecl* handler)());
const wchar_t* EngineError();
int CurrentGamePhase();
int StageDelay(int value, int& counter);
// Reads the engine's current health-bar / merit values (6.4 only) so a missing
// pl_06.ini can fall back to the values the game already holds.
bool EngineLegacyOptDefaults(int& healthBar, int& merit);
void CommitSettings();
bool SaveSettings();
bool OpenConfig(HWND owner);
void SyncConfig();
bool HandleConfigMessage(MSG* message);

inline int Bound(int value, int lo, int hi) { return value < lo ? lo : value > hi ? hi : value; }
inline int GearStep(int raw, int direction) {
    if (direction > 0) {
        if (raw < 0) return raw / 2;
        if (raw == 0) return 1;
        return raw <= 64 ? raw * 2 : raw;
    }
    if (raw > 0) return raw / 2;
    if (raw == 0) return -1;
    return raw >= -64 ? raw * 2 : raw;
}
inline int GearPosition(int raw) {
    if (!raw) return 8;
    return Bound(static_cast<int>(raw > 0 ? log2(static_cast<double>(raw)) + 9.0 :
        7.0 - log2(-static_cast<double>(raw))), 0, 16);
}
inline int GearValue(int position) {
    static const int values[17] = {-128, -64, -32, -16, -8, -4, -2, -1, 0, 1, 2, 4, 8, 16, 32, 64, 128};
    return values[Bound(position, 0, 16)];
}
