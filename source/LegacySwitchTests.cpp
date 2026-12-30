#include "EngineLayout.h"
#include "EngineProfile.h"
#include "Features.h"
#include "PeImage.h"
#include "LegacySwitches.h"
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

bool NopsAt(const std::vector<BYTE>& image, uintptr_t address, size_t length) {
    for (size_t i = 0; i < length; ++i)
        if (ByteAt(image, address + i) != 0x90) return false;
    return true;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    const EngineProfileId compiled = CompiledEngineProfile();
    if (argc < 2) {
        wprintf(L"usage: LegacySwitchTests <engine.exe>\n");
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
    Check(EngineTestInitializeImage(base), "initialize the mapped image for switch writes");

    if (compiled == EngineProfileId::Ccz64) {
        Settings settings;
        settings.optCheck[2] = true;
        settings.rouCheck[1] = true;
        Check(LegacySwitchesInitialize(), "6.4 build treats switch initialization as a no-op");
        Check(LegacySwitchesApply(settings), "6.4 build treats switch apply as a no-op");
        Check(LegacySwitchesTestWriteCount() == 0, "6.4 build performs no switch writes");
        Check(image == baseline, "6.4 build keeps every byte untouched");
        LegacySwitchesRestore();
        Check(image == baseline, "6.4 build restore keeps every byte untouched");
        wprintf(L"failures=%d\n", failures);
        return failures ? 1 : 0;
    }

    Check(LegacySwitchesInitialize(), "capture the 6.5/6.6 switch baselines");
    Check(image == baseline, "switch initialization is read-only");

    // All switches off must be byte-identical to the untouched engine.
    {
        Settings off;
        Check(LegacySwitchesApply(off), "all-off apply succeeds");
        Check(image == baseline, "all-off apply matches the native engine");
    }

    // Routine slot 1 (display buff state) and the empty slot 8.
    {
        Settings settings;
        settings.rouCheck[1] = true;
        settings.rouCheck[8] = true;
        Check(LegacySwitchesApply(settings), "routine slots apply");
        Check(ByteAt(image, 0x501A66) == 1, "routine slot 1 maps to 0x501A66");
        Check(ByteAt(image, 0x501A6D) == ByteAt(baseline, 0x501A6D),
            "routine slot 8 stays native (upstream never writes it)");
    }

    // Code points: 0x41333E and 0x413383.
    {
        Settings settings;
        settings.rouCheck[11] = true;
        settings.rouCheck[12] = true;
        Check(LegacySwitchesApply(settings), "routine code points apply");
        Check(ByteAt(image, 0x41333E) == 0xEB, "routine 11 flips 0x41333E to a short jump");
        Check(NopsAt(image, 0x413383, 7), "routine 12 nops the seven-byte restore block");
        Settings off;
        Check(LegacySwitchesApply(off), "routine code points restore");
        Check(image == baseline, "routine restore returns every byte");
    }

    // Optimisation switches.
    {
        Settings settings;
        settings.optCheck[2] = true;    // buff 固定三回合
        settings.optCheck[7] = true;    // 结束回合提示
        settings.optCheck[11] = true;   // 仓管不语
        settings.optCheck[0] = true;    // 暴击不语（原生开关）
        settings.optCheck[1] = true;    // 省略攻击动作（原生开关）
        Check(LegacySwitchesApply(settings), "optimisation switches apply");
        Check(NopsAt(image, 0x43C9A2, 21), "buff switch nops the duration block");
        Check(ByteAt(image, 0x44E602) == 0xB8, "turn-notice switch writes the immediate return");
        Check(NopsAt(image, 0x419796, 28), "storekeeper switch nops the dialogue call");
        Check(ByteAt(image, 0x501A76) == 1 && ByteAt(image, 0x501A75) == 1,
            "critical-hit silence and attack-animation switches use the native option slots");
        // The 6.6 buff block drifted by a call displacement; the restore path
        // must give the original bytes back instead of a hard-coded table.
        Settings off;
        Check(LegacySwitchesApply(off), "optimisation switches restore");
        Check(image == baseline, "optimisation restore returns every byte");
        Check(ByteAt(image, 0x43C9A2 + 12) == ByteAt(baseline, 0x43C9A2 + 12),
            "restore keeps the drifted buff call displacement");
    }

    {
        Settings notice;
        notice.optCheck[8] = true;
        Check(LegacySwitchesApply(notice) && image == baseline,
            "dependent notice flag alone leaves the native instruction intact");
        notice.optCheck[7] = true;
        notice.optCheck[10] = compiled == EngineProfileId::Ccz65;
        Check(LegacySwitchesApply(notice) && ByteAt(image, 0x44E603) == 1 &&
            (!notice.optCheck[10] || ByteAt(image, 0x459341) == 0x43),
            "embedded notice and store operands are composed with their parent blocks");
        const auto active = image;
        LegacySwitchesTestFailWrite(-1);
        Check(LegacySwitchesApply(notice) && image == active && LegacySwitchesTestWriteCount() == 0,
            "repeated save preserves embedded operands without writing");
        notice.optCheck[8] = false;
        Check(LegacySwitchesApply(notice) && ByteAt(image, 0x44E603) == 0 &&
            LegacySwitchesApply(notice) && ByteAt(image, 0x44E603) == 0,
            "notice result stays zero through repeated saves");
        Check(LegacySwitchesApply(Settings()) && image == baseline &&
            LegacySwitchesApply(notice) && LegacySwitchesApply(Settings()) && image == baseline,
            "two enable-disable cycles restore the complete image");
    }

    // Floating damage: 6.5 already ships it disabled, 6.6 uses 0x412CA1.
    {
        Settings settings;
        settings.optCheck[3] = true;
        Check(LegacySwitchesApply(settings), "floating-damage switch applies");
        if (compiled == EngineProfileId::Ccz66) {
            Check(ByteAt(image, 0x412CA1) == 0x00 && ByteAt(image, 0x412CC7) == 0x8B,
                "6.6 disables floating damage at 0x412CA1 and leaves 0x412CC7 intact");
        } else {
            Check(ByteAt(image, 0x412CC7) == ByteAt(baseline, 0x412CC7),
                "6.5 keeps its built-in floating-damage setting");
        }
    }

    // Merit bonus is always written from opt_edit[1].
    {
        Settings settings;
        settings.optEdit[1] = 20;
        settings.rouCheck[1] = true;
        Check(LegacySwitchesApply(settings), "merit value applies");
        Check(ByteAt(image, 0x44D52F) == 20, "merit bonus writes the push immediate");
        Check(ByteAt(image, 0x44D52E) == 0x6A, "merit bonus keeps the push opcode intact");
        LegacySwitchesRestore();
        Check(image == baseline, "restore returns the merit byte");
    }

    // Idempotency and rollback.
    Settings settings;
    settings.optCheck[2] = true;
    settings.rouCheck[1] = true;
    settings.rouCheck[4] = true;
    settings.optEdit[1] = 80;
    // Measure the on->off transition, then inject a failure at three positions.
    Check(LegacySwitchesApply(settings), "enable before the rollback measurements");
    LegacySwitchesTestFailWrite(-1);
    Check(LegacySwitchesApply(Settings()), "disable before the rollback measurements");
    const int total = LegacySwitchesTestWriteCount();
    Check(total > 0, "the off transition performs writes");
    LegacySwitchesTestFailWrite(-1);
    for (int failAt : {0, total / 2, total - 1}) {
        Check(LegacySwitchesApply(settings), "enable before a failure case");
        const std::vector<BYTE> before = image;
        LegacySwitchesTestFailWrite(failAt);
        const bool applied = LegacySwitchesApply(Settings());
        LegacySwitchesTestFailWrite(-1);
        Check(!applied && image == before, "write failure rolls every switch back");
    }
    Check(LegacySwitchesApply(Settings()), "disable before the idempotency check");
    LegacySwitchesTestFailWrite(-1);
    Check(LegacySwitchesApply(settings), "enable before the idempotency check");
    const int writes = LegacySwitchesTestWriteCount();
    Check(writes > 0, "enabling switches performs writes");
    LegacySwitchesTestFailWrite(-1);
    Check(LegacySwitchesApply(settings), "repeated apply succeeds");
    Check(LegacySwitchesTestWriteCount() == 0, "repeated apply performs no writes");

    LegacySwitchesRestore();
    Check(image == baseline, "switch restore returns every byte to the baseline");

    wprintf(L"failures=%d\n", failures);
    return failures ? 1 : 0;
}
