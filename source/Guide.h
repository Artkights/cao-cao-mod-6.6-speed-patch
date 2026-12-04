#pragma once

#include "Patch.h"
#include <cstddef>
#include <string>
#include <vector>

// The guide owns its modeless window and reads the current game's scripts.
// Valid loaded runtime names take priority; physical tables fill missing IDs.
bool OpenGuide(HWND owner, const wchar_t* gameRoot);
void CloseGuide();
bool IsGuideWindow(HWND window);
bool HandleGuideMessage(MSG* message);

// Enables only the independently audited 6.5/Protected220 conditional reader.
void ConfigureGuideConditionalExtension(bool enabled) noexcept;

// Called by the EXE CreateFileA import hook.  The guide keeps only the last
// successfully shaped RS/R_XX.eex or RS/S_XX.eex name; it never changes what
// the game opens.
void ObserveGuideScenarioPathA(const char* path);
bool GetObservedGuideScenario(std::wstring& name);

// Used by the native regression harness; the shipped DLL does not call this
// entry point from its game hooks.
bool BuildGuideTextForTest(const wchar_t* scenarioPath, const wchar_t* gameRoot, std::wstring& text);
bool ResolveGuideScenarioForTest(const wchar_t* scenarioPath, const wchar_t* gameRoot,
    std::wstring& battlefieldPath);
bool ListGuideScenarioJumpsForTest(const wchar_t* scenarioPath, std::vector<std::wstring>& targets);
bool FormatGuideScenarioJumpForTest(int rawValue, std::wstring& target);
bool EnumerateGuideScenariosForTest(const wchar_t* gameRoot, std::vector<std::wstring>& names);
bool SelectObservedGuideScenarioForTest(const wchar_t* gameRoot, std::wstring& selectedName,
    std::wstring& battlefieldPath);
bool FormatGuideStateSummaryForTest(unsigned attributeMask, int change, int abnormalMask,
    int hpLoss, int mpLoss, std::wstring& text);

// Pure in-memory helpers for the author-authored guide document and the
// generated all-battlefield export.  The production guide keeps file I/O and
// window state outside these helpers so the regression test can exercise the
// document format without a game installation or a modeless window.
struct GuideAuthorSectionTest {
    int number = -1;
    std::wstring text;
};

bool ParseGuideAuthorTextForTest(const wchar_t* source,
    std::vector<GuideAuthorSectionTest>& sections);
bool SelectGuideAuthorTextForTest(const wchar_t* source, int battlefieldNumber,
    std::wstring& text);

struct GuideExportSectionTest {
    int number = -1;
    std::wstring body;
};

bool BuildGuideExportTextForTest(const std::vector<GuideExportSectionTest>& sections,
    std::wstring& text);

bool BuildGuideDisplayTextForTest(const wchar_t* scenarioPath, const wchar_t* gameRoot,
    std::wstring& text, bool& authored);
bool ExportGuideBookForTest(const wchar_t* root, size_t& success,
    std::vector<int>& skipped, std::wstring& error);
bool DecodeGuideDocumentForTest(const std::vector<unsigned char>& bytes, std::wstring& text);

struct GuideTestStats {
    size_t commands = 0;
    size_t ambushCommands = 0;
    size_t aiCommands = 0;
    size_t conditionedAmbushCommands = 0;
    size_t matchedAmbushCommands = 0;
    size_t conditionedAiCommands = 0;
    size_t matchedAiCommands = 0;
    size_t changingAiCommands = 0;
    size_t dialogEntries = 0;
    size_t duelEntries = 0;
    size_t storyEntries = 0;
    size_t statusEntries = 0;
    size_t itemEntries = 0;
    size_t ambushEntries = 0;
    size_t aiEntries = 0;
    size_t stateEntries = 0;
    size_t rewardEntries = 0;
    size_t ambushConditions[124] = {};
    size_t aiConditions[124] = {};
};

bool BuildGuideStatsForTest(const wchar_t* scenarioPath, const wchar_t* gameRoot, GuideTestStats& stats);


// Synthetic EEX regression entry point: exercises the shared parser and full guide
// analysis without depending on a particular game's Data.e5 name table.
bool BuildGuideScriptTextForTest(const std::vector<unsigned char>& bytes,
    const std::vector<std::wstring>& people, std::wstring& text, std::wstring& diagnostics);

#ifdef XA66_TEST
struct BattleResourceSnapshot;
bool CaptureGuideResourcesForTest(const wchar_t* root, BattleResourceSnapshot& snapshot);
bool BuildGuideRStoryTextForTest(const std::vector<unsigned char>& bytes,
    const std::vector<std::wstring>& people, const std::vector<std::wstring>& items,
    std::wstring& text, std::wstring& diagnostics,
    const std::vector<int>* itemKinds = nullptr);
#endif
