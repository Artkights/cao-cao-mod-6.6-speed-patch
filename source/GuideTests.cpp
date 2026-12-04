#include "Guide.h"
#include "ScenarioScript.h"
#include "BattleRuntime.h"
#include "GuideAiFixtures.h"
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <thread>
#include <stdio.h>
#include <string>

Settings gSettings;
HMODULE gInstance = nullptr;
uintptr_t gGameBase = 0;
HWND gMainWindow = nullptr;
HWND gDialog = nullptr;

bool EndsWithInsensitive(const std::wstring& value, const wchar_t* suffix) {
    const size_t length = wcslen(suffix);
    return value.size() >= length && !_wcsicmp(value.c_str() + value.size() - length, suffix);
}

bool ValidateStateFormatting() {
    std::wstring text;
    if (!FormatGuideStateSummaryForTest(0x03, 2, -1, 0, 0, text) || text != L"攻防上升") return false;
    if (!FormatGuideStateSummaryForTest(0x1F, 2, 0x80 | 2 | 4 | 8 | 16, 0, 0, text) ||
        text != L"全能力上升并解除异常") return false;
    if (!FormatGuideStateSummaryForTest(0x01, 2, 0x80 | 2 | 16, 0, 0, text) ||
        text != L"攻击上升并解除麻痹和中毒") return false;
    if (!FormatGuideStateSummaryForTest(0x02, 0, 2 | 8, 0, 0, text) ||
        text != L"防御下降并陷入麻痹和混乱") return false;
    if (!FormatGuideScenarioJumpForTest(0, text) || text != L"S_00.eex") return false;
    if (!FormatGuideScenarioJumpForTest(1, text) || text != L"R_01.eex") return false;
    if (!FormatGuideScenarioJumpForTest(2, text) || text != L"S_01.eex") return false;
    if (!FormatGuideScenarioJumpForTest(19, text) || text != L"R_10.eex") return false;
    return true;
}

void ScriptWord(std::vector<unsigned char>& bytes, unsigned value) {
    bytes.push_back(static_cast<unsigned char>(value));
    bytes.push_back(static_cast<unsigned char>(value >> 8));
}

void ScriptDword(std::vector<unsigned char>& bytes, int32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8)
        bytes.push_back(static_cast<unsigned char>(static_cast<uint32_t>(value) >> shift));
}

void ScriptAbility(std::vector<unsigned char>& bytes, int person, int attribute,
    int operation, int32_t amount) {
    ScriptWord(bytes, 0x38);
    for (int value : {person, attribute, operation}) { ScriptWord(bytes, 0); ScriptWord(bytes, value); }
    ScriptWord(bytes, 0); ScriptDword(bytes, amount);
}

std::vector<unsigned char> ScriptEex(const std::vector<unsigned char>& actions,
    const std::vector<unsigned char>& conditions = {}) {
    std::vector<unsigned char> section = conditions;
    ScriptWord(section, 0);
    ScriptWord(section, static_cast<unsigned>(actions.size()));
    section.insert(section.end(), actions.begin(), actions.end());
    std::vector<unsigned char> bytes = {'E', 'E', 'X', 0, 0, 0, 0, 0, 0, 0};
    ScriptDword(bytes, 14);
    ScriptWord(bytes, 1);
    ScriptWord(bytes, static_cast<unsigned>(section.size()));
    bytes.insert(bytes.end(), section.begin(), section.end());
    return bytes;
}

bool ValidateAbilityCommands() {
    std::vector<unsigned char> actions;
    ScriptAbility(actions, 0, 0, 1, 50);
    ScriptAbility(actions, 1, 2, 2, 800);
    ScriptAbility(actions, 2, 7, 1, 300);
    ScriptAbility(actions, 3, 8, 2, 20);
    ScriptAbility(actions, 0, 0, 0, 0);
    ScriptAbility(actions, 0, 15, 1, 50);
    ScriptAbility(actions, 0, 0, 3, 50);
    ScriptAbility(actions, 123, 17, 4, 50);
    std::wstring text, diagnostics;
    if (!BuildGuideScriptTextForTest(ScriptEex(actions), {L"曹操", L"吕布", L"张飞", L"诸葛亮"},
        text, diagnostics)) return false;
    for (const wchar_t* expected : {L"曹操攻击提升 50 点", L"吕布精神下降 800 点",
        L"张飞当前HP提升 300 点", L"诸葛亮当前MP下降 20 点", L"曹操攻击设为 0 点",
        L"武将 123能力码 17 操作码 4 变化 50",
        L"曹操攻击操作码 3 变化 50"})
        if (text.find(expected) == std::wstring::npos) return false;
    if (text.find(L"能力码 15") != std::wstring::npos || text.find(L"头像") != std::wstring::npos) return false;
    if (text.find(L"当前 HP") != std::wstring::npos || text.find(L"当前 MP") != std::wstring::npos ||
        diagnostics.find(L"person-name-missing: id=123") == std::wstring::npos ||
        diagnostics.find(L"section=0 offset=") == std::wstring::npos) return false;
    std::vector<unsigned char> conditions;
    ScriptWord(conditions, 0x36);
    ScriptWord(conditions, 0); ScriptWord(conditions, 2);
    ScriptWord(conditions, 0); ScriptWord(conditions, 7);
    ScriptWord(conditions, 0); ScriptDword(conditions, 500);
    ScriptWord(conditions, 0); ScriptWord(conditions, 0);
    ScriptWord(conditions, 3); // structurally valid but unknown condition
    if (!BuildGuideScriptTextForTest(ScriptEex(actions, conditions), {L"曹操", L"吕布", L"张飞", L"诸葛亮"},
        text, diagnostics) || text.find(L"张飞当前HP") == std::wstring::npos ||
        text.find(L"不低于 500") == std::wstring::npos) {
        return false;
    }
    // A malformed section is skipped without discarding a later valid section.
    auto malformed = ScriptEex(actions);
    std::vector<unsigned char> truncated;
    ScriptAbility(truncated, 0, 0, 1, 50);
    truncated.resize(truncated.size() - 2);
    malformed = ScriptEex(truncated);
    const auto valid = ScriptEex(actions);
    malformed[14] = 2;
    malformed.insert(malformed.end(), valid.begin() + 16, valid.end());
    const bool malformedOkay = BuildGuideScriptTextForTest(malformed, {L"曹操"}, text, diagnostics) &&
        text.find(L"曹操攻击提升 50 点") != std::wstring::npos &&
        diagnostics.find(L"malformed-section") != std::wstring::npos;
    return malformedOkay;
}

void ScriptConditional(std::vector<unsigned char>& bytes, int branch,
    const char* expression) {
    ScriptWord(bytes, 0x7B);
    ScriptWord(bytes, 0);
    ScriptDword(bytes, branch);
    ScriptWord(bytes, 0);
    for (const char* cursor = expression; *cursor; ++cursor)
        bytes.push_back(static_cast<unsigned char>(*cursor));
    bytes.push_back(0);
}

bool ValidateConditionalExtension() {
    std::vector<unsigned char> condition;
    ScriptConditional(condition, 2, "0,1");
    std::vector<unsigned char> action;
    ScriptAbility(action, 0, 0, 1, 25);
    std::wstring text, diagnostics;
    ConfigureGuideConditionalExtension(true);
    const bool parsed = BuildGuideScriptTextForTest(ScriptEex(action, condition),
        {L"曹操"}, text, diagnostics);
    ConfigureGuideConditionalExtension(false);
    if (!parsed || text.find(L"曹操已加入我军") == std::wstring::npos ||
        text.find(L"曹操攻击提升 25 点") == std::wstring::npos) return false;
    if (!BuildGuideScriptTextForTest(ScriptEex(action, condition), {L"曹操"}, text, diagnostics) ||
        text.find(L"尚未解析的扩展条件（0x7B）") == std::wstring::npos ||
        text.find(L"曹操攻击提升 25 点") == std::wstring::npos ||
        diagnostics.find(L"condition-unresolved: id=123") == std::wstring::npos) return false;
    ConfigureGuideConditionalExtension(true);
    const int branches[] = {1, 3, 4, 5};
    const char* expressions[] = {"0,1,0", "0,0,2", "1", "0,0,3,1"};
    const wchar_t* expected[] = {L"总数不少于 1", L"地形编号为 2", L"天气编号为 1", L"曹操处于混乱状态"};
    bool okay = true;
    for (size_t i = 0; i < _countof(branches); ++i) {
        condition.clear();
        ScriptConditional(condition, branches[i], expressions[i]);
        okay = BuildGuideScriptTextForTest(ScriptEex(action, condition), {L"曹操"}, text, diagnostics) &&
            text.find(expected[i]) != std::wstring::npos && okay;
    }
    condition.clear();
    ScriptConditional(condition, 5, "0,0,99,1");
    okay = BuildGuideScriptTextForTest(ScriptEex(action, condition), {L"曹操"}, text, diagnostics) &&
        text.find(L"尚未解析的扩展条件（0x7B）") != std::wstring::npos &&
        text.find(L"曹操攻击提升 25 点") != std::wstring::npos && okay;
    ConfigureGuideConditionalExtension(false);
    return okay;
}

