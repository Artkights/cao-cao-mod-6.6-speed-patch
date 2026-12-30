#include "Patch.h"
#include "Legacy64.h"
#include "Legacy64Data.inc"
#include "EngineIo.h"
#include <stdint.h>

// Upstream reference: Puluomiyuhun/Patch-for-CaoCaoZhuan (v0.61), mydialog.h,
// version == 64 branches of stage_speed()/optimization()/routine().  Every
// address and control-flow decision below mirrors that source; the extracted
// byte tables in Legacy64Data.inc were generated from it verbatim.
//
// Two deliberate deviations, both forced by MOD engines that rewrote the same
// instructions the upstream patch assumed:
//
//  * The injected stage stub is *generated* from the operands EngineLayout
//    resolved and signature-checked for this build (speed variable, delay
//    helper, wait probe, phase byte) instead of being copied verbatim.  The
//    upstream bytes encode the stock 6.4 helpers; on a build that relocated
//    them the copy returns into the pushed arguments and crashes.
//  * Every "switch is off" branch rolls the range back to the baseline captured
//    at initialize time instead of writing the upstream offsets.  The upstream
//    tables are stock-6.4 constants, so writing them silently reverts whatever
//    the MOD changed at the same byte.

namespace {

constexpr size_t kMaxLegacyRange = 288;

struct RangeSpec {
    uintptr_t address;
    size_t length;
    bool executable;
};

// Every address the upstream 6.4 code paths may write.  Overlapping upstream
// writes (for example the 6.4 bytes inside the qi table, the swap fix inside
// the swap code, or 亡者不鞭 overlaying the qi code) live inside one range and
// are resolved by the compose step, where later writes win exactly like the
// original WriteIn order.
//
// The shared wait call at 0x42C4E8 belongs to the engine site table, not to
// this module: the redirect there is written by ApplyEngineState so a single
// owner keeps the journal/expected bookkeeping sound.
const RangeSpec kRanges[] = {
    {0x404388, 1, true},    // 省略攻击动作 A
    {0x405ED5, 13, true},   // 集气 gate
    {0x40612D, 8, true},    // 集气 entry
    {0x412233, 5, true},    // 每关清气 entry
    {0x412CC7, 1, true},    // 取消浮动伤害
    {0x4131D4, 1, true},    // 集气 speed select
    {0x4131FB, 1, true},    // 集气 dialog low
    {0x413206, 1, true},    // 集气 dialog high
    {0x413214, 1, true},    // 集气 show (no 辅助克制)
    {0x413217, 1, true},
    {0x41322C, 1, true},    // 集气 show (辅助克制)
    {0x41323E, 1, true},
    {0x41323F, 5, true},    // 集气 redirect
    {0x4132FF, 6, true},    // 快捷键存读档 entry
    {0x41333E, 1, true},    // 常规设置 11
    {0x413383, 7, true},    // 常规设置 12
    {0x415B9E, 8, true},    // 战前换位 jump A (6.4)
    {0x415DC2, 8, true},    // 战前换位 jump B (6.4)
    {0x419796, 28, true},   // 仓管不语
    {0x41AFFF, 76, true},   // 快捷键存读档 handler
    {0x4214A1, 1, true},    // 省略攻击动作 B (6.4)
    {0x423C4E, 78, true},   // 战前换位 gate (6.4)
    {0x43B4EC, 10, true},   // 集气 exit
    {0x43B4FD, 1, true},    // 集气 toggle
    {0x43C9A2, 21, true},   // buff固定三回合
    {0x43D79C, 9, true},    // 战前换位 entry
    {0x43D7ED, 15, true},   // 战前仓库 entry
    {0x43EC50, 1, true},    // 血条显示比例
    {0x4404BE, 70, true},   // 集气 code2 (6.4)
    {0x44D52F, 1, true},    // 功勋加成（0x44D52E 是 push 的操作码，写它会破坏指令）
    {0x44E602, 15, true},   // 结束回合提示
    {0x452789, 1, true},    // 暴击不语
    {0x459161, 287, true},  // 战前换位 code
    {0x459300, 73, true},   // 战前仓库 code
    {0x4593C9, 155, true},  // 集气 table code
    {0x45E11C, 227, true},  // 集气 code6 + 亡者不鞭 overlay
    {0x45E1FF, 38, true},   // 亡者不鞭 code
    {0x45E225, 26, true},   // 每关清气 code
    {0x4750DB, 115, true},  // 阶段加速 injected code
    {0x475200, 12, false},  // 阶段加速 values
    {0x48B000, 1, false},   // engine version byte
    {0x48E9BC, 35, false},  // 集气 text
    {0x501A65, 12, false},  // 常规设置 base (6.4)
};
constexpr size_t kRangeCount = sizeof(kRanges) / sizeof(kRanges[0]);

// Ranges owned by the engine site table; the legacy module must never touch
// them or the two journals would fight over the same bytes.
struct ExclusiveRange { uintptr_t address; size_t length; };
const ExclusiveRange kEngineOwned[] = {
    {0x42C4E8, 8},   // shared wait call (super S / phase redirect)
    {0x413324, 1},   // ctrl/shift modifier byte
};

struct RangeState {
    bool active = false;      // baseline captured
    bool undoable = false;    // last apply wrote this range
    BYTE original[kMaxLegacyRange] = {};
    BYTE expected[kMaxLegacyRange] = {};   // last bytes written by this module
    BYTE previous[kMaxLegacyRange] = {};   // live bytes before the last apply
    BYTE desired[kMaxLegacyRange] = {};    // compose buffer for the current apply
    bool touched[kMaxLegacyRange] = {};
};

RangeState gStates[kRangeCount] = {};

// Operands of the injected stage stub.  Filled from EngineLayout before any
// apply; the stub is only built when all four are known.
struct StageOperands {
    uintptr_t speed = 0;
    uintptr_t sleep = 0;
    uintptr_t deadline = 0;
    uintptr_t phase = 0;
    bool valid = false;
};
StageOperands gStageOperands;

bool gLegacyInitialized = false;
bool gLegacyFailed = false;
bool gConflictSkipped = false;
wchar_t gLegacyError[256] = {};
#ifdef XA66_TEST
int gFailLegacyWrite = -1;
int gLegacyWriteCount = 0;
#endif

bool LegacyEnabled() {
    return gLegacyInitialized && CompiledEngineProfile() == EngineProfileId::Ccz64;
}

void SetLegacyError(const wchar_t* text) {
    wcsncpy_s(gLegacyError, text, _TRUNCATE);
}

bool WriteRange(uintptr_t address, const BYTE* bytes, size_t length, bool executable) {
#ifdef XA66_TEST
    const int call = gLegacyWriteCount++;
    if (gFailLegacyWrite >= 0 && call == gFailLegacyWrite) return false;
#endif
    return EngineWriteProtectedRange(address, bytes, length, executable);
}

int RangeFor(uintptr_t address) {
    for (size_t i = 0; i < kRangeCount; ++i) {
        const RangeSpec& range = kRanges[i];
        if (address >= range.address && address < range.address + range.length)
            return static_cast<int>(i);
    }
    return -1;
}

bool Overlaps(const RangeSpec& range, uintptr_t address, size_t length) {
    return range.address < address + length && address < range.address + range.length;
}

// The upstream 集气 rewrite expects the reference build's instruction layout
// at 0x4131FB..0x41323E.  MOD engines that relocated that block (observed on
// two retail MODs) must not be rewritten, or the jump targets would corrupt
// unrelated code.  Detected once from the captured baseline.
bool gQiLayoutSupported = false;

bool DetectQiLayout() {
    struct Probe { uintptr_t address; BYTE expected; };
    const Probe probes[] = {
        {0x4131FB, 0xEC}, {0x413206, 0xF0}, {0x41322C, 0xF4}, {0x41323E, 0xF8},
    };
    for (const Probe& probe : probes) {
        BYTE value = 0;
        if (!EngineReadRange(probe.address, &value, 1) || value != probe.expected) return false;
    }
    return true;
}

// Guard against a future range edit that would steal bytes owned by the engine
// wait/modifier sites.
bool ValidateOwnership() {
    for (const RangeSpec& range : kRanges) {
        for (const ExclusiveRange& owned : kEngineOwned) {
            if (Overlaps(range, owned.address, owned.length)) {
                SetLegacyError(L"旧版兼容范围与公共站点重叠，已停用旧版兼容功能。");
                return false;
            }
        }
        if (range.length > kMaxLegacyRange) {
            SetLegacyError(L"旧版兼容范围超出快照缓冲，已停用旧版兼容功能。");
            return false;
        }
    }
    return true;
}

// Compose step: start from the last committed state so bytes that upstream
// leaves alone (the injected stage code when the phase switch is turned off,
// the save/load handler when its switch is off, ...) stay exactly as they are.
void MarkByte(uintptr_t address, BYTE value);
void MarkRestoreRange(uintptr_t address, size_t length);

void Begin() {
    for (size_t i = 0; i < kRangeCount; ++i) {
        memset(gStates[i].touched, 0, sizeof(gStates[i].touched));
        gStates[i].undoable = false;
        if (gStates[i].active) memcpy(gStates[i].desired, gStates[i].expected, kRanges[i].length);
    }
    gConflictSkipped = false;
    gLegacyError[0] = 0;
    // Upstream Init() also stored the detected engine version (4 for 6.4) at
    // 0x48B000.  The byte is not a version flag here: the engine pushes
    // 0x48B000 as a string buffer at 0x481623, so writing 4 would corrupt it.
    // The store is dropped entirely.
}

void Mark(uintptr_t address, const BYTE* bytes, size_t length) {
    for (size_t offset = 0; offset < length; ++offset) {
        const int index = RangeFor(address + offset);
        if (index < 0) continue;   // not a legacy-owned address
        RangeState& state = gStates[index];
        if (!state.active) continue;
        const size_t position = address + offset - kRanges[index].address;
        state.desired[position] = bytes[offset];
        state.touched[position] = true;
    }
}

void MarkByte(uintptr_t address, BYTE value) {
    Mark(address, &value, 1);
}

void MarkValue(uintptr_t address, unsigned value, size_t length) {
    BYTE bytes[8] = {};
    for (size_t i = 0; i < length && i < sizeof(bytes); ++i)
        bytes[i] = static_cast<BYTE>((value >> (8 * i)) & 0xFF);
    Mark(address, bytes, length);
}

void MarkBytes(uintptr_t address, const BYTE* bytes, size_t length) {
    Mark(address, bytes, length);
}

void MarkNops(uintptr_t address, size_t length) {
    for (size_t i = 0; i < length; ++i) MarkByte(address + i, 0x90);
}

// "Switch is off" path: put the bytes that were live at initialize time back.
// The upstream patch wrote its own stock-6.4 tables here, which on a MOD engine
// either reverts a value the MOD tuned (洗隋 0x452789 is 0x19, not 0x32) or
// re-inserts an instruction the MOD replaced with NOPs (0x45E11E).
void MarkRestoreRange(uintptr_t address, size_t length) {
    for (size_t offset = 0; offset < length; ++offset) {
        const uintptr_t here = address + offset;
        const int index = RangeFor(here);
        if (index < 0) continue;      // not a legacy-owned address
        RangeState& state = gStates[index];
        if (!state.active) continue;
        const size_t position = here - kRanges[index].address;
        state.desired[position] = state.original[position];
        state.touched[position] = true;
    }
}

struct PendingWrite {
    size_t range;
    size_t offset;
    size_t length;
    bool needed;
};

// Commits every touched range.  A range whose live bytes were changed by some
// other patch is skipped (and reported once) instead of failing the whole
// apply; a real write error rolls this apply back to the previous state.
bool Commit() {
    PendingWrite writes[kRangeCount] = {};
    size_t writeCount = 0;
    bool failed = false;
    for (size_t i = 0; i < kRangeCount && !failed; ++i) {
        const RangeSpec& spec = kRanges[i];
        RangeState& state = gStates[i];
        if (!state.active) continue;
        size_t first = spec.length, last = 0;
        for (size_t position = 0; position < spec.length; ++position) {
            if (!state.touched[position]) continue;
            if (position < first) first = position;
            if (position > last) last = position;
        }
        if (first > last) continue;   // nothing marked for this range
        BYTE live[kMaxLegacyRange] = {};
        if (!EngineReadRange(spec.address, live, spec.length)) {
            SetLegacyError(L"旧版兼容范围读取失败，本次设置未写入。");
            failed = true;
            break;
        }
        bool conflict = false;
        for (size_t position = first; position <= last && !conflict; ++position) {
            if (!state.touched[position]) continue;
            conflict = live[position] != state.expected[position] &&
                live[position] != state.original[position];
        }
        if (conflict) {
            memset(state.touched, 0, sizeof(state.touched));
            gConflictSkipped = true;
            continue;
        }
        writes[writeCount].range = i;
        writes[writeCount].offset = first;
        writes[writeCount].length = last - first + 1;
        writes[writeCount].needed =
            memcmp(live + first, state.desired + first, last - first + 1) != 0;
        ++writeCount;
    }
    for (size_t index = 0; index < writeCount && !failed; ++index) {
        const PendingWrite& pending = writes[index];
        if (!pending.needed) continue;   // already in the desired state
        const RangeSpec& spec = kRanges[pending.range];
        RangeState& state = gStates[pending.range];
        if (!EngineReadRange(spec.address, state.previous, spec.length)) {
            Legacy64UndoLastApply();
            SetLegacyError(L"旧版兼容范围读取失败，本次设置未写入。");
            failed = true;
            break;
        }
        state.undoable = true;
        if (WriteRange(spec.address + pending.offset, state.desired + pending.offset,
            pending.length, spec.executable)) continue;
        // Roll the ranges written so far back to the bytes they held before
        // this apply.
        for (size_t rollback = 0; rollback < index; ++rollback) {
            const PendingWrite& done = writes[rollback];
            if (!done.needed) continue;
            const RangeSpec& doneSpec = kRanges[done.range];
            RangeState& doneState = gStates[done.range];
            WriteRange(doneSpec.address + done.offset, doneState.previous + done.offset,
                done.length, doneSpec.executable);
            doneState.undoable = false;
        }
        state.undoable = false;
        SetLegacyError(L"旧版兼容范围写入失败，本次设置未生效。");
        failed = true;
    }
    if (!failed) {
        for (size_t index = 0; index < writeCount; ++index) {
            const PendingWrite& pending = writes[index];
            RangeState& state = gStates[pending.range];
            for (size_t position = 0; position < kRanges[pending.range].length; ++position) {
                if (!state.touched[position]) continue;
                state.expected[position] = state.desired[position];
            }
        }
    }
    for (size_t i = 0; i < kRangeCount; ++i) memset(gStates[i].touched, 0, sizeof(gStates[i].touched));
    if (failed) {
        gLegacyFailed = true;
        return false;
    }
    if (gConflictSkipped) SetLegacyError(L"旧版兼容部分项目与其它补丁冲突，已跳过这些字节。");
    return true;
}

// The injected stub is a copy of the engine's own "wait by speed" function with
// the phase divider spliced in, so four of its operands are build-specific:
//   [0x07] speed variable  - where the engine keeps the wait speed
//   [0x15] phase byte      - current side (own / ally / enemy)
//   [0x57] delay call      - rel32 from the stub address to the delay helper
//   [0x65] wait-probe call - rel32 from the stub address to the wait probe
// EngineLayout resolves and signature-checks all four (0x422B33 for 洗隋:
// speed 0x4CE7BC, delay 0x4298F6, probe 0x421DF2), so the bytes are generated
// rather than copied from the stock-6.4 table.
constexpr uintptr_t kStageCodeAddress = 0x4750DB;
constexpr size_t kStageSpeedOffset = 0x07;
constexpr size_t kStagePhaseOffset = 0x15;
constexpr size_t kStageSleepCall = 0x57;
constexpr size_t kStageDeadlineCall = 0x65;

void WriteImm32(BYTE* out, uintptr_t value) {
    for (int byte = 0; byte < 4; ++byte)
        out[byte] = static_cast<BYTE>((value >> (8 * byte)) & 0xFF);
}

bool WriteRel32At(BYTE* code, size_t opcodeOffset, uintptr_t target) {
    if (!target) return false;
    const long long displacement = static_cast<long long>(target) -
        static_cast<long long>(kStageCodeAddress + opcodeOffset + 5);
    if (displacement < -2147483648LL || displacement > 2147483647LL) return false;
    const int32_t value = static_cast<int32_t>(displacement);
    memcpy(code + opcodeOffset + 1, &value, sizeof(value));
    return true;
}

// The template must still be the upstream 115-byte block: if a future edit
// moves the operands the generated stub would silently corrupt the engine.
bool StageTemplateOk() {
    static const BYTE kSpeedPrefix[] = {0x0F, 0xB7, 0x0D};
    static const BYTE kDeadlinePrefix[] = {0x8B, 0x4D, 0xFC, 0xE8};
    return sizeof(kStageCode) == 115 &&
        memcmp(kStageCode + kStageSpeedOffset - 3, kSpeedPrefix, sizeof(kSpeedPrefix)) == 0 &&
        kStageCode[kStagePhaseOffset - 1] == 0xA0 &&
        kStageCode[kStageSleepCall] == 0xE8 &&
        memcmp(kStageCode + kStageDeadlineCall - 3, kDeadlinePrefix, sizeof(kDeadlinePrefix)) == 0;
}

bool StageBuildable() {
    return gStageOperands.valid && StageTemplateOk();
}

bool BuildStageCode(const StageOperands& operands, BYTE* out) {
    if (!operands.valid || !StageTemplateOk()) return false;
    memcpy(out, kStageCode, sizeof(kStageCode));
    WriteImm32(out + kStageSpeedOffset, operands.speed);
    WriteImm32(out + kStagePhaseOffset, operands.phase);
    return WriteRel32At(out, kStageSleepCall, operands.sleep) &&
        WriteRel32At(out, kStageDeadlineCall, operands.deadline);
}

bool MarkStage(const Settings& settings) {
    const unsigned value0 = settings.phaseFlags[0] ? static_cast<unsigned>(settings.phase[0]) : 80;
    const unsigned value1 = settings.phaseFlags[1] ? static_cast<unsigned>(settings.phase[1]) : 80;
    const unsigned value2 = settings.phaseFlags[2] ? static_cast<unsigned>(settings.phase[2]) : 80;
    BYTE code[sizeof(kStageCode)] = {};
    if (!BuildStageCode(gStageOperands, code)) {
        SetLegacyError(L"阶段加速等待函数结构与补丁不一致，已停用阶段加速。");
        return false;
    }
    MarkValue(0x475200, value0, 4);
    MarkValue(0x475204, value1, 4);
    MarkValue(0x475208, value2, 4);
    MarkBytes(kStageCodeAddress, code, sizeof(code));
    return true;
}

void MarkOptimize(const Settings& settings) {
    // [0] 暴击不语
    if (settings.optCheck[0]) MarkByte(0x452789, 0x00);
    else MarkRestoreRange(0x452789, 1);
    // [1] 省略攻击动作 (6.4 second address)
    if (settings.optCheck[1]) {
        MarkByte(0x404388, 0xC3);
        MarkByte(0x4214A1, 0xC3);
    } else {
        MarkRestoreRange(0x404388, 1);
        MarkRestoreRange(0x4214A1, 1);
    }
    // [2] buff固定三回合
    if (settings.optCheck[2]) MarkNops(0x43C9A2, 21);
    else MarkRestoreRange(0x43C9A2, sizeof(kBuffNative));
    // [3] 取消浮动伤害
    if (settings.optCheck[3]) MarkByte(0x412CC7, 0x00);
    else MarkRestoreRange(0x412CC7, 1);
    // 血条显示比例，默认值保留原生阈值
    if (settings.optEdit[0] == 100) MarkRestoreRange(0x43EC50, 1);
    else MarkByte(0x43EC50, static_cast<BYTE>(settings.optEdit[0] * 2 / 5 + 1));
    // 功勋加成 (always written).  The native sequence is `6A 32` = push 0x32;
    // 0x44D52E is the opcode, so the value belongs to the immediate at 0x44D52F.
    // Writing the opcode re-decodes the whole block and crashes the 332 merit
    // dialog when +/- is pressed.
    MarkByte(0x44D52F, static_cast<BYTE>(settings.optEdit[1]));
    // [4] ctrl改shift lives on the engine modifier site; the upstream 6.4 path
    // never writes a restore byte when the switch is off.
    // [5] 快捷键存读档 (6.4)
    if (settings.optCheck[5]) {
        MarkBytes(0x4132FF, kSaveLoadOn, sizeof(kSaveLoadOn));
        MarkBytes(0x41AFFF, kSaveLoadCode, sizeof(kSaveLoadCode));
        if (LOBYTE(settings.hotkeys[5])) MarkByte(0x41B00E, LOBYTE(settings.hotkeys[5]));
        if (LOBYTE(settings.hotkeys[6])) MarkByte(0x41B01A, LOBYTE(settings.hotkeys[6]));
    } else {
        MarkRestoreRange(0x4132FF, sizeof(kSaveLoadOff));
    }
    // [7]/[8] 结束回合提示
    if (settings.optCheck[7]) {
        MarkBytes(0x44E602, kTurnNoticeOn, sizeof(kTurnNoticeOn));
        if (settings.optCheck[8]) MarkByte(0x44E603, 1);
    } else {
        MarkRestoreRange(0x44E602, sizeof(kTurnNoticeOff));
    }
    // [9] 战前换位
    if (settings.optCheck[9]) {
        MarkBytes(0x43D79C, kSwapOn, sizeof(kSwapOn));
        MarkBytes(0x459161, kSwapCode, sizeof(kSwapCode));
        MarkBytes(0x4591BB, kSwapFix, sizeof(kSwapFix));
        MarkBytes(0x415B9E, kSwapJump3, sizeof(kSwapJump3));
        MarkBytes(0x415DC2, kSwapJump4, sizeof(kSwapJump4));
        MarkBytes(0x423C4E, kSwapGate, sizeof(kSwapGate));
    } else {
        MarkRestoreRange(0x43D79C, 9);
    }
    // [10] 战前仓库
    if (settings.optCheck[10]) {
        MarkBytes(0x43D7ED, kStoreOn, sizeof(kStoreOn));
        MarkBytes(0x459300, kStoreCode, sizeof(kStoreCode));
        MarkByte(0x459341, 0x43);
    } else {
        MarkRestoreRange(0x43D7ED, sizeof(kStoreOff));
    }
    // [11] 仓管不语 (version >= 64)
    if (settings.optCheck[11]) MarkNops(0x419796, 28);
    else MarkRestoreRange(0x419796, sizeof(kStorekeeperOff));
    // Everything below belongs to the version <= 64 continuation (6.4 runs it).
    BYTE probe = 0;
    const bool showJiqi = !EngineReadRange(0x413218, &probe, 1) || probe != 0x90;
    const bool qiAny = settings.optCheck[12] || settings.optCheck[13] ||
        settings.optCheck[14] || settings.optCheck[15];
    if (!gQiLayoutSupported &&
        (qiAny || settings.optCheck[16] || settings.optCheck[17] || settings.optCheck[18])) {
        SetLegacyError(L"该基底的集气代码布局与旧补丁不同，已跳过集气相关项目。");
    }
    if (qiAny && gQiLayoutSupported) {
        MarkByte(0x43B4FD, 0x65);
        if (settings.optCheck[18]) {
            MarkByte(0x4131D4, 0x28);
            MarkByte(0x4131FB, 0xE0);
            MarkByte(0x413206, 0xE4);
            if (showJiqi) {
                MarkByte(0x41322C, 0xE8);
                MarkByte(0x41323E, 0xEC);
            } else {
                MarkByte(0x413214, 0xE8);
                MarkByte(0x413217, 0xEC);
            }
            MarkBytes(0x41323F, kQiShowRedir, sizeof(kQiShowRedir));
            MarkBytes(0x4404BE, kQiShow2, sizeof(kQiShow2));
            MarkBytes(0x4593C9, kQiTable, sizeof(kQiTable));
        } else {
            MarkByte(0x4131D4, 0x14);
            MarkByte(0x4131FB, 0xEC);
            MarkByte(0x413206, 0xF0);
            if (showJiqi) {
                MarkByte(0x41322C, 0xF4);
                MarkByte(0x41323E, 0xF8);
            } else {
                MarkByte(0x413214, 0xF4);
                MarkByte(0x413217, 0xF8);
            }
            MarkBytes(0x41323F, kQiHideRedir, sizeof(kQiHideRedir));
            MarkBytes(0x4404BE, kQiHide2, sizeof(kQiHide2));
        }
        MarkBytes(0x48E9BC, kQiText, sizeof(kQiText));
        MarkBytes(0x40612D, kQiEntry, sizeof(kQiEntry));
        if (settings.optCheck[12]) MarkBytes(0x45E11C, kQiCode12, sizeof(kQiCode12));
        else if (settings.optCheck[13]) MarkBytes(0x45E11C, kQiCode13, sizeof(kQiCode13));
        else if (settings.optCheck[14]) MarkBytes(0x45E11C, kQiCode14, sizeof(kQiCode14));
        else MarkBytes(0x45E11C, kQiCode15, sizeof(kQiCode15));
        MarkBytes(0x405ED5, kQiGate, sizeof(kQiGate));
        MarkBytes(0x43B4EC, kQiExit, sizeof(kQiExit));
        // 6.4-only overlay inside the qi table range.
        MarkByte(0x4593DA, 0x20);
        MarkByte(0x4593DB, 0x7B);
        MarkByte(0x4593DC, 0x4A);
        MarkByte(0x4593DF, 0x30);
        MarkByte(0x4593FB, 0x20);
        MarkByte(0x4593FC, 0x7B);
        MarkByte(0x4593FD, 0x4A);
        MarkByte(0x459400, 0x30);
    } else if (gQiLayoutSupported) {
        // 集气 off: roll every byte the enabled branch may touch back to the
        // captured baseline.  Upstream restored only the *selected* show/hide
        // pair, which left the other pair carrying the enabled pattern; the
        // baseline restore covers both pairs and does not depend on the stock
        // 6.4 values.
        static const uintptr_t kQiLayoutBytes[] = {0x43B4FD, 0x4131D4, 0x4131FB,
            0x413206, 0x413214, 0x413217, 0x41322C, 0x41323E};
        for (uintptr_t address : kQiLayoutBytes) MarkRestoreRange(address, 1);
        MarkRestoreRange(0x41323F, sizeof(kQiHideRedir));
        MarkRestoreRange(0x4404BE, sizeof(kQiOff2));
        MarkRestoreRange(0x40612D, sizeof(kQiOffEntry));
        MarkRestoreRange(0x405ED5, sizeof(kQiOffGate));
        MarkRestoreRange(0x43B4EC, sizeof(kQiOffExit));
    }
    // [16] 每关清气 / [17] 亡者不鞭 both live inside the 集气 layout, so they
    // follow the same availability rule.
    if (gQiLayoutSupported) {
        if (settings.optCheck[16]) {
            MarkBytes(0x412233, kClearOn, sizeof(kClearOn));
            MarkBytes(0x45E225, kClearCode, sizeof(kClearCode));
        } else {
            MarkRestoreRange(0x412233, sizeof(kClearOff));
        }
        // [17] 亡者不鞭 (version >= 63)
        if (settings.optCheck[17]) {
            if (settings.optCheck[12] || settings.optCheck[13]) {
                MarkBytes(0x45E125, kDeadOnA, sizeof(kDeadOnA));
                MarkBytes(0x45E1FF, kDeadOnACode, sizeof(kDeadOnACode));
            } else {
                MarkBytes(0x45E11E, kDeadOnB, sizeof(kDeadOnB));
                MarkBytes(0x45E1FF, kDeadOnBCode, sizeof(kDeadOnBCode));
            }
        } else {
            // The upstream restore stops one byte short of the last instruction
            // (the "5-byte quirk"); the baseline restore keeps exactly that
            // length so the overlaid tail stays as the enabled state left it.
            if (settings.optCheck[12] || settings.optCheck[13])
                MarkRestoreRange(0x45E125, sizeof(kDeadOffA));
            else
                MarkRestoreRange(0x45E11E, sizeof(kDeadOffB));
        }
    }
}

void MarkRoutine(const Settings& settings) {
    // 0x501A65..0x501A70 is the engine's own "initial environment" option array,
    // not a patch-owned switch bank:
    //   slot 0 = 不显示生命条 - the engine skips the whole draw at 0x43EBFC
    //            (`cmp byte [0x501A65],0 / jne skip`), so writing 1 hides every
    //            HP bar while the in-game option screen shows the box checked.
    //   slots 3/4/5/9 ship as 01 in this base (显示双爆 / 地形适应 / 自动存档 /
    //            敌军仇恨), so writing 0 silently clears four MOD defaults.
    // The upstream dialog had a "常规设置" page for them; the current UI does
    // not, so there is no user intent to express and the block is left alone.
    // pl_06.ini lines 52..64 keep the upstream layout for config compatibility
    // but no longer reach the engine.
    // The two code points below are switch-driven and byte-identical to the
    // native bytes when off, so they stay.
    if (settings.rouCheck[11]) MarkByte(0x41333E, 0xEB);
    else MarkRestoreRange(0x41333E, 1);
    if (settings.rouCheck[12]) MarkNops(0x413383, 7);
    else MarkRestoreRange(0x413383, sizeof(kRoutineOff));   // 6-byte quirk
}

} // namespace

