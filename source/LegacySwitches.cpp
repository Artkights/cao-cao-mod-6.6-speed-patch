#include "Patch.h"
#include "LegacySwitches.h"
#include "Legacy64Data.inc"
#include "EngineIo.h"

// 6.5/6.6 option switches, re-hosted from the upstream v0.61 semantics.
//
// The upstream patch wrote code bytes at hard-coded 6.4 addresses.  In 6.5 and
// 6.6 most of those options became real engine switches in the 32-byte block at
// 0x501A65 (labels at 0x4BEEC0, 13/18/21 entries), so the faithful mapping is a
// one-byte write there instead of an instruction patch.  Hosts that moved or
// were rewritten are listed as unavailable and never written.

namespace {

constexpr uint8_t kOptBase = 0x00;   // item = optCheck index
constexpr uint8_t kRouBase = 0x80;   // item = kRouBase | rouCheck index

enum class SiteMode : uint8_t { Value, Bytes, JumpRel32 };

struct SwitchSite {
    uint8_t item;
    SiteMode mode;
    uintptr_t address;     // 0 = 该版本无落点（不在表内出现，仅作说明）
    uint16_t length;
    uint8_t onByte;        // Value
    const BYTE* onBytes;   // Bytes
    uintptr_t target;      // JumpRel32
    bool experimental;
};

const BYTE kNop7[] = {0x90,0x90,0x90,0x90,0x90,0x90,0x90};
const BYTE kNop21[] = {
    0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,
    0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90};
const BYTE kNop28[] = {
    0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,
    0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90,0x90};

// 0x501A65..0x501A70 is the same option array in every build; only the default
// values of +3/+4/+5 differ.  Slot 0 is deliberately absent: 6.4 labels it
// "不显示生命条" while 6.5/6.6 label it "显示生命条" and flip the compare, so a
// blind write would invert the user's choice.
const SwitchSite kSitesCommon[] = {
    // 体验优化
    {kOptBase + 0,  SiteMode::Value, 0x501A76, 1, 1, nullptr, 0, true},   // 暴击不语（原生开关 m-）
    {kOptBase + 1,  SiteMode::Value, 0x501A75, 1, 1, nullptr, 0, true},   // 省略攻击动作（原生开关 l-跳过战斗过程）
    {kOptBase + 2,  SiteMode::Bytes, 0x43C9A2, 21, 0, kNop21, 0, false},  // buff 固定三回合
    {kOptBase + 7,  SiteMode::Bytes, 0x44E602, 15, 0, kTurnNoticeOn, 0, false},
    {kOptBase + 11, SiteMode::Bytes, 0x419796, 28, 0, kNop28, 0, false},  // 仓管不语
    // 常规设置：槽 1..7、9..11 与旧补丁一一对应（1 = 显示/开启）
    {kRouBase + 1,  SiteMode::Value, 0x501A66, 1, 1, nullptr, 0, false},
    {kRouBase + 2,  SiteMode::Value, 0x501A67, 1, 1, nullptr, 0, false},
    {kRouBase + 3,  SiteMode::Value, 0x501A68, 1, 1, nullptr, 0, false},
    {kRouBase + 4,  SiteMode::Value, 0x501A69, 1, 1, nullptr, 0, false},
    {kRouBase + 5,  SiteMode::Value, 0x501A6A, 1, 1, nullptr, 0, false},
    {kRouBase + 6,  SiteMode::Value, 0x501A6B, 1, 1, nullptr, 0, false},
    {kRouBase + 7,  SiteMode::Value, 0x501A6C, 1, 1, nullptr, 0, false},
    {kRouBase + 8,  SiteMode::Value, 0x501A6E, 1, 1, nullptr, 0, false},
    {kRouBase + 9,  SiteMode::Value, 0x501A6F, 1, 1, nullptr, 0, false},
    {kRouBase + 10, SiteMode::Value, 0x501A70, 1, 1, nullptr, 0, false},
    // 两个代码点：6.4 用它们实现"显示危险区域"与热键改造，字节三版一致
    {kRouBase + 11, SiteMode::Value, 0x41333E, 1, 0xEB, nullptr, 0, true},
    {kRouBase + 12, SiteMode::Bytes, 0x413383, 7, 0, kNop7, 0, true},
    // 数值项：功勋加成。旧补丁写 0x44D52E，但那在三代基底里都是 push 的操作码
    // （0x44D52E=6A, 0x44D52F=32）；6.5/6.6 改写到立即数 0x44D52F，避免破坏指令。
    {kOptBase + 19, SiteMode::Value, 0x44D52F, 1, 0, nullptr, 0, false},
};

// 6.5 only: 取消浮动伤害已内置（0x412CC7 已是 6A 00），换位/仓库入口与代码洞仍在原位。
const SwitchSite kSites65Extra[] = {
    {kOptBase + 9,  SiteMode::Bytes, 0x43D79C, 9, 0, kSwapOn, 0, false},
    {kOptBase + 9,  SiteMode::Bytes, 0x459161, sizeof(kSwapCode), 0, kSwapCode, 0, true},
    {kOptBase + 9,  SiteMode::JumpRel32, 0x415C2C, 8, 0, nullptr, 0x423C4E, true},
    {kOptBase + 10, SiteMode::Bytes, 0x43D7ED, 15, 0, kStoreOn, 0, false},
    {kOptBase + 10, SiteMode::Bytes, 0x459300, sizeof(kStoreCode), 0, kStoreCode, 0, true},
};

// 6.6 only: 浮动伤害的函数被重编译，立即数 6A 07 在 0x412CA0 → 0x412CA1。
const SwitchSite kSites66Extra[] = {
    {kOptBase + 3,  SiteMode::Value, 0x412CA1, 1, 0x00, nullptr, 0, false},
};

constexpr size_t kCommonCount = sizeof(kSitesCommon) / sizeof(kSitesCommon[0]);
constexpr size_t kExtra65Count = sizeof(kSites65Extra) / sizeof(kSites65Extra[0]);
constexpr size_t kExtra66Count = sizeof(kSites66Extra) / sizeof(kSites66Extra[0]);
constexpr size_t kMaxSites = kCommonCount + kExtra65Count + kExtra66Count;
constexpr size_t kMaxSiteLength = 287;

struct SiteState {
    bool active = false;
    BYTE original[kMaxSiteLength] = {};
    BYTE previous[kMaxSiteLength] = {};
    bool undoable = false;
};

SiteState gStates[kMaxSites] = {};
size_t gSiteCount = 0;
bool gInitialized = false;
bool gFailed = false;
wchar_t gError[256] = {};
#ifdef XA66_TEST
int gFailWrite = -1;
int gWriteCount = 0;
#endif

bool Enabled() {
    return gInitialized && CompiledEngineProfile() != EngineProfileId::Ccz64;
}

void SetError(const wchar_t* text) {
    wcsncpy_s(gError, text, _TRUNCATE);
}

const SwitchSite* SitesFor(size_t& count) {
    static SwitchSite merged[kMaxSites] = {};
    static size_t mergedCount = 0;
    static EngineProfileId mergedFor = EngineProfileId::Unknown;
    const EngineProfileId profile = CompiledEngineProfile();
    if (mergedFor == profile) {
        count = mergedCount;
        return merged;
    }
    mergedCount = 0;
    for (size_t i = 0; i < kCommonCount; ++i) merged[mergedCount++] = kSitesCommon[i];
    const SwitchSite* extra = nullptr;
    size_t extraCount = 0;
    if (profile == EngineProfileId::Ccz65) {
        extra = kSites65Extra;
        extraCount = kExtra65Count;
    } else if (profile == EngineProfileId::Ccz66) {
        extra = kSites66Extra;
        extraCount = kExtra66Count;
    }
    for (size_t i = 0; i < extraCount; ++i) merged[mergedCount++] = extra[i];
    mergedFor = profile;
    count = mergedCount;
    return merged;
}

bool SiteEnabled(const Settings& settings, uint8_t item) {
    if (item & kRouBase) {
        const int index = item & 0x7F;
        return index < 13 && settings.rouCheck[index];
    }
    if (item == kOptBase + 19) return true;   // 功勋加成总是写
    return item < 19 && settings.optCheck[item];
}

// Applies the option value for one site into `desired`; returns false when the
// site has no usable host.
bool DesiredBytes(const SwitchSite& site, const Settings& settings, BYTE* desired,
    size_t* length) {
    *length = site.length;
    const bool enabled = SiteEnabled(settings, site.item);
    if (site.mode == SiteMode::Value) {
        if (enabled) {
            // 功勋加成写配置值，其余开关写 1（或站点指定的开启字节）
            desired[0] = site.item == kOptBase + 19 ?
                static_cast<BYTE>(settings.optEdit[1]) : site.onByte;
        }
        return true;
    }
    if (site.mode == SiteMode::Bytes) {
        if (enabled) {
            memcpy(desired, site.onBytes, *length);
            // Compose embedded operands before comparing live bytes. Separate
            // pending writes would alternate between two values on reapply.
            if (site.onBytes == kTurnNoticeOn && settings.optCheck[8]) desired[1] = 1;
            if (site.onBytes == kStoreCode) desired[0x41] = 0x43;
        }
        return true;
    }
    if (site.mode == SiteMode::JumpRel32) {
        if (!enabled) return true;
        const uintptr_t rel = site.target - (site.address + 5);
        desired[0] = 0xE9;
        for (int i = 0; i < 4; ++i) desired[1 + i] = static_cast<BYTE>((rel >> (8 * i)) & 0xFF);
        for (size_t i = 5; i < *length; ++i) desired[i] = 0x90;
        return true;
    }
    return false;
}

bool WriteRange(uintptr_t address, const BYTE* bytes, size_t length) {
#ifdef XA66_TEST
    const int call = gWriteCount++;
    if (gFailWrite >= 0 && call == gFailWrite) return false;
#endif
    return EngineWriteProtectedRange(address, bytes, length, true);
}

struct Pending {
    size_t index;
    size_t offset;
    size_t length;
};

} // namespace