bool ValidateGuideResourceReadiness() {
    wchar_t temporary[MAX_PATH] = {};
    if (!GetTempPathW(MAX_PATH, temporary)) return false;
    const auto root = std::filesystem::path(temporary) / (L"GuideNames-" + std::to_wstring(GetCurrentProcessId()));
    std::filesystem::create_directories(root);
    std::vector<BYTE> data(396 + 1024 * 32 + 104 * 25, 0);
    const BYTE diskPerson[] = {0xB2,0xDC,0xB2,0xD9};
    const BYTE diskItem[] = {0xCC,0xFA,0xBD,0xA3};
    // 陆逊: valid CP936 bytes that also happen to form valid UTF-8; the name
    // table must decode Data.e5 as GBK instead of the general text heuristic.
    const BYTE gbkUtf8CollisionPerson[] = {0xC2,0xBD,0xD1,0xB7};
    for (size_t i = 0; i < 1024; ++i) memcpy(data.data() + 396 + i * 32, diskPerson, sizeof(diskPerson));
    memcpy(data.data() + 396 + 81 * 32, gbkUtf8CollisionPerson, sizeof(gbkUtf8CollisionPerson));
    for (size_t i = 0; i < 104; ++i) memcpy(data.data() + 33164 + i * 25, diskItem, sizeof(diskItem));
    FILE* file = nullptr;
    const auto dataPath = root / L"Data.e5";
    if (_wfopen_s(&file, dataPath.c_str(), L"wb")) return false;
    const bool written = fwrite(data.data(), 1, data.size(), file) == data.size();
    fclose(file);
    if (!written) return false;
    std::vector<BYTE> people(1024 * 0x48), items(255 * 25);
    for (unsigned i = 0; i < 1024; ++i) {
        const uint16_t tag = static_cast<uint16_t>(0x1000 + i);
        memcpy(people.data() + i * 0x48, &tag, sizeof(tag));
    }
    const BYTE runtimePerson[] = {0xCF,0xC4,0xBA,0xEE,0x90,0xAA}; // 夏侯惇 (CP936)
    const BYTE runtimeItem[] = {0xB6,0xCC,0xBD,0xA3};
    memcpy(people.data() + 8, runtimePerson, sizeof(runtimePerson));
    memcpy(items.data(), runtimeItem, sizeof(runtimeItem));
    uintptr_t personPointer = 0;
    ConfigureBattleResourceLayoutForTest(reinterpret_cast<uintptr_t>(&personPointer), reinterpret_cast<uintptr_t>(items.data()));
    const ULONGLONG started = GetTickCount64();
    std::thread publish([&]() {
        Sleep(150);
        InterlockedExchangePointer(reinterpret_cast<void* volatile*>(&personPointer), people.data());
    });
    BattleResourceSnapshot snapshot;
    const bool captured = CaptureGuideResourcesForTest(root.c_str(), snapshot);
    publish.join();
    const ULONGLONG elapsed = GetTickCount64() - started;
    const bool okay = captured && elapsed >= 450 && elapsed < 5000 &&
        snapshot.peopleReady && snapshot.itemsReady && snapshot.people[0] != L"曹操" &&
        snapshot.people[1] == L"曹操" && snapshot.people[81] == L"陆逊" &&
        snapshot.items[0] == L"短剑" && snapshot.items[1] == L"铁剑" &&
        snapshot.peopleOrigin == BattleResourceOrigin::RuntimeWithDiskFallback &&
        snapshot.itemOrigin == BattleResourceOrigin::RuntimeWithDiskFallback && IsBattleResourceSnapshotCurrent(snapshot);
    ResetBattleRuntime();
    std::filesystem::remove_all(root);
    return okay;
}

bool ValidateRWithoutBattlefield() {
    wchar_t temporary[MAX_PATH] = {}, unique[MAX_PATH] = {};
    if (!GetTempPathW(MAX_PATH, temporary) || !GetTempFileNameW(temporary, L"g32", 0, unique)) return false;
    DeleteFileW(unique);
    const std::wstring root = unique;
    const std::wstring rs = root + L"\\RS";
    if (!CreateDirectoryW(root.c_str(), nullptr) || !CreateDirectoryW(rs.c_str(), nullptr)) return false;
    std::vector<unsigned char> actions;
    ScriptAbility(actions, 123, 7, 1, 300);
    for (int person : {7, 7, 9, 11, 12}) {
        ScriptWord(actions, 0x3B);
        ScriptWord(actions, person == 12 ? 0x7F : 0x02); ScriptWord(actions, person);
        ScriptWord(actions, 0x0E); ScriptWord(actions, person == 11 ? 1 : 0);
        ScriptWord(actions, 0x3E); ScriptWord(actions, 0);
    }
    const auto bytes = ScriptEex(actions);
    const std::wstring path = rs + L"\\R_00.eex";
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD written = 0;
    const bool wrote = file != INVALID_HANDLE_VALUE &&
        WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) && written == bytes.size();
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    std::wstring text;
    std::vector<int> joins;
    std::wstring diagnostics;
    const bool okay = wrote && BuildGuideTextForTest(path.c_str(), root.c_str(), text) &&
        text.find(L"武将 7加入我军") != std::wstring::npos &&
        ExtractScenarioJoinCandidates(path, joins, diagnostics) && joins == std::vector<int>({7, 9});
    DeleteFileW(path.c_str());
    for (const wchar_t* generation : {L"64", L"65", L"66"}) {
        const std::wstring privateRoot = root + L"\\patch\\xiaoan" + generation;
        DeleteFileW((privateRoot + L"\\diagnostics\\guide.log").c_str());
        RemoveDirectoryW((privateRoot + L"\\diagnostics").c_str());
        RemoveDirectoryW(privateRoot.c_str());
    }
    RemoveDirectoryW((root + L"\\patch").c_str());
    RemoveDirectoryW(rs.c_str());
    RemoveDirectoryW(root.c_str());
    return okay;
}