bool Legacy64Initialize() {
    gLegacyInitialized = false;
    gLegacyFailed = false;
    gLegacyError[0] = 0;
    gConflictSkipped = false;
    if (CompiledEngineProfile() != EngineProfileId::Ccz64) return true;
    if (!ValidateOwnership()) {
        gLegacyFailed = true;
        return false;
    }
    for (size_t i = 0; i < kRangeCount; ++i) {
        RangeState& state = gStates[i];
        state = RangeState();
        if (!EngineReadRange(kRanges[i].address, state.original, kRanges[i].length))
            continue;   // page unreadable: range stays inactive and is skipped
        memcpy(state.expected, state.original, kRanges[i].length);
        state.active = true;
    }
    // Upstream Init() also stored the engine version at 0x48B000.  That byte is
    // no longer written: this base hands 0x48B000 to a routine as a string
    // buffer (0x481623), so it is not a version flag.
    gQiLayoutSupported = DetectQiLayout();
    gLegacyInitialized = true;
    return true;
}

void Legacy64SetStageOperands(uintptr_t speed, uintptr_t sleep, uintptr_t deadline,
    uintptr_t phase) {
    gStageOperands.speed = speed;
    gStageOperands.sleep = sleep;
    gStageOperands.deadline = deadline;
    gStageOperands.phase = phase;
    gStageOperands.valid = speed && sleep && deadline && phase;
}

