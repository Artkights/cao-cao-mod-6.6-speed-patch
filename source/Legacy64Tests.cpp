#include "EngineLayout.h"
#include "EngineProfile.h"
#include "Features.h"
#include "PeImage.h"
#include "Legacy64.h"
#include <stdio.h>
#include <vector>
#include <string.h>

HMODULE gInstance = nullptr;
uintptr_t gGameBase = 0;
bool EngineTestInitializeImage(uintptr_t virtualBase);

namespace {

int failures = 0;

void Check(bool condition, const char* name) {
    wprintf(L"%ls %hs\n", condition ? L"PASS" : L"FAIL", name);
    fflush(stdout);
    if (!condition) ++failures;
}

bool LoadImage(const wchar_t* path, std::vector<BYTE>& image, DWORD& base) {
    PeFileView file;
    PeAnalysisView view;
    std::wstring error;
    if (!file.Open(path, error) || !view.Map(file, error)) return false;
    image.assign(view.Data(), view.Data() + view.Size());
    base = static_cast<DWORD>(view.PreferredBase());
    return true;
}

BYTE ByteAt(const std::vector<BYTE>& image, uintptr_t address) {
    return image[address - 0x400000];
}

// Unsigned little-endian 32-bit read, used for the stage stub operands.
uintptr_t Imm32At(const std::vector<BYTE>& image, uintptr_t address) {
    uintptr_t value = 0;
    for (int byte = 3; byte >= 0; --byte) value = (value << 8) | ByteAt(image, address + byte);
    return value;
}

// Absolute target of the `E8 rel32` opcode at `opcode`.
uintptr_t CallTarget(const std::vector<BYTE>& image, uintptr_t opcode) {
    long long displacement = static_cast<long long>(Imm32At(image, opcode + 1));
    if (displacement > 0x7FFFFFFFLL) displacement -= 0x100000000LL;
    return static_cast<uintptr_t>(static_cast<long long>(opcode) + 5 + displacement);
}

// Offsets inside the injected stage stub (see Legacy64.cpp).
constexpr uintptr_t kStageStub = 0x4750DB;
constexpr uintptr_t kStubSpeed = kStageStub + 0x07;
constexpr uintptr_t kStubPhase = kStageStub + 0x15;
constexpr uintptr_t kStubSleepCall = kStageStub + 0x57;
constexpr uintptr_t kStubDeadlineCall = kStageStub + 0x65;

bool RangeEquals(const std::vector<BYTE>& image, uintptr_t address, const std::vector<BYTE>& reference,
    size_t length) {
    return memcmp(image.data() + address - 0x400000, reference.data() + address - 0x400000, length) == 0;
}

// True when the two images differ only at the given addresses.
bool DiffIsOnly(const std::vector<BYTE>& image, const std::vector<BYTE>& reference,
    const uintptr_t* allowed, size_t count) {
    if (image.size() != reference.size()) return false;
    for (size_t i = 0; i < image.size(); ++i) {
        if (image[i] == reference[i]) continue;
        const uintptr_t address = 0x400000 + i;
        bool permitted = false;
        for (size_t a = 0; a < count && !permitted; ++a) permitted = allowed[a] == address;
        if (!permitted) return false;
    }
    return true;
}

Settings AllOn() {
    Settings settings;
    settings.phaseEnabled = true;
    settings.phase[0] = 60;
    settings.phase[1] = 61;
    settings.phase[2] = 62;
    for (bool& value : settings.optCheck) value = true;
    for (bool& value : settings.rouCheck) value = true;
    settings.optEdit[0] = 100;
    settings.optEdit[1] = 50;
    settings.hotkeys[5] = MAKEWORD('s', 0);
    settings.hotkeys[6] = MAKEWORD('l', 0);
    return settings;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    const EngineProfileId compiled = CompiledEngineProfile();
    if (argc < 2) {
        wprintf(L"usage: Legacy64Tests <engine.exe>\n");
        return 2;
    }
    std::vector<BYTE> image;
    DWORD base = 0;
    if (!LoadImage(argv[1], image, base)) {
        wprintf(L"cannot load %ls\n", argv[1]);
        return 2;
    }
    const std::vector<BYTE> baseline = image;
    gGameBase = reinterpret_cast<uintptr_t>(image.data());
    const bool initialized = EngineTestInitializeImage(base);
    Check(initialized, "initialize the mapped image for legacy range writes");

    if (compiled != EngineProfileId::Ccz64) {
        // 6.5/6.6 must stay completely untouched by the legacy module.
        Settings settings = AllOn();
        Check(Legacy64Initialize(), "non-6.4 initialization is a no-op");
        Check(Legacy64ApplyAll(settings), "non-6.4 apply is a no-op");
        Check(Legacy64TestWriteCount() == 0, "non-6.4 apply performs no writes");
        Check(image == baseline, "non-6.4 apply leaves every byte untouched");
        Check(!Legacy64StageAvailable(), "non-6.4 stage ranges are never advertised");
        Legacy64Restore();
        Check(image == baseline, "non-6.4 restore leaves every byte untouched");
        wprintf(L"failures=%d\n", failures);
        return failures ? 1 : 0;
    }

    Check(Legacy64Initialize(), "capture every 6.4 legacy baseline range");
    // Upstream Init() records the engine version, but the proxy defers every
    // game-byte write to the first apply.
    Check(image == baseline, "6.4 initialization captures baselines without writing game bytes");
    // The upstream bytes encode the stock 6.4 helpers.  Without the operands
    // EngineLayout resolves for this build the stub must not be advertised, or
    // the redirect would jump into a relocated function and crash.
    Check(!Legacy64StageAvailable(), "6.4 stage stays unavailable until the stub operands are known");
    Legacy64SetStageOperands(0x500F53, 0x4298E7, 0x42C476, 0x4B3D18);
    Check(Legacy64StageAvailable(), "6.4 stage value table and injected code are captured");
    Legacy64TestFailWrite(-1);

    // All switches off: only the two always-written values change.  Every switch
    // byte is rolled back to its captured baseline, so the strict comparison now
    // also holds for MOD engines that rewrote those instructions.
    {
        Settings off;
        Check(Legacy64ApplyAll(off), "6.4 all-off apply succeeds");
        const uintptr_t allowed[] = {0x43EC50, 0x44D52F};
        Check(DiffIsOnly(image, baseline, allowed, 2),
            "6.4 all-off apply rolls every switch byte back to the captured baseline");
        Check(ByteAt(image, 0x48B000) == ByteAt(baseline, 0x48B000),
            "6.4 apply never writes the 0x48B000 string buffer");
        Check(image == baseline,
            "6.4 defaults preserve the entire native image");
        Check(ByteAt(image, 0x44D52E) == 0x6A,
            "6.4 merit bonus writes the push immediate and leaves the opcode intact");
    }

    // A custom merit value must move only the immediate.  Writing 0x44D52E used
    // to re-decode `6A 32` into an unrelated instruction and crashed the merit
    // dialog as soon as +/- was pressed.
    {
        Settings merit;
        merit.optEdit[1] = 20;
        Check(LegacySwitchRequested(merit), "merit-only changes request an apply");
        merit.optEdit[0] = 50;
        int ratio = 0, bonus = 0;
        Check(Legacy64ApplyAll(merit) && Legacy64ReadEngineOptDefaults(ratio, bonus) &&
            ratio == 50 && bonus == 20, "health threshold and merit values round trip");
        Check(Legacy64ApplyAll(merit), "6.4 merit bonus applies a custom value");
        Check(ByteAt(image, 0x44D52F) == 20 && ByteAt(image, 0x44D52E) == 0x6A,
            "6.4 custom merit value keeps the push opcode and writes the immediate");
    }

    // All switches on.
    Settings on = AllOn();
    Check(Legacy64ApplyAll(on), "6.4 all-on apply succeeds");
    {
        bool nops = true;
        for (size_t i = 0; i < 21; ++i) nops = nops && ByteAt(image, 0x43C9A2 + i) == 0x90;
        bool routine = ByteAt(image, 0x41333E) == 0xEB;
        for (size_t i = 0; i < 7; ++i) routine = routine && ByteAt(image, 0x413383 + i) == 0x90;
        Check(ByteAt(image, 0x404388) == 0xC3 && ByteAt(image, 0x4214A1) == 0xC3 && nops &&
            ByteAt(image, 0x4132FF) == 0xE8 && ByteAt(image, 0x41B00E) == 's' &&
            ByteAt(image, 0x41B01A) == 'l' && routine,
            "6.4 enabled switches write the upstream optimisation and routine bytes");
        Check(ByteAt(image, 0x475200) == 60 && ByteAt(image, 0x475204) == 61 &&
            ByteAt(image, 0x475208) == 62 && ByteAt(image, 0x4750DB) == 0x55,
            "6.4 stage switch writes the pacing table and injects the code block");
        // The engine's own option array must stay exactly as the engine left it:
        // slot 0 is 不显示生命条 (the engine skips the draw when it is non-zero),
        // and slots 3/4/5/9 ship enabled in this base.
        bool options = true;
        for (size_t i = 0; i < 11; ++i)
            options = options && ByteAt(image, 0x501A65 + i) == ByteAt(baseline, 0x501A65 + i);
        Check(options, "6.4 routine switches never touch the native option array");
    }

    // The injected stub must carry the operands handed in, not the stock ones.
    {
        Legacy64SetStageOperands(0x4CE7BC, 0x4298F6, 0x421DF2, 0x4B3D18);
        Check(Legacy64ApplyAll(on), "6.4 stage apply with rebuilt-engine operands succeeds");
        Check(Imm32At(image, kStubSpeed) == 0x4CE7BC && Imm32At(image, kStubPhase) == 0x4B3D18,
            "6.4 stage stub embeds the resolved speed and phase addresses");
        Check(CallTarget(image, kStubSleepCall) == 0x4298F6 &&
            CallTarget(image, kStubDeadlineCall) == 0x421DF2,
            "6.4 stage stub calls the resolved delay helper and wait probe");
        Legacy64SetStageOperands(0x500F53, 0x4298E7, 0x42C476, 0x4B3D18);
        Check(Legacy64ApplyAll(on), "6.4 stage apply with stock operands succeeds");
        Check(Imm32At(image, kStubSpeed) == 0x500F53 &&
            CallTarget(image, kStubSleepCall) == 0x4298E7 &&
            CallTarget(image, kStubDeadlineCall) == 0x42C476,
            "6.4 stage stub reproduces the upstream stock targets byte for byte");
        // Without operands the stage must refuse to install instead of writing
        // the stock bytes over a rebuilt engine.
        Legacy64ClearStageOperands();
        Check(!Legacy64StageAvailable(), "6.4 stage becomes unavailable once the operands are cleared");
        Legacy64SetStageOperands(0x500F53, 0x4298E7, 0x42C476, 0x4B3D18);
    }

    // A 超级加速 toggle must not be able to start the legacy module: optCheck[4]
    // mirrors shiftKey and optCheck[6] is unused.
    {
        Settings shiftOnly;
        shiftOnly.shiftKey = true;
        shiftOnly.optCheck[4] = shiftOnly.shiftKey;
        Check(!LegacySwitchRequested(shiftOnly),
            "6.4 native shift switch does not request a legacy apply");
        shiftOnly.optCheck[6] = true;
        Check(!LegacySwitchRequested(shiftOnly), "6.4 unused optCheck[6] does not request an apply");
        shiftOnly.rouCheck[0] = true;
        Check(LegacySwitchRequested(shiftOnly), "6.4 routine switch requests an apply");
        Settings optionOnly;
        optionOnly.optCheck[11] = true;
        Check(LegacySwitchRequested(optionOnly), "6.4 optimisation switch requests an apply");
    }

    // The 5-byte restore quirk of 亡者不鞭 leaves the sixth byte from the
    // enabled state in place.  MOD engines with a relocated 集气 block are
    // skipped entirely, so the check only runs for the reference layout.
    if (ByteAt(baseline, 0x4131FB) == 0xEC) {
        const BYTE enabledTail = ByteAt(image, 0x45E123);
        Settings quirk = on;
        quirk.optCheck[17] = false;
        quirk.optCheck[12] = false;
        quirk.optCheck[13] = false;
        Check(Legacy64ApplyAll(quirk), "6.4 apply with 亡者不鞭 disabled succeeds");
        Check(RangeEquals(image, 0x45E11E, baseline, 5) && ByteAt(image, 0x45E123) == enabledTail,
            "6.4 亡者不鞭 restore writes five bytes and keeps the overlaid tail");
    }

    // Idempotency: applying the same settings again must not touch memory.
    const int writeTotal = Legacy64TestWriteCount();
    Check(writeTotal > 0, "6.4 enabling switches writes the legacy ranges");
    {
        Legacy64TestFailWrite(-1);
        Check(Legacy64ApplyAll(on), "6.4 repeated apply succeeds");
        Check(Legacy64TestWriteCount() == 0, "6.4 repeated apply performs no writes");
    }

    // Write failures roll the whole apply back.  The count is measured on the
    // same on->off transition the failure cases replay.
    Check(Legacy64ApplyAll(on), "6.4 enable before the failure measurements");
    Legacy64TestFailWrite(-1);
    Check(Legacy64ApplyAll(Settings()), "6.4 disable before the failure measurements");
    const int offWrites = Legacy64TestWriteCount();
    Check(offWrites > 0, "6.4 disabling switches writes the legacy ranges");
    for (int failAt : {0, offWrites / 2, offWrites - 1}) {
        Check(Legacy64ApplyAll(on), "6.4 re-enable before a failure case");
        const std::vector<BYTE> before = image;
        Legacy64TestFailWrite(failAt);
        const bool applied = Legacy64ApplyAll(Settings());
        Legacy64TestFailWrite(-1);
        Check(!applied && image == before && Legacy64Error()[0] != 0,
            "6.4 write failure rolls every range back");
    }

    // Turning the stage switch off keeps the injected code and values in place.
    {
        Settings stageOn = on;
        Check(Legacy64ApplyAll(stageOn), "6.4 stage apply before switch-off succeeds");
        const BYTE stageValue = ByteAt(image, 0x475204);
        Settings stageOff = stageOn;
        stageOff.phaseEnabled = false;
        Check(Legacy64ApplyAll(stageOff), "6.4 stage switch-off succeeds");
        Check(ByteAt(image, 0x475204) == stageValue && ByteAt(image, 0x4750DB) == 0x55,
            "6.4 stage switch-off leaves the injected code and pacing values in place");
    }

    Legacy64Restore();
    Check(image == baseline, "6.4 restore returns every legacy range to its baseline");

    wprintf(L"failures=%d\n", failures);
    return failures ? 1 : 0;
}