bool ValidateAuthorGuideFormatting() {
    // The parser accepts both the compact heading requested for authored files
    // and the spaced heading used by the generated guide, then normalizes all
    // line endings for the returned body.
    const wchar_t authored[] =
        L"第01关简易攻略\n"
        L"第一关作者攻略。\n"
        L"第 00 关简易攻略\r\n"
        L"零关作者攻略。";
    std::vector<GuideAuthorSectionTest> sections;
    if (!ParseGuideAuthorTextForTest(authored, sections) || sections.size() != 2) return false;
    if (sections[0].number != 0 || sections[0].text != L"零关作者攻略。") return false;
    if (sections[1].number != 1 || sections[1].text != L"第一关作者攻略。") return false;

    std::wstring selected;
    if (!SelectGuideAuthorTextForTest(authored, 1, selected) ||
        selected != L"第一关作者攻略。") return false;

    // A matching authored section wins over generated content.  A missing
    // section reports a miss so the caller can retain its generated fallback.
    const std::wstring generated = L"自动生成攻略。";
    std::wstring displayed = generated;
    if (SelectGuideAuthorTextForTest(authored, 0, selected)) displayed = selected;
    if (displayed != L"零关作者攻略。") return false;
    displayed = generated;
    selected.clear();
    if (SelectGuideAuthorTextForTest(authored, 2, selected)) displayed = selected;
    if (displayed != generated || !selected.empty()) return false;

    // Empty or whitespace-only sections behave like an absent authored guide.
    // The helpers clear prior output on misses to prevent stale author text
    // from remaining visible after a reload or a change of battlefield.
    selected = L"stale";
    if (SelectGuideAuthorTextForTest(L"", 0, selected) || !selected.empty()) return false;
    selected = L"stale";
    if (SelectGuideAuthorTextForTest(L"第00关简易攻略\r\n \t\r\n", 0, selected) ||
        !selected.empty()) return false;
    sections.push_back({99, L"stale"});
    if (!ParseGuideAuthorTextForTest(L"", sections) || !sections.empty()) return false;

    const wchar_t duplicate[] =
        L"第03关简易攻略\r\n旧攻略\r\n"
        L"第 03 关简易攻略\r\n最后修订的攻略";
    if (!SelectGuideAuthorTextForTest(duplicate, 3, selected) ||
        selected != L"最后修订的攻略") return false;
    const wchar_t duplicateEmpty[] =
        L"第03关简易攻略\r\n旧攻略\r\n"
        L"第03关简易攻略\r\n\t ";
    selected = L"stale";
    if (SelectGuideAuthorTextForTest(duplicateEmpty, 3, selected) || !selected.empty()) return false;

    // Only a complete heading line starts a section.  Incidental references to
    // the title in an author's prose remain part of that author's text.
    const wchar_t prose[] =
        L"文件说明：第04关简易攻略不应成为分隔标记。\n"
        L"第04关简易攻略\n"
        L"请阅读第05关简易攻略作为参考。\n"
        L"第05关简易攻略附注\n"
        L"第05关简易攻略\n"
        L"第五关正文";
    if (!ParseGuideAuthorTextForTest(prose, sections) || sections.size() != 2 ||
        sections[0].number != 4 || sections[1].number != 5) return false;
    if (sections[0].text != L"请阅读第05关简易攻略作为参考。\r\n第05关简易攻略附注")
        return false;

    const wchar_t boundaries[] =
        L"第-1关简易攻略\n无效负编号\n"
        L"第1000关简易攻略\n无效超界编号\n"
        L"第000关简易攻略\n零号正文\n"
        L"第999关简易攻略\n最大编号正文";
    if (!ParseGuideAuthorTextForTest(boundaries, sections) || sections.size() != 2 ||
        sections[0].number != 0 || sections[0].text != L"零号正文" ||
        sections[1].number != 999 || sections[1].text != L"最大编号正文") return false;
    selected = L"stale";
    if (SelectGuideAuthorTextForTest(boundaries, -1, selected) || !selected.empty()) return false;
    selected = L"stale";
    if (SelectGuideAuthorTextForTest(boundaries, 1000, selected) || !selected.empty()) return false;

    const wchar_t layout[] =
        L"第10关简易攻略\n"
        L"\n"
        L"一、准备\r"
        L"\t先补给。\r\n"
        L"\r\n"
        L"二、进军\n"
        L"第11关简易攻略\n下一关正文";
    if (!SelectGuideAuthorTextForTest(layout, 10, selected) ||
        selected != L"\r\n一、准备\r\n\t先补给。\r\n\r\n二、进军") return false;

    // Export is sorted by battlefield number, de-duplicates repeated numbers
    // using the last supplied body, and removes trailing CRLF from each body.
    const std::vector<GuideExportSectionTest> exportSections = {
        {2, L"旧的二关内容。"},
        {0, L"零关自动攻略。"},
        {2, L"最终的二关内容。\r\n\r\n"}
    };
    std::wstring exported;
    if (!BuildGuideExportTextForTest(exportSections, exported)) return false;
    const std::wstring expected =
        L"第 00 关简易攻略\r\n"
        L"零关自动攻略。\r\n\r\n"
        L"第 02 关简易攻略\r\n"
        L"最终的二关内容。";
    if (exported != expected) return false;
    if (!BuildGuideExportTextForTest({{999, L"最大编号正文"}}, exported) ||
        exported != L"第 999 关简易攻略\r\n最大编号正文") return false;
    exported = L"stale";
    if (BuildGuideExportTextForTest({}, exported) || !exported.empty()) return false;
    exported = L"stale";
    if (BuildGuideExportTextForTest({{-1, L"无效编号"}}, exported) || !exported.empty()) return false;
    exported = L"stale";
    if (BuildGuideExportTextForTest({{1000, L"无效编号"}}, exported) || !exported.empty()) return false;
    return true;
}

size_t CountScenarioFiles(const std::wstring& root, const wchar_t* pattern) {
    WIN32_FIND_DATAW data = {};
    HANDLE find = FindFirstFileW((root + L"\\RS\\" + pattern).c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) return 0;
    size_t count = 0;
    do {
        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const wchar_t* name = data.cFileName;
        if ((name[0] != L'R' && name[0] != L'S') || name[1] != L'_') continue;
        wchar_t* end = nullptr;
        const long number = wcstol(name + 2, &end, 10);
        if (end != name + 2 && number >= 0 && number <= 999 && !_wcsicmp(end, L".eex")) ++count;
    } while (FindNextFileW(find, &data));
    FindClose(find);
    return count;
}

bool ValidateScenarioSelection(const std::wstring& root) {
    std::vector<std::wstring> names;
    const size_t expected = CountScenarioFiles(root, L"R_*.eex") + CountScenarioFiles(root, L"S_*.eex");
    if (!expected || !EnumerateGuideScenariosForTest(root.c_str(), names) || names.size() != expected) return false;
    if (std::find_if(names.begin(), names.end(), [](const std::wstring& name) {
        return !_wcsicmp(name.c_str(), L"R_10.eex");
    }) == names.end()) return false;
    if (std::find_if(names.begin(), names.end(), [](const std::wstring& name) {
        return !_wcsicmp(name.c_str(), L"S_10.eex");
    }) == names.end()) return false;
    ObserveGuideScenarioPathA("RS\\R_10.eex");
    std::wstring selected;
    std::wstring target;
    if (!SelectObservedGuideScenarioForTest(root.c_str(), selected, target) ||
        _wcsicmp(selected.c_str(), L"R_10.eex") || !EndsWithInsensitive(target, L"\\RS\\S_10.eex"))
        return false;
    ObserveGuideScenarioPathA("RS\\S_10.eex");
    if (!SelectObservedGuideScenarioForTest(root.c_str(), selected, target) ||
        _wcsicmp(selected.c_str(), L"S_10.eex") || !EndsWithInsensitive(target, L"\\RS\\S_10.eex"))
        return false;
    return true;
}

bool ValidatePlayerText(const std::wstring& value) {
    static const wchar_t* forbidden[] = {
        L"来源", L"未确认", L"未完全解析", L"命令编号", L"偏移", L"[loose@",
        L".eex", L"满足战场条件", L"改变行动策略", L"原始人物", L"原始物品", L"建议攻略"
    };
    if (value.find(L"简易攻略") == std::wstring::npos) return false;
    if (value.find(L"\r\n\r\n") != std::wstring::npos) return false;
    for (const wchar_t* word : forbidden) if (value.find(word) != std::wstring::npos) return false;
    return true;
}

size_t CountOccurrences(const std::wstring& value, const std::wstring& needle) {
    if (needle.empty()) return 0;
    size_t count = 0;
    for (size_t at = 0; (at = value.find(needle, at)) != std::wstring::npos; at += needle.size()) ++count;
    return count;
}

bool ValidateShanZeiS00(const std::wstring& value, const GuideTestStats& stats) {
    static const wchar_t* required[] = {
        L"第 00 关简易攻略",
        L"二、对话： 刘备-裴元绍（裴元绍当前HP低于 100；获得精壮果）",
        L"第 13 回合：6 支隐藏敌军在（1，6）至（2，8）范围出现",
        L"战斗开始时，由脚本变量 2100 指定的部队可由玩家控制",
        L"我方部队进入（0，6）至（6，10）区域且第 8 回合前",
        L"我方部队进入（8，8）至（13，13）区域且第 13 回合前",
        L"战利品：20000 金钱",
        L"刘备当前HP低于 80后：刘备全能力上升并解除异常",
        L"关羽当前HP低于 80后：关羽全能力上升并解除异常",
        L"张飞当前HP低于 80后：张飞全能力上升并解除异常",
        L"变量1000+2且第 1 回合开始：赵云解除异常",
        L"触发刘备对话且第 1 回合开始：刘备全能力和移动力恢复正常",
        L"第 1 回合开始：张飞全能力和移动力上升"
    };
    static const wchar_t* forbidden[] = {
        L"触发关羽的对话后", L"触发邓茂的对话后", L"触发刘备的对话后",
        L"触发张飞的对话后", L"触发程远志的对话后", L"触发裴元绍的对话后",
        L"触发对话。", L"满足其他事件条件后", L"本关暂无可整理的攻略信息"
    };
    if (!ValidatePlayerText(value)) return false;
    for (const wchar_t* text : required) if (value.find(text) == std::wstring::npos) return false;
    if (!GuideAiFixtures::LineHas(value, L"我方部队到达（9，17）", L"获得时空遗枝") ||
        !GuideAiFixtures::LineHas(value, L"关羽撤退", L"失去 500 金钱") ||
        !GuideAiFixtures::LineHas(value, L"邓茂撤退", L"获得时空遗枝")) return false;
    for (const wchar_t* text : forbidden) if (value.find(text) != std::wstring::npos) return false;
    if (GuideAiFixtures::HasExclusiveConditionJoin(value)) return false;
    return stats.commands == 815 && stats.dialogEntries == 1 && stats.statusEntries > 0 &&
        stats.itemEntries > 0;
}