void Legacy64ClearStageOperands() {
    gStageOperands = StageOperands();
}

bool Legacy64StageAvailable() {
    if (!LegacyEnabled()) return false;
    const int code = RangeFor(kStageCodeAddress);
    const int values = RangeFor(0x475200);
    return code >= 0 && values >= 0 && gStates[code].active && gStates[values].active &&
        StageBuildable();
}

bool LegacySwitchRequested(const Settings& settings) {
    // optCheck[4] is the native ctrl/shift switch (written through the
    // input-modifier site) and optCheck[6] is unused; counting either one made
    // the legacy module run - and rewrite the engine's option array - on every
    // settings commit, including a plain 超级加速 toggle.
    if (settings.optEdit[1] != 50 ||
        (CompiledEngineProfile() == EngineProfileId::Ccz64 && settings.optEdit[0] != 100)) return true;
    for (int i = 0; i < 19; ++i) {
        if (i == 4 || i == 6 || i == 8) continue;
        if (settings.optCheck[i]) return true;
    }
    for (bool value : settings.rouCheck) {
        if (value) return true;
    }
    return false;
}

void Legacy64Restore() {
    if (!gLegacyInitialized) return;
    for (size_t i = 0; i < kRangeCount; ++i) {
        const RangeSpec& spec = kRanges[i];
        RangeState& state = gStates[i];
        if (!state.active) continue;
        bool mismatch = false;
        for (size_t position = 0; position < spec.length && !mismatch; ++position) {
            BYTE current = 0;
            if (!EngineReadRange(spec.address + position, &current, 1) ||
                (current != state.expected[position] && current != state.original[position]))
                mismatch = true;
        }
        if (mismatch) {
            SetLegacyError(L"运行时恢复冲突：旧版兼容范围已被其它补丁修改，未覆盖现有字节。");
            continue;
        }
        WriteRange(spec.address, state.original, spec.length, spec.executable);
        memcpy(state.expected, state.original, spec.length);
        memset(state.touched, 0, sizeof(state.touched));
        state.undoable = false;
    }
    // The captured baselines stay valid, so the module can apply again after a
    // restore (the proxy restores on uninstall and re-applies on reload).
    gConflictSkipped = false;
}