bool LegacySwitchesInitialize() {
    gInitialized = false;
    gFailed = false;
    gError[0] = 0;
    if (CompiledEngineProfile() == EngineProfileId::Ccz64) return true;
    size_t count = 0;
    const SwitchSite* sites = SitesFor(count);
    gSiteCount = count;
    for (size_t i = 0; i < count; ++i) gStates[i] = SiteState();
    for (size_t i = 0; i < count; ++i) {
        const SwitchSite& site = sites[i];
        if (!site.address || !site.length || site.length > kMaxSiteLength) continue;
        if (!EngineReadRange(site.address, gStates[i].original, site.length)) continue;
        gStates[i].active = true;
    }
    gInitialized = true;
    return true;
}

bool LegacySwitchesApply(const Settings& settings) {
    if (CompiledEngineProfile() == EngineProfileId::Ccz64) return true;
    if (!Enabled()) return true;
    gError[0] = 0;
    size_t count = 0;
    const SwitchSite* sites = SitesFor(count);
    Pending pending[kMaxSites] = {};
    size_t pendingCount = 0;
    BYTE desired[kMaxSiteLength] = {};
    for (size_t i = 0; i < count; ++i) {
        const SwitchSite& site = sites[i];
        SiteState& state = gStates[i];
        state.undoable = false;
        if (!state.active) continue;
        size_t length = site.length;
        memcpy(desired, state.original, length);
        if (!DesiredBytes(site, settings, desired, &length)) continue;
        // 命中即写：不比对旧补丁的 preimage，只跳过与当前字节相同的写入。
        BYTE live[kMaxSiteLength] = {};
        if (!EngineReadRange(site.address, live, length)) {
            SetError(L"旧版兼容范围读取失败，本次设置未写入。");
            gFailed = true;
            return false;
        }
        if (memcmp(live, desired, length) == 0) continue;
        pending[pendingCount].index = i;
        pending[pendingCount].offset = 0;
        pending[pendingCount].length = length;
        ++pendingCount;
    }
    for (size_t index = 0; index < pendingCount; ++index) {
        const Pending& item = pending[index];
        const SwitchSite& site = sites[item.index];
        SiteState& state = gStates[item.index];
        if (!EngineReadRange(site.address, state.previous, item.length)) {
            LegacySwitchesUndoLastApply();
            SetError(L"旧版兼容范围读取失败，本次设置未写入。");
            gFailed = true;
            return false;
        }
        memcpy(desired, state.original, item.length);
        size_t length = item.length;
        DesiredBytes(site, settings, desired, &length);
        if (WriteRange(site.address, desired, item.length)) {
            state.undoable = true;
            continue;
        }
        for (size_t rollback = 0; rollback < index; ++rollback) {
            const Pending& done = pending[rollback];
            const SwitchSite& doneSite = sites[done.index];
            SiteState& doneState = gStates[done.index];
            WriteRange(doneSite.address, doneState.previous, done.length);
            doneState.undoable = false;
        }
        SetError(L"旧版兼容范围写入失败，本次设置未生效。");
        gFailed = true;
        return false;
    }
    return true;
}