bool ValidateShanZeiS85(const std::wstring& value, const GuideTestStats& stats) {
    static const wchar_t* required[] = {
        L"第 85 关简易攻略",
        L"二、对话： 刘备-裴元绍（裴元绍当前HP低于 200；获得功勋书）",
        L"三、单挑： 关羽-程远志（程远志当前HP低于 200；程远志死亡；关羽防御提升 20 点）",
        L"第 16 回合：9 支隐藏敌军在（0，6）至（2，8）范围出现",
        L"我方部队进入（0，6）至（6，10）区域且第 16 回合前",
        L"（5，3）至（15，10）区域内的敌军攻防下降",
        L"（1，2）至（2，3）区域内的敌军防御上升",
        L"（5，3）至（19，11）区域内的敌军防御上升",
        L"（6，8）至（8，10）区域内的敌军攻击上升",
        L"刘备当前HP低于 80后：刘备全能力上升并解除异常",
        L"关羽当前HP低于 80后：关羽全能力上升并解除异常",
        L"第 1 回合：刘备攻击上升；张飞攻击上升；关羽攻击上升",
        L"第 1 回合开始：姜维当前MP提升 75 点；姜维当前HP提升 200 点",
        L"触发关羽-程远志的单挑后：程远志死亡",
        L"触发程远志-关羽的对话后：关羽防御提升 20 点",
        L"战利品：30000 金钱"
    };
    if (!ValidatePlayerText(value) || value.find(L"本关暂无可整理的攻略信息") != std::wstring::npos)
        return false;
    for (const wchar_t* text : required) if (value.find(text) == std::wstring::npos) return false;
    if (!GuideAiFixtures::LineHas(value, L"我方部队到达（1，2）", L"获得功勋书") ||
        !GuideAiFixtures::LineHas(value, L"触发刘备-裴元绍的对话", L"获得功勋书") ||
        !GuideAiFixtures::LineHas(value, L"关羽撤退", L"失去 500 金钱") ||
        !GuideAiFixtures::LineHas(value, L"邓茂撤退", L"获得功勋书")) return false;
    if (value.find(L"击退姜维时，姜维触发对话") != std::wstring::npos ||
        value.find(L"击退姜维后，姜维死亡") != std::wstring::npos ||
        value.find(L"第 3 回合时，程远志触发对话。") != std::wstring::npos ||
        value.find(L"触发关羽的对话后") != std::wstring::npos ||
        value.find(L"触发张飞的对话后") != std::wstring::npos ||
        value.find(L"触发刘备的对话后") != std::wstring::npos ||
        value.find(L"触发邓茂的对话后") != std::wstring::npos ||
        value.find(L"触发程远志的对话后") != std::wstring::npos ||
        value.find(L"触发裴元绍的对话后") != std::wstring::npos ||
        GuideAiFixtures::Has(GuideAiFixtures::Dialogues(value), L"相邻") ||
        GuideAiFixtures::LineHas(GuideAiFixtures::Dialogues(value),
            L"我方部队进入（0，6）至（6，10）区域", L"触发对话") ||
        GuideAiFixtures::LineHas(GuideAiFixtures::Dialogues(value),
            L"我方部队进入（8，8）至（13，13）区域", L"触发对话")) return false;
    if (value.find(L"第 16 回合前，区域内的敌军") != std::wstring::npos) return false;
    // Each script branch retains its condition; dialogue and AI now both show
    // these outcomes, so a whole-document occurrence count is not meaningful.
    // This regression uses the National Day ShanZei fixture: both source 3F
    // conditions are [16, 1]. The earlier ShanZei fixture instead uses [17, 1].
    if (!GuideAiFixtures::LineHas(GuideAiFixtures::Ai(value),
        L"我方部队进入（0，6）至（6，10）区域", L"第 16 回合前")) return false;
    if (!GuideAiFixtures::LineHas(GuideAiFixtures::Ai(value),
        L"我方部队进入（8，8）至（13，13）区域", L"第 16 回合前")) return false;
    if (GuideAiFixtures::HasExclusiveConditionJoin(value)) return false;
    return stats.commands > 0 && stats.dialogEntries == 1 && stats.duelEntries > 0 &&
        stats.statusEntries > 0 && stats.itemEntries > 0;
}

bool ValidateStandard65(const std::wstring& value, const GuideTestStats& stats, bool finalStage) {
    if (!ValidatePlayerText(value) || stats.commands == 0 || stats.statusEntries == 0)
        return false;
    static const wchar_t* first[] = {
        L"第 00 关简易攻略",
        L"二、对话： 曹操-张宝",
        L"张宝死亡且张梁死亡且触发曹操与刘备对话未发生后：曹操撤退",
        L"战利品：200 金钱",
        L"张宝死亡后：获得恢复用麦、太平清领道",
        L"张梁死亡后：获得恢复用麦"
    };
    static const wchar_t* last[] = {
        L"第 58 关简易攻略",
        L"（2，12）至（39，39）区域内的敌军数量等于0且我军阶段开始：",
        L"诸葛亮全能力上升；诸葛亮兵种改为 79",
        L"战斗开始时，187 支隐藏敌军在（2，2）至（37，37）范围出现",
        L"变量1+2且触发对话后：吕布解除异常；诸葛亮解除异常"
    };
    if (finalStage) {
        for (const wchar_t* item : last) if (value.find(item) == std::wstring::npos) return false;
        const auto ai = GuideAiFixtures::Ai(value);
        if (!GuideAiFixtures::LineHas(ai, L"（0，0）", L"主动出击") ||
            !GuideAiFixtures::LineHas(ai, L"（39，39）", L"主动出击") ||
            GuideAiFixtures::Has(GuideAiFixtures::Dialogues(value), L"魔王触发对话") ||
            !GuideAiFixtures::LineHas(ai, L"诸葛亮全能力上升", L"我军阶段开始") ||
            GuideAiFixtures::HasExclusiveConditionJoin(value)) return false;
        return stats.commands == 477 && stats.dialogEntries == 0 && stats.statusEntries > 0 &&
            stats.itemEntries == 0;
    }
    for (const wchar_t* item : first) if (value.find(item) == std::wstring::npos) return false;
    if (!GuideAiFixtures::LineHas(value, L"我方部队到达（13，12）", L"获得恢复用豆")) return false;
    if (value.find(L"触发张宝的对话后") != std::wstring::npos ||
        value.find(L"触发张梁的对话后") != std::wstring::npos) return false;
    const auto ai = GuideAiFixtures::Ai(value);
    if (!GuideAiFixtures::LineHas(ai, L"（0，0）", L"主动出击") ||
        !GuideAiFixtures::LineHas(ai, L"（19，19）", L"主动出击") ||
        GuideAiFixtures::HasExclusiveConditionJoin(value)) return false;
    // AI now covers all camps, unconditional changes and direct control writes.
    // Their entry count is not the former count of changing deployed enemies.
    return stats.commands == 819 && stats.dialogEntries == 1 && stats.statusEntries > 0 &&
        stats.itemEntries > 0;
}