bool Legacy64ApplyStage(const Settings& settings) {
    if (!LegacyEnabled()) return true;
    if (!settings.phaseEnabled) return true;   // upstream leaves the ranges in place
    if (!Legacy64StageAvailable()) {
        SetLegacyError(L"阶段加速旧版兼容范围无法定位，已停用阶段加速。");
        return false;
    }
    Begin();
    if (!MarkStage(settings)) return false;
    return Commit();
}

bool Legacy64ApplyOptimize(const Settings& settings) {
    if (!LegacyEnabled()) return true;
    Begin();
    MarkOptimize(settings);
    return Commit();
}

bool Legacy64ApplyRoutine(const Settings& settings) {
    if (!LegacyEnabled()) return true;
    Begin();
    MarkRoutine(settings);
    return Commit();
}

bool Legacy64ApplyAll(const Settings& settings) {
    if (!LegacyEnabled()) return true;
    if (settings.phaseEnabled && !Legacy64StageAvailable()) {
        SetLegacyError(L"阶段加速旧版兼容范围无法定位，已停用阶段加速。");
        return false;
    }
    Begin();
    if (settings.phaseEnabled && !MarkStage(settings)) return false;
    MarkOptimize(settings);
    MarkRoutine(settings);
    return Commit();
}

void Legacy64UndoLastApply() {
    if (!gLegacyInitialized) return;
    for (size_t i = 0; i < kRangeCount; ++i) {
        RangeState& state = gStates[i];
        if (!state.active || !state.undoable) continue;
        WriteRange(kRanges[i].address, state.previous, kRanges[i].length, kRanges[i].executable);
        memcpy(state.expected, state.previous, kRanges[i].length);
        state.undoable = false;
    }
}

const wchar_t* Legacy64Error() {
    return gLegacyError;
}

bool Legacy64ReadEngineOptDefaults(int& healthBar, int& merit) {
    BYTE value = 0;
    if (CompiledEngineProfile() != EngineProfileId::Ccz64) return false;
    if (!EngineReadRange(0x43EC50, &value, 1)) return false;
    // Invert floor(percent * 2 / 5) + 1 with upward rounding.
    healthBar = value >= 41 ? 100 : value <= 1 ? 1 : ((value - 1) * 5 + 1) / 2;
    if (!EngineReadRange(0x44D52F, &value, 1)) return false;
    merit = value;
    return true;
}

#ifdef XA66_TEST
void Legacy64TestFailWrite(int index) {
    gFailLegacyWrite = index;
    gLegacyWriteCount = 0;
}

int Legacy64TestWriteCount() {
    return gLegacyWriteCount;
}
#endif