void LegacySwitchesUndoLastApply() {
    if (!Enabled()) return;
    size_t count = 0;
    const SwitchSite* sites = SitesFor(count);
    for (size_t i = 0; i < count; ++i) {
        SiteState& state = gStates[i];
        if (!state.active || !state.undoable) continue;
        WriteRange(sites[i].address, state.previous, sites[i].length);
        state.undoable = false;
    }
}

void LegacySwitchesRestore() {
    if (!Enabled()) return;
    size_t count = 0;
    const SwitchSite* sites = SitesFor(count);
    for (size_t i = 0; i < count; ++i) {
        SiteState& state = gStates[i];
        if (!state.active) continue;
        EngineWriteProtectedRange(sites[i].address, state.original, sites[i].length, true);
        state.undoable = false;
    }
}

const wchar_t* LegacySwitchesError() {
    return gError;
}

bool LegacySwitchesReadEngineOptDefaults(int& healthBar, int& merit) {
    if (CompiledEngineProfile() == EngineProfileId::Ccz64) return false;
    BYTE value = 0;
    if (!EngineReadRange(0x44D52F, &value, 1)) return false;
    merit = value;
    // 6.5/6.6 have no health-bar ratio variable; keep the configured value.
    (void)healthBar;
    return true;
}

#ifdef XA66_TEST
void LegacySwitchesTestFailWrite(int index) {
    gFailWrite = index;
    gWriteCount = 0;
}

int LegacySwitchesTestWriteCount() {
    return gWriteCount;
}
#endif