bool ValidateXiSui(const std::wstring& value, const GuideTestStats& stats, bool finalStage) {
    if (!ValidatePlayerText(value) || value.find(L"本关暂无可整理的攻略信息") != std::wstring::npos)
        return false;
    static const wchar_t* first[] = {
        L"第 01 关简易攻略",
        L"三、单挑： 拓跋骏-来护儿（",
        L"来护儿当前HP低于 100",
        L"第 2 回合：",
        L"壮汉1爆发下降、陷入麻痹和混乱和中毒并HP减少 40",
        L"刀兵1撤退",
        L"第 3 回合：6 支隐藏敌军在（8，1）至（11，2）范围出现",
        L"击退轻骑兵1且击退轻骑兵2且西凉骑1撤退后"
    };
    static const wchar_t* last[] = {
        L"第 61 关简易攻略",
        L"杜伏威-杨双（杜伏威爆发下降）",
        L"谢一-夏溪（谢一精神上升；夏溪攻击上升）",
        L"普罗-苗海潮（苗海潮防御下降、陷入麻痹并HP减少 200；获得将军印）",
        L"辅公祏撤退后：获得腾蛇越涧",
        L"战利品：将军印和5000 金钱",
        L"触发普罗-苗海潮的单挑后：获得将军印"
    };
    if (finalStage) {
        for (const wchar_t* item : last) if (value.find(item) == std::wstring::npos) return false;
        if (!GuideAiFixtures::LineHas(value, L"我方部队到达（7，27）", L"获得珍珠")) return false;
        if (value.find(L"触发辅公祏的对话后") != std::wstring::npos ||
            value.find(L"触发说书人的对话后") != std::wstring::npos ||
            GuideAiFixtures::HasExclusiveConditionJoin(value)) return false;
        // Person 2 has a CP936 name in the 6.4 fixture; the guide must use the
        // decoded name rather than the former "武将 2" ID fallback.
        return stats.commands == 1203 && stats.dialogEntries > 0 && stats.duelEntries > 0 &&
            stats.statusEntries > 0 && stats.itemEntries > 0 &&
            GuideAiFixtures::LineHas(GuideAiFixtures::Ai(value), L"（13，9）", L"主动出击") &&
            GuideAiFixtures::LineHas(GuideAiFixtures::Ai(value), L"（22，11）", L"主动出击");
    }
    for (const wchar_t* item : first) if (value.find(item) == std::wstring::npos) return false;
    if (!GuideAiFixtures::LineHas(GuideAiFixtures::Ai(value), L"第 2 回合",
        L"西凉骑1攻击下降")) return false;
    if (!GuideAiFixtures::LineHas(GuideAiFixtures::Ai(value), L"第 2 回合",
        L"壮汉1爆发下降")) return false;
    if (value.find(L"触发壮汉1的对话后") != std::wstring::npos ||
        GuideAiFixtures::HasExclusiveConditionJoin(value)) return false;
    // Assert intended policies, rather than comparing with the initial enemy
    // deployment (which cannot prove an event's previous policy).
    return stats.commands == 497 && stats.dialogEntries == 0 && stats.duelEntries > 0 &&
        stats.statusEntries > 0 && stats.itemEntries == 0 &&
        GuideAiFixtures::Has(GuideAiFixtures::Ai(value), L"主动出击") &&
        GuideAiFixtures::Has(GuideAiFixtures::Ai(value), L"攻击指定武将");
}

bool ValidateExclusiveConditionScan(const std::wstring& root) {
    std::vector<std::wstring> names;
    if (!EnumerateGuideScenariosForTest(root.c_str(), names) || names.empty()) return false;
    for (const std::wstring& name : names) {
        std::wstring text;
        const std::wstring path = root + L"\\RS\\" + name;
        if (!BuildGuideTextForTest(path.c_str(), root.c_str(), text)) {
            wprintf(L"FAIL build %ls\n", name.c_str());
            return false;
        }
        if (GuideAiFixtures::HasExclusiveConditionJoin(text)) {
            wprintf(L"FAIL exclusive condition join in %ls\n", name.c_str());
            return false;
        }
    }
    wprintf(L"PASS %zu scenarios without exclusive phase or exact-turn joins\n", names.size());
    return true;
}

bool ValidateXiSuiAuthorConditions(const std::wstring& root) {
    const auto build = [&](int number, std::wstring& text) {
        wchar_t name[32] = {};
        swprintf_s(name, L"\\RS\\S_%02d.eex", number);
        return BuildGuideTextForTest((root + name).c_str(), root.c_str(), text);
    };
    std::wstring text;
    if (!build(2, text) ||
        (!GuideAiFixtures::LineHas(text, L"雪貂白毛袄", L"完成本关") &&
         !GuideAiFixtures::LineHas(text, L"雪貂白毛袄", L"全灭敌军")) ||
        text.find(L"触发史祥-拓跋骏的对话后") != std::wstring::npos) return false;
    if (!build(5, text) ||
        !GuideAiFixtures::LineHas(text, L"1000 金钱", L"百姓") ||
        text.find(L"触发百姓1-百姓3的对话后") != std::wstring::npos) return false;
    if (!build(7, text) ||
        !GuideAiFixtures::LineHas(text, L"赤锋", L"全灭敌军")) return false;
    if (!build(9, text) ||
        !GuideAiFixtures::LineHas(text, L"将军印", L"等于1")) return false;
    if (!build(10, text) ||
        !GuideAiFixtures::LineHas(text, L"山后雪", L"杨西罗")) return false;
    const std::wstring rewards = GuideAiFixtures::Rewards(text);
    if (GuideAiFixtures::Occurrences(rewards, L"夜明盔") != 1 ||
        !GuideAiFixtures::LineHas(rewards, L"夜明盔", L" 或 ") ||
        !GuideAiFixtures::LineHas(rewards, L"夜明盔", L"第 2 回合") ||
        !GuideAiFixtures::LineHas(rewards, L"夜明盔", L"单挑后")) return false;
    if (!build(11, text) ||
        (!GuideAiFixtures::LineHas(text, L"将军印", L"完成本关") &&
         !GuideAiFixtures::LineHas(text, L"将军印", L"江洋"))) return false;
    if (!build(12, text) ||
        !GuideAiFixtures::LineHas(text, L"红锦百花袍", L"完成本关")) return false;
    if (!build(41, text) ||
        text.find(L"我军阶段开始且敌军阶段开始") != std::wstring::npos ||
        !GuideAiFixtures::LineHas(text, L"已进入敌军阶段", L"我军阶段开始") ||
        !GuideAiFixtures::LineHas(text, L"触发糜潇云与陈浮对话未发生", L"我军阶段开始") ||
        GuideAiFixtures::HasExclusiveConditionJoin(text)) return false;
    if (!build(1, text)) return false;
    const std::wstring story1 = GuideAiFixtures::Story(text);
    const std::wstring duels1 = GuideAiFixtures::Duels(text);
    if (!GuideAiFixtures::LineHas(story1, L"失去 200 金钱", L"谢谢惠顾") ||
        !GuideAiFixtures::Has(story1, L"抽奖：谢谢惠顾 50%") ||
        GuideAiFixtures::Has(story1, L"与奸商对话后（概率：抽奖）") ||
        !GuideAiFixtures::Has(story1, L"获得 100 金钱 20%") ||
        !GuideAiFixtures::Has(story1, L"获得文方便当 15%") ||
        !GuideAiFixtures::Has(story1, L"获得 400 金钱 10.5%") ||
        !GuideAiFixtures::Has(story1, L"获得HP果 4.5%") ||
        GuideAiFixtures::Has(story1, L"与拓跋骏对话后（概率：抽奖）") ||
        !GuideAiFixtures::LineHas(story1, L"拓跋骏携带断鳞双剑加入我军", L"光环：") ||
        GuideAiFixtures::Has(story1, L"拓跋骏携带方天对戟加入我军") ||
        !GuideAiFixtures::Has(story1, L"光环：【平凡世界】 10%") ||
        !GuideAiFixtures::Has(story1, L"【功勋宅急送】") ||
        !GuideAiFixtures::LineHas(duels1, L"拓跋骏-来护儿", L"触发拓跋骏与魏文通对话") ||
        GuideAiFixtures::Has(duels1, L"触发拓跋骏与来护儿单挑未发生") ||
        GuideAiFixtures::Has(story1, L"】]") ||
        GuideAiFixtures::Has(story1, L"；90% ")) return false;
    if (!build(2, text)) return false;
    const std::wstring rewards2 = GuideAiFixtures::Rewards(text);
    if (!GuideAiFixtures::LineHas(rewards2, L"我方部队到达（9，0）", L"获得文方便当") ||
        !GuideAiFixtures::LineHas(rewards2, L"我方部队到达（9，9）", L"获得文方便当") ||
        !GuideAiFixtures::LineHas(rewards2, L"我方部队到达（11，0）", L"获得文方便当") ||
        GuideAiFixtures::Has(rewards2, L"（9，0） 或 ") ||
        GuideAiFixtures::Has(rewards2, L"（9，9） 或 ") ||
        GuideAiFixtures::Has(rewards2, L"（11，0） 或 ")) return false;
    const size_t reach90 = rewards2.find(L"我方部队到达（9，0）：获得文方便当");
    const size_t reach99 = rewards2.find(L"我方部队到达（9，9）：获得文方便当");
    const size_t reach110 = rewards2.find(L"我方部队到达（11，0）：获得文方便当");
    if (reach90 == std::wstring::npos || reach99 == std::wstring::npos ||
        reach110 == std::wstring::npos ||
        !(reach90 < reach99 && reach99 < reach110)) return false;
    if (!build(5, text) ||
        !GuideAiFixtures::Has(GuideAiFixtures::Story(text), L"蒋若携带满楼折扇加入我军") ||
        !GuideAiFixtures::Has(GuideAiFixtures::Story(text), L"陶苍携带虎头湛金枪加入我军") ||
        GuideAiFixtures::Has(GuideAiFixtures::Story(text), L"蒋若携带罗生门加入我军") ||
        GuideAiFixtures::Has(GuideAiFixtures::Story(text), L"陶苍携带凤翅镏金镋加入我军")) return false;
    if (!build(6, text)) return false;
    const std::wstring story6 = GuideAiFixtures::Story(text);
    if (!GuideAiFixtures::LineHas(story6, L"果子培养模式", L"获得反曹操传") ||
        !GuideAiFixtures::LineHas(story6, L"功勋培养模式", L"获得水浒风云录") ||
        GuideAiFixtures::LineHas(story6, L"获得反曹操传", L"获得水浒风云录") ||
        !GuideAiFixtures::LineHas(story6, L"失去 5000 金钱", L"失败 30%") ||
        !GuideAiFixtures::Has(story6, L"概率：失败 30%") ||
        !GuideAiFixtures::Has(story6, L"拓跋骏统帅提升 1 点且拓跋骏敏捷提升 2 点 14%") ||
        GuideAiFixtures::Has(story6, L"；拓跋骏敏捷提升 2 点 14%") ||
        !GuideAiFixtures::Has(story6, L"陶苍离队") ||
        !GuideAiFixtures::Has(story6, L"蒋若离队") ||
        !GuideAiFixtures::Has(story6, L"失去虎头湛金枪") ||
        !GuideAiFixtures::Has(story6, L"失去满楼折扇")) return false;
    return true;
}

bool ValidateYanyun(const std::wstring& value, bool finalStage) {
    const std::wstring story = GuideAiFixtures::Story(value);
    const std::wstring ai = GuideAiFixtures::Ai(value);
    if (story.empty() || !GuideAiFixtures::Has(story, L"加入我军")) return false;
    if (!finalStage) {
        if (GuideAiFixtures::Occurrences(ai, L"1 支隐藏敌军在（18，7）出现") != 1) return false;
        if (!GuideAiFixtures::LineHas(ai, L"贼首1死亡", L"耿林与贼首1相邻")) return false;
        const size_t producer = ai.find(L"触发耿林-贼首1的单挑后：贼首1死亡");
        const size_t consumer = ai.find(L"贼首1死亡 或 耿林与贼首1相邻后");
        if (producer == std::wstring::npos || consumer == std::wstring::npos || producer >= consumer)
            return false;
        if (!GuideAiFixtures::Has(story, L"与欧阳修对话后选择「冲锋陷阵【武者】」")) return false;
        if (!GuideAiFixtures::Has(story, L"获得HP果")) return false;
        if (story.find(L'&') != std::wstring::npos) return false;
    } else {
        if (GuideAiFixtures::Occurrences(ai, L"32 支隐藏敌军在（4，0）至（19，39）范围出现") != 1)
            return false;
        if (!GuideAiFixtures::LineHas(ai, L"张源进入（16，29）至（19，30）区域",
            L"李辉进入（16，29）至（19，30）区域")) return false;
        const size_t turn3 = ai.find(L"第 3 回合");
        const size_t turn18 = ai.find(L"第 18 回合");
        const size_t turn19 = ai.find(L"第 19 回合");
        const size_t turn20 = ai.find(L"第 20 回合");
        const size_t turn42 = ai.find(L"第 42 回合");
        if (turn3 == std::wstring::npos || turn18 == std::wstring::npos ||
            turn19 == std::wstring::npos || turn20 == std::wstring::npos ||
            turn42 == std::wstring::npos ||
            !(turn3 < turn18 && turn18 < turn19 && turn19 < turn20 && turn20 < turn42))
            return false;
        if (!GuideAiFixtures::Has(story, L"张源加入我军") ||
            !GuideAiFixtures::Has(story, L"洛瑶加入我军")) return false;
        if (!GuideAiFixtures::Has(story, L"提高战场输出") ||
            !GuideAiFixtures::Has(story, L"增加施法次数")) return false;
        if (story.find(L"蓟州军") != std::wstring::npos) return false;
    }
    return true;
}

bool ValidateStandard65S17(const std::wstring& value) {
    if (!ValidatePlayerText(value)) return false;
    if (value.find(L"二、对话：") != std::wstring::npos) return false;
    if (value.find(L"触发刘备的对话后") != std::wstring::npos) return false;
    return value.find(L"刘备撤退后：获得印绶") != std::wstring::npos;
}

bool ValidateCrossScenarioVariable() {
    const auto root = std::filesystem::temp_directory_path() /
        (L"GuideCrossVar-" + std::to_wstring(GetCurrentProcessId()));
    std::error_code error;
    std::filesystem::remove_all(root, error);
    std::filesystem::create_directories(root / L"RS", error);
    const auto write = [&](const wchar_t* name, const GuideAiFixtures::Bytes& bytes) {
        std::ofstream output(root / L"RS" / name, std::ios::binary);
        output.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
        return output.good();
    };
    GuideAiFixtures::Bytes origin;
    GuideAiFixtures::Dialogue(origin);
    GuideAiFixtures::Duel(origin, 0, 1);
    GuideAiFixtures::Assign(origin, 20, 1);
    const auto battlefield = GuideAiFixtures::Scenario(origin, GuideAiFixtures::Adjacent(0, 1));
    GuideAiFixtures::Bytes reward;
    GuideAiFixtures::Command(reward, 0x38, std::array<unsigned, 4>{2, 0x23, 0x34, 4},
        std::array<int, 4>{0, 0, 1, 10}, 8);
    GuideAiFixtures::Command(reward, 0x3D, std::array<unsigned, 4>{2, 2, 2, 2},
        std::array<int, 4>{7, 0, 0, 0});
    const auto later = GuideAiFixtures::Scenario(reward, GuideAiFixtures::VariableTest(20, 1));
    std::wstring text;
    const bool okay = write(L"S_07.eex", battlefield) && write(L"S_08.eex", later) &&
        BuildGuideTextForTest((root / L"RS" / L"S_08.eex").c_str(), root.c_str(), text) &&
        text.find(L"第 07 关触发武将 0与武将 1单挑后") != std::wstring::npos &&
        text.find(L"第 07 关获取道具 7的条件：触发武将 0与武将 1单挑") != std::wstring::npos;
    if (!okay) wprintf(L"cross-scenario evidence:\n%ls\n", text.c_str());
    std::filesystem::remove_all(root, error);
    return okay;
}

bool ValidateRStoryCommands() {
    using namespace GuideAiFixtures;
    const std::vector<std::wstring> people{L"主角", L"友军甲"};
    std::vector<std::wstring> items(20);
    items[10] = L"长剑";
    items[11] = L"铁剑";
    std::wstring text, diagnostics;
    {
        Bytes actions;
        Dialogue(actions, "主角");
        Command(actions, 0x3D, std::array<unsigned, 4>{2, 2, 2, 2},
            std::array<int, 4>{10, 0, 0, 0});
        if (!BuildGuideRStoryTextForTest(Scenario(actions), people, items, text, diagnostics) ||
            !Has(Story(text), L"与主角对话后：获得长剑")) return false;
    }
    {
        Bytes pure;
        Dialogue(pure, "主角");
        if (!BuildGuideRStoryTextForTest(Scenario(pure), people, items, text, diagnostics) ||
            !Story(text).empty() || Has(text, L"Fixture dialogue")) return false;
    }
    {
        Bytes join;
        Command(join, 0x3B, std::array<unsigned, 3>{2, 0x0E, 0x3E},
            std::array<int, 3>{1, 0, 0});
        Command(join, 0x3E, std::array<unsigned, 6>{2, 4, 4, 4, 4, 4},
            std::array<int, 6>{1, 0, 10, 0, 0, 0});
        if (!BuildGuideRStoryTextForTest(Scenario(join), people, items, text, diagnostics) ||
            !Has(Story(text), L"友军甲携带长剑加入我军")) return false;
    }
    {
        Bytes join;
        Command(join, 0x3B, std::array<unsigned, 3>{2, 0x0E, 0x3E},
            std::array<int, 3>{1, 0, 0});
        Command(join, 0x3E, std::array<unsigned, 6>{2, 4, 4, 4, 4, 4},
            std::array<int, 6>{1, 0, 255, 0, 0, 0});
        if (!BuildGuideRStoryTextForTest(Scenario(join), people, items, text, diagnostics) ||
            !Has(Story(text), L"友军甲加入我军") || Has(Story(text), L"携带")) return false;
    }
    {
        Bytes item;
        Command(item, 0x3D, std::array<unsigned, 4>{2, 2, 2, 2},
            std::array<int, 4>{11, 0, 0, 0});
        Bytes branch;
        Child(branch, item, ChoiceBranch(1));
        Bytes choice;
        Child(choice, branch, ChoicePrompt("选项A\n选项B"));
        if (!BuildGuideRStoryTextForTest(Scenario(std::vector<Bytes>{Event(choice)}),
            people, items, text, diagnostics) ||
            !Has(Story(text), L"选择「选项A」：获得铁剑")) return false;
    }
    {
        Bytes item;
        Command(item, 0x3D, std::array<unsigned, 4>{2, 2, 2, 2},
            std::array<int, 4>{11, 0, 0, 0});
        Bytes branch;
        Child(branch, item, ChoiceBranch(1));
        Bytes choice;
        Child(choice, branch, ChoicePrompt("选项A\n选项B"));
        Bytes actions;
        Dialogue(actions, "主角");
        Append(actions, choice);
        if (!BuildGuideRStoryTextForTest(Scenario(std::vector<Bytes>{Event(actions)}),
            people, items, text, diagnostics) ||
            !Has(Story(text), L"与主角对话后选择「选项A」：获得铁剑")) return false;
    }
    {
        const auto probability = [](int value) {
            Bytes bytes;
            Command(bytes, 0x6E, std::array<unsigned, 1>{4},
                std::array<int, 1>{value}, 1);
            return bytes;
        };
        Bytes firstItem;
        Command(firstItem, 0x3D, std::array<unsigned, 4>{2, 2, 2, 2},
            std::array<int, 4>{10, 0, 0, 0});
        Bytes secondItem;
        Command(secondItem, 0x3D, std::array<unsigned, 4>{2, 2, 2, 2},
            std::array<int, 4>{11, 0, 0, 0});
        Bytes firstBranch;
        Child(firstBranch, firstItem, probability(50));
        Bytes secondBranch;
        Child(secondBranch, secondItem, probability(50));
        Bytes actions;
        Dialogue(actions, "主角");
        Append(actions, firstBranch);
        Append(actions, secondBranch);
        if (!BuildGuideRStoryTextForTest(Scenario(std::vector<Bytes>{Event(actions)}),
            people, items, text, diagnostics) ||
            !Has(Story(text), L"与主角对话后（概率") ||
            !Has(Story(text), L"获得长剑 50%") ||
            !Has(Story(text), L"获得铁剑 50%")) return false;
    }
    {
        Bytes drop;
        Command(drop, 0x6F, std::array<unsigned, 1>{0x17}, std::array<int, 1>{10});
        if (!BuildGuideRStoryTextForTest(Scenario(drop), people, items, text, diagnostics) ||
            !Has(Story(text), L"失去长剑")) return false;
    }
    {
        Bytes leave;
        Command(leave, 0x3B, std::array<unsigned, 3>{2, 0x0E, 0x3E},
            std::array<int, 3>{1, 255, 0});
        if (!BuildGuideRStoryTextForTest(Scenario(leave), people, items, text, diagnostics) ||
            !Has(Story(text), L"友军甲离队")) return false;
    }
    {
        Bytes join;
        Command(join, 0x3B, std::array<unsigned, 3>{2, 0x0E, 0x3E},
            std::array<int, 3>{1, 0, 0});
        Command(join, 0x3E, std::array<unsigned, 6>{2, 4, 4, 4, 4, 4},
            std::array<int, 6>{1, 10, 0, 0, 0, 0});
        if (!BuildGuideRStoryTextForTest(Scenario(join), people, items, text, diagnostics) ||
            !Has(Story(text), L"友军甲携带长剑加入我军")) return false;
    }
    {
        Bytes join;
        Command(join, 0x3E, std::array<unsigned, 6>{2, 4, 4, 4, 4, 4},
            std::array<int, 6>{1, 10, 0, 0, 0, 0});
        Command(join, 0x3B, std::array<unsigned, 3>{2, 0x0E, 0x3E},
            std::array<int, 3>{1, 0, 0});
        if (!BuildGuideRStoryTextForTest(Scenario(join), people, items, text, diagnostics) ||
            !Has(Story(text), L"友军甲加入我军") || Has(Story(text), L"携带")) return false;
    }
    {
        std::vector<std::wstring> kindsItems = items;
        if (kindsItems.size() < 16) kindsItems.resize(16);
        kindsItems[10] = L"长剑"; kindsItems[11] = L"铁剑"; kindsItems[12] = L"普通剑";
        kindsItems[13] = L"宝丹";
        std::vector<int> kinds(16, 3);
        kinds[10] = 1; kinds[11] = 2; kinds[13] = 4;
        Bytes join;
        Command(join, 0x3B, std::array<unsigned, 3>{2, 0x0E, 0x3E},
            std::array<int, 3>{1, 0, 0});
        Command(join, 0x3E, std::array<unsigned, 6>{2, 0x3B, 0x3C, 0x3D, 4, 4},
            std::array<int, 6>{1, 12, 13, 14, 0, 0});
        Command(join, 0x3E, std::array<unsigned, 6>{2, 0x3B, 0x3C, 0x3D, 4, 4},
            std::array<int, 6>{1, 15, 0, 0, 0, 0});
        if (!BuildGuideRStoryTextForTest(Scenario(join), people, kindsItems, text,
            diagnostics, &kinds) ||
            !Has(Story(text), L"友军甲携带长剑、铁剑加入我军") ||
            Has(Story(text), L"普通剑") || Has(Story(text), L"宝丹")) return false;
    }
    {
        Bytes actions;
        Dialogue(actions, "主角");
        Command(actions, 0x2D, std::array<unsigned, 1>{2}, std::array<int, 1>{1});
        Command(actions, 0x3D, std::array<unsigned, 4>{2, 2, 2, 2},
            std::array<int, 4>{10, 0, 0, 0});
        if (!BuildGuideRStoryTextForTest(Scenario(actions), people, items, text, diagnostics) ||
            !Has(Story(text), L"与友军甲对话后：获得长剑")) return false;
    }
    {
        Bytes write;
        Text(write, 0x02, "semantic comment");
        Assign(write, 7, 1);
        Bytes read;
        Bytes reward;
        Command(reward, 0x3D, std::array<unsigned, 4>{2, 2, 2, 2},
            std::array<int, 4>{10, 0, 0, 0});
        Child(read, reward, VariableTest(7, 1));
        if (!BuildGuideRStoryTextForTest(
            Scenario(std::vector<Bytes>{Event(write), Event(read)}),
            people, items, text, diagnostics) ||
            !Has(Story(text), L"semantic comment") ||
            !Has(Story(text), L"获得长剑")) return false;
    }
    return true;
}

int wmain(int argc, wchar_t** argv) {
    if (argc == 3 && wcscmp(argv[1], L"--daming-s01") == 0) {
        std::ifstream input(std::filesystem::path(argv[2]), std::ios::binary);
        const std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(input)),
            std::istreambuf_iterator<char>());
        std::vector<std::wstring> people(1024);
        people[0] = L"朱重八"; people[2] = L"周德兴";
        people[34] = L"梁必追"; people[239] = L"华云龙"; people[243] = L"费聚";
        std::wstring text, diagnostics;
        std::vector<ScenarioCommand> commands;
        const bool okay = !bytes.empty() && BuildGuideScriptTextForTest(bytes, people, text, diagnostics) &&
            GuideAiFixtures::ValidateDaming(text) && ParseScenarioScript(bytes, commands) &&
            GuideAiFixtures::ValidateDamingStructure(commands);
        printf("%s real Daming S01 parent dialogues and child control writes in both sections\n", okay ? "PASS" : "FAIL");
        return okay ? 0 : 22;
    }
    const bool aiFixtures = GuideAiFixtures::Run(BuildGuideScriptTextForTest,
        [](bool okay, const char* description, const std::wstring& text, const std::wstring& diagnostics) {
            printf("%s %s\n", okay ? "PASS" : "FAIL", description);
            if (!okay) {
                const std::wstring evidence = text + L"\nDiagnostics: " + diagnostics + L"\n";
                const int count = WideCharToMultiByte(CP_UTF8, 0, evidence.data(), static_cast<int>(evidence.size()),
                    nullptr, 0, nullptr, nullptr);
                std::string utf8(static_cast<size_t>(count), '\0');
                WideCharToMultiByte(CP_UTF8, 0, evidence.data(), static_cast<int>(evidence.size()), utf8.data(),
                    count, nullptr, nullptr);
                fwrite(utf8.data(), 1, utf8.size(), stdout);
            }
        });
    if (!aiFixtures) return 21;
    if (!ValidateAbilityCommands()) return 17;
    if (!ValidateConditionalExtension()) return 19;
    if (!ValidateGuideResourceReadiness()) return 20;
    if (!ValidateRWithoutBattlefield()) return 18;
    if (!ValidateCrossScenarioVariable()) return 23;
    if (!ValidateRStoryCommands()) return 28;
    if (argc == 2 && (wcscmp(argv[1], L"--synthetic") == 0 || wcscmp(argv[1], L"--self-test") == 0)) return 0;
    if (argc == 3 && wcscmp(argv[1], L"--xisui-author") == 0) {
        if (!ValidateXiSuiAuthorConditions(argv[2])) return 25;
        return 0;
    }
    if (argc == 3 && wcscmp(argv[1], L"--scan-exclusive") == 0) {
        if (!ValidateExclusiveConditionScan(argv[2])) return 26;
        return 0;
    }
    if (argc != 3 && argc != 4) return 2;
    if (!ValidateStateFormatting()) return 7;
    if (!ValidateAuthorGuideFormatting()) return 16;
    if (argc == 4 && wcscmp(argv[3], L"--jumps") == 0) {
        std::vector<std::wstring> targets;
        if (!ListGuideScenarioJumpsForTest(argv[1], targets)) return 12;
        for (size_t i = 0; i < targets.size(); ++i) wprintf(i ? L",%ls" : L"%ls", targets[i].c_str());
        wprintf(L"\n");
        return 0;
    }
    if (argc == 4 && wcscmp(argv[3], L"--resolve") == 0) {
        std::wstring target;
        if (!ResolveGuideScenarioForTest(argv[1], argv[2], target)) return 11;
        const wchar_t* slash = wcsrchr(target.c_str(), L'\\');
        wprintf(L"%ls\n", slash ? slash + 1 : target.c_str());
        return 0;
    }
    if (argc == 4 && wcscmp(argv[3], L"--stats") == 0) {
        GuideTestStats stats;
        if (!BuildGuideStatsForTest(argv[1], argv[2], stats)) return 5;
        wprintf(L"commands=%zu ambushCommands=%zu aiCommands=%zu conditionedAmbushCommands=%zu "
            L"matchedAmbushCommands=%zu conditionedAiCommands=%zu matchedAiCommands=%zu "
            L"changingAiCommands=%zu dialogEntries=%zu duelEntries=%zu statusEntries=%zu "
            L"itemEntries=%zu ambushEntries=%zu aiEntries=%zu rewardEntries=%zu\n",
            stats.commands, stats.ambushCommands, stats.aiCommands, stats.conditionedAmbushCommands,
            stats.matchedAmbushCommands, stats.conditionedAiCommands, stats.matchedAiCommands,
            stats.changingAiCommands, stats.dialogEntries, stats.duelEntries, stats.statusEntries,
            stats.itemEntries, stats.ambushEntries, stats.aiEntries, stats.rewardEntries);
        wprintf(L"ambushConditionKinds=");
        for (size_t i = 0; i < _countof(stats.ambushConditions); ++i)
            if (stats.ambushConditions[i]) wprintf(L"%02zX:%zu,", i, stats.ambushConditions[i]);
        wprintf(L" aiConditionKinds=");
        for (size_t i = 0; i < _countof(stats.aiConditions); ++i)
            if (stats.aiConditions[i]) wprintf(L"%02zX:%zu,", i, stats.aiConditions[i]);
        wprintf(L"\n");
        return 0;
    }
    std::wstring text;
    if (!BuildGuideTextForTest(argv[1], argv[2], text)) return 3;
    if (!ValidatePlayerText(text)) return 4;
    if (argc == 4 && (wcscmp(argv[3], L"--shan-ze-s00") == 0 ||
        wcscmp(argv[3], L"--shan-ze-s85") == 0)) {
        GuideTestStats stats;
        if (!BuildGuideStatsForTest(argv[1], argv[2], stats)) return 6;
        if (wcscmp(argv[3], L"--shan-ze-s85") == 0) {
            if (!ValidateShanZeiS85(text, stats)) return 13;
        } else if (!ValidateShanZeiS00(text, stats)) return 6;
        if (wcscmp(argv[3], L"--shan-ze-s85") == 0) {
            const int bytes = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                nullptr, 0, nullptr, nullptr);
            std::string utf8(static_cast<size_t>(bytes), '\0');
            WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                utf8.data(), bytes, nullptr, nullptr);
            fwrite(utf8.data(), 1, utf8.size(), stdout);
            return 0;
        }
        const std::wstring r00 = std::wstring(argv[2]) + L"\\RS\\R_00.eex";
        std::wstring target;
        if (!ResolveGuideScenarioForTest(r00.c_str(), argv[2], target) ||
            !EndsWithInsensitive(target, L"\\RS\\S_00.eex")) return 8;
        if (!ValidateScenarioSelection(argv[2])) return 10;
        std::wstring fromR;
        if (!BuildGuideTextForTest(r00.c_str(), argv[2], fromR) ||
            fromR.find(L"刘备当前HP低于 80后：刘备全能力上升并解除异常") ==
                std::wstring::npos)
            return 9;
    } else if (argc == 4 && (wcscmp(argv[3], L"--standard65-s00") == 0 ||
        wcscmp(argv[3], L"--standard65-s58") == 0)) {
        GuideTestStats stats;
        if (!BuildGuideStatsForTest(argv[1], argv[2], stats) ||
            !ValidateStandard65(text, stats, wcscmp(argv[3], L"--standard65-s58") == 0) ||
            !ValidateScenarioSelection(argv[2])) return 14;
    } else if (argc == 4 && wcscmp(argv[3], L"--standard65-s17") == 0) {
        if (!ValidateStandard65S17(text) || !ValidateScenarioSelection(argv[2])) return 24;
    } else if (argc == 4 && (wcscmp(argv[3], L"--xisui-s01") == 0 ||
        wcscmp(argv[3], L"--xisui-s61") == 0)) {
        GuideTestStats stats;
        if (!BuildGuideStatsForTest(argv[1], argv[2], stats) ||
            !ValidateXiSui(text, stats, wcscmp(argv[3], L"--xisui-s61") == 0) ||
            !ValidateScenarioSelection(argv[2])) return 15;
    } else if (argc == 4 && (wcscmp(argv[3], L"--yanyun-s00") == 0 ||
        wcscmp(argv[3], L"--yanyun-s07") == 0)) {
        if (!ValidateYanyun(text, wcscmp(argv[3], L"--yanyun-s07") == 0)) return 27;
    } else if (argc == 4) {
        return 2;
    }
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
        nullptr, 0, nullptr, nullptr);
    std::string utf8(static_cast<size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), utf8.data(), bytes, nullptr, nullptr);
    fwrite(utf8.data(), 1, utf8.size(), stdout);
    return 0;
}
