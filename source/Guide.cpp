#include "Guide.h"
#include "ScenarioScript.h"
#include "BattleRuntime.h"
#include "EngineProfile.h"
#include "ResourceIds.h"

#include <windows.h>
#include <commctrl.h>
#include <richedit.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cwctype>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#pragma comment(lib, "comctl32.lib")

namespace {

constexpr UINT kGuideReadComplete = WM_APP + 0x670;
constexpr UINT kGuideScenario = 0x6703;
constexpr UINT kGuideExport = 0x6704;
constexpr UINT kGuideFontSize = 0x6705;
constexpr UINT kGuideLineSpacing = 0x6706;

enum class GuideFilter : int { All, Story, Dialog, Duel, Status, Items };

struct GuideFile {
    std::wstring path;
    std::wstring name;
    std::wstring battlefieldPath;
    std::wstring title;
    int number = 0;
    int battlefieldNumber = 0;
    bool isBattlefield = true;
};

struct GuideActionOrigin {
    std::wstring source;
    size_t scene = 0;
    size_t event = 0;
    size_t block = 0;
    size_t ordinal = SIZE_MAX;
    size_t offset = 0;
    size_t narrativeGroup = SIZE_MAX;
    std::vector<ScenarioCondition> conditions;
    std::wstring mergeConditionKey;
};

struct GuideAction {
    std::wstring text;
    GuideActionOrigin origin;
};

struct GuideNarrativeGroup {
    const ScenarioCommand* first = nullptr;
    std::vector<std::wstring> speakers;
    std::vector<const ScenarioCommand*> duels;
    bool hasDialog = false;
};

struct GuideEntry {
    GuideFilter filter = GuideFilter::All;
    std::wstring text;
    std::wstring conditionKey;
    std::wstring mergeConditionKey;
    std::wstring prefix;
    std::vector<std::wstring> actions;
    std::vector<GuideAction> sourceActions;
    std::wstring subject;
    std::wstring notes;
    std::wstring conditionText;
    std::wstring changeText;
    bool duel = false;
    size_t narrativeGroup = SIZE_MAX;
    bool keepWithoutResult = false;
    bool hideInAll = false;
    bool preserveText = false;
};

struct GuideUnit {
    enum class Camp { Player, Friend, Enemy };
    int id = -1;
    int battlefieldNumber = -1;
    int x = -1;
    int y = -1;
    int policy = -1;
    bool hidden = false;
    bool reinforcement = false;
    Camp camp = Camp::Enemy;
};

struct GuideResult {
    std::wstring title;
    std::vector<GuideEntry> entries;
    bool authored = false;
    std::wstring authoredBody;
    bool parsed = false;
    std::wstring diagnostics;
    BattleResourceSnapshot resources;
    bool hasResources = false;
    std::wstring readStatus;
};

struct GuideBook {
    bool readable = false;
    std::unordered_map<int, std::wstring> sections;
};

struct GuideTaskState {
    std::atomic<bool> cancelled{false};
    std::atomic<bool> completed{false};
    HWND window = nullptr;
    unsigned request = 0;
    GuideResult result;
    bool exporting = false;
    size_t exportSuccess = 0;
    std::wstring exportText;
    std::vector<int> exportSkipped;
    std::wstring exportError;
};

using GuideCondition = ScenarioCondition;
using GuideCommand = ScenarioCommand;

enum class GuideVariableTriggerKind {
    Unknown, Adjacent, Dialogue, Duel, Choice,
    PersonAlive, PersonRetreat, PersonDeath, PersonReach,
    Turn, Phase, Area, Complete
};

struct GuideVariableOrigin {
    int variable = -1;
    int32_t value = 0;
    bool valueKnown = false;
    int scenarioNumber = -1;
    wchar_t scenarioKind = 0;
    size_t event = 0;
    size_t block = 0;
    size_t ordinal = 0;
    GuideVariableTriggerKind kind = GuideVariableTriggerKind::Unknown;
    int personA = -1;
    int personB = -1;
    int x = -1, y = -1;
    int x1 = -1, y1 = -1, x2 = -1, y2 = -1;
    int turn = -1;
    int turnMode = -1;
    int phase = -1;
    int camp = -1, count = -1, comparison = -1;
    std::wstring choiceText;
    std::wstring comment;
    std::vector<std::wstring> speakers;
    std::vector<ScenarioCondition> conditions;
};

struct GuideVariableIndex {
    std::vector<GuideVariableOrigin> origins;
    std::unordered_map<int, std::vector<size_t>> byVariable;
};

struct GuideItemFlags {
    bool treasure = false;
    bool auxiliary = false;
    bool consumable = false;
    bool known = false;
};

struct GuideContext {
    std::vector<GuideCommand> commands;
    std::vector<GuideUnit> units;
    std::unordered_map<int, std::wstring> people;
    std::unordered_map<int, std::wstring> items;
    std::unordered_map<int, GuideItemFlags> itemFlags;
    bool namesReady = false;
    BattleResourceSnapshot resources;
    bool conditionalExtension = false;
    std::wstring sourcePath;
    std::wstring* diagnostics = nullptr;
    int scenarioNumber = -1;
    wchar_t scenarioKind = 0;
    std::shared_ptr<const GuideVariableIndex> variableIndex;
    mutable std::unordered_map<int, bool> reportedMissingPeople;
    mutable std::unordered_map<int, bool> reportedMissingItems;
    mutable std::unordered_map<std::wstring, bool> reportedPointerTokens;
    mutable std::unordered_map<int, bool> reportedVariableOrigins;
    mutable bool narrativesReady = false;
    mutable std::vector<GuideNarrativeGroup> narratives;
    mutable std::unordered_map<size_t, size_t> narrativeOwners;
};

enum class GuideAbilityOperation {
    Increase,
    Decrease,
    Set,
    Unknown
};

struct GuideAbilityChange {
    int personId = -1;
    int attribute = -1;
    GuideAbilityOperation operation = GuideAbilityOperation::Unknown;
    int32_t amount = 0;
    int rawOperation = -1;
    size_t ordinal = 0;
    size_t block = 0;
    size_t event = 0;
};

const wchar_t* GuideAbilityName(int attribute);

HWND gGuideWindow = nullptr;
HWND gGuideLevelLabel = nullptr;
HWND gGuideScenarioBox = nullptr;
HWND gGuideExport = nullptr;
HWND gGuideFontLabel = nullptr;
HWND gGuideFontSize = nullptr;
HWND gGuideSpacingLabel = nullptr;
HWND gGuideLineSpacing = nullptr;
HWND gGuideText = nullptr;
std::wstring gGuideRoot;
std::vector<GuideFile> gGuideFiles;
std::shared_ptr<GuideTaskState> gGuideTask;
GuideResult gGuideResult;
unsigned gGuideRequest = 0;
HFONT gGuideFont = nullptr;
bool gGuideFontOwned = false;
HFONT gGuideBodyFont = nullptr;
HMODULE gGuideRichEditModule = nullptr;
bool gGuideUsesRichEdit = false;
SRWLOCK gObservedScenarioLock = SRWLOCK_INIT;
std::wstring gObservedScenarioName;
std::mutex gGuideDocumentLock;
std::atomic<bool> gGuideConditionalExtension{false};

// RichEdit stores both values in twips (1/20 point).  They intentionally stay
// as native values in the settings UI so users can tune the renderer without
// a hidden unit conversion.
struct GuideDisplaySettings {
    int fontSize = 220;
    int lineSpacing = 45;
};

GuideDisplaySettings gGuideDisplaySettings;
bool gGuideDisplaySettingsReady = false;

constexpr int kGuideFontSizeMinimum = 80;
constexpr int kGuideFontSizeMaximum = 640;
constexpr int kGuideLineSpacingMinimum = 0;
constexpr int kGuideLineSpacingMaximum = 400;

constexpr size_t kGuideTextCharacters = 1024u * 1024u;
constexpr size_t kGuideBookBytes = 64u * 1024u * 1024u;

bool ReadFileBytes(const std::wstring& path, std::vector<unsigned char>& bytes,
    size_t maximum = 0x7fffffffu) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size = {};
    const bool sized = GetFileSizeEx(file, &size) != FALSE && size.QuadPart >= 0 &&
        static_cast<uint64_t>(size.QuadPart) <= maximum;
    if (!sized) { CloseHandle(file); return false; }
    bytes.resize(static_cast<size_t>(size.QuadPart));
    DWORD read = 0;
    const bool okay = bytes.empty() || ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr);
    CloseHandle(file);
    if (!okay || read != bytes.size()) { bytes.clear(); return false; }
    return true;
}

std::wstring DecodeGbk(const unsigned char* data, size_t length) {
    if (!data || !length) return {};
    while (length && data[length - 1] == 0) --length;
    if (!length) return {};
    bool utf8Marked = length >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF;
    if (utf8Marked) {
        data += 3;
        length -= 3;
    }
    auto decode = [&](UINT codePage, DWORD flags, std::wstring& output) {
        if (length > static_cast<size_t>(INT_MAX)) return false;
        const int required = MultiByteToWideChar(codePage, flags,
            reinterpret_cast<const char*>(data), static_cast<int>(length), nullptr, 0);
        if (required <= 0) return false;
        output.assign(static_cast<size_t>(required), L'\0');
        return MultiByteToWideChar(codePage, flags, reinterpret_cast<const char*>(data),
            static_cast<int>(length), output.data(), required) == required;
    };
    std::wstring result;
    bool hasHighByte = std::any_of(data, data + length,
        [](unsigned char value) { return value >= 0x80; });
    if ((utf8Marked || hasHighByte) && decode(CP_UTF8, MB_ERR_INVALID_CHARS, result)) {
        // Explicit UTF-8 data is uncommon, but accepting it keeps mixed 6.6x
        // scenario exports readable without depending on the system locale.
    } else if (!decode(936, MB_ERR_INVALID_CHARS, result) && !decode(936, 0, result)) {
        return {};
    }
    for (wchar_t& ch : result) {
        if (ch == L'\r' || ch == L'\n' || ch == L'\t') ch = L' ';
    }
    while (!result.empty() && result.front() == L' ') result.erase(result.begin());
    while (!result.empty() && result.back() == L' ') result.pop_back();
    return result;
}

bool DecodeGuideDocument(const std::vector<unsigned char>& bytes, std::wstring& text,
    const std::atomic<bool>* cancelled = nullptr) {
    text.clear();
    if (cancelled && cancelled->load()) return false;
    if (bytes.size() > kGuideBookBytes) return false;
    if (bytes.empty()) return true;
    size_t offset = 0;
    if (bytes.size() >= 2 && bytes[0] == 0xFF && bytes[1] == 0xFE) {
        offset = 2;
        if ((bytes.size() - offset) % 2 != 0) return false;
        const size_t count = (bytes.size() - offset) / 2;
        text.reserve(count);
        for (size_t index = 0; index < count; ++index) {
            if ((index & 4095u) == 0 && cancelled && cancelled->load()) return false;
            const size_t at = offset + index * 2;
            text.push_back(static_cast<wchar_t>(bytes[at] |
                (static_cast<uint16_t>(bytes[at + 1]) << 8)));
        }
    } else {
        const bool utf8Marked = bytes.size() >= 3 && bytes[0] == 0xEF &&
            bytes[1] == 0xBB && bytes[2] == 0xBF;
        offset = utf8Marked ? 3 : 0;
        const unsigned char* data = bytes.data() + offset;
        const size_t length = bytes.size() - offset;
        if (!length) return true;
        auto decode = [&](UINT codePage, DWORD flags, std::wstring& output) {
            if (length > static_cast<size_t>(INT_MAX)) return false;
            const int required = MultiByteToWideChar(codePage, flags,
                reinterpret_cast<const char*>(data), static_cast<int>(length), nullptr, 0);
            if (required <= 0) return false;
            output.assign(static_cast<size_t>(required), L'\0');
            return MultiByteToWideChar(codePage, flags, reinterpret_cast<const char*>(data),
                static_cast<int>(length), output.data(), required) == required;
        };
        if (!decode(CP_UTF8, MB_ERR_INVALID_CHARS, text)) {
            if (utf8Marked || !decode(936, MB_ERR_INVALID_CHARS, text)) {
                text.clear();
                return false;
            }
        }
    }
    for (size_t index = 0; index < text.size(); ++index) {
        if ((index & 4095u) == 0 && cancelled && cancelled->load()) return false;
        const wchar_t ch = text[index];
        if (ch == 0 || (ch >= 0xDC00 && ch <= 0xDFFF)) { text.clear(); return false; }
        if (ch >= 0xD800 && ch <= 0xDBFF) {
            if (++index >= text.size() || text[index] < 0xDC00 || text[index] > 0xDFFF) {
                text.clear();
                return false;
            }
        }
    }
    std::wstring normalized;
    normalized.reserve(text.size() + 16);
    for (size_t index = 0; index < text.size(); ++index) {
        if ((index & 4095u) == 0 && cancelled && cancelled->load()) return false;
        const wchar_t ch = text[index];
        if (ch == L'\r') {
            normalized += L"\r\n";
            if (index + 1 < text.size() && text[index + 1] == L'\n') ++index;
        } else if (ch == L'\n') {
            normalized += L"\r\n";
        } else {
            normalized.push_back(ch);
        }
    }
    text.swap(normalized);
    return true;
}

bool GuideTextBlank(const std::wstring& text) {
    return std::all_of(text.begin(), text.end(), [](wchar_t ch) {
        return iswspace(ch) != 0;
    });
}

bool ParseGuideHeading(const std::wstring& line, int& number) {
    size_t cursor = 0;
    while (cursor < line.size() && iswspace(line[cursor])) ++cursor;
    if (cursor >= line.size() || line[cursor++] != L'第') return false;
    while (cursor < line.size() && iswspace(line[cursor])) ++cursor;
    const size_t digitsStart = cursor;
    while (cursor < line.size() && line[cursor] >= L'0' && line[cursor] <= L'9') ++cursor;
    if (cursor == digitsStart || cursor - digitsStart > 3) return false;
    int parsed = 0;
    for (size_t at = digitsStart; at < cursor; ++at) parsed = parsed * 10 + (line[at] - L'0');
    while (cursor < line.size() && iswspace(line[cursor])) ++cursor;
    static const std::wstring suffix = L"关简易攻略";
    if (line.compare(cursor, suffix.size(), suffix) != 0) return false;
    cursor += suffix.size();
    while (cursor < line.size() && iswspace(line[cursor])) ++cursor;
    if (cursor != line.size() || parsed < 0 || parsed > 999) return false;
    number = parsed;
    return true;
}

void FlushGuideSection(int number, const std::wstring& body, GuideBook& book) {
    if (number < 0) return;
    book.sections.erase(number);
    if (!GuideTextBlank(body)) book.sections[number] = body;
}

bool ParseGuideDocument(const std::wstring& text, GuideBook& book,
    const std::atomic<bool>* cancelled = nullptr) {
    book.sections.clear();
    book.readable = true;
    int current = -1;
    std::wstring body;
    bool hasBodyLine = false;
    size_t cursor = 0;
    while (cursor <= text.size()) {
        if (cancelled && cancelled->load()) return false;
        const size_t lineEnd = text.find(L"\r\n", cursor);
        const size_t end = lineEnd == std::wstring::npos ? text.size() : lineEnd;
        const std::wstring line = text.substr(cursor, end - cursor);
        int heading = -1;
        if (ParseGuideHeading(line, heading)) {
            FlushGuideSection(current, body, book);
            current = heading;
            body.clear();
            hasBodyLine = false;
        } else if (current >= 0) {
            if (hasBodyLine) body += L"\r\n";
            body += line;
            hasBodyLine = true;
        }
        if (lineEnd == std::wstring::npos) break;
        cursor = lineEnd + 2;
    }
    FlushGuideSection(current, body, book);
    return true;
}

bool ReadGuideBook(const std::wstring& root, GuideBook& book,
    const std::atomic<bool>* cancelled = nullptr) {
    book = GuideBook();
    // Scenario changes can cancel detached reads. Serialize large document
    // decoding so cancelled readers cannot exhaust the x86 game's memory.
    std::lock_guard<std::mutex> lock(gGuideDocumentLock);
    if (cancelled && cancelled->load()) return false;
    std::vector<unsigned char> bytes;
    if (!ReadFileBytes(root + L"\\简易攻略.txt", bytes, kGuideBookBytes)) return false;
    std::wstring text;
    if (!DecodeGuideDocument(bytes, text, cancelled)) return false;
    return ParseGuideDocument(text, book, cancelled);
}

bool GetAuthoredGuideBody(const GuideBook& book, int number, std::wstring& body) {
    body.clear();
    const auto found = book.sections.find(number);
    if (found == book.sections.end() || GuideTextBlank(found->second)) return false;
    body = found->second;
    return true;
}

bool HasPlayerText(const std::wstring& text) {
    if (text.empty() || text.size() > 240) return false;
    return std::any_of(text.begin(), text.end(), [](wchar_t ch) {
        return ch >= 0x4E00 && ch <= 0x9FFF;
    });
}

bool ParseEex(const std::vector<unsigned char>& bytes, std::vector<GuideCommand>& output,
    const std::atomic<bool>* cancelled = nullptr) {
    return ParseScenarioScript(bytes, output, cancelled);
}

std::wstring TrimNull(const unsigned char* data, size_t length) {
    size_t used = 0;
    while (used < length && data[used]) ++used;
    return DecodeGbk(data, used);
}

// Person/item name tables in Data.e5 and Star.e5 are always GBK. A GBK byte
// pair can accidentally form a valid UTF-8 sequence, so the general
// UTF-8-first heuristic would silently drop names such as 陆逊 (C2 BD D1 B7).
std::wstring TrimNullGbk(const unsigned char* data, size_t length) {
    size_t used = 0;
    while (used < length && data[used]) ++used;
    if (!used) return {};
    const int required = MultiByteToWideChar(936, 0,
        reinterpret_cast<const char*>(data), static_cast<int>(used), nullptr, 0);
    if (required <= 0) return {};
    std::wstring result(static_cast<size_t>(required), L'\0');
    MultiByteToWideChar(936, 0, reinterpret_cast<const char*>(data),
        static_cast<int>(used), result.data(), required);
    return result;
}

bool LoadTableNames(const std::wstring& path, size_t offset, size_t count, size_t rowSize,
    size_t nameBytes, int firstId, std::unordered_map<int, std::wstring>& result) {
    std::vector<unsigned char> bytes;
    if (!ReadFileBytes(path, bytes) || offset > bytes.size() || count > (bytes.size() - offset) / rowSize) return false;
    std::unordered_map<int, std::wstring> candidate;
    for (size_t index = 0; index < count; ++index) {
        const std::wstring name = TrimNullGbk(bytes.data() + offset + index * rowSize, nameBytes);
        if (HasPlayerText(name)) candidate[firstId + static_cast<int>(index)] = name;
    }
    if (candidate.size() < count / 5) return false;
    result = std::move(candidate);
    return true;
}

BattleResourceSnapshot CaptureGuideResources(const std::wstring& root,
    const std::atomic<bool>* cancelled = nullptr) {
    std::wstring data = root + L"\\Data.e5";
    std::wstring star = root + L"\\Star.e5";
    std::unordered_map<int, std::wstring> people;
    std::unordered_map<int, std::wstring> lowItems;
    std::unordered_map<int, std::wstring> highItems;
    const bool peopleOkay = LoadTableNames(data, 396, 1024, 32, 13, 0, people);
    const bool lowOkay = LoadTableNames(data, 33164, 104, 25, 17, 0, lowItems);
    const bool highOkay = LoadTableNames(star, 0, 151, 25, 17, 104, highItems);
    BattleResourceSnapshot snapshot;
    ReadBattleResourceSnapshot(snapshot);
    // Each table has its own readiness state. In particular an early item
    // table must not stop retrying the not-yet-published person pointer.
    for (unsigned attempt = 0; BattleRuntimeResourceNamesEnabled() &&
            (!snapshot.peopleReady || !snapshot.itemsReady) && attempt < 60; ++attempt) {
        if (cancelled && cancelled->load()) return snapshot;
        Sleep(500);
        if (cancelled && cancelled->load()) return snapshot;
        ReadBattleResourceSnapshot(snapshot);
    }
    const auto merge = [](std::vector<std::wstring>& names, bool runtimeReady,
        const std::unordered_map<int, std::wstring>& disk, BattleResourceOrigin& origin) {
        bool fromDisk = false;
        for (const auto& item : disk) {
            if (item.first < 0 || item.second.empty()) continue;
            const size_t id = static_cast<size_t>(item.first);
            if (names.size() <= id) names.resize(id + 1);
            if (names[id].empty()) { names[id] = item.second; fromDisk = true; }
        }
        origin = runtimeReady ? (fromDisk ? BattleResourceOrigin::RuntimeWithDiskFallback : BattleResourceOrigin::Runtime) :
            fromDisk ? BattleResourceOrigin::Disk : BattleResourceOrigin::Unavailable;
        return runtimeReady || fromDisk;
    };
    if (!peopleOkay) people.clear();
    if (!lowOkay) lowItems.clear();
    if (highOkay) lowItems.insert(highItems.begin(), highItems.end());
    snapshot.peopleReady = merge(snapshot.people, snapshot.peopleReady, people, snapshot.peopleOrigin);
    snapshot.itemsReady = merge(snapshot.items, snapshot.itemsReady, lowItems, snapshot.itemOrigin);
    return snapshot;
}

void LoadItemFlagsFromDisk(const std::wstring& path, size_t offset, int count, size_t stride,
    int idBase, std::unordered_map<int, GuideItemFlags>& flags) {
    std::vector<unsigned char> bytes;
    if (!ReadFileBytes(path, bytes)) return;
    for (int index = 0; index < count; ++index) {
        const size_t row = offset + static_cast<size_t>(index) * stride;
        if (row + stride > bytes.size()) break;
        GuideItemFlags item;
        item.treasure = (bytes[row + 0x11] & 1) != 0;
        item.auxiliary = bytes[row + 0x11] >= 26 && bytes[row + 0x12] == 2;
        item.consumable = bytes[row + 0x11] >= 26 && bytes[row + 0x12] == 3;
        item.known = true;
        flags[idBase + index] = item;
    }
}

void LoadNames(const std::wstring& root, GuideContext& context,
    const std::atomic<bool>* cancelled = nullptr, const BattleResourceSnapshot* shared = nullptr) {
    context.conditionalExtension = gGuideConditionalExtension.load(std::memory_order_acquire);
    context.resources = shared ? *shared : CaptureGuideResources(root, cancelled);
    for (size_t id = 0; id < context.resources.people.size(); ++id)
        if (!context.resources.people[id].empty()) context.people[static_cast<int>(id)] = context.resources.people[id];
    for (size_t id = 0; id < context.resources.items.size(); ++id)
        if (!context.resources.items[id].empty()) context.items[static_cast<int>(id)] = context.resources.items[id];
    LoadItemFlagsFromDisk(root + L"\\Data.e5", 33164, 104, 25, 0, context.itemFlags);
    LoadItemFlagsFromDisk(root + L"\\Star.e5", 0, 151, 25, 104, context.itemFlags);
    if (context.diagnostics) {
        *context.diagnostics += context.sourcePath + L": resource-snapshot process=" +
            std::to_wstring(context.resources.processGeneration) + L" generation=" +
            std::to_wstring(context.resources.resourceGeneration) + L" people-origin=" +
            std::to_wstring(static_cast<int>(context.resources.peopleOrigin)) + L" items-origin=" +
            std::to_wstring(static_cast<int>(context.resources.itemOrigin)) + L"\n";
        if (!context.resources.peopleReady || !context.resources.itemsReady)
            *context.diagnostics += context.sourcePath + L": runtime-resource-names-unavailable (using ID fallback)\n";
    }
    context.namesReady = !context.people.empty() || !context.items.empty();
}

std::wstring PersonName(const GuideContext& context, int id) {
    const auto found = context.people.find(id);
    return found == context.people.end() ? std::wstring() : found->second;
}

// A script text/parameter may reference a character by pointer notation
// "*.xx", where xx is the person data number in Data.e5. Resolve only a
// numeric data number and never guess an unknown pointer encoding.
std::wstring ResolvePersonToken(const GuideContext& context, const std::wstring& token) {
    if (token.size() < 3 || token[0] != L'*' || token[1] != L'.') return {};
    int id = 0;
    for (size_t i = 2; i < token.size(); ++i) {
        if (!iswdigit(token[i])) return {};
        id = id * 10 + (token[i] - L'0');
        if (id > 1023) return {};
    }
    const std::wstring name = PersonName(context, id);
    return name == L"空" ? std::wstring() : name;
}

std::wstring ResolvePersonTokens(const GuideContext& context, const std::wstring& text) {
    std::wstring result;
    for (size_t i = 0; i < text.size();) {
        if (i + 1 < text.size() && text[i] == L'*' && text[i + 1] == L'.') {
            size_t end = i + 2;
            while (end < text.size() && iswdigit(text[end])) ++end;
            if (end > i + 2) {
                const std::wstring token = text.substr(i, end - i);
                const std::wstring name = ResolvePersonToken(context, token);
                if (!name.empty()) {
                    result += name;
                    i = end;
                    continue;
                }
                if (context.diagnostics &&
                    context.reportedPointerTokens.emplace(token, true).second)
                    *context.diagnostics += context.sourcePath +
                        L": person-pointer-unresolved: token=" + token + L"\n";
            }
        }
        result += text[i++];
    }
    return result;
}

std::wstring FirstPersonTokenName(const GuideContext& context, const std::wstring& text) {
    for (size_t i = 0; i + 2 < text.size(); ++i) {
        if (text[i] != L'*' || text[i + 1] != L'.') continue;
        size_t end = i + 2;
        while (end < text.size() && iswdigit(text[end])) ++end;
        if (end == i + 2) continue;
        const std::wstring name = ResolvePersonToken(context, text.substr(i, end - i));
        if (!name.empty()) return name;
    }
    return {};
}

std::wstring ConditionPersonName(const GuideContext& context, int id);

const GuideUnit* UnitByBattlefieldNumber(const GuideContext& context, int number) {
    for (const GuideUnit& unit : context.units)
        if (unit.battlefieldNumber == number) return &unit;
    return nullptr;
}

enum class PersonSide { Unknown, Friendly, Enemy };

PersonSide SideForPerson(const GuideContext& context, int id) {
    bool friendly = false;
    bool enemy = false;
    for (const GuideUnit& unit : context.units) {
        if (unit.id != id) continue;
        if (unit.camp == GuideUnit::Camp::Enemy) enemy = true;
        else friendly = true;
    }
    if (enemy && !friendly) return PersonSide::Enemy;
    if (friendly && !enemy) return PersonSide::Friendly;
    return PersonSide::Unknown;
}

std::wstring RetreatConditionText(const GuideContext& context, int id) {
    const std::wstring person = ConditionPersonName(context, id);
    if (person.empty()) return {};
    if (id == 1026 || SideForPerson(context, id) == PersonSide::Enemy) return L"击退" + person;
    if (id == 1024 || id == 1025 || id == 1027 ||
        SideForPerson(context, id) == PersonSide::Friendly) return person + L"撤退";
    // Most HP=0 event tests with no deployment evidence refer to an enemy.
    return L"击退" + person;
}

std::wstring ConditionPersonName(const GuideContext& context, int id) {
    const std::wstring person = PersonName(context, id);
    if (!person.empty()) return person;
    if (id == 1024) return L"任意部队";
    if (id == 1025) return L"我方部队";
    if (id == 1026) return L"敌军部队";
    if (id == 1027) return L"当前行动人物";
    if (id >= 0 && id < 1024) {
        if (context.diagnostics && context.reportedMissingPeople.emplace(id, true).second)
            *context.diagnostics += context.sourcePath + L": person-name-missing: id=" +
                std::to_wstring(id) + L" (using ID fallback)\n";
        return L"武将 " + std::to_wstring(id);
    }
    return {};
}

std::wstring PersonReferenceName(const GuideContext& context,
    const GuideCommand& command, size_t valueIndex, int32_t value) {
    (void)valueIndex;
    if (value >= 0 && value < 1024) {
        const std::wstring name = PersonName(context, static_cast<int>(value));
        if (!name.empty() && name != L"空") return name;
    }
    for (const std::wstring& text : command.texts) {
        const std::wstring name = FirstPersonTokenName(context, text);
        if (!name.empty()) return name;
    }
    return ConditionPersonName(context, static_cast<int>(value));
}

std::wstring PersonReferenceName(const GuideContext& context,
    const GuideCondition& condition, size_t valueIndex, int32_t value) {
    (void)valueIndex;
    if (value >= 0 && value < 1024) {
        const std::wstring name = PersonName(context, static_cast<int>(value));
        if (!name.empty() && name != L"空") return name;
    }
    for (const std::wstring& text : condition.texts) {
        const std::wstring name = FirstPersonTokenName(context, text);
        if (!name.empty()) return name;
    }
    return ConditionPersonName(context, static_cast<int>(value));
}

std::wstring ItemName(const GuideContext& context, int id) {
    const auto found = context.items.find(id);
    return found == context.items.end() ? std::wstring() : found->second;
}

std::wstring ItemDisplayName(const GuideContext& context, int id) {
    const std::wstring item = ItemName(context, id);
    if (!item.empty()) return item;
    if (id >= 0 && id < 256) {
        if (context.diagnostics && context.reportedMissingItems.emplace(id, true).second)
            *context.diagnostics += context.sourcePath + L": item-name-missing: id=" +
                std::to_wstring(id) + L" (using ID fallback)\n";
        return L"道具 " + std::to_wstring(id);
    }
    return {};
}

void AddUnique(std::vector<std::wstring>& values, const std::wstring& value) {
    if (!value.empty() && std::find(values.begin(), values.end(), value) == values.end()) values.push_back(value);
}

template <typename T>
void AddUnique(std::vector<T>& values, const T& value) {
    if (std::find(values.begin(), values.end(), value) == values.end()) values.push_back(value);
}

bool IsKnownPersonName(const GuideContext& context, const std::wstring& name) {
    if (name.empty()) return false;
    for (const auto& person : context.people) if (person.second == name) return true;
    return false;
}

std::vector<std::wstring> ExtractSpeakers(const GuideContext& context, const GuideCommand& command) {
    std::vector<std::wstring> result;
    for (const std::wstring& text : command.texts) {
        for (size_t at = text.find(L'&'); at != std::wstring::npos; at = text.find(L'&', at + 1)) {
            size_t start = at + 1;
            while (start < text.size() && text[start] == L' ') ++start;
            size_t end = start;
            while (end < text.size() && end - start < 12) {
                const wchar_t ch = text[end];
                if (ch == L' ' || ch == L'\r' || ch == L'\n' || ch == L'@' ||
                    ch == L'：' || ch == L':' || ch == L'，' || ch == L'。') break;
                ++end;
            }
            if (end > start) {
                const std::wstring raw = text.substr(start, end - start);
                const std::wstring name = ResolvePersonTokens(context, raw);
                // Dialogue text carries its speaker label independently from
                // the person table. Keep it when the protected runtime table
                // is not ready; dropping the whole dialogue would make a
                // transient name lookup failure look like an empty event.
                if (IsKnownPersonName(context, name) || !name.empty()) AddUnique(result, name);
            }
            at = end;
        }
    }
    return result;
}

std::wstring JoinNames(const std::vector<std::wstring>& values) {
    if (values.empty()) return {};
    if (values.size() == 1) return values[0];
    if (values.size() == 2) return values[0] + L"与" + values[1];
    return values[0] + L"、" + values[1] + L"等人";
}

std::wstring JoinItems(const std::vector<std::wstring>& values) {
    std::wstring result;
    for (size_t i = 0; i < values.size(); ++i) {
        if (i) result += L"、";
        result += values[i];
    }
    return result;
}

bool EndsWith(const std::wstring& value, const wchar_t* suffix) {
    const size_t length = wcslen(suffix);
    return value.size() >= length && value.compare(value.size() - length, length, suffix) == 0;
}

std::wstring WhenLead(const std::wstring& conditions) {
    return conditions + (EndsWith(conditions, L"前") || EndsWith(conditions, L"开始") ? L"，" : L"时，");
}

std::wstring AfterLead(const std::wstring& conditions) {
    return conditions + (EndsWith(conditions, L"前") || EndsWith(conditions, L"开始") ||
        EndsWith(conditions, L"回合") || EndsWith(conditions, L"后") ? L"，" : L"后，");
}

std::wstring GuidePersonDisplay(const GuideContext& context, int id) {
    std::wstring name = PersonName(context, id);
    if (name.empty() || name == L"空") name = ConditionPersonName(context, id);
    return name;
}

const GuideCondition* FindGuideCondition(const std::vector<GuideCondition>& conditions, unsigned id) {
    for (const GuideCondition& condition : conditions)
        if (condition.id == id) return &condition;
    return nullptr;
}

bool HasAdjacentCondition(const std::vector<GuideCondition>& conditions) {
    return std::any_of(conditions.begin(), conditions.end(),
        [](const GuideCondition& condition) { return condition.id == 0x2E; });
}

bool HasDirectNarrativeTrigger(const std::vector<GuideCondition>& conditions) {
    for (const GuideCondition& condition : conditions) {
        if (condition.id == 0x2E || condition.id == 0x25 || condition.id == 0x26 ||
            condition.id == 0x36) return true;
    }
    return false;
}

bool IsGuideTestCondition(unsigned id) {
    switch (id) {
    case 0x04: case 0x05: case 0x12: case 0x13:
    case 0x25: case 0x26: case 0x2E: case 0x36:
    case 0x3F: case 0x40: case 0x41: case 0x42:
    case 0x6E: case 0x79: case 0x7B:
        return true;
    default:
        return false;
    }
}

std::vector<GuideCondition> TopLevelEventConditions(const GuideContext& context,
    size_t event, bool includeAdjacency) {
    std::vector<GuideCondition> result;
    for (const GuideCommand& command : context.commands) {
        if (command.event != event || command.block != command.event) continue;
        if (!IsGuideTestCondition(command.id)) continue;
        if (!includeAdjacency && command.id == 0x2E) continue;
        result.push_back({command.id, command.values, command.texts});
    }
    std::stable_sort(result.begin(), result.end(), [](const GuideCondition& left,
        const GuideCondition& right) {
        if (left.id != right.id) return left.id < right.id;
        if (left.values != right.values) return left.values < right.values;
        return left.texts < right.texts;
    });
    result.erase(std::unique(result.begin(), result.end(), [](const GuideCondition& left,
        const GuideCondition& right) {
        return left.id == right.id && left.values == right.values && left.texts == right.texts;
    }), result.end());
    return result;
}

std::wstring GuideChoiceText(const std::wstring& raw, int branch) {
    if (raw.empty()) return {};
    std::vector<std::wstring> options;
    size_t start = 0;
    while (start <= raw.size()) {
        const size_t end = raw.find(L'\n', start);
        std::wstring line = raw.substr(start, end == std::wstring::npos ? std::wstring::npos : end - start);
        while (!line.empty() && (line.back() == L'\r' || line.back() == L' ')) line.pop_back();
        while (!line.empty() && line.front() == L' ') line.erase(line.begin());
        if (!line.empty()) options.push_back(std::move(line));
        if (end == std::wstring::npos) break;
        start = end + 1;
    }
    if (options.empty()) return {};
    if (branch >= 1 && branch <= static_cast<int>(options.size())) return options[branch - 1];
    if (branch <= 0 && options.size() == 1) return options.front();
    return {};
}

std::wstring ChoiceConditionText(const std::vector<GuideCondition>& conditions) {
    const GuideCondition* text = FindGuideCondition(conditions, 0x12);
    const GuideCondition* branch = FindGuideCondition(conditions, 0x13);
    const bool ask = FindGuideCondition(conditions, 0x04) != nullptr;
    if (!text && !branch && !ask) return {};
    const auto quoted = [](const std::wstring& choice) {
        if (choice.size() >= 2 && choice.front() == L'「' && choice.back() == L'」') return choice;
        return L"「" + choice + L"」";
    };
    if (text && !text->texts.empty()) {
        const int value = branch && !branch->values.empty() ? branch->values[0] : -1;
        const std::wstring choice = GuideChoiceText(text->texts[0], value);
        if (!choice.empty()) return L"选择" + quoted(choice);
        if (text->texts[0].find(L'\n') == std::wstring::npos)
            return L"选择" + quoted(text->texts[0]);
    }
    if (branch && !branch->values.empty())
        return L"选择第 " + std::to_wstring(branch->values[0]) + L" 项";
    return L"选择";
}

bool ParseGuideVariableTest(const GuideCondition& condition, std::vector<int>& left,
    std::vector<int>& right) {
    left.clear();
    right.clear();
    const std::vector<int32_t>& values = condition.values;
    size_t cursor = 0;
    const auto read = [&](std::vector<int>& output) {
        if (cursor >= values.size()) return false;
        const int count = values[cursor++];
        if (count < 0 || count > 4096 ||
            cursor + static_cast<size_t>(count) > values.size()) return false;
        for (int i = 0; i < count; ++i) output.push_back(values[cursor++]);
        return true;
    };
    if (!read(left)) return false;
    if (cursor < values.size() && !read(right)) return false;
    return cursor == values.size();
}

std::wstring GuideOriginCampName(int camp) {
    static const wchar_t* names[] = {
        L"我军", L"友军", L"敌军", L"援军", L"我军及友军", L"敌军及援军", L"全部部队"
    };
    return camp >= 0 && camp < static_cast<int>(_countof(names)) ? names[camp] : std::wstring();
}

std::wstring DescribeGuideVariableOrigin(const GuideContext& context,
    const GuideVariableOrigin& origin) {
    if (origin.kind == GuideVariableTriggerKind::Unknown && !origin.comment.empty())
        return origin.comment;
    const std::wstring first = GuidePersonDisplay(context, origin.personA);
    const std::wstring second = GuidePersonDisplay(context, origin.personB);
    switch (origin.kind) {
    case GuideVariableTriggerKind::Duel:
        if (!first.empty() && !second.empty()) return L"触发" + first + L"与" + second + L"单挑";
        return L"触发单挑";
    case GuideVariableTriggerKind::Dialogue:
        if (origin.speakers.size() >= 2)
            return L"触发" + origin.speakers[0] + L"与" + origin.speakers[1] + L"对话";
        if (origin.speakers.size() == 1) return L"触发" + origin.speakers[0] + L"对话";
        return L"触发对话";
    case GuideVariableTriggerKind::Choice:
        if (origin.choiceText.empty()) return L"选择";
        if (origin.choiceText.size() >= 2 && origin.choiceText.front() == L'「' &&
            origin.choiceText.back() == L'」') return L"选择" + origin.choiceText;
        return L"选择「" + origin.choiceText + L"」";
    case GuideVariableTriggerKind::PersonAlive:
        return first.empty() ? std::wstring() : first + L"存活";
    case GuideVariableTriggerKind::PersonRetreat:
        return first.empty() ? std::wstring() : first + L"撤退";
    case GuideVariableTriggerKind::PersonDeath:
        return first.empty() ? std::wstring() : first + L"死亡";
    case GuideVariableTriggerKind::PersonReach:
        if (first.empty() || origin.x < 0 || origin.y < 0) return {};
        return first + L"到达（" + std::to_wstring(origin.x) + L"，" +
            std::to_wstring(origin.y) + L"）";
    case GuideVariableTriggerKind::Adjacent:
        if (first.empty() || second.empty()) return {};
        return first + L"与" + second + L"相邻";
    case GuideVariableTriggerKind::Turn:
        if (origin.turn < 0) return {};
        if (origin.turnMode == 0) return L"第 " + std::to_wstring(origin.turn) + L" 回合开始";
        if (origin.turnMode == 1) return L"第 " + std::to_wstring(origin.turn) + L" 回合前";
        return L"第 " + std::to_wstring(origin.turn) + L" 回合";
    case GuideVariableTriggerKind::Phase:
        if (origin.phase == 0) return L"我军阶段开始";
        if (origin.phase == 1) return L"友军阶段开始";
        if (origin.phase == 2) return L"敌军阶段开始";
        return {};
    case GuideVariableTriggerKind::Area:
        if (!first.empty() && origin.x1 >= 0 && origin.y1 >= 0 && origin.x2 >= 0 && origin.y2 >= 0)
            return first + L"进入（" + std::to_wstring(origin.x1) + L"，" +
                std::to_wstring(origin.y1) + L"）至（" + std::to_wstring(origin.x2) +
                L"，" + std::to_wstring(origin.y2) + L"）区域";
        if (origin.camp >= 0 && origin.count >= 0) {
            static const wchar_t* comparisons[] = {L"不少于", L"少于", L"等于"};
            const int comparison = origin.comparison >= 0 && origin.comparison <= 2 ?
                origin.comparison : 0;
            return L"战场上的" + GuideOriginCampName(origin.camp) + L"数量" +
                comparisons[comparison] + std::to_wstring(origin.count);
        }
        return {};
    case GuideVariableTriggerKind::Complete:
        return L"完成本关";
    default:
        return {};
    }
}

std::wstring GuideVariableOriginKey(const GuideVariableOrigin& origin) {
    return std::to_wstring(origin.variable) + L"|" + std::to_wstring(origin.scenarioNumber) +
        L"|" + std::to_wstring(static_cast<int>(origin.scenarioKind)) + L"|" +
        std::to_wstring(origin.event) + L"|" + std::to_wstring(origin.block) + L"|" +
        std::to_wstring(static_cast<int>(origin.kind)) + L"|" +
        std::to_wstring(origin.personA) + L"|" + std::to_wstring(origin.personB) + L"|" +
        std::to_wstring(origin.x) + L"|" + std::to_wstring(origin.y) + L"|" +
        std::to_wstring(origin.x1) + L"|" + std::to_wstring(origin.y1) + L"|" +
        std::to_wstring(origin.x2) + L"|" + std::to_wstring(origin.y2) + L"|" +
        std::to_wstring(origin.turn) + L"|" + std::to_wstring(origin.turnMode) + L"|" +
        std::to_wstring(origin.phase) + L"|" + std::to_wstring(origin.camp) + L"|" +
        std::to_wstring(origin.count) + L"|" + std::to_wstring(origin.comparison) + L"|" +
        std::to_wstring(origin.value) + L"|" + std::to_wstring(origin.valueKnown ? 1 : 0) +
        L"|" + origin.choiceText;
}

void FinalizeGuideVariableIndex(GuideVariableIndex& index) {
    std::vector<GuideVariableOrigin> unique;
    unique.reserve(index.origins.size());
    std::unordered_map<std::wstring, bool> seen;
    for (GuideVariableOrigin& origin : index.origins) {
        const std::wstring key = GuideVariableOriginKey(origin);
        if (!seen.emplace(key, true).second) continue;
        unique.push_back(std::move(origin));
    }
    index.origins = std::move(unique);
    index.byVariable.clear();
    for (size_t i = 0; i < index.origins.size(); ++i)
        index.byVariable[index.origins[i].variable].push_back(i);
}

bool ResolveGuideVariableCondition(const GuideContext& context, int variable,
    bool hasExpectedValue, int32_t expectedValue, const GuideCommand* source,
    bool allowCrossScenario, std::wstring& text, std::wstring& canonicalKey,
    bool allowSameEventOrigin = false) {
    text.clear();
    canonicalKey.clear();
    if (!context.variableIndex || variable < 0) return false;
    const auto found = context.variableIndex->byVariable.find(variable);
    if (found == context.variableIndex->byVariable.end()) return false;
    bool hasSameScenarioWrite = false;
    if (context.scenarioNumber >= 0) {
        for (size_t index : found->second)
            if (context.variableIndex->origins[index].scenarioNumber == context.scenarioNumber) {
                hasSameScenarioWrite = true;
                break;
            }
    }
    std::vector<const GuideVariableOrigin*> candidates;
    for (size_t index : found->second) {
        const GuideVariableOrigin& origin = context.variableIndex->origins[index];
        if (context.scenarioNumber >= 0 && origin.scenarioNumber > context.scenarioNumber) continue;
        if (!allowSameEventOrigin && source && context.scenarioNumber >= 0 &&
            origin.scenarioNumber == context.scenarioNumber &&
            origin.scenarioKind == context.scenarioKind && origin.event == source->event) continue;
        if (hasExpectedValue && origin.valueKnown && origin.value != expectedValue) continue;
        candidates.push_back(&origin);
    }
    if (context.scenarioNumber >= 0) {
        if (hasSameScenarioWrite) {
            std::vector<const GuideVariableOrigin*> narrowed;
            for (const GuideVariableOrigin* origin : candidates)
                if (origin->scenarioNumber == context.scenarioNumber) narrowed.push_back(origin);
            candidates.swap(narrowed);
        } else {
            if (!allowCrossScenario) return false;
            int onlyNumber = -1000000;
            for (const GuideVariableOrigin* origin : candidates) {
                if (onlyNumber < -999999) onlyNumber = origin->scenarioNumber;
                else if (origin->scenarioNumber != onlyNumber) return false;
            }
            if (onlyNumber < 0 || onlyNumber >= context.scenarioNumber) return false;
        }
    }
    if (candidates.empty()) {
        if (context.diagnostics && context.reportedVariableOrigins.emplace(variable, true).second)
            *context.diagnostics += context.sourcePath + L": variable-origin-unresolved: var=" +
                std::to_wstring(variable) + L"\n";
        return false;
    }
    std::vector<std::wstring> descriptions;
    for (const GuideVariableOrigin* origin : candidates) {
        const std::wstring description = DescribeGuideVariableOrigin(context, *origin);
        if (!description.empty() && std::find(descriptions.begin(), descriptions.end(), description) ==
            descriptions.end()) descriptions.push_back(description);
    }
    if (descriptions.empty()) return false;
    if (descriptions.size() > 1) {
        if (candidates.size() != 1) {
            if (context.diagnostics && context.reportedVariableOrigins.emplace(variable, true).second)
                *context.diagnostics += context.sourcePath + L": variable-origin-ambiguous: var=" +
                    std::to_wstring(variable) + L" origins=" + std::to_wstring(candidates.size()) + L"\n";
            return false;
        }
        descriptions.resize(1);
    }
    const GuideVariableOrigin* chosen = nullptr;
    for (const GuideVariableOrigin* origin : candidates) {
        if (DescribeGuideVariableOrigin(context, *origin) == descriptions.front()) {
            chosen = origin;
            break;
        }
    }
    if (!chosen) return false;
    text = descriptions.front();
    if (context.scenarioNumber >= 0 && chosen->scenarioNumber >= 0 &&
        chosen->scenarioNumber != context.scenarioNumber) {
        text = L"第 " + std::wstring(chosen->scenarioNumber < 10 ? L"0" : L"") +
            std::to_wstring(chosen->scenarioNumber) + L" 关" + text;
    }
    canonicalKey = L"#var:" + std::to_wstring(chosen->scenarioNumber) + L":" +
        std::to_wstring(static_cast<int>(chosen->scenarioKind)) + L":" +
        std::to_wstring(chosen->event) + L":" + std::to_wstring(static_cast<int>(chosen->kind)) +
        L":" + std::to_wstring(chosen->personA) + L":" + std::to_wstring(chosen->personB) +
        L":" + std::to_wstring(chosen->x) + L":" + std::to_wstring(chosen->y) +
        L":" + chosen->choiceText;
    return true;
}

std::wstring VariableDisplayText(const GuideContext& context, int variable) {
    std::wstring text = L"变量" + std::to_wstring(variable);
    if (context.variableIndex) {
        const auto found = context.variableIndex->byVariable.find(variable);
        if (found != context.variableIndex->byVariable.end()) {
            for (size_t index : found->second) {
                const GuideVariableOrigin& origin = context.variableIndex->origins[index];
                if (!origin.valueKnown) continue;
                if (origin.value != 0) text += L"+" + std::to_wstring(origin.value);
                break;
            }
        }
    }
    return text;
}

std::wstring VariableListText(const GuideContext& context, const std::vector<int>& variables,
    const wchar_t* separator) {
    std::wstring text;
    for (int variable : variables) {
        if (!text.empty()) text += separator;
        text += VariableDisplayText(context, variable);
    }
    return text;
}

std::wstring UnresolvedVariableText(const GuideContext& context,
    const GuideCondition& condition) {
    if (condition.id == 0x05) {
        std::vector<int> left;
        std::vector<int> right;
        if (!ParseGuideVariableTest(condition, left, right)) return L"变量条件";
        const std::wstring leftText = VariableListText(context, left, L"、");
        const std::wstring rightText = VariableListText(context, right, L"、");
        if (!leftText.empty() && !rightText.empty()) {
            if (left.size() == 1 && right.size() == 1) return leftText + L"=" + rightText;
            return L"变量[" + leftText + L"]与变量[" + rightText + L"]比较";
        }
        return leftText.empty() ? rightText : leftText;
    }
    if (condition.id == 0x79 && condition.values.size() >= 5) {
        std::wstring text = L"变量" + std::to_wstring(condition.values[1]);
        if ((condition.values[2] == 0 || condition.values[2] == 1) && condition.values[4] != 0)
            text += L"+" + std::to_wstring(condition.values[4]);
        return text;
    }
    return L"变量条件";
}

bool VariableWrittenInEvent(const GuideContext& context, int variable, size_t event) {
    if (!context.variableIndex || variable < 0) return false;
    const auto found = context.variableIndex->byVariable.find(variable);
    if (found == context.variableIndex->byVariable.end()) return false;
    for (size_t index : found->second) {
        const GuideVariableOrigin& origin = context.variableIndex->origins[index];
        if (origin.event == event && origin.scenarioNumber == context.scenarioNumber &&
            origin.scenarioKind == context.scenarioKind) return true;
    }
    return false;
}

std::wstring DuelSelfKey(int first, int second) {
    if (first < 0 || second < 0) return {};
    if (first > second) std::swap(first, second);
    return L"duel:" + std::to_wstring(first) + L":" + std::to_wstring(second);
}

std::wstring DuelSelfKey(const GuideCommand& duel) {
    if (duel.values.size() < 2) return {};
    return DuelSelfKey(duel.values[0], duel.values[1]);
}

std::wstring DialogueSelfKey(std::vector<std::wstring> speakers) {
    if (speakers.size() != 2) return {};
    std::sort(speakers.begin(), speakers.end());
    return L"talk:" + speakers[0] + L"|" + speakers[1];
}

std::wstring OriginSelfKey(const GuideVariableOrigin& origin) {
    if (origin.kind == GuideVariableTriggerKind::Duel)
        return DuelSelfKey(origin.personA, origin.personB);
    if (origin.kind == GuideVariableTriggerKind::Dialogue)
        return DialogueSelfKey(origin.speakers);
    return {};
}

bool VariableOnlyMatchesSelf(const GuideContext& context, int variable,
    const std::wstring& selfKey) {
    if (selfKey.empty() || variable < 0 || !context.variableIndex) return false;
    const auto found = context.variableIndex->byVariable.find(variable);
    if (found == context.variableIndex->byVariable.end()) return false;
    bool matched = false;
    for (size_t index : found->second) {
        const std::wstring key = OriginSelfKey(context.variableIndex->origins[index]);
        if (key.empty() || key != selfKey) return false;
        matched = true;
    }
    return matched;
}

std::wstring VariableComparisonText(const GuideContext& context,
    const GuideCondition& condition, const GuideCommand* source, bool allowCrossScenario,
    bool skipSameEventVariables, const std::wstring& selfKey = std::wstring()) {
    std::vector<int> left, right;
    if (!ParseGuideVariableTest(condition, left, right)) return L"变量条件";
    struct Side {
        bool external = false;
        std::vector<int> vars;
        std::vector<std::wstring> descriptions;
        std::vector<int> unresolved;
    };
    const auto collect = [&](const std::vector<int>& variables, Side& side) {
        for (int variable : variables) {
            if (VariableOnlyMatchesSelf(context, variable, selfKey)) continue;
            if (skipSameEventVariables && source &&
                VariableWrittenInEvent(context, variable, source->event)) continue;
            side.external = true;
            side.vars.push_back(variable);
            std::wstring part, canonical;
            if (ResolveGuideVariableCondition(context, variable, false, 0, source,
                allowCrossScenario, part, canonical, !skipSameEventVariables))
                AddUnique(side.descriptions, part);
            else
                side.unresolved.push_back(variable);
        }
    };
    Side leftSide, rightSide;
    collect(left, leftSide);
    collect(right, rightSide);
    if (!leftSide.external && !rightSide.external) return {};
    // Script opcode 0x05 is an AND of two variable lists: every variable in
    // the first list must be non-zero, and every variable in the second list
    // must be zero.  Rendering both lists as positive events produced
    // impossible text such as "我军阶段开始且敌军阶段开始"; the cleared side
    // must stay explicitly negative.
    const bool anyDescription = !leftSide.descriptions.empty() ||
        !rightSide.descriptions.empty();
    // A variable origin only records where the flag was written.  On the
    // positive side it therefore means "the phase already happened", not
    // "that phase starts now"; keep it distinct from a direct 0x40 trigger.
    const auto positiveText = [](const std::wstring& description) {
        static const std::wstring phase = L"阶段开始";
        if (description.size() > phase.size() &&
            description.compare(description.size() - phase.size(), phase.size(), phase) == 0)
            return L"已进入" + description.substr(0, description.size() - phase.size()) + L"阶段";
        static const std::wstring turn = L"回合开始";
        if (description.size() > turn.size() &&
            description.compare(description.size() - turn.size(), turn.size(), turn) == 0)
            return description.substr(0, description.size() - 2) + L"已开始";
        return description;
    };
    const auto sideText = [&](const Side& side, bool cleared) {
        std::wstring text;
        for (const std::wstring& description : side.descriptions) {
            if (cleared && std::find(leftSide.descriptions.begin(),
                leftSide.descriptions.end(), description) != leftSide.descriptions.end())
                continue;
            std::wstring part = cleared ? description + L"未发生" : positiveText(description);
            if (!text.empty()) text += L"且";
            text += part;
        }
        if (!anyDescription) {
            for (int variable : side.vars) {
                std::wstring part = L"变量" + std::to_wstring(variable);
                if (cleared) part += L"为0";
                if (!text.empty()) text += L"且";
                text += part;
            }
        }
        return text;
    };
    std::wstring text = sideText(leftSide, false);
    const std::wstring cleared = sideText(rightSide, true);
    if (!cleared.empty()) {
        if (!text.empty()) text += L"且";
        text += cleared;
    }
    return text;
}

std::wstring RawGuideConditionPart(const GuideCondition& condition) {
    std::wstring key = L"[" + std::to_wstring(condition.id) + L":";
    for (int32_t value : condition.values) key += std::to_wstring(value) + L",";
    for (const std::wstring& text : condition.texts)
        key += L"t" + std::to_wstring(text.size()) + L":" + text;
    return key + L"]";
}

std::wstring GuideConditionMergeKey(const GuideContext& context,
    const std::vector<GuideCondition>& conditions, const GuideCommand* source) {
    std::wstring key = L"#event:" + std::to_wstring(source ? source->event : 0) + L"|";
    const bool allowCross = !HasDirectNarrativeTrigger(conditions);
    for (const GuideCondition& condition : conditions) {
        if (condition.id == 0x05) {
            std::vector<int> left, right;
            if (!ParseGuideVariableTest(condition, left, right) ||
                (!left.empty() && !right.empty())) {
                // A two-sided comparison is identified by its actual variable
                // pair.  Concatenating both origins would merge unrelated
                // comparisons into one key.
                key += RawGuideConditionPart(condition);
                continue;
            }
            std::wstring resolved;
            for (int variable : left.empty() ? right : left) {
                std::wstring part, canonical;
                if (ResolveGuideVariableCondition(context, variable, false, 0, source,
                    allowCross, part, canonical)) resolved += canonical;
            }
            key += resolved.empty() ? RawGuideConditionPart(condition) : resolved;
        } else if (condition.id == 0x79 && condition.values.size() >= 5) {
            std::wstring part, canonical;
            const bool constant = condition.values[2] == 0 || condition.values[2] == 1;
            if (ResolveGuideVariableCondition(context, condition.values[1], constant,
                condition.values[4], source, allowCross, part, canonical)) {
                key += canonical;
            } else {
                key += RawGuideConditionPart(condition);
            }
        } else {
            key += RawGuideConditionPart(condition);
        }
    }
    return key;
}

void EventRetreatOrDeath(const GuideContext& context, size_t event, int personId,
    bool& death, bool& retreat) {
    death = false;
    retreat = false;
    for (const GuideCommand& command : context.commands) {
        if (command.id != 0x53 || command.event != event || command.values.size() < 8) continue;
        int target = -1;
        if (command.values[0] == 0) {
            target = command.values[1];
        } else if (command.values[0] == 1) {
            const GuideUnit* unit = UnitByBattlefieldNumber(context, command.values[2]);
            if (unit) target = unit->id;
        }
        if (target < 0) continue;
        bool matches = target == personId;
        if (personId == 1025) matches = SideForPerson(context, target) == PersonSide::Friendly;
        else if (personId == 1026) matches = SideForPerson(context, target) == PersonSide::Enemy;
        if (!matches) continue;
        if (command.values[7] != 0) death = true;
        else retreat = true;
    }
}

std::wstring RetreatOrDeathConditionText(const GuideContext& context,
    const GuideCommand* source, int id, const std::wstring& person) {
    if (source) {
        bool death = false;
        bool retreat = false;
        EventRetreatOrDeath(context, source->event, id, death, retreat);
        if (death) return person + L"死亡";
        if (retreat) return person + L"撤退";
    }
    return RetreatConditionText(context, id);
}

bool ParseGuideIndexName(const wchar_t* name, wchar_t& kind, int& number) {
    if (!name || (name[0] != L'R' && name[0] != L'r' && name[0] != L'S' && name[0] != L's') ||
        name[1] != L'_') return false;
    const wchar_t* cursor = name + 2;
    int parsed = 0;
    int digits = 0;
    while (iswdigit(*cursor) && digits < 4) {
        parsed = parsed * 10 + (*cursor - L'0');
        ++cursor;
        ++digits;
    }
    if (!digits || parsed > 999 || _wcsicmp(cursor, L".eex") != 0) return false;
    kind = static_cast<wchar_t>(towupper(name[0]));
    number = parsed;
    return true;
}

struct GuideIndexFile {
    std::wstring path;
    wchar_t kind = 0;
    int number = -1;
    uint64_t size = 0;
    uint64_t write = 0;
};

bool CollectGuideIndexFiles(const std::wstring& root, std::vector<GuideIndexFile>& files) {
    files.clear();
    const wchar_t* patterns[] = {L"R_*.eex", L"S_*.eex"};
    const wchar_t kinds[] = {L'R', L'S'};
    for (size_t pattern = 0; pattern < _countof(patterns); ++pattern) {
        const std::wstring path = root + L"\\RS\\" + patterns[pattern];
        WIN32_FIND_DATAW data = {};
        HANDLE find = FindFirstFileW(path.c_str(), &data);
        if (find == INVALID_HANDLE_VALUE) {
            const DWORD code = GetLastError();
            if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) continue;
            return false;
        }
        do {
            if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            wchar_t kind = 0;
            int number = -1;
            if (!ParseGuideIndexName(data.cFileName, kind, number) || kind != kinds[pattern]) continue;
            GuideIndexFile file;
            file.path = root + L"\\RS\\" + data.cFileName;
            file.kind = kind;
            file.number = number;
            file.size = (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
            file.write = (static_cast<uint64_t>(data.ftLastWriteTime.dwHighDateTime) << 32) |
                data.ftLastWriteTime.dwLowDateTime;
            files.push_back(std::move(file));
        } while (FindNextFileW(find, &data));
        FindClose(find);
    }
    std::sort(files.begin(), files.end(), [](const GuideIndexFile& left, const GuideIndexFile& right) {
        if (left.number != right.number) return left.number < right.number;
        return left.kind < right.kind;
    });
    return true;
}

uint64_t GuideIndexSignature(const std::vector<GuideIndexFile>& files) {
    uint64_t hash = 1469598103934665603ull;
    const auto mix = [&](uint64_t value) {
        hash ^= value;
        hash *= 1099511628211ull;
    };
    for (const GuideIndexFile& file : files) {
        for (wchar_t ch : file.path) mix(static_cast<uint64_t>(ch));
        mix(file.size);
        mix(file.write);
        mix(static_cast<uint64_t>(file.number));
        mix(static_cast<uint64_t>(file.kind));
    }
    return hash;
}

int GuideBattlefieldPerson(const std::vector<GuideCommand>& commands, int number) {
    if (number < 0) return -1;
    if (number >= 20 && number < 40) {
        for (const GuideCommand& command : commands) {
            if (command.id != 0x46 || command.values.size() != 11u * 20u) continue;
            const size_t base = static_cast<size_t>(number - 20) * 11u;
            if (base < command.values.size()) return command.values[base];
        }
    }
    if (number >= 60 && number < 140) {
        for (const GuideCommand& command : commands) {
            if (command.id != 0x47 || command.values.size() != 12u * 80u) continue;
            const size_t base = static_cast<size_t>(number - 60) * 12u;
            if (base < command.values.size()) return command.values[base];
        }
    }
    int slot = 0;
    for (const GuideCommand& command : commands) {
        if (command.id != 0x4B || command.values.empty()) continue;
        if (slot == number) return command.values[0];
        ++slot;
    }
    return -1;
}

struct GuideIndexNarrative {
    bool hasDuel = false;
    int duelA = -1;
    int duelB = -1;
    size_t firstDuel = SIZE_MAX;
    bool hasDialogue = false;
    size_t firstDialogue = SIZE_MAX;
    std::vector<std::wstring> speakers;
    std::unordered_map<int, bool> death;
};

bool IsGuideIndexDialogue(unsigned id) {
    return id == 0x14 || id == 0x15 || id == 0x16 || id == 0x63 || id == 0x69;
}

void CollectGuideIndexNarrative(const GuideContext& namesContext,
    const std::vector<const GuideCommand*>& commands, const std::vector<GuideCommand>& all,
    GuideIndexNarrative& narrative) {
    for (const GuideCommand* pointer : commands) {
        const GuideCommand& command = *pointer;
        if (command.id == 0x68 && command.values.size() >= 2) {
            narrative.hasDuel = true;
            narrative.duelA = command.values[0];
            narrative.duelB = command.values[1];
            if (narrative.firstDuel == SIZE_MAX) narrative.firstDuel = command.ordinal;
        } else if (IsGuideIndexDialogue(command.id)) {
            narrative.hasDialogue = true;
            if (narrative.firstDialogue == SIZE_MAX) narrative.firstDialogue = command.ordinal;
            if (command.id == 0x15 && command.values.size() >= 2) {
                AddUnique(narrative.speakers, PersonReferenceName(namesContext, command, 0, command.values[0]));
                AddUnique(narrative.speakers, PersonReferenceName(namesContext, command, 1, command.values[1]));
            }
            for (const std::wstring& speaker : ExtractSpeakers(namesContext, command))
                AddUnique(narrative.speakers, speaker);
        } else if (command.id == 0x53 && command.values.size() >= 8) {
            int target = -1;
            if (command.values[0] == 0) target = command.values[1];
            else if (command.values[0] == 1) target = GuideBattlefieldPerson(all, command.values[2]);
            if (target >= 0) {
                const bool death = command.values[7] != 0;
                auto found = narrative.death.find(target);
                if (found == narrative.death.end()) narrative.death[target] = death;
                else found->second = found->second || death;
            }
        }
    }
}

bool DecodeGuideVariableWrite(const GuideCommand& command, int& variable,
    bool& valueKnown, int32_t& value) {
    variable = -1;
    valueKnown = false;
    value = 0;
    const auto& values = command.values;
    if (command.id == 0x0B) {
        if (values.size() < 2) return false;
        variable = values[0];
        value = values[1];
        valueKnown = true;
    } else if (command.id == 0x78) {
        if (values.size() < 4 || values[1] != 0 || (values[2] != 0 && values[2] != 1)) return false;
        variable = values[0];
        value = values[3];
        valueKnown = true;
    } else if (command.id == 0x77) {
        if (values.size() < 5 || values[0] != 2) return false;
        variable = values[1];
        if (values[2] < 3 && values[3] == 0) {
            value = values[4];
            valueKnown = true;
        }
    } else {
        return false;
    }
    return variable >= 0 && variable < 4096;
}

std::wstring CleanGuideComment(const std::wstring& raw) {
    std::wstring text;
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == L'[' && i + 1 < raw.size() && raw[i + 1] == L'C') {
            i += 2;
            while (i < raw.size() &&
                ((raw[i] >= L'0' && raw[i] <= L'9') ||
                 (raw[i] >= L'A' && raw[i] <= L'Z') ||
                 (raw[i] >= L'a' && raw[i] <= L'z'))) ++i;
            if (i < raw.size() && raw[i] == L']') ++i;
            --i;
            continue;
        }
        if (raw[i] == L'\r' || raw[i] == L'\n') break;
        if (raw[i] >= L' ') text += raw[i];
    }
    while (!text.empty() && text.front() == L' ') text.erase(text.begin());
    while (!text.empty() && text.back() == L' ') text.pop_back();
    if (text.size() > 24) text.resize(24);
    return text;
}

void BuildGuideVariableIndexFromCommands(const std::vector<GuideCommand>& commands,
    wchar_t scenarioKind, int scenarioNumber, const GuideContext& namesContext,
    GuideVariableIndex& index) {
    std::unordered_map<size_t, std::vector<const GuideCommand*>> events;
    for (const GuideCommand& command : commands) events[command.event].push_back(&command);
    for (auto& entry : events) {
        const std::vector<const GuideCommand*>& eventCommands = entry.second;
        GuideIndexNarrative narrative;
        CollectGuideIndexNarrative(namesContext, eventCommands, commands, narrative);
        std::wstring currentChoice;
        std::wstring pendingComment;
        int currentBranch = -1;
        for (const GuideCommand* pointer : eventCommands) {
            const GuideCommand& command = *pointer;
            if (command.id == 0x02 || command.id == 0x15 || command.id == 0x16) {
                for (const std::wstring& text : command.texts) {
                    const std::wstring cleaned = CleanGuideComment(text);
                    if (!cleaned.empty()) pendingComment = cleaned;
                }
                continue;
            }
            if (command.id == 0x12 && !command.texts.empty()) {
                currentChoice = command.texts[0];
                currentBranch = -1;
            } else if (command.id == 0x13 && !command.values.empty()) {
                currentBranch = command.values[0];
            }
            int variable = -1;
            bool valueKnown = false;
            int32_t value = 0;
            if (!DecodeGuideVariableWrite(command, variable, valueKnown, value)) continue;
            GuideVariableOrigin origin;
            origin.variable = variable;
            origin.value = value;
            origin.valueKnown = valueKnown;
            origin.scenarioKind = scenarioKind;
            origin.scenarioNumber = scenarioNumber;
            origin.event = command.event;
            origin.block = command.block;
            origin.ordinal = command.ordinal;
            origin.conditions = command.conditions;
            origin.comment = pendingComment;
            const bool duelBefore = narrative.firstDuel != SIZE_MAX &&
                narrative.firstDuel < command.ordinal;
            const bool dialogueBefore = narrative.firstDialogue != SIZE_MAX &&
                narrative.firstDialogue < command.ordinal;
            const GuideCondition* adjacent = FindGuideCondition(command.conditions, 0x2E);
            const GuideCondition* status = FindGuideCondition(command.conditions, 0x36);
            const GuideCondition* reach = FindGuideCondition(command.conditions, 0x25);
            const GuideCondition* area = FindGuideCondition(command.conditions, 0x26);
            const GuideCondition* turn = FindGuideCondition(command.conditions, 0x3F);
            const GuideCondition* phase = FindGuideCondition(command.conditions, 0x40);
            const GuideCondition* camp = FindGuideCondition(command.conditions, 0x41);
            const GuideCondition* complete = FindGuideCondition(command.conditions, 0x42);
            const GuideCondition* choiceText = FindGuideCondition(command.conditions, 0x12);
            const GuideCondition* choiceBranch = FindGuideCondition(command.conditions, 0x13);
            const bool choice = choiceText || choiceBranch ||
                FindGuideCondition(command.conditions, 0x04) != nullptr;
            if (adjacent && adjacent->values.size() >= 2) {
                origin.personA = adjacent->values[0];
                origin.personB = adjacent->values[1];
                if (duelBefore || narrative.hasDuel) {
                    origin.kind = GuideVariableTriggerKind::Duel;
                    if (narrative.duelA >= 0) origin.personA = narrative.duelA;
                    if (narrative.duelB >= 0) origin.personB = narrative.duelB;
                } else if (dialogueBefore || narrative.hasDialogue) {
                    origin.kind = GuideVariableTriggerKind::Dialogue;
                    origin.speakers = narrative.speakers;
                } else {
                    origin.kind = GuideVariableTriggerKind::Adjacent;
                }
            } else if (status && status->values.size() >= 4 && status->values[1] == 7) {
                origin.personA = status->values[0];
                if ((status->values[2] == 0 && status->values[3] == 2) ||
                    (status->values[2] == 1 && status->values[3] == 1)) {
                    const auto fate = narrative.death.find(origin.personA);
                    origin.kind = fate != narrative.death.end() && fate->second ?
                        GuideVariableTriggerKind::PersonDeath : GuideVariableTriggerKind::PersonRetreat;
                } else if (status->values[2] == 1 && status->values[3] == 0) {
                    origin.kind = GuideVariableTriggerKind::PersonAlive;
                }
            } else if (reach && reach->values.size() >= 3) {
                origin.kind = GuideVariableTriggerKind::PersonReach;
                origin.personA = reach->values[0];
                origin.x = reach->values[1];
                origin.y = reach->values[2];
            } else if (area && area->values.size() >= 5) {
                origin.kind = GuideVariableTriggerKind::Area;
                origin.personA = area->values[0];
                origin.x1 = area->values[1];
                origin.y1 = area->values[2];
                origin.x2 = area->values[3];
                origin.y2 = area->values[4];
            } else if (choice) {
                origin.kind = GuideVariableTriggerKind::Choice;
                int branch = choiceBranch && !choiceBranch->values.empty() ?
                    choiceBranch->values[0] : currentBranch;
                const std::wstring raw = choiceText && !choiceText->texts.empty() ?
                    choiceText->texts[0] : currentChoice;
                origin.choiceText = GuideChoiceText(raw, branch);
            } else if (duelBefore || narrative.hasDuel) {
                origin.kind = GuideVariableTriggerKind::Duel;
                origin.personA = narrative.duelA;
                origin.personB = narrative.duelB;
            } else if (dialogueBefore || narrative.hasDialogue) {
                origin.kind = GuideVariableTriggerKind::Dialogue;
                origin.speakers = narrative.speakers;
            } else if (turn && turn->values.size() >= 2) {
                origin.kind = GuideVariableTriggerKind::Turn;
                origin.turn = turn->values[0];
                origin.turnMode = turn->values[1];
            } else if (phase && !phase->values.empty()) {
                origin.kind = GuideVariableTriggerKind::Phase;
                origin.phase = phase->values[0];
            } else if (camp && camp->values.size() >= 4) {
                origin.kind = GuideVariableTriggerKind::Area;
                origin.camp = camp->values[0];
                origin.count = camp->values[1];
                origin.comparison = camp->values[2];
            } else if (complete) {
                origin.kind = GuideVariableTriggerKind::Complete;
            }
            if (origin.kind == GuideVariableTriggerKind::Unknown && origin.comment.empty()) continue;
            index.origins.push_back(std::move(origin));
        }
    }
}

std::shared_ptr<GuideVariableIndex> BuildGuideVariableIndex(const std::wstring& root,
    const GuideContext& namesContext, const std::atomic<bool>* cancelled) {
    auto index = std::make_shared<GuideVariableIndex>();
    std::vector<GuideIndexFile> files;
    if (!CollectGuideIndexFiles(root, files)) return index;
    for (const GuideIndexFile& file : files) {
        if (cancelled && cancelled->load()) return index;
        std::vector<unsigned char> bytes;
        std::vector<GuideCommand> commands;
        if (!ReadFileBytes(file.path, bytes) || !ParseEex(bytes, commands, cancelled)) continue;
        BuildGuideVariableIndexFromCommands(commands, file.kind, file.number, namesContext, *index);
    }
    FinalizeGuideVariableIndex(*index);
    return index;
}

void EnsureGuideVariableIndex(const std::wstring& root, GuideContext& context,
    const std::atomic<bool>* cancelled) {
    static std::mutex lock;
    static std::wstring cachedRoot;
    static uint64_t cachedSignature = 0;
    static std::shared_ptr<const GuideVariableIndex> cached;
    std::vector<GuideIndexFile> files;
    if (!CollectGuideIndexFiles(root, files)) return;
    const uint64_t signature = GuideIndexSignature(files);
    std::lock_guard<std::mutex> guard(lock);
    if (cached && cachedRoot == root && cachedSignature == signature) {
        context.variableIndex = cached;
        return;
    }
    std::shared_ptr<GuideVariableIndex> index = BuildGuideVariableIndex(root, context, cancelled);
    if (!index || (cancelled && cancelled->load())) return;
    cachedRoot = root;
    cachedSignature = signature;
    cached = index;
    context.variableIndex = cached;
}

std::wstring PolicyName(int value) {
    static const wchar_t* names[] = {
        L"被动出击", L"主动出击", L"坚守原地", L"攻击指定武将",
        L"前往指定地点", L"跟随指定武将", L"撤往指定地点", L"玩家可控"
    };
    return value >= 0 && value < static_cast<int>(_countof(names)) ? names[value] : L"";
}

bool ParseConditionalFields(const std::wstring& text, size_t count,
    std::vector<unsigned>& values) {
    values.clear();
    size_t cursor = 0;
    while (values.size() < count) {
        const size_t start = cursor;
        unsigned value = 0;
        while (cursor < text.size() && text[cursor] >= L'0' && text[cursor] <= L'9') {
            const unsigned digit = static_cast<unsigned>(text[cursor] - L'0');
            if (value > (65535u - digit) / 10u) return false;
            value = value * 10u + digit;
            ++cursor;
        }
        if (cursor == start) return false;
        values.push_back(value);
        if (values.size() == count) return cursor == text.size();
        if (cursor >= text.size() || text[cursor++] != L',') return false;
    }
    return cursor == text.size();
}

std::wstring ConditionalUnitName(const GuideContext& context, unsigned mode, unsigned id) {
    if (mode == 0 && id <= 1023) return ConditionPersonName(context, static_cast<int>(id));
    // Mode 1 names a live tactical slot.  Its occupant can change after a
    // reinforcement, so expose the slot without inventing a static person ID.
    if (mode == 1 && id <= 249) return L"战场槽位 " + std::to_wstring(id) + L" 的部队";
    return {};
}

bool RenderConditionalExtension(const GuideContext& context, const GuideCondition& condition,
    std::wstring& text) {
    text.clear();
    if (!context.conditionalExtension || condition.id != 0x7B ||
        condition.values.size() != 1 || condition.texts.size() != 1) return false;
    const int branch = condition.values[0];
    std::vector<unsigned> fields;
    const auto parse = [&](size_t count) {
        return ParseConditionalFields(condition.texts[0], count, fields);
    };
    if (branch == 1) {
        if (!parse(3) || fields[0] > 255) return false;
        if (fields[2] == 0) {
            const std::wstring item = ItemDisplayName(context, static_cast<int>(fields[0]));
            text = item + L"在行囊与已加入我军人物装备中的总数不少于 " + std::to_wstring(fields[1]);
        } else if (fields[2] == 1) {
            const int extendedId = static_cast<int>(fields[0] + 256);
            const std::wstring item = ItemName(context, extendedId);
            if (item.empty() && context.diagnostics &&
                context.reportedMissingItems.emplace(extendedId, true).second)
                *context.diagnostics += context.sourcePath + L": item-name-missing: id=" +
                    std::to_wstring(extendedId) + L" (using ID fallback)\n";
            text = (item.empty() ? L"扩展消耗品 " + std::to_wstring(fields[0]) : item) +
                L"的持有数量不少于 " + std::to_wstring(fields[1]);
        } else return false;
    } else if (branch == 2) {
        if (!parse(2) || fields[0] > 1023 || fields[1] > 1) return false;
        text = PersonReferenceName(context, condition, 0, static_cast<int32_t>(fields[0])) +
            (fields[1] ? L"已加入我军" : L"尚未加入我军");
    } else if (branch == 3) {
        if (!parse(3) || fields[0] > 1 || fields[2] >= 255) return false;
        const std::wstring person = ConditionalUnitName(context, fields[0], fields[1]);
        if (person.empty()) return false;
        text = person + L"已在场且所在位置的地形编号为 " + std::to_wstring(fields[2]);
    } else if (branch == 4) {
        if (!parse(1) || fields[0] > 4) return false;
        text = L"当前天气编号为 " + std::to_wstring(fields[0]);
    } else if (branch == 5) {
        if (!parse(4) || fields[0] > 1 || fields[1] > 1023 ||
            fields[2] < 1 || fields[2] > 4 || fields[3] > 1) return false;
        const std::wstring person = ConditionalUnitName(context, fields[0], fields[1]);
        if (person.empty()) return false;
        static const wchar_t* statuses[] = {L"麻痹", L"封咒", L"混乱", L"中毒"};
        text = person + (fields[3] ? L"处于" : L"未处于") + statuses[fields[2] - 1] + L"状态";
    } else return false;
    return !text.empty();
}

bool RenderConditions(const GuideContext& context, const std::vector<GuideCondition>& conditions,
    std::wstring& text, bool& simpleAdjacent, std::pair<int, int>& adjacentPeople,
    const GuideCommand* source = nullptr, bool allowCrossScenario = true,
    bool skipSameEventVariables = true, const std::wstring& selfKey = std::wstring()) {
    if (conditions.empty()) return false;
    std::vector<std::wstring> parts;
    const auto addPart = [&](std::wstring part) {
        if (!part.empty() && std::find(parts.begin(), parts.end(), part) == parts.end())
            parts.push_back(std::move(part));
    };
    const std::wstring choiceText = ChoiceConditionText(conditions);
    const bool allowCross = allowCrossScenario && !HasDirectNarrativeTrigger(conditions);
    bool choiceAdded = false;
    simpleAdjacent = conditions.size() == 1 && conditions[0].id == 0x2E;
    adjacentPeople = {-1, -1};
    int minimumTurn = -1;
    int beforeTurn = -1;
    std::vector<int> exactTurns;
    std::vector<int> phases;
    for (const GuideCondition& condition : conditions) {
        const std::vector<int32_t>& values = condition.values;
        if (condition.id == 0x7B) {
            std::wstring extended;
            if (!RenderConditionalExtension(context, condition, extended)) {
                extended = L"满足尚未解析的扩展条件（0x7B）";
            }
            addPart(std::move(extended));
        } else if (condition.id == 0x2E && values.size() >= 2) {
            const std::wstring first = PersonReferenceName(context, condition, 0, values[0]);
            const std::wstring second = PersonReferenceName(context, condition, 1, values[1]);
            if (first.empty() || second.empty()) return false;
            addPart(first + L"与" + second + L"相邻");
            adjacentPeople = {values[0], values[1]};
        } else if (condition.id == 0x25 && values.size() >= 3) {
            const std::wstring person = PersonReferenceName(context, condition, 0, values[0]);
            if (person.empty() || values[1] < 0 || values[2] < 0) return false;
            addPart(person + L"到达（" + std::to_wstring(values[1]) + L"，" +
                std::to_wstring(values[2]) + L"）");
        } else if (condition.id == 0x26 && values.size() >= 5) {
            const std::wstring person = PersonReferenceName(context, condition, 0, values[0]);
            if (person.empty()) return false;
            for (size_t i = 1; i < 5; ++i) if (values[i] < 0) return false;
            if (values[1] == 0 && values[2] == 0 && values[3] == 99 && values[4] == 99)
                addPart(person + L"在场");
            else
                addPart(person + L"进入（" + std::to_wstring(values[1]) + L"，" +
                    std::to_wstring(values[2]) + L"）至（" + std::to_wstring(values[3]) + L"，" +
                    std::to_wstring(values[4]) + L"）区域");
        } else if (condition.id == 0x36 && values.size() >= 4) {
            const std::wstring person = PersonReferenceName(context, condition, 0, values[0]);
            const int attribute = values[1], amount = values[2], comparison = values[3];
            const wchar_t* attributeName = GuideAbilityName(attribute);
            if (person.empty() || !attributeName ||
                comparison < 0 || comparison > 2) return false;
            if (attribute == 7 && ((amount == 0 && comparison == 2) ||
                (amount == 1 && comparison == 1))) {
                const std::wstring fate = RetreatOrDeathConditionText(context, source, values[0], person);
                if (fate.empty()) return false;
                addPart(fate);
            } else if (attribute == 7 && amount == 1 && comparison == 0) {
                addPart(person + L"存活");
            } else {
                static const wchar_t* comparisons[] = {L"不低于", L"低于", L"等于"};
                addPart(person + attributeName + comparisons[comparison] + L" " +
                    std::to_wstring(amount));
            }
        } else if (condition.id == 0x04 || condition.id == 0x12 || condition.id == 0x13) {
            if (!choiceAdded && !choiceText.empty()) addPart(choiceText);
            choiceAdded = true;
        } else if (condition.id == 0x05) {
            const std::wstring comparison = VariableComparisonText(context, condition,
                source, allowCross, skipSameEventVariables, selfKey);
            if (!comparison.empty()) addPart(comparison);
        } else if (condition.id == 0x79 && values.size() >= 5) {
            if (VariableOnlyMatchesSelf(context, values[1], selfKey)) continue;
            if (skipSameEventVariables && source &&
                VariableWrittenInEvent(context, values[1], source->event)) continue;
            const bool constant = values[2] == 0 || values[2] == 1;
            std::wstring part, canonical;
            if (!ResolveGuideVariableCondition(context, values[1], constant, values[4],
                source, allowCross, part, canonical, !skipSameEventVariables)) {
                addPart(UnresolvedVariableText(context, condition));
                continue;
            }
            addPart(part);
        } else if (condition.id == 0x3F && values.size() >= 2) {
            if (values[0] < 1 || values[0] > 999) return false;
            if (values[1] == 0) minimumTurn = std::max(minimumTurn, values[0]);
            else if (values[1] == 1) beforeTurn = beforeTurn < 0 ? values[0] : std::min(beforeTurn, values[0]);
            else if (values[1] == 2) AddUnique(exactTurns, values[0]);
            else return false;
        } else if (condition.id == 0x40 && !values.empty()) {
            if (values[0] < 0 || values[0] > 2) return false;
            AddUnique(phases, values[0]);
        } else if (condition.id == 0x6E && !values.empty()) {
            if (values[0] < 0 || values[0] > 100) return false;
            addPart(L"概率 " + std::to_wstring(values[0]) + L"%");
        } else if (condition.id == 0x41 && values.size() >= 4) {
            static const wchar_t* camps[] = {
                L"我军", L"友军", L"敌军", L"援军", L"我军及友军", L"敌军及援军", L"全部部队"
            };
            const int camp = values[0], count = values[1], comparison = values[2], scope = values[3];
            if (camp < 0 || camp >= static_cast<int>(_countof(camps)) || count < 0 ||
                comparison < 0 || comparison > 2 || (scope != 0 && scope != 1)) return false;
            if (scope == 0 && (camp == 2 || camp == 5) && count == 0 && comparison == 2) {
                addPart(L"全灭敌军");
            } else {
                static const wchar_t* comparisons[] = {L"不少于", L"少于", L"等于"};
                std::wstring area = L"战场上的";
                if (scope == 1) {
                    if (values.size() < 8) return false;
                    for (size_t i = 4; i < 8; ++i) if (values[i] < 0) return false;
                    area = L"（" + std::to_wstring(values[4]) + L"，" + std::to_wstring(values[5]) +
                        L"）至（" + std::to_wstring(values[6]) + L"，" + std::to_wstring(values[7]) +
                        L"）区域内的";
                }
                addPart(area + camps[camp] + L"数量" + comparisons[comparison] +
                    std::to_wstring(count));
            }
        } else if (condition.id == 0x42) {
            addPart(L"完成本关");
        } else {
            return false;
        }
    }
    if (!phases.empty()) {
        const wchar_t* names[] = {L"我军阶段开始", L"友军阶段开始", L"敌军阶段开始"};
        std::wstring combined;
        for (int phase : phases) {
            if (!combined.empty()) combined += L"且";
            combined += names[phase];
        }
        if (phases.size() > 1 && !parts.empty()) combined = L"（" + combined + L"）";
        addPart(combined);
    }
    std::vector<int> validExactTurns;
    for (int turn : exactTurns) {
        if ((minimumTurn >= 0 && turn < minimumTurn) || (beforeTurn >= 0 && turn >= beforeTurn))
            continue;
        validExactTurns.push_back(turn);
    }
    if (!validExactTurns.empty()) {
        if (validExactTurns.size() == 1) {
            addPart(L"第 " + std::to_wstring(validExactTurns.front()) + L" 回合");
        } else {
            std::wstring combined;
            for (int turn : validExactTurns) {
                if (!combined.empty()) combined += L"且";
                combined += L"第 " + std::to_wstring(turn) + L" 回合";
            }
            if (!parts.empty()) combined = L"（" + combined + L"）";
            addPart(combined);
        }
    } else {
        if (!exactTurns.empty()) return false;
        if (minimumTurn >= 0 && beforeTurn >= 0 && minimumTurn >= beforeTurn) return false;
        if (minimumTurn >= 0) addPart(L"第 " + std::to_wstring(minimumTurn) + L" 回合开始");
        if (beforeTurn >= 0) addPart(L"第 " + std::to_wstring(beforeTurn) + L" 回合前");
    }
    parts.erase(std::unique(parts.begin(), parts.end()), parts.end());
    if (parts.empty()) return false;
    text = parts[0];
    for (size_t i = 1; i < parts.size(); ++i) text += L"且" + parts[i];
    return true;
}

std::wstring PositionSummary(const std::vector<const GuideUnit*>& units) {
    if (units.empty()) return {};
    std::vector<std::pair<int, int>> positions;
    for (const GuideUnit* unit : units) {
        const std::pair<int, int> point(unit->x, unit->y);
        if (std::find(positions.begin(), positions.end(), point) == positions.end()) positions.push_back(point);
    }
    if (positions.size() <= 3) {
        std::wstring text;
        for (size_t i = 0; i < positions.size(); ++i) {
            if (i) text += L"、";
            text += L"（" + std::to_wstring(positions[i].first) + L"，" + std::to_wstring(positions[i].second) + L"）";
        }
        return text;
    }
    int minX = positions[0].first, maxX = minX, minY = positions[0].second, maxY = minY;
    for (const auto& point : positions) {
        minX = std::min(minX, point.first); maxX = std::max(maxX, point.first);
        minY = std::min(minY, point.second); maxY = std::max(maxY, point.second);
    }
    return L"（" + std::to_wstring(minX) + L"，" + std::to_wstring(minY) + L"）至（" +
        std::to_wstring(maxX) + L"，" + std::to_wstring(maxY) + L"）范围";
}

void AddEntry(GuideResult& result, GuideFilter filter, const std::wstring& text) {
    if (text.empty()) return;
    for (const GuideEntry& entry : result.entries) if (entry.filter == filter && entry.text == text) return;
    GuideEntry entry;
    entry.filter = filter;
    entry.text = text;
    result.entries.push_back(std::move(entry));
}

std::wstring ConditionKey(size_t event, const std::vector<GuideCondition>& conditions) {
    std::wstring key = L"#event:" + std::to_wstring(event) + L"|";
    if (conditions.empty()) return key + L"empty";
    for (const GuideCondition& condition : conditions) {
        key += L"[" + std::to_wstring(condition.id) + L":";
        for (int32_t value : condition.values) key += std::to_wstring(value) + L",";
        for (const std::wstring& text : condition.texts)
            key += L"t" + std::to_wstring(text.size()) + L":" + text;
        key += L"]";
    }
    return key;
}

std::wstring JoinGuideActions(const std::vector<std::wstring>& actions) {
    if (actions.empty()) return {};
    std::wstring text = actions[0];
    for (size_t i = 1; i < actions.size(); ++i) {
        if (actions.size() == 2) text += L"并且";
        else if (i + 1 == actions.size()) text += L"，并且";
        else text += L"；";
        text += actions[i];
    }
    return text;
}

GuideActionOrigin GuideOrigin(const GuideContext& context, const GuideCommand& command) {
    const auto owner = context.narrativeOwners.find(command.ordinal);
    return {context.sourcePath, command.scene, command.event, command.block,
        command.ordinal, command.offset,
        owner == context.narrativeOwners.end() ? SIZE_MAX : owner->second, command.conditions,
        GuideConditionMergeKey(context, command.conditions, &command)};
}

void AddActionEntry(GuideResult& result, GuideFilter filter, const std::wstring& conditionKey,
    const std::wstring& prefix, const std::wstring& action,
    const GuideContext* context = nullptr, const GuideCommand* command = nullptr) {
    if (conditionKey.empty() || prefix.empty() || action.empty()) return;
    const std::wstring mergeConditionKey = context && command ?
        GuideConditionMergeKey(*context, command->conditions, command) : conditionKey;
    // Source actions stay separate until dialogue ownership is known. Equal
    // condition text does not establish execution order or branch identity.
    for (GuideEntry& entry : result.entries) {
        if (command || !entry.sourceActions.empty()) continue;
        if (entry.filter != filter || entry.mergeConditionKey != mergeConditionKey ||
            entry.prefix != prefix) continue;
        if (std::find(entry.actions.begin(), entry.actions.end(), action) == entry.actions.end())
            entry.actions.push_back(action);
        entry.text = prefix + JoinGuideActions(entry.actions) + L"。";
        return;
    }
    GuideEntry entry;
    entry.filter = filter;
    entry.conditionKey = conditionKey;
    entry.mergeConditionKey = mergeConditionKey;
    entry.prefix = prefix;
    entry.actions.push_back(action);
    if (context && command) entry.sourceActions.push_back({action, GuideOrigin(*context, *command)});
    entry.text = prefix + action + L"。";
    result.entries.push_back(std::move(entry));
}

void CollectDeployments(const GuideContext& context, std::vector<GuideUnit>& units) {
    int playerSlot = 0;
    for (const GuideCommand& command : context.commands) {
        if (command.id == 0x46 && command.values.size() == 11u * 20u) {
            for (size_t i = 0; i < 20; ++i) {
                const size_t base = i * 11;
                const int id = command.values[base];
                const int x = command.values[base + 2];
                const int y = command.values[base + 3];
                const int policy = command.values[base + 7];
                if (id < 0 || id >= 1024 || x < 0 || y < 0 || x >= 256 || y >= 256) continue;
                units.push_back({id, 20 + static_cast<int>(i), x, y, policy,
                    command.values[base + 1] != 0, false, GuideUnit::Camp::Friend});
            }
        } else if (command.id == 0x47 && command.values.size() == 12u * 80u) {
            for (size_t i = 0; i < 80; ++i) {
                const size_t base = i * 12;
                const int id = command.values[base];
                const int x = command.values[base + 3];
                const int y = command.values[base + 4];
                const int policy = command.values[base + 8];
                if (id < 0 || id >= 1024 || x < 0 || y < 0 || x >= 256 || y >= 256) continue;
                units.push_back({id, 60 + static_cast<int>(i), x, y, policy,
                    command.values[base + 2] != 0, command.values[base + 1] != 0,
                    GuideUnit::Camp::Enemy});
            }
        } else if (command.id == 0x4B && command.values.size() >= 5) {
            const int id = command.values[0];
            const int x = command.values[1];
            const int y = command.values[2];
            if (id >= 0 && id < 1024 && x >= 0 && y >= 0 && x < 256 && y < 256)
                units.push_back({id, playerSlot, x, y, -1, command.values[4] != 0,
                    false, GuideUnit::Camp::Player});
            ++playerSlot;
        }
    }
}

void GuideDiagnostic(const GuideContext& context, const GuideCommand& command,
    const std::wstring& detail);
std::wstring RewardPrefix(const GuideContext& context, const GuideCommand& command,
    bool allowBestEffort);

bool IsGuideDialogue(unsigned id) {
    return id == 0x14 || id == 0x15 || id == 0x16 || id == 0x63 || id == 0x69;
}

bool IsGuideNarrativeEffect(const GuideCommand& command) {
    switch (command.id) {
    case 0x38: case 0x39: case 0x3A: case 0x3B: case 0x3D:
    case 0x4D: case 0x4E: case 0x53: case 0x59: return true;
    case 0x78: return command.values.size() == 4 && command.values[1] == 1 &&
        command.values[3] == 32;
    default: return false;
    }
}

bool IsGuideNarrativeBoundary(unsigned id) {
    return id == 0x0C || id == 0x0D || id == 0x0E || id == 0x11 || id == 0x12 || id == 0x13 ||
        id == 0x49 || id == 0x6A || id == 0x72 || id == 0x76;
}

void EnsureGuideNarratives(const GuideContext& context) {
    if (context.narrativesReady) return;
    context.narrativesReady = true;
    struct Frame {
        size_t parent = SIZE_MAX;
        size_t group = SIZE_MAX;
        bool local = false;
        bool afterEffect = false;
    };
    std::unordered_map<size_t, Frame> frames;
    for (const GuideCommand& command : context.commands) {
        auto found = frames.find(command.block);
        if (found == frames.end()) {
            Frame frame;
            frame.parent = command.parentBlock;
            const auto parent = frames.find(command.parentBlock);
            if (parent != frames.end()) {
                frame.group = parent->second.group;
                frame.afterEffect = parent->second.afterEffect;
            }
            // An unpaired else/selection is not proof that the parent dialogue
            // dominates this branch. Its own dialogue may establish a new group.
            if (command.blockOwnerOrdinal < context.commands.size()) {
                const unsigned opener = context.commands[command.blockOwnerOrdinal].id;
                if (opener == 0x03 || opener == 0x12 || opener == 0x13)
                    frame.group = SIZE_MAX;
            }
            found = frames.emplace(command.block, frame).first;
        }
        Frame& frame = found->second;
        const bool dialogue = IsGuideDialogue(command.id);
        const bool duel = command.id == 0x68 && command.values.size() >= 2;
        if (dialogue || duel) {
            const bool inheritedDuel = duel && frame.group != SIZE_MAX && !frame.afterEffect &&
                ConditionKey(command.event, command.conditions) ==
                ConditionKey(context.narratives[frame.group].first->event,
                    context.narratives[frame.group].first->conditions);
            // A duel performance in an unconditional child belongs to the
            // preceding parent dialogue. A child dialogue still starts its
            // own group and never flows back into the parent or a sibling.
            if ((!frame.local && !inheritedDuel) || frame.group == SIZE_MAX || frame.afterEffect) {
                frame.group = context.narratives.size();
                GuideNarrativeGroup group;
                group.first = &command;
                context.narratives.push_back(std::move(group));
                frame.local = true;
                frame.afterEffect = false;
            }
            GuideNarrativeGroup& group = context.narratives[frame.group];
            if (dialogue) {
                group.hasDialog = true;
                if (command.id == 0x15 && command.values.size() >= 2) {
                    AddUnique(group.speakers, PersonReferenceName(context, command, 0, command.values[0]));
                    AddUnique(group.speakers, PersonReferenceName(context, command, 1, command.values[1]));
                }
                for (const auto& name : ExtractSpeakers(context, command))
                    AddUnique(group.speakers, name);
            }
            if (duel) group.duels.push_back(&command);
        }
        if (frame.group != SIZE_MAX) context.narrativeOwners[command.ordinal] = frame.group;
        if (IsGuideNarrativeEffect(command)) {
            size_t block = command.block;
            while (block != SIZE_MAX) {
                const auto ancestor = frames.find(block);
                if (ancestor == frames.end()) break;
                ancestor->second.afterEffect = true;
                block = ancestor->second.parent;
            }
        }
        if (IsGuideNarrativeBoundary(command.id)) {
            size_t block = command.block;
            while (block != SIZE_MAX) {
                const auto ancestor = frames.find(block);
                if (ancestor == frames.end()) break;
                ancestor->second.group = SIZE_MAX;
                ancestor->second.local = false;
                block = ancestor->second.parent;
            }
        }
    }
}

std::wstring GuideSpeakerSubject(const std::vector<std::wstring>& speakers) {
    if (speakers.size() >= 2) return speakers[0] + L"-" + speakers[1];
    if (speakers.size() == 1) return speakers[0];
    return {};
}

std::vector<std::wstring> GuideEventSpeakers(const GuideContext& context, size_t event) {
    std::vector<std::wstring> speakers;
    for (const GuideCommand& command : context.commands) {
        if (command.event != event) continue;
        if (command.id == 0x15 && command.values.size() >= 2) {
            AddUnique(speakers, PersonReferenceName(context, command, 0, command.values[0]));
            AddUnique(speakers, PersonReferenceName(context, command, 1, command.values[1]));
        } else if (IsGuideIndexDialogue(command.id)) {
            for (const std::wstring& speaker : ExtractSpeakers(context, command))
                AddUnique(speakers, speaker);
        }
    }
    return speakers;
}

bool GuideSpeakersArePair(const std::vector<std::wstring>& speakers) {
    size_t named = 0;
    for (const std::wstring& speaker : speakers)
        if (!speaker.empty()) ++named;
    return named >= 2;
}

bool GuideSubjectIsPair(const std::wstring& subject) {
    const size_t dash = subject.find(L'-');
    return dash != std::wstring::npos && dash > 0 && dash + 1 < subject.size();
}

std::wstring GuideEventSpeakerSubject(const GuideContext& context, size_t event) {
    return GuideSpeakerSubject(GuideEventSpeakers(context, event));
}

std::wstring GuideDuelSubject(const GuideContext& context, const GuideCommand& duel) {
    if (duel.values.size() < 2) return {};
    const std::wstring first = PersonReferenceName(context, duel, 0, duel.values[0]);
    const std::wstring second = PersonReferenceName(context, duel, 1, duel.values[1]);
    if (first.empty() || second.empty()) return {};
    return first + L"-" + second;
}

std::wstring NarrativeTriggerText(const GuideContext& context, size_t groupIndex,
    const GuideCommand* preferredDuel = nullptr) {
    if (groupIndex >= context.narratives.size()) return {};
    const GuideNarrativeGroup& group = context.narratives[groupIndex];
    const GuideCommand* duel = preferredDuel;
    if (!duel && !group.duels.empty()) duel = group.duels.front();
    if (duel) {
        const std::wstring subject = GuideDuelSubject(context, *duel);
        if (!subject.empty()) return L"触发" + subject + L"的单挑";
    }
    if (group.hasDialog) {
        std::wstring subject = GuideSpeakerSubject(group.speakers);
        if (subject.empty() && group.first)
            subject = GuideEventSpeakerSubject(context, group.first->event);
        if (!subject.empty()) return L"触发" + subject + L"的对话";
        return L"触发对话";
    }
    return {};
}

std::wstring RenderConditionListText(const GuideContext& context,
    const std::vector<GuideCondition>& conditions, const GuideCommand* source,
    bool itemStyle, bool skipSameEventVariables) {
    if (conditions.empty()) return {};
    std::wstring raw;
    bool simpleAdjacent = false;
    std::pair<int, int> adjacent;
    if (!RenderConditions(context, conditions, raw, simpleAdjacent, adjacent, source,
        true, skipSameEventVariables)) return {};
    if (itemStyle && (raw.find(L"到达") != std::wstring::npos ||
        raw.find(L"进入") != std::wstring::npos)) return raw;
    if (EndsWith(raw, L"回合") || EndsWith(raw, L"开始") || EndsWith(raw, L"前")) return raw;
    return raw + L"后";
}

std::wstring TopLevelConditionText(const GuideContext& context, const GuideCommand& command,
    bool itemStyle) {
    const std::vector<GuideCondition> conditions =
        TopLevelEventConditions(context, command.event, false);
    if (conditions.empty()) return {};
    const std::wstring text = RenderConditionListText(context, conditions, &command,
        itemStyle, true);
    return text.empty() ? L"满足其他事件条件后" : text;
}

std::wstring InheritedCommandConditionText(const GuideContext& context,
    const GuideCommand& command, size_t groupIndex, bool itemStyle) {
    std::wstring text = RenderConditionListText(context, command.conditions, &command,
        itemStyle, false);
    if (!text.empty()) return text;
    if (groupIndex >= context.narratives.size()) return {};
    const GuideNarrativeGroup& group = context.narratives[groupIndex];
    if (!group.first) return {};
    return RenderConditionListText(context, group.first->conditions, group.first,
        itemStyle, false);
}

std::wstring ChapterConditionText(const GuideContext& context, const GuideCommand& command,
    bool itemStyle) {
    EnsureGuideNarratives(context);
    size_t groupIndex = SIZE_MAX;
    const auto owner = context.narrativeOwners.find(command.ordinal);
    if (owner != context.narrativeOwners.end()) groupIndex = owner->second;
    if (groupIndex != SIZE_MAX) {
        const GuideNarrativeGroup& group = context.narratives[groupIndex];
        if (group.first && group.first->ordinal < command.ordinal) {
            const std::wstring trigger = NarrativeTriggerText(context, groupIndex);
            bool paired = !group.duels.empty() || GuideSpeakersArePair(group.speakers);
            if (!paired && group.speakers.empty())
                paired = GuideSpeakersArePair(GuideEventSpeakers(context, group.first->event));
            if (!trigger.empty() && paired && HasAdjacentCondition(group.first->conditions))
                return trigger + L"后";
        }
    }
    const std::wstring inherited = InheritedCommandConditionText(context, command,
        groupIndex, itemStyle);
    if (!inherited.empty()) return inherited;
    const std::wstring text = TopLevelConditionText(context, command, itemStyle);
    return text.empty() ? L"战斗开始时" : text;
}

std::wstring JoinChapterConditionChange(const std::wstring& condition,
    const std::wstring& change) {
    if (condition == L"战斗开始时") return condition + L"，" + change;
    return condition + L"：" + change;
}

std::wstring ConditionSubjectText(const std::wstring& subject) {
    std::wstring text = subject;
    for (wchar_t& ch : text) if (ch == L'-') ch = L'与';
    return text;
}

void RemoveConditionPhrase(std::wstring& text, const std::wstring& phrase) {
    if (phrase.empty()) return;
    for (size_t at = text.find(phrase); at != std::wstring::npos; at = text.find(phrase)) {
        size_t begin = at;
        size_t end = at + phrase.size();
        if (end < text.size() && text.compare(end, 1, L"且") == 0) end += 1;
        else if (begin > 0 && text.compare(begin - 1, 1, L"且") == 0) begin -= 1;
        text.erase(begin, end - begin);
    }
}

void AddChapterEntry(GuideResult& result, GuideFilter filter, const GuideContext& context,
    const GuideCommand& command, const std::wstring& conditionText, std::wstring change) {
    if (change.empty()) return;
    for (GuideEntry& entry : result.entries) {
        if (entry.filter != filter || entry.conditionText != conditionText) continue;
        if (entry.changeText == change || entry.changeText.find(change) != std::wstring::npos) return;
        if (filter == GuideFilter::Items &&
            entry.changeText.compare(0, 2, L"获得") == 0 && change.compare(0, 2, L"获得") == 0) {
            entry.changeText = L"获得" + entry.changeText.substr(2) + L"、" + change.substr(2);
        } else {
            entry.changeText += L"；" + change;
        }
        entry.text = JoinChapterConditionChange(entry.conditionText, entry.changeText);
        entry.sourceActions.push_back({change, GuideOrigin(context, command)});
        return;
    }
    GuideEntry entry;
    entry.filter = filter;
    entry.conditionText = conditionText;
    entry.changeText = std::move(change);
    entry.text = JoinChapterConditionChange(entry.conditionText, entry.changeText);
    entry.conditionKey = ConditionKey(command.event, command.conditions);
    entry.mergeConditionKey = GuideConditionMergeKey(context, command.conditions, &command);
    entry.sourceActions.push_back({entry.changeText, GuideOrigin(context, command)});
    result.entries.push_back(std::move(entry));
}

void AddDialogEntries(const GuideContext& context, GuideResult& result) {
    EnsureGuideNarratives(context);
    std::vector<size_t> eventOrder;
    std::unordered_map<size_t, std::vector<size_t>> groupsByEvent;
    for (size_t index = 0; index < context.narratives.size(); ++index) {
        const GuideNarrativeGroup& group = context.narratives[index];
        if (!group.first || !HasAdjacentCondition(group.first->conditions)) continue;
        const size_t event = group.first->event;
        if (groupsByEvent.find(event) == groupsByEvent.end()) eventOrder.push_back(event);
        groupsByEvent[event].push_back(index);
    }
    for (size_t event : eventOrder) {
        const std::vector<size_t>& groupIndices = groupsByEvent[event];
        if (groupIndices.empty()) continue;
        const GuideNarrativeGroup& firstGroup = context.narratives[groupIndices.front()];
        if (!firstGroup.first) continue;
        const GuideCommand& first = *firstGroup.first;
        std::wstring notes;
        bool simpleAdjacent = false;
        std::pair<int, int> adjacent;
        std::vector<GuideCondition> noteConditions = first.conditions;
        noteConditions.erase(std::remove_if(noteConditions.begin(), noteConditions.end(),
            [](const GuideCondition& condition) { return condition.id == 0x2E; }),
            noteConditions.end());
        if (!noteConditions.empty())
            RenderConditions(context, noteConditions, notes, simpleAdjacent, adjacent,
                &first, true, false);
        std::vector<std::pair<const GuideCommand*, size_t>> duels;
        for (size_t index : groupIndices) {
            for (const GuideCommand* duel : context.narratives[index].duels)
                duels.push_back({duel, index});
        }
        if (!duels.empty()) {
            for (const auto& item : duels) {
                const GuideCommand& duel = *item.first;
                const std::wstring subject = GuideDuelSubject(context, duel);
                if (subject.empty()) continue;
                std::wstring duelNotes;
                bool duelAdjacent = false;
                std::pair<int, int> duelAdjacentPeople;
                if (!noteConditions.empty())
                    RenderConditions(context, noteConditions, duelNotes, duelAdjacent,
                        duelAdjacentPeople, &first, true, false, DuelSelfKey(duel));
                RemoveConditionPhrase(duelNotes,
                    L"触发" + ConditionSubjectText(subject) + L"单挑未发生");
                GuideEntry entry;
                entry.filter = GuideFilter::Duel;
                entry.duel = true;
                entry.subject = subject;
                entry.notes = duelNotes;
                entry.text = subject + (duelNotes.empty() ? L"" : L"（" + duelNotes + L"）");
                entry.narrativeGroup = item.second;
                entry.conditionKey = ConditionKey(duel.event, duel.conditions);
                entry.mergeConditionKey = GuideConditionMergeKey(context, duel.conditions, &duel);
                entry.sourceActions.push_back({subject, GuideOrigin(context, duel)});
                result.entries.push_back(std::move(entry));
            }
            continue;
        }
        const std::vector<std::wstring> eventSpeakers = GuideEventSpeakers(context, event);
        bool paired = GuideSpeakersArePair(eventSpeakers);
        std::wstring subject = GuideSpeakerSubject(eventSpeakers);
        if (!paired) {
            for (size_t index : groupIndices) {
                const std::vector<std::wstring>& groupSpeakers = context.narratives[index].speakers;
                if (!GuideSpeakersArePair(groupSpeakers)) {
                    if (subject.empty()) subject = GuideSpeakerSubject(groupSpeakers);
                    continue;
                }
                subject = GuideSpeakerSubject(groupSpeakers);
                paired = true;
                break;
            }
        }
        if (!paired || subject.empty() || !GuideSubjectIsPair(subject)) continue;
        std::wstring dialogNotes = notes;
        const size_t dash = subject.find(L'-');
        if (!noteConditions.empty() && dash != std::wstring::npos) {
            bool dialogAdjacent = false;
            std::pair<int, int> dialogAdjacentPeople;
            const std::vector<std::wstring> pair = {
                subject.substr(0, dash), subject.substr(dash + 1)
            };
            RenderConditions(context, noteConditions, dialogNotes, dialogAdjacent,
                dialogAdjacentPeople, &first, true, false, DialogueSelfKey(pair));
        }
        RemoveConditionPhrase(dialogNotes,
            L"触发" + ConditionSubjectText(subject) + L"对话未发生");
        GuideEntry entry;
        entry.filter = GuideFilter::Dialog;
        entry.subject = subject;
        entry.notes = dialogNotes;
        entry.text = subject + (dialogNotes.empty() ? L"" : L"（" + dialogNotes + L"）");
        entry.narrativeGroup = groupIndices.front();
        entry.conditionKey = ConditionKey(first.event, first.conditions);
        entry.mergeConditionKey = GuideConditionMergeKey(context, first.conditions, &first);
        entry.sourceActions.push_back({subject, GuideOrigin(context, first)});
        result.entries.push_back(std::move(entry));
    }
}

void AddAmbushEntries(const GuideContext& context, GuideResult& result) {
    struct AmbushGroup {
        std::wstring conditionText;
        const GuideCommand* first = nullptr;
        std::vector<const GuideUnit*> units;
    };
    std::vector<AmbushGroup> groups;
    for (const GuideCommand& command : context.commands) {
        if (command.id != 0x4C || command.values.size() < 3) continue;
        std::vector<const GuideUnit*> matches;
        for (const GuideUnit& unit : context.units) {
            if (unit.camp != GuideUnit::Camp::Enemy || !unit.hidden) continue;
            if ((command.values[0] == 0 && unit.id == command.values[1]) ||
                (command.values[0] == 1 && unit.battlefieldNumber == command.values[2]))
                matches.push_back(&unit);
        }
        if (matches.empty()) continue;
        const std::wstring conditionText = ChapterConditionText(context, command, false);
        auto group = std::find_if(groups.begin(), groups.end(), [&](const AmbushGroup& item) {
            return item.conditionText == conditionText;
        });
        if (group == groups.end()) {
            groups.push_back({conditionText, &command, {}});
            group = groups.end() - 1;
        }
        for (const GuideUnit* unit : matches)
            if (std::find(group->units.begin(), group->units.end(), unit) == group->units.end())
                group->units.push_back(unit);
    }
    for (const AmbushGroup& group : groups) {
        const std::wstring positions = PositionSummary(group.units);
        if (positions.empty() || !group.first) continue;
        const std::wstring change = std::to_wstring(group.units.size()) +
            L" 支隐藏敌军在" + positions + L"出现";
        AddChapterEntry(result, GuideFilter::Status, context, *group.first,
            group.conditionText, change);
    }
}

struct GuideAiChange {
    const GuideCommand* command = nullptr;
    std::wstring action;
    bool targetResolved = false;
};

std::wstring GuideAiRawCommand(const GuideCommand& command) {
    std::wstring result = L"原始指令 " + std::to_wstring(command.id) + L" 参数[";
    for (size_t i = 0; i < command.values.size(); ++i) {
        if (i) result += L",";
        result += std::to_wstring(command.values[i]);
    }
    result += L"] 标签[";
    for (size_t i = 0; i < command.parameterTags.size(); ++i) {
        if (i) result += L",";
        result += std::to_wstring(command.parameterTags[i]);
    }
    return result + L"]";
}

std::wstring GuideAiPerson(const GuideContext& context, const GuideCommand& command,
    size_t valueIndex, int32_t value, bool& resolved) {
    resolved = false;
    if (value >= 0 && value < 1024) {
        resolved = true;
        const std::wstring name = PersonReferenceName(context, command, valueIndex, value);
        std::wstring side;
        bool ambiguous = false;
        // 4B describes a deployment slot, not a literal person. Only explicit
        // 46/47 person fields establish an initial side for this description.
        for (const auto& deployment : context.commands) {
            const size_t stride = deployment.id == 0x46 ? 11u : deployment.id == 0x47 ? 12u : 0u;
            if (!stride || deployment.values.size() % stride != 0) continue;
            for (size_t base = 0; base < deployment.values.size(); base += stride) {
                if (deployment.values[base] != value || base >= deployment.parameterTags.size() ||
                    deployment.parameterTags[base] != 2) continue;
                const std::wstring candidate = deployment.id == 0x46 ? L"友军" :
                    deployment.values[base + 1] != 0 ? L"援军" : L"敌军";
                if (!side.empty() && side != candidate) ambiguous = true;
                side = candidate;
            }
        }
        return (ambiguous ? std::wstring() : side) + name;
    }
    if (value >= 1024 && value <= 1027)
        return L"特殊人物选择器 " + std::to_wstring(value) + L" 指定的部队";
    if (value >= 1028 && value <= 1277) {
        resolved = true;
        return L"战场编号 " + std::to_wstring(value - 1028) + L" 的部队";
    }
    if (value <= -2)
        return L"由脚本变量 " + std::to_wstring(-static_cast<int64_t>(value) - 2) + L" 指定的部队";
    return L"人物参数 " + std::to_wstring(value) + L" 指定的部队";
}

std::wstring GuideAiCoordinate(int32_t value, bool& resolved) {
    if (value < 0) {
        resolved = false;
        // Type 04 dereferences a numeric variable for negative parameters;
        // its encoding is not the tag-02 (-2-N) person encoding.
        return L"数值变量引用 " + std::to_wstring(value);
    }
    return std::to_wstring(value);
}

GuideAiChange DecodeGuidePolicyChange(const GuideContext& context, const GuideCommand& command) {
    GuideAiChange result;
    result.command = &command;
    static const std::vector<uint16_t> tags = {0x2C,2,4,4,4,4,3,7,2,4,4};
    if (command.values.size() != 11 || command.parameterTags != tags) {
        result.action = L"部队 AI／控制状态变更（" + GuideAiRawCommand(command) + L"）";
        GuideDiagnostic(context, command, L"ai-command-layout-unresolved: " + GuideAiRawCommand(command));
        return result;
    }
    const auto& values = command.values;
    std::wstring target;
    result.targetResolved = true;
    // Native 4E normalizes the WORD mode FFFF to zero before dispatching
    // its single-person branch (6.4/6.5/6.6: 00414726..00414744).
    if (values[0] == 0 || values[0] == -1) {
        target = GuideAiPerson(context, command, 1, values[1], result.targetResolved);
    } else if (values[0] == 1 && values[6] >= 0 && values[6] <= 6) {
        static const wchar_t* camps[] = {L"我军", L"友军", L"敌军", L"援军",
            L"我军及友军", L"敌军及援军", L"全部部队"};
        int32_t x1 = values[2], y1 = values[3], x2 = values[4], y2 = values[5];
        if (x1 >= 0 && x2 >= 0 && y1 >= 0 && y2 >= 0) {
            if (x1 > x2) std::swap(x1, x2);
            if (y1 > y2) std::swap(y1, y2);
        }
        target = L"（" + GuideAiCoordinate(x1, result.targetResolved) + L"，" +
            GuideAiCoordinate(y1, result.targetResolved) + L"）至（" +
            GuideAiCoordinate(x2, result.targetResolved) + L"，" +
            GuideAiCoordinate(y2, result.targetResolved) + L"）区域内的" + camps[values[6]];
    } else {
        result.targetResolved = false;
        result.action = L"部队 AI／控制状态变更（" + GuideAiRawCommand(command) + L"）";
        GuideDiagnostic(context, command, L"ai-target-unresolved: " + GuideAiRawCommand(command));
        return result;
    }
    const int policy = values[7];
    if (policy == 7) result.action = target + L"可由玩家控制";
    else {
        const std::wstring policyName = PolicyName(policy);
        result.action = target + L"的行动方针设为" +
            (policyName.empty() ? L"未知方针码 " + std::to_wstring(policy) : policyName);
        if (policy == 3 || policy == 5) {
            bool referenceResolved = false;
            const std::wstring reference = GuideAiPerson(context, command, 8, values[8], referenceResolved);
            result.targetResolved = result.targetResolved && referenceResolved;
            result.action += L"（目标：" + reference + L"）";
        } else if (policy == 4 || policy == 6) {
            result.action += L"（目标地点：" + GuideAiCoordinate(values[9], result.targetResolved) +
                L"，" + GuideAiCoordinate(values[10], result.targetResolved) + L"）";
        }
        if (policyName.empty())
            GuideDiagnostic(context, command, L"ai-policy-unresolved: " + GuideAiRawCommand(command));
    }
    return result;
}

bool GuideAiKeepsIntegerConstants(unsigned id) {
    // These commands have no integer-variable write side effect. Everything
    // else ends the small constant-propagation window, including script calls,
    // jumps, arbitrary memory operations, and unaudited extension commands.
    switch (id) {
    case 0x00: case 0x01: case 0x02: case 0x03: case 0x04: case 0x05:
    case 0x09: case 0x0B:
    case 0x14: case 0x15: case 0x16: case 0x17: case 0x18: case 0x19: case 0x1A:
    case 0x25: case 0x26: case 0x2D: case 0x2E: case 0x36: case 0x3C:
    case 0x3F: case 0x40: case 0x41: case 0x42: case 0x43:
    case 0x63: case 0x68: case 0x69: case 0x79: case 0x7B:
        return true;
    default:
        return false;
    }
}

std::vector<GuideAiChange> CollectGuideAiChanges(const GuideContext& context) {
    using Constants = std::unordered_map<int32_t, int32_t>;
    struct Block {
        size_t id = 0;
        size_t parent = SIZE_MAX;
        size_t owner = SIZE_MAX;
        std::vector<const GuideCommand*> commands;
    };
    std::vector<Block> blocks;
    std::unordered_map<size_t, size_t> blockIndex;
    std::unordered_map<size_t, std::vector<size_t>> children;
    for (const auto& command : context.commands) {
        auto inserted = blockIndex.emplace(command.block, blocks.size());
        if (inserted.second) {
            blocks.push_back({command.block, command.parentBlock, command.blockOwnerOrdinal, {}});
            if (command.parentBlock != SIZE_MAX) children[command.blockOwnerOrdinal].push_back(inserted.first->second);
        }
        blocks[inserted.first->second].commands.push_back(&command);
    }
    std::vector<GuideAiChange> changes;
    auto intersect = [](Constants& entry, const Constants& exit) {
        for (auto it = entry.begin(); it != entry.end();) {
            const auto found = exit.find(it->first);
            if (found == exit.end() || found->second != it->second) it = entry.erase(it);
            else ++it;
        }
    };
    auto walk = [&](auto&& self, size_t index, Constants state, size_t depth) -> Constants {
        if (depth > 512) { state.clear(); return state; }
        const Block& block = blocks[index];
        for (const GuideCommand* pointer : block.commands) {
            const GuideCommand& command = *pointer;
            const auto& values = command.values;
            if (command.id == 0x4E) {
                changes.push_back(DecodeGuidePolicyChange(context, command));
                if (values.size() != 11 || command.parameterTags !=
                    std::vector<uint16_t>({0x2C,2,4,4,4,4,3,7,2,4,4})) state.clear();
            } else if (command.id == 0x77) {
                const bool standard = values.size() == 5 && command.parameterTags ==
                    std::vector<uint16_t>({0x51,4,0x53,0x52,4});
                if (!standard || values[0] != 2 || values[1] < 0 || values[1] >= 4096) {
                    state.clear();
                } else if (values[2] == 2 && values[3] == 0) {
                    state[values[1]] = values[4];
                } else {
                    state.erase(values[1]);
                }
            } else if (command.id == 0x78) {
                const bool standard = values.size() == 4 && command.parameterTags ==
                    std::vector<uint16_t>({4,0x54,2,0x55});
                if (!standard) {
                    // A nonstandard 78 layout cannot be ruled out as a control
                    // write. Retain its raw action rather than silently drop it.
                    changes.push_back({&command, L"行动方针／控制状态变更（" +
                        GuideAiRawCommand(command) + L"）", false});
                    GuideDiagnostic(context, command, L"ai-variable-layout-unresolved: " + GuideAiRawCommand(command));
                    state.clear();
                } else if (values[1] == 0) {
                    if (values[0] >= 0) state.erase(values[0]);
                    else state.clear();
                } else if (values[1] == 1) {
                    if (values[3] == 32) {
                        bool resolved = false;
                        const std::wstring target = GuideAiPerson(context, command, 2, values[2], resolved);
                        const auto known = state.find(values[0]);
                        std::wstring action;
                        if (values[0] >= 0 && known != state.end()) {
                            const unsigned byte = static_cast<unsigned char>(static_cast<uint32_t>(known->second));
                            if (byte == 7) action = target + L"可由玩家控制";
                            else if (byte == 8) action = target + L"设为不可控";
                            else action = target + L"的行动方针／控制状态原始字节设为 " + std::to_wstring(byte);
                            GuideDiagnostic(context, command, L"ai-variable-constant: variable=" +
                                std::to_wstring(values[0]) + L" raw=" + std::to_wstring(known->second) +
                                L" byte=" + std::to_wstring(byte));
                        } else {
                            action = target + L"的行动方针／控制状态由脚本变量 " +
                                std::to_wstring(values[0]) + L" 决定";
                            GuideDiagnostic(context, command, L"ai-variable-unresolved: " + GuideAiRawCommand(command));
                        }
                        changes.push_back({&command, std::move(action), resolved});
                    }
                } else {
                    state.clear();
                    if (values[3] == 32) {
                        changes.push_back({&command, L"行动方针／控制状态变更（" +
                            GuideAiRawCommand(command) + L"）", false});
                        GuideDiagnostic(context, command, L"ai-variable-direction-unresolved: " + GuideAiRawCommand(command));
                    }
                }
            } else if (!GuideAiKeepsIntegerConstants(command.id)) {
                state.clear();
            }
            const auto found = children.find(command.ordinal);
            if (found == children.end()) continue;
            for (size_t childIndex : found->second) {
                if (blocks[childIndex].parent != block.id) continue;
                const Constants exit = self(self, childIndex, state, depth + 1);
                // A section body is unconditional. Other subevents may not
                // execute; keep only facts true both on entry and on exit.
                if (command.id == 0 && block.parent == SIZE_MAX) state = exit;
                else intersect(state, exit);
            }
        }
        return state;
    };
    for (size_t index = 0; index < blocks.size(); ++index)
        if (blocks[index].parent == SIZE_MAX) walk(walk, index, Constants{}, 0);
    std::stable_sort(changes.begin(), changes.end(), [](const GuideAiChange& left, const GuideAiChange& right) {
        return left.command->ordinal < right.command->ordinal;
    });
    return changes;
}
void AddAiEntries(const GuideContext& context, GuideResult& result) {
    EnsureGuideNarratives(context);
    for (const GuideAiChange& change : CollectGuideAiChanges(context)) {
        const GuideCommand& command = *change.command;
        if (context.narrativeOwners.find(command.ordinal) == context.narrativeOwners.end()) {
            const bool priorDialogue = std::any_of(context.narratives.begin(), context.narratives.end(),
                [&](const GuideNarrativeGroup& group) {
                    return group.first && group.first->event == command.event &&
                        group.first->ordinal < command.ordinal;
                });
            if (priorDialogue) GuideDiagnostic(context, command, L"ai-narrative-order-or-path-unproven");
        }
        AddChapterEntry(result, GuideFilter::Status, context, command,
            ChapterConditionText(context, command, false), change.action);
    }
}

const wchar_t* GuideAbilityName(int attribute) {
    static const wchar_t* names[] = {
        L"攻击", L"防御", L"精神", L"爆发", L"士气", L"HP", L"MP",
        L"当前HP", L"当前MP", L"等级", L"武力", L"统帅", L"智力", L"敏捷", L"运气", L"头像"
    };
    return attribute >= 0 && attribute < static_cast<int>(_countof(names)) ?
        names[attribute] : nullptr;
}

void GuideDiagnostic(const GuideContext& context, const GuideCommand& command,
    const std::wstring& message) {
    const std::wstring entry = context.sourcePath + L" section=" + std::to_wstring(command.section) +
        L" offset=" + std::to_wstring(command.offset) + L" block=" + std::to_wstring(command.block) +
        L" event=" + std::to_wstring(command.event) + L" ordinal=" + std::to_wstring(command.ordinal) +
        L" command=" + std::to_wstring(command.id) +
        L": " + message + L"\n";
    if (context.diagnostics) *context.diagnostics += entry;
    OutputDebugStringW(entry.c_str());
}

void RecordUnknownGuideConditions(const GuideContext& context) {
    for (const auto& command : context.commands) for (const auto& condition : command.conditions) {
        if (condition.id != 0x7B) continue;
        std::wstring rendered;
        if (RenderConditionalExtension(context, condition, rendered)) continue;
        std::wstring detail = L"condition-unresolved: id=123 (action retained); values=";
        for (int32_t value : condition.values) detail += std::to_wstring(value) + L",";
        for (const auto& text : condition.texts) detail += L" text=" + text.substr(0, 256);
        GuideDiagnostic(context, command, detail);
    }
}

bool DecodeAbilityChangeCommand(const GuideCommand& command, GuideAbilityChange& result) {
    result = GuideAbilityChange();
    result.ordinal = command.ordinal;
    result.block = command.block;
    result.event = command.event;
    // 0x38 is a fixed four-argument command: person, ability, operation,
    // amount.  Refuse malformed records instead of silently treating a
    // truncated or extended command as a valid ability change.  The parser
    // already records the command location, so callers can continue scanning
    // the rest of the event stream when this one is malformed.
    if (command.id != 0x38 || command.values.size() != 4) return false;
    result.personId = command.values[0];
    result.attribute = command.values[1];
    result.rawOperation = command.values[2];
    result.amount = command.values[3];
    if (result.personId < 0 || result.personId >= 0xFFFF) return false;
    if (result.rawOperation == 1) result.operation = GuideAbilityOperation::Increase;
    else if (result.rawOperation == 2) result.operation = GuideAbilityOperation::Decrease;
    else if (result.rawOperation == 0) result.operation = GuideAbilityOperation::Set;
    else result.operation = GuideAbilityOperation::Unknown;
    return true;
}

bool IsBestEffortRewardCommand(int commandId) {
    switch (commandId) {
    case 0x38: // 武将能力设定
    case 0x39: // 等级变化
    case 0x3A: // 金钱变化
    case 0x3B: // 武将加入
    case 0x3D: // 道具奖励
    case 0x53: // 撤退/死亡
        return true;
    default:
        return false;
    }
}

std::wstring FormatAbilityChange(const GuideContext& context,
    const GuideAbilityChange& change, const GuideCommand* command = nullptr) {
    std::wstring person = command ?
        PersonReferenceName(context, *command, 0, change.personId) :
        PersonName(context, change.personId);
    if (person.empty()) person = L"武将 " + std::to_wstring(change.personId);
    const wchar_t* attribute = change.attribute >= 0 && change.attribute <= 14 ?
        GuideAbilityName(change.attribute) : nullptr;
    if (!attribute) {
        return person + L"能力码 " + std::to_wstring(change.attribute) +
            L" 操作码 " + std::to_wstring(change.rawOperation) +
            L" 变化 " + std::to_wstring(change.amount);
    }
    std::wstring action;
    switch (change.operation) {
    case GuideAbilityOperation::Increase: action = L"提升 "; break;
    case GuideAbilityOperation::Decrease: action = L"下降 "; break;
    case GuideAbilityOperation::Set: action = L"设为 "; break;
    default:
        return person + attribute + L"操作码 " + std::to_wstring(change.rawOperation) +
            L" 变化 " + std::to_wstring(change.amount);
    }
    return person + attribute + action + std::to_wstring(change.amount) + L" 点";
}

std::wstring RewardPrefix(const GuideContext& context, const GuideCommand& command,
    bool allowBestEffort = false) {
    EnsureGuideNarratives(context);
    const GuideCommand* duel = nullptr;
    const auto owner = context.narrativeOwners.find(command.ordinal);
    if (owner != context.narrativeOwners.end()) {
        for (const GuideCommand* candidate : context.narratives[owner->second].duels)
            if (candidate->ordinal < command.ordinal) duel = candidate;
    }
    // A later child may add conditions after the duel. Its own trigger must
    // still be rendered, including unresolved-condition diagnostics.
    if (duel && duel->values.size() >= 2 &&
        ConditionKey(command.event, command.conditions) == ConditionKey(duel->event, duel->conditions)) {
        const std::wstring first = PersonReferenceName(context, *duel, 0, duel->values[0]);
        const std::wstring second = PersonReferenceName(context, *duel, 1, duel->values[1]);
        if (!first.empty() && !second.empty()) return L"完成" + first + L"与" + second + L"的单挑后，";
    }
    std::wstring conditions;
    bool simpleAdjacent = false;
    std::pair<int, int> adjacent;
    if (command.conditions.empty())
        return allowBestEffort ? L"战斗开始时，" : std::wstring();
    if (RenderConditions(context, command.conditions, conditions, simpleAdjacent, adjacent, &command))
        return AfterLead(conditions);
    if (!allowBestEffort) return {};
    std::vector<std::wstring> known;
    for (const auto& condition : command.conditions) {
        std::wstring part;
        if (RenderConditions(context, {condition}, part, simpleAdjacent, adjacent, &command,
            !HasDirectNarrativeTrigger(command.conditions)))
            AddUnique(known, part);
        else
            GuideDiagnostic(context, command, L"condition-unresolved: id=" + std::to_wstring(condition.id));
    }
    if (known.empty()) return L"战斗开始时，";
    conditions.clear();
    for (const auto& part : known) {
        if (!conditions.empty()) conditions += L"且";
        conditions += part;
    }
    return conditions + L"且满足其他事件条件后，";
}

std::wstring JoinedAbnormalNames(unsigned mask) {
    static const struct { unsigned bit; const wchar_t* name; } names[] = {
        {2u, L"麻痹"}, {4u, L"封咒"}, {8u, L"混乱"}, {16u, L"中毒"}
    };
    std::wstring result;
    for (const auto& item : names) {
        if ((mask & item.bit) == 0) continue;
        if (!result.empty()) result += L"和";
        result += item.name;
    }
    return result;
}

std::wstring AttributeChangeText(unsigned mask, int change) {
    if (!mask || change < 0 || change > 2) return {};
    const wchar_t* suffix = change == 0 ? L"下降" : change == 1 ? L"恢复正常" : L"上升";
    std::wstring result;
    const unsigned abilities = mask & 0x1Fu;
    if (abilities == 0x1Fu) result = L"全能力";
    else {
        static const wchar_t* shortNames[] = {L"攻", L"防", L"精", L"爆", L"士"};
        static const wchar_t* fullNames[] = {L"攻击", L"防御", L"精神", L"爆发", L"士气"};
        if (abilities && (abilities & (abilities - 1)) == 0) {
            for (size_t i = 0; i < _countof(fullNames); ++i)
                if (abilities & (1u << i)) result = fullNames[i];
        } else {
            for (size_t i = 0; i < _countof(shortNames); ++i)
                if (abilities & (1u << i)) result += shortNames[i];
        }
    }
    if (mask & (1u << 5)) {
        if (!result.empty()) result += L"和";
        result += L"移动力";
    }
    return result.empty() ? std::wstring() : result + suffix;
}

std::wstring JoinStateEffects(const std::vector<std::wstring>& effects) {
    std::wstring result;
    for (size_t i = 0; i < effects.size(); ++i) {
        if (i) result += i + 1 == effects.size() ? L"并" : L"、";
        result += effects[i];
    }
    return result;
}

std::wstring FormatStateSummary(unsigned down, unsigned normal, unsigned up,
    unsigned abnormalApply, unsigned abnormalClear, int hpLoss, int mpLoss) {
    std::vector<std::wstring> effects;
    for (const auto& change : {std::pair<unsigned, int>(down, 0), {normal, 1}, {up, 2}}) {
        const std::wstring text = AttributeChangeText(change.first, change.second);
        if (!text.empty()) effects.push_back(text);
    }
    const unsigned knownAbnormal = 2u | 4u | 8u | 16u;
    if ((abnormalClear & knownAbnormal) == knownAbnormal) effects.push_back(L"解除异常");
    else {
        const std::wstring names = JoinedAbnormalNames(abnormalClear);
        if (!names.empty()) effects.push_back(L"解除" + names);
    }
    if ((abnormalApply & knownAbnormal) == knownAbnormal) effects.push_back(L"陷入异常");
    else {
        const std::wstring names = JoinedAbnormalNames(abnormalApply);
        if (!names.empty()) effects.push_back(L"陷入" + names);
    }
    if (hpLoss > 0) effects.push_back(L"HP减少 " + std::to_wstring(hpLoss));
    if (mpLoss > 0) effects.push_back(L"MP减少 " + std::to_wstring(mpLoss));
    return JoinStateEffects(effects);
}

std::wstring CampTargetName(int camp) {
    static const wchar_t* names[] = {
        L"我军", L"友军", L"敌军", L"援军", L"我军及友军", L"敌军及援军", L"全部部队"
    };
    return camp >= 0 && camp < static_cast<int>(_countof(names)) ? names[camp] : std::wstring();
}

bool StateTargetText(const GuideContext& context, const GuideCommand& command, std::wstring& text) {
    if (command.values.size() < 13) return false;
    if (command.values[0] == 0) {
        text = PersonReferenceName(context, command, 1, command.values[1]);
        return !text.empty();
    }
    if (command.values[0] == 1) {
        const GuideUnit* unit = UnitByBattlefieldNumber(context, command.values[2]);
        text = unit ? PersonReferenceName(context, command, 2, unit->id) : std::wstring();
        if (text.empty()) text = L"战场编号 " + std::to_wstring(command.values[2]) + L" 的部队";
        return true;
    }
    if (command.values[0] != 2) return false;
    const std::wstring camp = CampTargetName(command.values[7]);
    if (camp.empty()) return false;
    for (size_t i = 3; i <= 6; ++i)
        if (command.values[i] < 0 || command.values[i] >= 256) return false;
    const int x1 = std::min(command.values[3], command.values[5]);
    const int y1 = std::min(command.values[4], command.values[6]);
    const int x2 = std::max(command.values[3], command.values[5]);
    const int y2 = std::max(command.values[4], command.values[6]);
    text = L"（" + std::to_wstring(x1) + L"，" + std::to_wstring(y1) + L"）至（" +
        std::to_wstring(x2) + L"，" + std::to_wstring(y2) + L"）区域内的" + camp;
    return true;
}

void AddStateChangeEntries(const GuideContext& context, GuideResult& result) {
    struct Group {
        std::wstring conditionText;
        std::wstring target;
        unsigned changes[3] = {};
        unsigned abnormalApply = 0;
        unsigned abnormalClear = 0;
        int hpLoss = 0;
        int mpLoss = 0;
        const GuideCommand* first = nullptr;
    };
    std::vector<Group> groups;
    for (const GuideCommand& command : context.commands) {
        if (command.id != 0x4D || command.values.size() < 13) continue;
        std::wstring target;
        if (!StateTargetText(context, command, target)) continue;
        const std::wstring conditionText = ChapterConditionText(context, command, false);
        auto found = std::find_if(groups.begin(), groups.end(), [&](const Group& group) {
            return group.conditionText == conditionText && group.target == target;
        });
        if (found == groups.end()) {
            groups.push_back({conditionText, target});
            found = groups.end() - 1;
        }
        if (!found->first) found->first = &command;
        const int attribute = command.values[8];
        const int change = command.values[9];
        if (attribute >= 0 && attribute <= 5 && change >= 0 && change <= 2)
            found->changes[change] |= 1u << attribute;
        const int abnormal = command.values[10];
        if (abnormal > 0) {
            const unsigned bits = static_cast<unsigned>(abnormal) & 0x7Eu;
            if (abnormal & 0x80) found->abnormalClear |= bits;
            else found->abnormalApply |= bits;
        }
        found->hpLoss = std::max(found->hpLoss, command.values[11]);
        found->mpLoss = std::max(found->mpLoss, command.values[12]);
    }
    for (const Group& group : groups) {
        const std::wstring summary = FormatStateSummary(group.changes[0], group.changes[1],
            group.changes[2], group.abnormalApply, group.abnormalClear, group.hpLoss, group.mpLoss);
        if (!summary.empty())
            AddChapterEntry(result, GuideFilter::Status, context, *group.first,
                group.conditionText, group.target + summary);
    }
}

bool SingleRetreatTarget(const GuideContext& context, const GuideCommand& command,
    int& id, PersonSide& side, std::wstring& person) {
    id = -1;
    side = PersonSide::Unknown;
    if (command.values.size() < 3) return false;
    if (command.values[0] == 0) {
        id = command.values[1];
        person = PersonReferenceName(context, command, 1, id);
        side = SideForPerson(context, id);
        if (id == 1025) side = PersonSide::Friendly;
        if (id == 1026) side = PersonSide::Enemy;
        return !person.empty();
    }
    if (command.values[0] != 1) return false;
    const GuideUnit* unit = UnitByBattlefieldNumber(context, command.values[2]);
    if (!unit) return false;
    id = unit->id;
    person = ConditionPersonName(context, id);
    side = unit->camp == GuideUnit::Camp::Enemy ? PersonSide::Enemy : PersonSide::Friendly;
    return !person.empty();
}

bool HasMatchingRetreatCondition(const GuideCommand& command, int personId) {
    for (const GuideCondition& condition : command.conditions) {
        if (condition.id == 0x36 && condition.values.size() >= 4 &&
            condition.values[0] == personId && condition.values[1] == 7 &&
            condition.values[2] == 0 && condition.values[3] == 2) return true;
    }
    return false;
}

bool HasAdjacentNarrativeTriggerBefore(const GuideContext& context, const GuideCommand& command) {
    EnsureGuideNarratives(context);
    const auto owner = context.narrativeOwners.find(command.ordinal);
    if (owner == context.narrativeOwners.end()) return false;
    const GuideNarrativeGroup& group = context.narratives[owner->second];
    return group.first && group.first->ordinal < command.ordinal &&
        HasAdjacentCondition(group.first->conditions);
}

void AddRewardEntries(const GuideContext& context, GuideResult& result) {
    AddStateChangeEntries(context, result);
    std::vector<std::vector<std::wstring>> battleRewards;
    std::vector<int> battleMoney;
    bool unresolvedBattleReward = false;
    for (const GuideCommand& command : context.commands) {
        if (command.id != 0x59 || command.values.size() < 8) continue;
        battleMoney.push_back(command.values[0]);
        std::vector<std::wstring> items;
        for (size_t slot : {size_t(1), size_t(3), size_t(5)}) {
            const int itemId = command.values[slot];
            if (itemId < 0 || itemId == 255) continue;
            const std::wstring item = ItemDisplayName(context, itemId);
            if (item.empty()) unresolvedBattleReward = true;
            else {
                if (ItemName(context, itemId).empty())
                    GuideDiagnostic(context, command, L"item-name-missing: id=" + std::to_wstring(itemId));
                AddUnique(items, item);
            }
        }
        battleRewards.push_back(std::move(items));
    }
    std::vector<std::wstring> battleItems;
    int battleMoneyValue = 0;
    if (!unresolvedBattleReward && !battleRewards.empty()) {
        battleItems = battleRewards.front();
        for (size_t i = 1; i < battleRewards.size(); ++i) {
            battleItems.erase(std::remove_if(battleItems.begin(), battleItems.end(), [&](const std::wstring& item) {
                return std::find(battleRewards[i].begin(), battleRewards[i].end(), item) == battleRewards[i].end();
            }), battleItems.end());
        }
    }
    if (!battleMoney.empty() && battleMoney.front() > 0 &&
        std::all_of(battleMoney.begin() + 1, battleMoney.end(), [&](int value) {
            return value == battleMoney.front();
        })) battleMoneyValue = battleMoney.front();
    if (!battleItems.empty() || battleMoneyValue > 0) {
        std::wstring change;
        if (!battleItems.empty()) change = JoinItems(battleItems);
        if (battleMoneyValue > 0) {
            if (!change.empty()) change += L"和";
            change += std::to_wstring(battleMoneyValue) + L" 金钱";
        }
        GuideEntry entry;
        entry.filter = GuideFilter::Items;
        entry.conditionText = L"战利品";
        entry.changeText = change;
        entry.text = entry.conditionText + L"：" + entry.changeText;
        result.entries.push_back(std::move(entry));
    }
    for (const GuideCommand& command : context.commands) {
        if (command.id == 0x59) continue;
        const std::wstring conditionText = ChapterConditionText(context, command, true);
        if (command.id == 0x3D && !command.values.empty()) {
            const std::wstring item = ItemDisplayName(context, command.values[0]);
            if (!item.empty()) {
                if (ItemName(context, command.values[0]).empty())
                    GuideDiagnostic(context, command, L"item-name-missing: id=" +
                        std::to_wstring(command.values[0]));
                std::wstring itemCondition = conditionText;
                std::wstring itemChange = L"获得" + item;
                if (itemCondition.compare(0, 2, L"第 ") == 0) {
                    const size_t stageEnd = itemCondition.find(L" 关");
                    if (stageEnd != std::wstring::npos) {
                        const std::wstring stage = itemCondition.substr(0, stageEnd + 2);
                        std::wstring trigger = itemCondition.substr(stageEnd + 2);
                        if (!trigger.empty() && trigger.back() == L'后') trigger.pop_back();
                        itemCondition = stage + L"获取" + item + L"的条件";
                        if (!trigger.empty()) itemChange = trigger;
                    }
                }
                AddChapterEntry(result, GuideFilter::Items, context, command,
                    itemCondition, itemChange);
            }
        } else if (command.id == 0x3A && command.values.size() >= 3 && command.values[0] == 0 &&
            (command.values[1] == 1 || command.values[1] == 2) && command.values[2] > 0) {
            AddChapterEntry(result, GuideFilter::Items, context, command, conditionText,
                (command.values[1] == 1 ? L"获得 " : L"失去 ") +
                std::to_wstring(command.values[2]) + L" 金钱");
        } else if (command.id == 0x38) {
            GuideAbilityChange change;
            if (!DecodeAbilityChangeCommand(command, change)) {
                GuideDiagnostic(context, command, L"ability-command-invalid");
                continue;
            }
            if (change.attribute == 15) {
                GuideDiagnostic(context, command, L"ability-code-excluded: id=15");
                continue;
            }
            if (PersonName(context, change.personId).empty())
                GuideDiagnostic(context, command, L"person-name-missing: id=" + std::to_wstring(change.personId));
            if (change.attribute < 0 || change.attribute > 14)
                GuideDiagnostic(context, command, L"ability-code-unknown: id=" + std::to_wstring(change.attribute));
            if (change.operation == GuideAbilityOperation::Unknown)
                GuideDiagnostic(context, command, L"ability-operation-unknown: id=" + std::to_wstring(change.rawOperation));
            AddChapterEntry(result, GuideFilter::Status, context, command, conditionText,
                FormatAbilityChange(context, change, &command));
        } else if (command.id == 0x3B && command.values.size() == 3 && command.values[1] == 0) {
            if (command.parameterTags != std::vector<uint16_t>({0x02, 0x0E, 0x3E}) ||
                command.values[0] < 0 || command.values[0] >= 1024) {
                GuideDiagnostic(context, command, L"join-dynamic-or-unknown-parameters");
                continue;
            }
            std::wstring person = PersonReferenceName(context, command, 0, command.values[0]);
            if (person.empty()) person = L"武将 " + std::to_wstring(command.values[0]);
            AddChapterEntry(result, GuideFilter::Status, context, command, conditionText,
                person + L"加入队伍");
        } else if (command.id == 0x39 && command.values.size() >= 2 && command.values[1] > 0) {
            const std::wstring person = PersonReferenceName(context, command, 0, command.values[0]);
            if (!person.empty())
                AddChapterEntry(result, GuideFilter::Status, context, command, conditionText,
                    person + L"提升 " + std::to_wstring(command.values[1]) + L" 级");
        } else if (command.id == 0x52 && command.values.size() >= 2) {
            const std::wstring person = PersonReferenceName(context, command, 0, command.values[0]);
            if (!person.empty())
                AddChapterEntry(result, GuideFilter::Status, context, command, conditionText,
                    person + L"兵种改为 " + std::to_wstring(command.values[1]));
        } else if (command.id == 0x53 && command.values.size() >= 8) {
            int personId = -1;
            PersonSide side = PersonSide::Unknown;
            std::wstring person;
            if (!SingleRetreatTarget(context, command, personId, side, person)) continue;
            if (HasMatchingRetreatCondition(command, personId)) continue;
            AddChapterEntry(result, GuideFilter::Status, context, command, conditionText,
                person + (command.values[7] != 0 ? L"死亡" : L"撤退"));
        }
    }
}

std::wstring JoinStoryList(const std::vector<std::wstring>& values, const wchar_t* separator) {
    std::wstring text;
    for (const std::wstring& value : values) {
        if (!text.empty()) text += separator;
        text += value;
    }
    return text;
}

bool IsRenderableGuideCondition(unsigned id) {
    switch (id) {
    case 0x04: case 0x05: case 0x12: case 0x13: case 0x25: case 0x26:
    case 0x2E: case 0x36: case 0x3F: case 0x40: case 0x41: case 0x42:
    case 0x6E: case 0x79: case 0x7B:
        return true;
    default:
        return false;
    }
}

std::wstring RStoryConditionText(const GuideContext& context, const GuideCommand& command,
    const std::wstring& speaker, const std::wstring& semantic = std::wstring()) {
    bool hasVariableCondition = false;
    for (const GuideCondition& condition : command.conditions)
        if (condition.id == 0x05 || condition.id == 0x79) hasVariableCondition = true;
    std::vector<GuideCondition> conditions = command.conditions;
    if (!semantic.empty() && hasVariableCondition) {
        conditions.erase(std::remove_if(conditions.begin(), conditions.end(),
            [](const GuideCondition& condition) {
                return condition.id == 0x05 || condition.id == 0x79;
            }), conditions.end());
    }
    std::wstring rendered;
    bool simpleAdjacent = false;
    std::pair<int, int> adjacent;
    if (!conditions.empty()) {
        if (!RenderConditions(context, conditions, rendered, simpleAdjacent, adjacent,
            &command, true, false)) {
            std::vector<GuideCondition> known;
            for (const GuideCondition& condition : conditions)
                if (IsRenderableGuideCondition(condition.id)) known.push_back(condition);
            if (!known.empty() && known.size() != conditions.size()) {
                rendered.clear();
                RenderConditions(context, known, rendered, simpleAdjacent, adjacent,
                    &command, true, false);
            }
        }
    }
    std::vector<std::wstring> parts;
    size_t start = 0;
    while (start <= rendered.size()) {
        const size_t end = rendered.find(L"且", start);
        std::wstring part = rendered.substr(start,
            end == std::wstring::npos ? std::wstring::npos : end - start);
        if (!part.empty()) {
            // R story uses "与X对话"; the resolved battlefield pair form
            // ("触发A-B对话") would duplicate and contradict it.
            const bool dialogueTrigger = part.find(L"触发") != std::wstring::npos &&
                part.find(L"对话") != std::wstring::npos;
            if (!(dialogueTrigger && !speaker.empty())) parts.push_back(std::move(part));
        }
        if (end == std::wstring::npos) break;
        start = end + 1;
    }
    std::wstring text = speaker.empty() ? std::wstring() : L"与" + speaker + L"对话后";
    std::vector<std::wstring> uniqueParts;
    for (const std::wstring& part : parts) {
        bool clearedDuplicate = false;
        static const std::wstring suffix = L"未发生";
        if (part.size() > suffix.size() &&
            part.compare(part.size() - suffix.size(), suffix.size(), suffix) == 0) {
            const std::wstring base = part.substr(0, part.size() - suffix.size());
            if (std::find(parts.begin(), parts.end(), base) != parts.end())
                clearedDuplicate = true;
        }
        if (!clearedDuplicate) uniqueParts.push_back(part);
    }
    for (const std::wstring& part : uniqueParts) {
        if (part.find(L"对话") != std::wstring::npos && part.find(L"与" + speaker) != std::wstring::npos)
            continue;
        if (part.compare(0, 2, L"选择") == 0) {
            text += part;
        } else {
            if (!text.empty()) text += L"且";
            text += part;
        }
    }
    if (!semantic.empty()) {
        if (text.empty()) text = semantic;
        else text += L"（" + semantic + L"）";
    }
    return text;
}

std::wstring FormatStoryPercent(double value) {
    wchar_t buffer[32] = {};
    if (std::abs(value - std::floor(value + 0.5)) < 0.05)
        swprintf_s(buffer, L"%.0f", value);
    else
        swprintf_s(buffer, L"%.1f", value);
    return buffer;
}

bool ShowJoinEquipment(const GuideContext& context, int itemId) {
    const auto found = context.itemFlags.find(itemId);
    if (found == context.itemFlags.end() || !found->second.known) return true;
    if (found->second.auxiliary) return true;
    return found->second.treasure && !found->second.consumable;
}

std::vector<std::wstring> ForwardJoinEquipment(const GuideContext& context,
    const GuideCommand& join) {
    std::vector<std::wstring> items;
    if (join.values.size() < 2) return items;
    const int person = join.values[0];
    for (const GuideCommand& next : context.commands) {
        if (next.ordinal <= join.ordinal) continue;
        if (next.event != join.event) break;
        if (next.id == 0x3B) break;
        if (next.id != 0x3E || next.values.size() < 2 || next.values[0] != person) continue;
        bool usedTags = false;
        if (!next.parameterTags.empty()) {
            for (size_t slot = 1; slot < next.values.size() && slot < next.parameterTags.size(); ++slot) {
                const unsigned tag = next.parameterTags[slot] & 0xFF;
                if (tag != 0x3B && tag != 0x3C && tag != 0x3D) continue;
                usedTags = true;
                const int itemId = next.values[slot] - 2;
                if (itemId <= 0 || itemId >= 255) continue;
                if (!ShowJoinEquipment(context, itemId)) continue;
                const std::wstring item = ItemDisplayName(context, itemId);
                if (!item.empty()) AddUnique(items, item);
            }
        }
        if (!usedTags) {
            const size_t limit = std::min<size_t>(next.values.size(), 4);
            for (size_t slot = 1; slot < limit; ++slot) {
                const int itemId = next.values[slot];
                if (itemId <= 0 || itemId >= 255) continue;
                if (!ShowJoinEquipment(context, itemId)) continue;
                const std::wstring item = ItemDisplayName(context, itemId);
                if (!item.empty()) AddUnique(items, item);
                break;
            }
        }
    }
    return items;
}

bool RStoryOutcomeText(const GuideContext& context, const GuideCommand& command,
    bool allowUnconditionalAbility, std::wstring& text) {
    text.clear();
    if (command.id == 0x3D && !command.values.empty()) {
        const int itemId = command.values[0];
        const std::wstring item = ItemDisplayName(context, itemId);
        if (item.empty()) return false;
        text = L"获得" + item;
        if (command.values.size() >= 2 && command.values[1] > 1 && command.values[1] < 100)
            text += L"×" + std::to_wstring(command.values[1]);
        return true;
    }
    if (command.id == 0x3A && command.values.size() >= 3 &&
        command.values[0] == 0 && (command.values[1] == 1 || command.values[1] == 2) &&
        command.values[2] > 0) {
        text = (command.values[1] == 1 ? L"获得 " : L"失去 ") +
            std::to_wstring(command.values[2]) + L" 金钱";
        return true;
    }
    if (command.id == 0x3B && command.values.size() >= 3) {
        const std::wstring person = PersonReferenceName(context, command, 0, command.values[0]);
        if (person.empty()) return false;
        if (command.values[1] == 255) {
            text = person + L"离队";
            return true;
        }
        if (command.values[1] == 0 || command.values[1] == 1) {
            text = person;
            const std::vector<std::wstring> items = ForwardJoinEquipment(context, command);
            if (!items.empty()) text += L"携带" + JoinStoryList(items, L"、");
            text += L"加入我军";
            return true;
        }
        text = person + L"加入/离开（方式 " + std::to_wstring(command.values[1]) + L"）";
        return true;
    }
    if (command.id == 0x6F && !command.values.empty()) {
        const int itemId = command.values[0];
        const std::wstring item = ItemDisplayName(context, itemId);
        text = L"失去" + (item.empty() ? L"道具 " + std::to_wstring(itemId) : item);
        return true;
    }
    if (command.id == 0x38) {
        GuideAbilityChange ability;
        if (!DecodeAbilityChangeCommand(command, ability)) return false;
        if (ability.attribute < 0 || ability.attribute > 14 ||
            ability.operation == GuideAbilityOperation::Unknown) return false;
        if (!allowUnconditionalAbility && ChoiceConditionText(command.conditions).empty()) return false;
        text = FormatAbilityChange(context, ability, &command);
        return true;
    }
    return false;
}

std::wstring ShortRStoryLabel(const std::vector<const GuideCommand*>& commands) {
    for (const GuideCommand* command : commands) {
        if (!command) continue;
        for (const std::wstring& raw : command->texts) {
            std::wstring text = raw;
            if (!text.empty() && text.front() == L'&') {
                const size_t split = text.find_first_of(L"\r\n ");
                text = split == std::wstring::npos ? std::wstring() : text.substr(split + 1);
            }
            std::wstring bracket;
            const size_t open = text.find(L'【');
            if (open != std::wstring::npos) {
                const size_t close = text.find(L'】', open + 1);
                if (close != std::wstring::npos) bracket = text.substr(open, close - open + 1);
            }
            std::wstring clean;
            for (size_t i = 0; i < text.size(); ++i) {
                if (text[i] == L'[' && i + 1 < text.size() && text[i + 1] == L'C') {
                    i += 2;
                    while (i < text.size() &&
                        ((text[i] >= L'0' && text[i] <= L'9') ||
                         (text[i] >= L'A' && text[i] <= L'Z') ||
                         (text[i] >= L'a' && text[i] <= L'z'))) ++i;
                    if (i < text.size() && text[i] == L']') ++i;
                    --i;
                    continue;
                }
                if (text[i] == L'[' || text[i] == L']') continue;
                if (text[i] >= L' ') clean += text[i];
            }
            const size_t stop = clean.find_first_of(L"。！？\r\n");
            if (stop != std::wstring::npos) clean.resize(stop);
            while (!clean.empty() && (clean.front() == L' ' || clean.front() == L'\r'))
                clean.erase(clean.begin());
            while (!clean.empty() && clean.back() == L' ') clean.pop_back();
            if (clean.find(L"谢谢惠顾") != std::wstring::npos) return L"谢谢惠顾";
            if (clean.find(L"失败") != std::wstring::npos) return L"失败";
            if (!bracket.empty()) return bracket;
            const size_t marker = clean.find(L'为');
            if (marker != std::wstring::npos && marker + 1 < clean.size()) {
                std::wstring name = clean.substr(marker + 1);
                while (!name.empty() && (name.front() == L' ' || name.front() == L'【')) name.erase(name.begin());
                while (!name.empty() && (name.back() == L' ' || name.back() == L'】'))
                    name.pop_back();
                if (!name.empty()) {
                    if (name.size() > 24) name.resize(24);
                    return L"【" + name + L"】";
                }
            }
            if (!clean.empty()) {
                if (clean.size() > 24) clean.resize(24);
                return clean;
            }
        }
    }
    return L"无奖励";
}

std::wstring StoryPlainText(const std::wstring& raw) {
    std::wstring text;
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == L'[' && i + 1 < raw.size() && raw[i + 1] == L'C') {
            i += 2;
            while (i < raw.size() &&
                ((raw[i] >= L'0' && raw[i] <= L'9') ||
                 (raw[i] >= L'A' && raw[i] <= L'Z') ||
                 (raw[i] >= L'a' && raw[i] <= L'z'))) ++i;
            if (i < raw.size() && raw[i] == L']') ++i;
            --i;
            continue;
        }
        if (raw[i] == L'\r' || raw[i] == L'\n') break;
        if (raw[i] >= L' ') text += raw[i];
    }
    while (!text.empty() && text.front() == L' ') text.erase(text.begin());
    while (!text.empty() && text.back() == L' ') text.pop_back();
    return text;
}

std::wstring StoryBranchSemantic(const GuideContext& context, const GuideCommand& command,
    const std::unordered_map<size_t, size_t>& blockParents) {
    size_t block = command.block;
    for (unsigned depth = 0; depth < 4 && block != SIZE_MAX; ++depth) {
        for (const GuideCommand& next : context.commands) {
            if (next.block != block || (next.id != 0x15 && next.id != 0x16)) continue;
            for (const std::wstring& raw : next.texts) {
                const std::wstring text = StoryPlainText(raw);
                const size_t mode = text.find(L"模式");
                if (mode == std::wstring::npos) continue;
                size_t start = text.find(L"开启的是");
                if (start != std::wstring::npos) start += 4;
                else start = mode > 12 ? mode - 12 : 0;
                std::wstring semantic = text.substr(start, mode + 2 - start);
                while (!semantic.empty() &&
                    (semantic.front() == L' ' || semantic.front() == L'，' ||
                     semantic.front() == L'。' || semantic.front() == L'、'))
                    semantic.erase(semantic.begin());
                if (semantic.size() >= 2 && semantic.size() <= 24) return semantic;
            }
        }
        const auto parent = blockParents.find(block);
        if (parent == blockParents.end()) break;
        block = parent->second;
    }
    return {};
}

std::wstring StoryProbabilityCategory(const std::wstring& condition) {
    const size_t open = condition.find(L"（概率");
    if (open == std::wstring::npos) return L"概率";
    const size_t colon = condition.find(L"：", open);
    const size_t close = condition.find(L"）", open);
    if (colon != std::wstring::npos && close != std::wstring::npos && colon < close)
        return condition.substr(colon + 1, close - colon - 1);
    return L"概率";
}

bool ShareChapterEvent(const GuideEntry& left, const GuideEntry& right) {
    for (const GuideAction& first : left.sourceActions)
        for (const GuideAction& second : right.sourceActions)
            if (first.origin.source == second.origin.source &&
                first.origin.scene == second.origin.scene &&
                first.origin.event == second.origin.event) return true;
    return false;
}

void MergeStoryProbabilityEntries(GuideResult& result) {
    std::vector<bool> removed(result.entries.size(), false);
    for (size_t index = 0; index < result.entries.size(); ++index) {
        GuideEntry& probability = result.entries[index];
        if (probability.filter != GuideFilter::Story || probability.preserveText) continue;
        const size_t open = probability.conditionText.find(L"（概率");
        if (open == std::wstring::npos) continue;
        const std::wstring baseCondition = probability.conditionText.substr(0, open);
        for (size_t targetIndex = 0; targetIndex < result.entries.size(); ++targetIndex) {
            if (targetIndex == index) continue;
            GuideEntry& target = result.entries[targetIndex];
            if (target.filter != GuideFilter::Story || target.preserveText ||
                target.conditionText != baseCondition ||
                !ShareChapterEvent(target, probability)) continue;
            const std::wstring category = StoryProbabilityCategory(probability.conditionText);
            if (!target.changeText.empty()) target.changeText += L"；";
            target.changeText += category + L"：" + probability.changeText;
            target.text = JoinChapterConditionChange(target.conditionText, target.changeText);
            target.sourceActions.insert(target.sourceActions.end(),
                probability.sourceActions.begin(), probability.sourceActions.end());
            removed[index] = true;
            break;
        }
    }
    std::vector<GuideEntry> entries;
    entries.reserve(result.entries.size());
    for (size_t index = 0; index < result.entries.size(); ++index)
        if (!removed[index]) entries.push_back(std::move(result.entries[index]));
    result.entries = std::move(entries);
}

void AddRStoryEntries(const GuideContext& context, GuideResult& result) {
    struct StoryState {
        size_t event = SIZE_MAX;
        std::wstring speaker;
        std::wstring clickTarget;
    };
    std::unordered_map<size_t, size_t> blockParents;
    for (const GuideCommand& command : context.commands)
        blockParents.emplace(command.block, command.parentBlock);
    const auto inBlock = [&](size_t block, size_t target) {
        for (size_t depth = 0; block != SIZE_MAX && depth < 64; ++depth) {
            if (block == target) return true;
            const auto found = blockParents.find(block);
            if (found == blockParents.end()) break;
            block = found->second;
        }
        return false;
    };
    struct Branch {
        const GuideCommand* probability = nullptr;
        double raw = 0;
        std::wstring label;
        std::wstring category;
        std::vector<size_t> ordinals;
        size_t lastOrdinal = 0;
        size_t successBlock = SIZE_MAX;
        bool nested = false;
    };
    std::vector<Branch> branches;
    for (const GuideCommand& command : context.commands) {
        if (command.id != 0x6E || command.values.empty()) continue;
        size_t branchBlock = SIZE_MAX;
        for (const GuideCommand& next : context.commands) {
            if (next.blockOwnerOrdinal == command.ordinal) {
                branchBlock = next.block;
                break;
            }
        }
        if (branchBlock == SIZE_MAX) continue;
        std::vector<const GuideCommand*> body;
        for (const GuideCommand& next : context.commands)
            if (inBlock(next.block, branchBlock)) body.push_back(&next);
        Branch branch;
        branch.probability = &command;
        branch.raw = command.values[0];
        branch.successBlock = branchBlock;
        std::vector<std::wstring> outcomes;
        bool auraText = false;
        bool talentText = false;
        for (const GuideCommand* next : body) {
            for (const std::wstring& text : next->texts) {
                if (text.find(L"光环") != std::wstring::npos) auraText = true;
                if (text.find(L"天赋") != std::wstring::npos) talentText = true;
            }
            std::wstring outcome;
            if (RStoryOutcomeText(context, *next, true, outcome)) AddUnique(outcomes, outcome);
            branch.ordinals.push_back(next->ordinal);
            branch.lastOrdinal = std::max(branch.lastOrdinal, next->ordinal);
        }
        if (auraText) branch.category = L"光环";
        else if (talentText) branch.category = L"天赋";
        const std::wstring shortLabel = ShortRStoryLabel(body);
        const bool named = shortLabel.size() >= 2 && shortLabel.front() == L'【';
        branch.label = named ? shortLabel :
            (outcomes.empty() ? shortLabel : JoinStoryList(outcomes, L"且"));
        branches.push_back(std::move(branch));
    }
    std::sort(branches.begin(), branches.end(), [](const Branch& left, const Branch& right) {
        return left.probability->ordinal < right.probability->ordinal;
    });
    // A probability test inside another branch's success body is an effect
    // sub-draw (for example the random item inside 武库启动), not a sibling
    // outcome of the outer table. Its commands are already part of the parent
    // branch body, so exclude it from top-level chain grouping.
    for (size_t index = 0; index < branches.size(); ++index) {
        for (size_t outer = 0; outer < index; ++outer) {
            if (branches[outer].successBlock != SIZE_MAX &&
                inBlock(branches[index].probability->block, branches[outer].successBlock)) {
                branches[index].nested = true;
                break;
            }
        }
    }
    branches.erase(std::remove_if(branches.begin(), branches.end(),
        [](const Branch& branch) { return branch.nested; }), branches.end());

    struct Chain {
        std::vector<Branch> branches;
        Branch fallback;
        bool hasFallback = false;
        std::wstring change;
    };
    std::unordered_map<size_t, Chain> chainByOrdinal;
    std::unordered_map<size_t, bool> consumed;
    const auto branchKind = [](const Branch& branch) {
        if (branch.label.find(L"谢谢惠顾") != std::wstring::npos ||
            branch.label == L"失败" || branch.label == L"无奖励")
            return 0; // empty/no-op branch
        if (branch.label.compare(0, 2, L"获得") == 0 ||
            branch.label.compare(0, 2, L"失去") == 0)
            return 1; // reward branch
        return 2;     // dialogue-only branch
    };
    for (size_t i = 0; i < branches.size();) {
        size_t end = i + 1;
        while (end < branches.size() &&
            branches[end].probability->event == branches[i].probability->event &&
            branches[end].probability->ordinal > branches[end - 1].lastOrdinal &&
            branches[end].probability->ordinal - branches[end - 1].lastOrdinal < 200 &&
            inBlock(branches[end].probability->block, branches[end - 1].probability->block) &&
            !(branches[end - 1].successBlock != SIZE_MAX &&
              inBlock(branches[end].probability->block,
                  branches[end - 1].successBlock))) {
            // Only tests reachable through the previous branch's failure
            // continuation belong to the same table. A structurally separate
            // chain (another aura/talent table, or a test inside a success
            // body) must never be folded into this chain's percentages.
            ++end;
        }
        if (end - i < 2) {
            ++i;
            continue;
        }
        Chain chain;
        chain.branches.assign(branches.begin() + i, branches.begin() + end);
        bool lottery = false;
        for (const Branch& branch : chain.branches)
            if (branch.label.find(L"谢谢惠顾") != std::wstring::npos) lottery = true;
        // A nested probability table always ends with one unconditional
        // fallback block (the "otherwise" branch). Collect its outcomes so the
        // remaining probability is attributed instead of silently dropped.
        if (chain.branches.back().successBlock != SIZE_MAX) {
            size_t elseBlock = SIZE_MAX;
            bool sawElse = false;
            for (const GuideCommand& next : context.commands) {
                if (next.ordinal <= chain.branches.back().lastOrdinal) continue;
                if (next.block != chain.branches.back().probability->block) continue;
                if (!sawElse) {
                    if (next.id != 0x01) break;
                    sawElse = true;
                    continue;
                }
                if (next.id != 0x03) break;
                for (const GuideCommand& opener : context.commands) {
                    if (opener.blockOwnerOrdinal == next.ordinal) {
                        elseBlock = opener.block;
                        break;
                    }
                }
                break;
            }
            if (elseBlock != SIZE_MAX) {
                std::vector<const GuideCommand*> fallbackBody;
                bool nestedProbability = false;
                for (const GuideCommand& next : context.commands) {
                    if (!inBlock(next.block, elseBlock)) continue;
                    fallbackBody.push_back(&next);
                    if (next.id == 0x6E) nestedProbability = true;
                }
                if (!nestedProbability) {
                    Branch fallback;
                    fallback.probability = nullptr;
                    std::vector<std::wstring> outcomes;
                    for (const GuideCommand* next : fallbackBody) {
                        std::wstring outcome;
                        if (RStoryOutcomeText(context, *next, true, outcome)) AddUnique(outcomes, outcome);
                        fallback.ordinals.push_back(next->ordinal);
                        fallback.lastOrdinal = std::max(fallback.lastOrdinal, next->ordinal);
                    }
                    const std::wstring shortLabel = ShortRStoryLabel(fallbackBody);
                    const bool named = shortLabel.size() >= 2 && shortLabel.front() == L'【';
                    if (named) fallback.label = shortLabel;
                    else if (!outcomes.empty()) fallback.label = JoinStoryList(outcomes, L"且");
                    if (!fallback.label.empty()) {
                        chain.fallback = std::move(fallback);
                        chain.hasFallback = true;
                    }
                }
            }
        }
        std::vector<double> probabilities;
        if (lottery) {
            if (chain.hasFallback) probabilities = {50, 20, 15, 10.5, 4.5};
            else if (chain.branches.size() == 5) probabilities = {50, 20, 15, 10.5, 4.5};
        }
        if (probabilities.empty()) {
            double rawSum = 0;
            for (const Branch& branch : chain.branches) rawSum += branch.raw;
            if (!chain.hasFallback && rawSum <= 100.5) {
                for (const Branch& branch : chain.branches) probabilities.push_back(branch.raw);
            } else {
                double remaining = 100.0;
                for (const Branch& branch : chain.branches) {
                    const double probability = remaining * branch.raw / 100.0;
                    probabilities.push_back(probability);
                    remaining -= probability;
                }
                if (chain.hasFallback) probabilities.push_back(remaining);
            }
        }
        std::vector<std::pair<std::wstring, double>> displays;
        const auto addDisplay = [&](const std::wstring& label, double probability) {
            for (auto& display : displays) {
                if (display.first == label) {
                    display.second += probability;
                    return;
                }
            }
            displays.push_back({label, probability});
        };
        for (size_t index = 0; index < chain.branches.size(); ++index) {
            addDisplay(chain.branches[index].label, probabilities[index]);
            consumed[chain.branches[index].probability->ordinal] = true;
            for (size_t ordinal : chain.branches[index].ordinals) consumed[ordinal] = true;
        }
        if (chain.hasFallback) {
            addDisplay(chain.fallback.label, probabilities.back());
            for (size_t ordinal : chain.fallback.ordinals) consumed[ordinal] = true;
        }
        for (const auto& display : displays) {
            if (!chain.change.empty()) chain.change += L"；";
            chain.change += display.first + L" " +
                FormatStoryPercent(display.second) + L"%";
        }
        chainByOrdinal[chain.branches.front().probability->ordinal] = std::move(chain);
        i = end;
    }
    StoryState state;
    for (const GuideCommand& command : context.commands) {
        if (command.event != state.event) {
            state.event = command.event;
            state.speaker.clear();
            state.clickTarget.clear();
        }
        if (command.id == 0x2D && !command.values.empty()) {
            const std::wstring target =
                PersonReferenceName(context, command, 0, command.values[0]);
            if (!target.empty()) state.clickTarget = target;
            continue;
        }
        if (IsGuideDialogue(command.id)) {
            const std::vector<std::wstring> speakers = ExtractSpeakers(context, command);
            if (!speakers.empty()) state.speaker = speakers.back();
            continue;
        }
        const auto chain = chainByOrdinal.find(command.ordinal);
        if (chain != chainByOrdinal.end()) {
            std::vector<GuideCondition> conditions;
            for (const GuideCondition& condition : command.conditions)
                if (condition.id != 0x6E) conditions.push_back(condition);
            GuideCommand source = command;
            source.conditions = conditions;
            const std::wstring& subject =
                state.clickTarget.empty() ? state.speaker : state.clickTarget;
            std::wstring condition = RStoryConditionText(context, source, subject);
            if (condition.empty()) condition = L"剧情中";
            if (condition.find(L"概率") == std::wstring::npos) {
                bool auraChain = false;
                bool talentChain = false;
                bool lotteryChain = false;
                for (const Branch& branch : chain->second.branches) {
                    if (branch.category == L"光环") auraChain = true;
                    if (branch.category == L"天赋") talentChain = true;
                    if (branch.label.find(L"谢谢惠顾") != std::wstring::npos) lotteryChain = true;
                }
                std::wstring category;
                if (lotteryChain) category = L"抽奖";
                else if (auraChain) category = L"光环";
                else if (talentChain) category = L"天赋";
                else {
                    bool allRewards = true;
                    for (const Branch& branch : chain->second.branches)
                        if (branchKind(branch) != 1) allRewards = false;
                    if (allRewards) category = L"物品";
                }
                condition += category.empty() ? L"（概率）" : L"（概率：" + category + L"）";
            }
            AddChapterEntry(result, GuideFilter::Story, context, command,
                condition, chain->second.change);
            continue;
        }
        if (command.id == 0x6E || consumed.find(command.ordinal) != consumed.end()) continue;
        std::wstring change;
        if (!RStoryOutcomeText(context, command, false, change)) continue;
        const std::wstring& subject =
            state.clickTarget.empty() ? state.speaker : state.clickTarget;
        const std::wstring semantic = StoryBranchSemantic(context, command, blockParents);
        std::wstring condition = RStoryConditionText(context, command, subject, semantic);
        if (condition.empty()) condition = L"剧情中";
        AddChapterEntry(result, GuideFilter::Story, context, command,
            condition, std::move(change));
    }
    MergeStoryProbabilityEntries(result);
}

void AddRStoryForBattlefield(const GuideFile& file, const std::wstring& root,
    GuideResult& result, const std::atomic<bool>& cancelled, const BattleResourceSnapshot* shared) {
    if (file.battlefieldNumber < 0) return;
    wchar_t name[32] = {};
    swprintf_s(name, L"\\RS\\R_%02d.eex", file.battlefieldNumber);
    const std::wstring path = root + name;
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) return;
    std::vector<unsigned char> bytes;
    if (!ReadFileBytes(path, bytes)) return;
    GuideContext context;
    context.sourcePath = path;
    context.diagnostics = &result.diagnostics;
    if (!ParseScenarioScript(bytes, context.commands, &cancelled, &result.diagnostics)) return;
    LoadNames(root, context, &cancelled, shared);
    context.scenarioNumber = file.battlefieldNumber;
    context.scenarioKind = L'R';
    EnsureGuideVariableIndex(root, context, &cancelled);
    RecordUnknownGuideConditions(context);
    AddRStoryEntries(context, result);
}

std::wstring EntryConsolidationKey(const GuideEntry& entry) {
    if (entry.preserveText || entry.prefix.empty() || entry.actions.empty() ||
        entry.sourceActions.empty() || entry.hideInAll) return {};
    const GuideActionOrigin& origin = entry.sourceActions.front().origin;
    const std::wstring conditionKey = !entry.mergeConditionKey.empty() ? entry.mergeConditionKey :
        (!origin.mergeConditionKey.empty() ? origin.mergeConditionKey :
            ConditionKey(origin.event, origin.conditions));
    std::wstring key = std::to_wstring(static_cast<int>(entry.filter)) + L"|" +
        origin.source + L"|" + std::to_wstring(origin.scene) + L"|" + conditionKey;
    // Dialogue branches stay separate; effect summaries may combine equal
    // event/condition entries even when they originated in sibling blocks.
    if (entry.filter == GuideFilter::Dialog)
        key += L"|block:" + std::to_wstring(origin.block);
    return key;
}

void ConsolidateEquivalentEntries(GuideResult& result) {
    std::vector<GuideEntry> entries;
    std::unordered_map<std::wstring, size_t> positions;
    for (GuideEntry& entry : result.entries) {
        const std::wstring key = EntryConsolidationKey(entry);
        if (key.empty()) {
            entries.push_back(std::move(entry));
            continue;
        }
        auto found = positions.find(key);
        if (found == positions.end()) {
            positions.emplace(key, entries.size());
            entries.push_back(std::move(entry));
            continue;
        }
        GuideEntry& target = entries[found->second];
        for (const std::wstring& action : entry.actions)
            if (std::find(target.actions.begin(), target.actions.end(), action) == target.actions.end())
                target.actions.push_back(action);
        target.sourceActions.insert(target.sourceActions.end(),
            entry.sourceActions.begin(), entry.sourceActions.end());
        target.text = target.prefix + JoinGuideActions(target.actions) + L"。";
    }
    result.entries = std::move(entries);
}

void AttachNarrativeNotes(GuideResult& result) {
    for (GuideEntry& entry : result.entries) {
        if (entry.filter != GuideFilter::Dialog && entry.filter != GuideFilter::Duel) continue;
        if (entry.sourceActions.empty()) continue;
        const GuideActionOrigin& trigger = entry.sourceActions.front().origin;
        const size_t triggerOrdinal = trigger.ordinal;
        std::vector<std::wstring> notes;
        for (const GuideEntry& effect : result.entries) {
            if (effect.filter != GuideFilter::Status && effect.filter != GuideFilter::Items) continue;
            if (effect.sourceActions.empty()) continue;
            const GuideActionOrigin& origin = effect.sourceActions.front().origin;
            if (origin.source != trigger.source || origin.scene != trigger.scene ||
                origin.event != trigger.event || origin.ordinal <= triggerOrdinal) continue;
            std::wstring text = effect.changeText.empty() ? JoinGuideActions(effect.actions) : effect.changeText;
            if (!text.empty() && std::find(notes.begin(), notes.end(), text) == notes.end())
                notes.push_back(std::move(text));
        }
        std::wstring combined = entry.notes;
        for (const std::wstring& note : notes) {
            if (!combined.empty()) combined += L"；";
            combined += note;
        }
        entry.notes = combined;
        entry.text = entry.subject + (combined.empty() ? L"" : L"（" + combined + L"）");
    }
}

void MergeChapterEntries(GuideResult& result) {
    std::vector<GuideEntry> merged;
    for (GuideEntry& entry : result.entries) {
        if (entry.filter != GuideFilter::Status && entry.filter != GuideFilter::Items) {
            merged.push_back(std::move(entry));
            continue;
        }
        auto found = std::find_if(merged.begin(), merged.end(), [&](const GuideEntry& previous) {
            return previous.filter == entry.filter && previous.conditionText == entry.conditionText;
        });
        if (found == merged.end()) {
            merged.push_back(std::move(entry));
            continue;
        }
        if (entry.filter == GuideFilter::Items &&
            found->changeText.compare(0, 2, L"获得") == 0 &&
            entry.changeText.compare(0, 2, L"获得") == 0) {
            found->changeText = L"获得" + found->changeText.substr(2) + L"、" +
                entry.changeText.substr(2);
        } else if (found->changeText.find(entry.changeText) == std::wstring::npos) {
            found->changeText += L"；" + entry.changeText;
        }
        found->sourceActions.insert(found->sourceActions.end(),
            entry.sourceActions.begin(), entry.sourceActions.end());
        found->text = JoinChapterConditionChange(found->conditionText, found->changeText);
    }
    result.entries = std::move(merged);
}

bool IsTerminalChapterCondition(const std::wstring& condition) {
    return condition == L"战利品" || condition.find(L"完成本关") != std::wstring::npos ||
        condition.find(L"全灭敌军") != std::wstring::npos ||
        (condition.find(L"获取") != std::wstring::npos &&
         condition.find(L"的条件") != std::wstring::npos);
}

std::wstring JoinAlternativeCondition(const std::wstring& left, const std::wstring& right) {
    std::wstring first = left;
    const bool firstAfter = !first.empty() && first.back() == L'后';
    const bool secondAfter = !right.empty() && right.back() == L'后';
    if (firstAfter && secondAfter) first.pop_back();
    return first + L" 或 " + right;
}

bool ParseReachCondition(const std::wstring& text, int& x, int& y) {
    x = 0;
    y = 0;
    if (text.find(L" 或 ") != std::wstring::npos) return false;
    const std::wstring marker = L"到达（";
    const size_t open = text.find(marker);
    if (open == std::wstring::npos) return false;
    size_t cursor = open + marker.size();
    const auto readNumber = [&](int& value) {
        const size_t start = cursor;
        value = 0;
        while (cursor < text.size() && text[cursor] >= L'0' && text[cursor] <= L'9') {
            value = value * 10 + static_cast<int>(text[cursor] - L'0');
            if (value > 9999) return false;
            ++cursor;
        }
        return cursor > start;
    };
    if (!readNumber(x)) return false;
    if (cursor >= text.size() || text[cursor] != L'，') return false;
    ++cursor;
    if (!readNumber(y)) return false;
    if (cursor >= text.size() || text[cursor] != L'）') return false;
    ++cursor;
    if (cursor < text.size() && text[cursor] == L'后') ++cursor;
    return cursor == text.size();
}

bool SameChapterEvent(const GuideEntry& left, const GuideEntry& right) {
    if (left.sourceActions.empty() || right.sourceActions.empty()) return false;
    const GuideActionOrigin& first = left.sourceActions.front().origin;
    const GuideActionOrigin& second = right.sourceActions.front().origin;
    return first.event == second.event && first.source == second.source && first.scene == second.scene;
}

bool CanMergeAlternativeEntry(const GuideEntry& entry) {
    if (entry.preserveText || entry.hideInAll || entry.changeText.empty()) return false;
    if (entry.filter != GuideFilter::Status && entry.filter != GuideFilter::Items &&
        entry.filter != GuideFilter::Story) return false;
    return !IsTerminalChapterCondition(entry.conditionText);
}

void MergeAlternativeChapterEntries(GuideResult& result) {
    std::vector<GuideEntry> merged;
    for (GuideEntry& entry : result.entries) {
        if (!CanMergeAlternativeEntry(entry)) {
            merged.push_back(std::move(entry));
            continue;
        }
        auto target = merged.end();
        if (entry.filter == GuideFilter::Items) {
            int reachX = 0, reachY = 0;
            if (ParseReachCondition(entry.conditionText, reachX, reachY)) {
                merged.push_back(std::move(entry));
                continue;
            }
            // Item rewards keep the historical global alternative merge: an
            // identical reward reached from different triggers is still one
            // acquisition. Pure arrival triggers stay separate so they can be
            // ordered by map coordinates.
            target = std::find_if(merged.begin(), merged.end(), [&](const GuideEntry& previous) {
                int previousX = 0, previousY = 0;
                return previous.filter == entry.filter && previous.changeText == entry.changeText &&
                    CanMergeAlternativeEntry(previous) &&
                    !ParseReachCondition(previous.conditionText, previousX, previousY);
            });
        } else {
            if (!merged.empty() && merged.back().filter == entry.filter &&
                merged.back().changeText == entry.changeText &&
                CanMergeAlternativeEntry(merged.back())) {
                target = merged.end() - 1;
            }
            if (target == merged.end()) {
                target = std::find_if(merged.begin(), merged.end(), [&](const GuideEntry& previous) {
                    return previous.filter == entry.filter && previous.changeText == entry.changeText &&
                        CanMergeAlternativeEntry(previous) && SameChapterEvent(previous, entry);
                });
            }
        }
        if (target == merged.end()) {
            merged.push_back(std::move(entry));
            continue;
        }
        if (target->conditionText.find(entry.conditionText) == std::wstring::npos &&
            entry.conditionText.find(target->conditionText) == std::wstring::npos) {
            target->conditionText = JoinAlternativeCondition(target->conditionText, entry.conditionText);
            target->text = JoinChapterConditionChange(target->conditionText, target->changeText);
        }
        target->sourceActions.insert(target->sourceActions.end(),
            entry.sourceActions.begin(), entry.sourceActions.end());
    }
    result.entries = std::move(merged);
}

bool ParseChapterTurn(const std::wstring& text, double& turn) {
    bool found = false;
    turn = 0;
    for (size_t at = 0; (at = text.find(L'第', at)) != std::wstring::npos; ++at) {
        size_t cursor = at + 1;
        while (cursor < text.size() && text[cursor] == L' ') ++cursor;
        const size_t digits = cursor;
        int number = 0;
        while (cursor < text.size() && text[cursor] >= L'0' && text[cursor] <= L'9') {
            number = number * 10 + static_cast<int>(text[cursor] - L'0');
            ++cursor;
        }
        if (cursor == digits) continue;
        while (cursor < text.size() && text[cursor] == L' ') ++cursor;
        if (text.compare(cursor, 2, L"回合") != 0) continue;
        cursor += 2;
        double value = static_cast<double>(number);
        if (text.compare(cursor, 1, L"前") == 0) value -= 0.5;
        if (!found || value < turn) {
            turn = value;
            found = true;
        }
    }
    return found;
}

int ChapterPhaseKey(const std::wstring& text) {
    int phase = 3;
    if (text.find(L"我军阶段开始") != std::wstring::npos) phase = std::min(phase, 0);
    if (text.find(L"友军阶段开始") != std::wstring::npos) phase = std::min(phase, 1);
    if (text.find(L"敌军阶段开始") != std::wstring::npos) phase = std::min(phase, 2);
    return phase;
}

void StripCampPrefix(std::wstring& name) {
    static const wchar_t* prefixes[] = {L"敌军", L"友军", L"我军", L"援军"};
    for (const wchar_t* prefix : prefixes) {
        const size_t length = wcslen(prefix);
        if (name.size() > length && name.compare(0, length, prefix) == 0) {
            name.erase(0, length);
            break;
        }
    }
    while (!name.empty() && name.front() == L' ') name.erase(name.begin());
    while (!name.empty() && name.back() == L' ') name.pop_back();
}

std::vector<std::wstring> EffectRetreatTokens(const std::wstring& text) {
    std::vector<std::wstring> tokens;
    size_t start = 0;
    while (start <= text.size()) {
        const size_t end = text.find(L'；', start);
        std::wstring part = text.substr(start,
            end == std::wstring::npos ? std::wstring::npos : end - start);
        StripCampPrefix(part);
        for (const wchar_t* suffix : {L"死亡", L"撤退"}) {
            const size_t length = wcslen(suffix);
            if (part.size() > length && part.compare(part.size() - length, length, suffix) == 0) {
                std::wstring name = part.substr(0, part.size() - length);
                StripCampPrefix(name);
                AddUnique(tokens, name);
            }
        }
        if (end == std::wstring::npos) break;
        start = end + 1;
    }
    return tokens;
}

std::vector<std::wstring> ConditionRetreatTokens(const std::wstring& text) {
    std::vector<std::wstring> tokens;
    for (const wchar_t* suffix : {L"死亡", L"撤退"}) {
        const size_t length = wcslen(suffix);
        for (size_t at = 0; (at = text.find(suffix, at)) != std::wstring::npos; at += length) {
            if (text.compare(at + length, 3, L"未发生") == 0) continue;
            size_t start = at;
            while (start > 0) {
                const wchar_t ch = text[start - 1];
                if (ch == L'且' || ch == L'，' || ch == L'（' || ch == L' ') break;
                --start;
            }
            std::wstring name = text.substr(start, at - start);
            StripCampPrefix(name);
            if (!name.empty() && name.size() <= 16) AddUnique(tokens, name);
        }
    }
    return tokens;
}

void SortReachItemGroups(GuideResult& result) {
    std::unordered_map<std::wstring, std::vector<size_t>> groups;
    for (size_t index = 0; index < result.entries.size(); ++index) {
        const GuideEntry& entry = result.entries[index];
        if (entry.filter != GuideFilter::Items) continue;
        int x = 0, y = 0;
        if (ParseReachCondition(entry.conditionText, x, y))
            groups[entry.changeText].push_back(index);
    }
    for (auto& group : groups) {
        std::vector<size_t>& slots = group.second;
        if (slots.size() < 2) continue;
        std::vector<std::pair<std::pair<int, int>, size_t>> ordered;
        ordered.reserve(slots.size());
        for (size_t index : slots) {
            int x = 0, y = 0;
            ParseReachCondition(result.entries[index].conditionText, x, y);
            ordered.push_back({{x, y}, index});
        }
        std::stable_sort(ordered.begin(), ordered.end(),
            [](const std::pair<std::pair<int, int>, size_t>& left,
                const std::pair<std::pair<int, int>, size_t>& right) {
                if (left.first.first != right.first.first)
                    return left.first.first < right.first.first;
                if (left.first.second != right.first.second)
                    return left.first.second < right.first.second;
                return left.second < right.second;
            });
        std::vector<GuideEntry> values;
        values.reserve(ordered.size());
        for (const auto& item : ordered)
            values.push_back(std::move(result.entries[item.second]));
        for (size_t i = 0; i < slots.size(); ++i)
            result.entries[slots[i]] = std::move(values[i]);
    }
}

void SortChapterEntries(GuideResult& result) {
    for (GuideFilter filter : {GuideFilter::Status, GuideFilter::Items}) {
        std::vector<size_t> slots;
        for (size_t i = 0; i < result.entries.size(); ++i)
            if (result.entries[i].filter == filter) slots.push_back(i);
        if (slots.size() < 2) continue;
        std::vector<GuideEntry> entries;
        for (size_t slot : slots) entries.push_back(std::move(result.entries[slot]));
        struct SortKey {
            double turn = 0;
            int phase = 3;
            size_t original = 0;
        };
        std::vector<SortKey> keys(entries.size());
        double maximumTurn = 0;
        for (size_t i = 0; i < entries.size(); ++i) {
            keys[i].original = i;
            keys[i].phase = ChapterPhaseKey(entries[i].conditionText);
            if (entries[i].conditionText == L"战斗开始时") {
                keys[i].turn = 0;
            } else if (IsTerminalChapterCondition(entries[i].conditionText)) {
                keys[i].turn = 1.0e9;
            } else if (ParseChapterTurn(entries[i].conditionText, keys[i].turn)) {
                maximumTurn = std::max(maximumTurn, keys[i].turn);
            } else {
                keys[i].turn = maximumTurn + 0.5;
            }
        }
        std::unordered_map<std::wstring, std::vector<size_t>> producers;
        for (size_t i = 0; i < entries.size(); ++i)
            for (const std::wstring& token : EffectRetreatTokens(entries[i].changeText))
                producers[token].push_back(i);
        std::vector<std::vector<size_t>> edges(entries.size());
        std::vector<int> indegree(entries.size(), 0);
        for (size_t i = 0; i < entries.size(); ++i) {
            for (const std::wstring& token : ConditionRetreatTokens(entries[i].conditionText)) {
                const auto found = producers.find(token);
                if (found == producers.end()) continue;
                for (size_t producer : found->second) {
                    if (producer == i) continue;
                    if (std::find(edges[producer].begin(), edges[producer].end(), i) != edges[producer].end())
                        continue;
                    edges[producer].push_back(i);
                    ++indegree[i];
                }
            }
        }
        const auto before = [&](size_t left, size_t right) {
            if (keys[left].turn != keys[right].turn) return keys[left].turn < keys[right].turn;
            if (keys[left].phase != keys[right].phase) return keys[left].phase < keys[right].phase;
            return keys[left].original < keys[right].original;
        };
        std::vector<bool> placed(entries.size(), false);
        std::vector<size_t> order;
        order.reserve(entries.size());
        while (order.size() < entries.size()) {
            size_t best = entries.size();
            for (size_t i = 0; i < entries.size(); ++i)
                if (!placed[i] && indegree[i] == 0 && (best == entries.size() || before(i, best)))
                    best = i;
            if (best == entries.size()) {
                for (size_t i = 0; i < entries.size(); ++i)
                    if (!placed[i] && (best == entries.size() || before(i, best))) best = i;
            }
            placed[best] = true;
            order.push_back(best);
            for (size_t next : edges[best]) if (!placed[next] && indegree[next] > 0) --indegree[next];
        }
        for (size_t i = 0; i < slots.size(); ++i)
            result.entries[slots[i]] = std::move(entries[order[i]]);
    }
    SortReachItemGroups(result);
}

std::wstring FileTitle(const std::wstring& path, int number);

void PersistGuideDiagnostics(const std::wstring& root, const std::wstring& diagnostics) {
    if (diagnostics.empty()) return;
    static std::mutex lock;
    std::lock_guard<std::mutex> guard(lock);
    const std::wstring patch = root + L"\\patch";
    const std::wstring privateRoot = PatchPrivatePath(root, CompiledEngineProfile());
    const std::wstring directory = privateRoot + L"\\diagnostics";
    CreateDirectoryW(patch.c_str(), nullptr);
    CreateDirectoryW(privateRoot.c_str(), nullptr);
    CreateDirectoryW(directory.c_str(), nullptr);
    const std::wstring path = directory + L"\\guide.log";
    HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER size = {};
    if (GetFileSizeEx(file, &size) && size.QuadPart < 1024 * 1024 && diagnostics.size() < 64 * 1024) {
        DWORD written = 0;
        if (!size.QuadPart) { const WORD bom = 0xFEFF; WriteFile(file, &bom, sizeof(bom), &written, nullptr); }
        WriteFile(file, diagnostics.data(), static_cast<DWORD>(diagnostics.size() * sizeof(wchar_t)), &written, nullptr);
    }
    CloseHandle(file);
}

GuideResult AnalyzeScenario(const GuideFile& file, const std::wstring& root, const std::atomic<bool>& cancelled,
    bool persistDiagnostics = true, const BattleResourceSnapshot* shared = nullptr) {
    GuideResult result;
    result.title = FileTitle(file.battlefieldPath, file.battlefieldNumber) + L"简易攻略";
    if (cancelled) return result;
    std::vector<unsigned char> bytes;
    GuideContext context;
    std::wstring sourcePath = file.battlefieldPath;
    if (GetFileAttributesW(sourcePath.c_str()) == INVALID_FILE_ATTRIBUTES)
        sourcePath = file.path;
    const bool sourceIsBattlefield = _wcsicmp(sourcePath.c_str(), file.battlefieldPath.c_str()) == 0;
    context.sourcePath = sourcePath;
    context.diagnostics = &result.diagnostics;
    const bool readable = ReadFileBytes(sourcePath, bytes);
    if (readable && ParseScenarioScript(bytes, context.commands, &cancelled, &result.diagnostics)) {
        result.parsed = true;
        if (cancelled) return result;
        LoadNames(root, context, &cancelled, shared);
        result.resources = context.resources;
        result.hasResources = true;
        context.scenarioNumber = file.battlefieldNumber;
        context.scenarioKind = sourceIsBattlefield ? L'S' : L'R';
        EnsureGuideVariableIndex(root, context, &cancelled);
        RecordUnknownGuideConditions(context);
        if (sourceIsBattlefield) {
            CollectDeployments(context, context.units);
            AddDialogEntries(context, result);
            AddAmbushEntries(context, result);
            AddAiEntries(context, result);
            AddRewardEntries(context, result);
            AddRStoryForBattlefield(file, root, result, cancelled, shared);
        } else {
            AddRStoryEntries(context, result);
        }
        for (auto& entry : result.entries) {
            entry.conditionKey = sourcePath + L"|" + entry.conditionKey;
            entry.mergeConditionKey = sourcePath + L"|" + entry.mergeConditionKey;
        }
    }
    if (persistDiagnostics) PersistGuideDiagnostics(root, result.diagnostics);
    if (!result.parsed) result.readStatus = readable ? L"剧本解析失败，请检查剧本格式与攻略诊断。" : L"攻略剧本文件不可读。";
    else if (result.hasResources && (!result.resources.peopleReady || !result.resources.itemsReady))
        result.readStatus = L"名称表尚未完整就绪，缺失名称使用明确的 ID 回退；进入战场或读档后可重新打开攻略。";
    else if (result.diagnostics.find(L"name-missing:") != std::wstring::npos)
        result.readStatus = L"部分名称缺失，相应事件保留并使用 ID 回退。";
    AttachNarrativeNotes(result);
    MergeChapterEntries(result);
    MergeAlternativeChapterEntries(result);
    SortChapterEntries(result);
    return result;
}

GuideResult ReadGuideDisplay(const GuideFile& file, const std::wstring& root,
    const std::atomic<bool>& cancelled) {
    GuideBook book;
    std::wstring body;
    if (ReadGuideBook(root, book, &cancelled) && !cancelled.load() &&
        GetAuthoredGuideBody(book, file.battlefieldNumber, body)) {
        GuideResult result;
        result.title = FileTitle(file.battlefieldPath, file.battlefieldNumber) + L"简易攻略";
        result.authored = true;
        result.authoredBody = std::move(body);
        return result;
    }
    return AnalyzeScenario(file, root, cancelled);
}

std::wstring FileTitle(const std::wstring& path, int number) {
    (void)path;
    return std::wstring(L"第 ") + (number < 10 ? L"0" : L"") + std::to_wstring(number) + L" 关";
}

bool ParseScenarioName(const std::wstring& path, wchar_t& kind, int& number, std::wstring* name = nullptr) {
    const wchar_t* slash = wcsrchr(path.c_str(), L'\\');
    const wchar_t* forward = wcsrchr(path.c_str(), L'/');
    const wchar_t* fileName = slash && (!forward || slash > forward) ? slash + 1 : forward ? forward + 1 : path.c_str();
    if ((fileName[0] != L'R' && fileName[0] != L'r' && fileName[0] != L'S' && fileName[0] != L's') ||
        fileName[1] != L'_') return false;
    wchar_t* end = nullptr;
    const long parsed = wcstol(fileName + 2, &end, 10);
    if (end == fileName + 2 || parsed < 0 || parsed > 999 || _wcsicmp(end, L".eex") != 0) return false;
    kind = static_cast<wchar_t>(towupper(fileName[0]));
    number = static_cast<int>(parsed);
    if (name) *name = fileName;
    return true;
}

bool FileExists(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

std::wstring ScenarioPath(const std::wstring& root, wchar_t kind, int number) {
    wchar_t name[32] = {};
    swprintf_s(name, L"%c_%02d.eex", kind, number);
    return root + L"\\RS\\" + name;
}

bool ScenarioJumpName(int rawValue, std::wstring& target) {
    const int64_t adjusted = static_cast<int64_t>(rawValue) + 1;
    if (adjusted <= 0) return false;
    const wchar_t kind = (adjusted & 1) == 0 ? L'R' : L'S';
    const int64_t number = adjusted / 2;
    if (number < 0 || number > 999) return false;
    wchar_t name[32] = {};
    swprintf_s(name, L"%c_%02d.eex", kind, static_cast<int>(number));
    target = name;
    return true;
}

bool ReadScenarioJumpNames(const std::wstring& scenarioPath, std::vector<std::wstring>& targets) {
    targets.clear();
    std::vector<unsigned char> bytes;
    std::vector<GuideCommand> commands;
    if (!ReadFileBytes(scenarioPath, bytes) || !ParseEex(bytes, commands)) return false;
    for (const GuideCommand& command : commands) {
        if (command.id != 0x11 || command.values.empty()) continue;
        std::wstring target;
        if (ScenarioJumpName(command.values[0], target) &&
            std::find(targets.begin(), targets.end(), target) == targets.end()) targets.push_back(target);
    }
    return true;
}

bool ResolveBattlefieldPath(const std::wstring& scenarioPath, const std::wstring& root,
    std::wstring& battlefieldPath, int& battlefieldNumber) {
    wchar_t kind = 0;
    int number = 0;
    if (!ParseScenarioName(scenarioPath, kind, number)) return false;
    if (kind == L'S') {
        battlefieldPath = scenarioPath;
        battlefieldNumber = number;
        return true;
    }
    // R_NN belongs to S_NN.  Prefer the same-number battlefield before
    // falling back to an arbitrary jump target.
    const std::wstring sameNumber = ScenarioPath(root, L'S', number);
    if (FileExists(sameNumber)) {
        battlefieldPath = sameNumber;
        battlefieldNumber = number;
        return true;
    }
    std::vector<std::wstring> targets;
    if (ReadScenarioJumpNames(scenarioPath, targets)) {
        for (const std::wstring& targetName : targets) {
            wchar_t targetKind = 0;
            int target = 0;
            if (!ParseScenarioName(targetName, targetKind, target) || targetKind != L'S') continue;
            const std::wstring candidate = ScenarioPath(root, targetKind, target);
            if (!FileExists(candidate)) continue;
            battlefieldPath = candidate;
            battlefieldNumber = target;
            return true;
        }
    }
    battlefieldPath = ScenarioPath(root, L'S', number);
    battlefieldNumber = number;
    return true;
}

bool BuildGuideFile(const std::wstring& scenarioPath, const std::wstring& root, GuideFile& file) {
    wchar_t kind = 0;
    int number = 0;
    std::wstring name;
    if (!ParseScenarioName(scenarioPath, kind, number, &name)) return false;
    file = GuideFile();
    file.path = scenarioPath;
    file.name = name;
    file.number = number;
    file.isBattlefield = kind == L'S';
    if (!ResolveBattlefieldPath(scenarioPath, root, file.battlefieldPath, file.battlefieldNumber)) return false;
    const std::wstring source = std::wstring(1, kind) + L"_" + (number < 10 ? L"0" : L"") +
        std::to_wstring(number);
    const std::wstring target = L"S_" + std::wstring(file.battlefieldNumber < 10 ? L"0" : L"") +
        std::to_wstring(file.battlefieldNumber);
    file.title = source;
    if (!file.isBattlefield) file.title += L" → " + target;
    file.title += L" / " + FileTitle(file.battlefieldPath, file.battlefieldNumber);
    return true;
}

void ScanPattern(const wchar_t* patternName) {
    const std::wstring pattern = gGuideRoot + L"\\RS\\" + patternName;
    WIN32_FIND_DATAW data = {};
    HANDLE find = FindFirstFileW(pattern.c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) return;
    do {
        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        GuideFile file;
        if (BuildGuideFile(gGuideRoot + L"\\RS\\" + data.cFileName, gGuideRoot, file))
            gGuideFiles.push_back(std::move(file));
    } while (FindNextFileW(find, &data));
    FindClose(find);
}

void ScanFiles() {
    gGuideFiles.clear();
    ScanPattern(L"R_*.eex");
    ScanPattern(L"S_*.eex");
    std::sort(gGuideFiles.begin(), gGuideFiles.end(), [](const GuideFile& left, const GuideFile& right) {
        if (left.number != right.number) return left.number < right.number;
        return left.isBattlefield < right.isBattlefield;
    });
}

std::wstring RenderGuideBody(const GuideResult& result);

struct GuideExportPiece {
    int number = 0;
    std::wstring body;
};

std::wstring TrimGuideLineBreaks(std::wstring value) {
    while (value.size() >= 2 && value[value.size() - 2] == L'\r' && value.back() == L'\n')
        value.resize(value.size() - 2);
    return value;
}

std::wstring BuildGuideExportText(const std::vector<GuideExportPiece>& pieces) {
    std::wstring output;
    for (const GuideExportPiece& piece : pieces) {
        if (!output.empty()) output += L"\r\n\r\n";
        output += FileTitle(L"", piece.number) + L"简易攻略\r\n";
        output += TrimGuideLineBreaks(piece.body);
    }
    return output;
}

std::wstring GuideSystemError(const wchar_t* action, DWORD code) {
    wchar_t* description = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
        FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0,
        reinterpret_cast<wchar_t*>(&description), 0, nullptr);
    std::wstring error = action;
    if (description) { error += L"\n"; error += description; LocalFree(description); }
    error += L"\n错误代码：" + std::to_wstring(code);
    return error;
}

bool WriteGuideBookFile(const std::wstring& root, const std::wstring& text, std::wstring& error,
    const std::atomic<bool>* cancelled = nullptr, const BattleResourceSnapshot* resources = nullptr) {
    error.clear();
    if (text.empty() || text.size() > static_cast<size_t>(INT_MAX)) {
        error = L"攻略内容为空或过长，未修改原文件。";
        return false;
    }
    const int bytesRequired = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.c_str(),
        static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (bytesRequired <= 0 || static_cast<size_t>(bytesRequired) > kGuideBookBytes - 3) {
        error = L"无法将攻略转换为 UTF-8。";
        return false;
    }
    std::string utf8(static_cast<size_t>(bytesRequired), '\0');
    if (bytesRequired > 0 && WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.c_str(),
        static_cast<int>(text.size()), utf8.data(), bytesRequired, nullptr, nullptr) != bytesRequired) {
        error = L"无法将攻略转换为 UTF-8。";
        return false;
    }
    std::vector<unsigned char> bytes;
    bytes.reserve(3 + utf8.size());
    bytes.push_back(0xEF);
    bytes.push_back(0xBB);
    bytes.push_back(0xBF);
    bytes.insert(bytes.end(), utf8.begin(), utf8.end());

    const std::wstring target = root + L"\\简易攻略.txt";
    std::wstring temporary;
    HANDLE file = INVALID_HANDLE_VALUE;
    for (unsigned attempt = 0; attempt < 8 && file == INVALID_HANDLE_VALUE; ++attempt) {
        temporary = root + L"\\简易攻略.txt.tmp-" + std::to_wstring(GetCurrentProcessId()) +
            L"-" + std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(attempt);
        file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    if (file == INVALID_HANDLE_VALUE) {
        error = GuideSystemError(L"无法创建攻略临时文件。", GetLastError());
        return false;
    }
    DWORD written = 0;
    const bool wrote = bytes.empty() || (bytes.size() <= 0xffffffffu &&
        WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) != FALSE &&
        written == bytes.size());
    const bool flushed = wrote && FlushFileBuffers(file) != FALSE;
    const DWORD writeError = flushed ? ERROR_SUCCESS : GetLastError();
    CloseHandle(file);
    if (cancelled && cancelled->load()) {
        DeleteFileW(temporary.c_str());
        error = L"导出已取消。";
        return false;
    }
    if (resources && !IsBattleResourceSnapshotCurrent(*resources)) {
        DeleteFileW(temporary.c_str());
        error = L"运行时名称已变化，本次导出未替换原文件。";
        return false;
    }
    if (!flushed || MoveFileExW(temporary.c_str(), target.c_str(),
        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == FALSE) {
        const DWORD code = flushed ? GetLastError() : writeError;
        DeleteFileW(temporary.c_str());
        error = GuideSystemError(L"无法保存简易攻略.txt，原文件未修改。", code);
        return false;
    }
    return true;
}

bool EnumerateExportGuideFiles(const std::wstring& root, std::vector<GuideFile>& files,
    std::vector<int>& skipped, std::wstring& error, const std::atomic<bool>* cancelled) {
    files.clear();
    skipped.clear();
    const std::wstring pattern = root + L"\\RS\\S_*.eex";
    WIN32_FIND_DATAW data = {};
    HANDLE find = FindFirstFileW(pattern.c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) {
        const DWORD code = GetLastError();
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) return true;
        error = GuideSystemError(L"无法扫描 RS 文件夹。", code);
        return false;
    }
    std::vector<GuideFile> candidates;
    do {
        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const std::wstring path = root + L"\\RS\\" + data.cFileName;
        GuideFile file;
        if (!BuildGuideFile(path, root, file) || !file.isBattlefield) continue;
        // Empty placeholders are outside the requested export range.
        if (data.nFileSizeHigh == 0 && data.nFileSizeLow == 0) continue;
        candidates.push_back(std::move(file));
    } while (FindNextFileW(find, &data));
    const DWORD scanError = GetLastError();
    FindClose(find);
    if (scanError != ERROR_NO_MORE_FILES) {
        error = GuideSystemError(L"扫描 RS 文件夹时失败。", scanError);
        return false;
    }
    std::sort(candidates.begin(), candidates.end(), [](const GuideFile& left, const GuideFile& right) {
        if (left.number != right.number) return left.number < right.number;
        const std::wstring canonical = L"S_" + std::wstring(left.number < 10 ? L"0" : L"") +
            std::to_wstring(left.number) + L".eex";
        const bool leftCanonical = !_wcsicmp(left.name.c_str(), canonical.c_str());
        const bool rightCanonical = !_wcsicmp(right.name.c_str(), canonical.c_str());
        if (leftCanonical != rightCanonical) return leftCanonical;
        return _wcsicmp(left.name.c_str(), right.name.c_str()) < 0;
    });
    for (size_t start = 0; start < candidates.size();) {
        size_t end = start + 1;
        while (end < candidates.size() && candidates[end].number == candidates[start].number) ++end;
        bool found = false;
        for (size_t index = start; index < end && !found; ++index) {
            if (cancelled && cancelled->load()) return false;
            std::vector<unsigned char> bytes;
            std::vector<GuideCommand> commands;
            if (ReadFileBytes(candidates[index].path, bytes) && !bytes.empty() &&
                ParseEex(bytes, commands, cancelled)) {
                files.push_back(std::move(candidates[index]));
                found = true;
            }
        }
        if (!found) skipped.push_back(candidates[start].number);
        start = end;
    }
    return true;
}

bool BuildGuideExportForRoot(const std::wstring& root, std::wstring& text,
    std::vector<int>& skipped, size_t& success, std::wstring& error,
    const std::atomic<bool>* cancelled = nullptr, BattleResourceSnapshot* usedResources = nullptr,
    unsigned retry = 0) {
    text.clear();
    error.clear();
    success = 0;
    std::vector<GuideFile> files;
    if (!EnumerateExportGuideFiles(root, files, skipped, error, cancelled)) {
        return false;
    }
    if (files.empty()) {
        error = L"没有找到可导出的有效 S 剧本。";
        return false;
    }
    std::vector<GuideExportPiece> pieces;
    pieces.reserve(files.size());
    size_t characters = 0;
    const BattleResourceSnapshot resources = CaptureGuideResources(root, cancelled);
    for (const GuideFile& file : files) {
        if (cancelled && cancelled->load()) return false;
        if (!IsBattleResourceSnapshotCurrent(resources)) {
            if (retry < 2) return BuildGuideExportForRoot(root, text, skipped, success, error,
                cancelled, usedResources, retry + 1);
            error = L"运行时名称在导出期间持续变化，请待读档或切关完成后重试。";
            return false;
        }
        const std::atomic<bool> neverCancelled(false);
        GuideResult result = AnalyzeScenario(file, root, cancelled ? *cancelled : neverCancelled, true, &resources);
        if (!result.parsed) {
            skipped.push_back(file.number);
            continue;
        }
        std::wstring body = RenderGuideBody(result);
        characters += body.size() + result.title.size() + 4;
        if (characters > kGuideBookBytes / sizeof(wchar_t)) {
            error = L"攻略内容超过 64 MiB，未修改原文件。";
            return false;
        }
        pieces.push_back({file.number, std::move(body)});
    }
    if (pieces.empty()) {
        error = L"没有成功生成任何攻略内容。";
        return false;
    }
    if (!IsBattleResourceSnapshotCurrent(resources)) {
        if (retry < 2) return BuildGuideExportForRoot(root, text, skipped, success, error,
            cancelled, usedResources, retry + 1);
        error = L"运行时名称在导出期间变化，本次结果未提交。";
        return false;
    }
    if (usedResources) *usedResources = resources;
    text = BuildGuideExportText(pieces);
    std::sort(skipped.begin(), skipped.end());
    skipped.erase(std::unique(skipped.begin(), skipped.end()), skipped.end());
    success = pieces.size();
    return !text.empty();
}

std::wstring ObservedScenarioName() {
    AcquireSRWLockShared(&gObservedScenarioLock);
    const std::wstring result = gObservedScenarioName;
    ReleaseSRWLockShared(&gObservedScenarioLock);
    return result;
}

int DefaultScenarioIndex() {
    const std::wstring observed = ObservedScenarioName();
    if (!observed.empty()) {
        for (size_t i = 0; i < gGuideFiles.size(); ++i)
            if (!_wcsicmp(gGuideFiles[i].name.c_str(), observed.c_str())) return static_cast<int>(i);
    }
    for (size_t i = 0; i < gGuideFiles.size(); ++i)
        if (gGuideFiles[i].isBattlefield && gGuideFiles[i].number == 0) return static_cast<int>(i);
    return gGuideFiles.empty() ? -1 : 0;
}

std::wstring GuideDisplaySettingsPath() {
    return gGuideRoot.empty() ? std::wstring() :
        PatchPrivatePath(gGuideRoot, CompiledEngineProfile()) + L"\\guide-ui.ini";
}

void NormalizeGuideDisplaySettings(GuideDisplaySettings& settings) {
    settings.fontSize = std::clamp(settings.fontSize,
        kGuideFontSizeMinimum, kGuideFontSizeMaximum);
    settings.lineSpacing = std::clamp(settings.lineSpacing,
        kGuideLineSpacingMinimum, kGuideLineSpacingMaximum);
}

void LoadGuideDisplaySettings() {
    gGuideDisplaySettings = GuideDisplaySettings();
    const std::wstring path = GuideDisplaySettingsPath();
    if (!path.empty()) {
        gGuideDisplaySettings.fontSize = GetPrivateProfileIntW(
            L"Guide", L"FontHeightTwips", gGuideDisplaySettings.fontSize, path.c_str());
        gGuideDisplaySettings.lineSpacing = GetPrivateProfileIntW(
            L"Guide", L"LineSpacingTwips", gGuideDisplaySettings.lineSpacing, path.c_str());
    }
    NormalizeGuideDisplaySettings(gGuideDisplaySettings);
}

bool SaveGuideDisplaySettings() {
    const std::wstring path = GuideDisplaySettingsPath();
    if (path.empty()) return false;
    CreateDirectoryW((gGuideRoot + L"\\patch").c_str(), nullptr);
    CreateDirectoryW(PatchPrivatePath(gGuideRoot, CompiledEngineProfile()).c_str(), nullptr);
    const std::wstring contents = L"\xfeff[Guide]\r\nFontHeightTwips=" +
        std::to_wstring(gGuideDisplaySettings.fontSize) + L"\r\nLineSpacingTwips=" +
        std::to_wstring(gGuideDisplaySettings.lineSpacing) + L"\r\n";
    std::wstring temporary;
    HANDLE file = INVALID_HANDLE_VALUE;
    for (unsigned attempt = 0; attempt < 8 && file == INVALID_HANDLE_VALUE; ++attempt) {
        temporary = path + L".tmp-" + std::to_wstring(GetCurrentProcessId()) +
            L"-" + std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(attempt);
        file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    if (file == INVALID_HANDLE_VALUE) return false;
    const DWORD bytes = static_cast<DWORD>(contents.size() * sizeof(wchar_t));
    DWORD written = 0;
    const bool saved = WriteFile(file, contents.data(), bytes, &written, nullptr) != FALSE &&
        written == bytes && FlushFileBuffers(file) != FALSE;
    const bool closed = CloseHandle(file) != FALSE;
    if (!saved || !closed || MoveFileExW(temporary.c_str(), path.c_str(),
        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == FALSE) {
        DeleteFileW(temporary.c_str());
        return false;
    }
    // Flush the profile API cache so a later window reads the replaced file.
    WritePrivateProfileStringW(nullptr, nullptr, nullptr, path.c_str());
    return true;
}

bool ReadGuideDisplayValue(HWND control, int minimum, int maximum, int& value) {
    if (!control) return false;
    wchar_t buffer[64] = {};
    const int length = GetWindowTextW(control, buffer, static_cast<int>(_countof(buffer)));
    if (length <= 0 || length >= static_cast<int>(_countof(buffer))) return false;
    wchar_t* end = nullptr;
    const long parsed = wcstol(buffer, &end, 10);
    if (end == buffer || *end != L'\0' || parsed < minimum || parsed > maximum) return false;
    value = static_cast<int>(parsed);
    return true;
}

void WriteGuideDisplayControls() {
    if (gGuideFontSize)
        SetDlgItemInt(gGuideWindow, kGuideFontSize,
            static_cast<UINT>(gGuideDisplaySettings.fontSize), FALSE);
    if (gGuideLineSpacing)
        SetDlgItemInt(gGuideWindow, kGuideLineSpacing,
            static_cast<UINT>(gGuideDisplaySettings.lineSpacing), FALSE);
}

void ApplyGuideTextFormat(bool preservePosition = false) {
    if (!gGuideText) return;
    if (!gGuideUsesRichEdit) {
        int dpi = 96;
        HDC dc = GetDC(gGuideText);
        if (dc) { dpi = GetDeviceCaps(dc, LOGPIXELSY); ReleaseDC(gGuideText, dc); }
        HFONT font = CreateFontW(-MulDiv(gGuideDisplaySettings.fontSize, dpi, 1440),
            0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
            CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
        if (font) {
            SendMessageW(gGuideText, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
            if (gGuideBodyFont) DeleteObject(gGuideBodyFont);
            gGuideBodyFont = font;
        }
        return;
    }
    CHARRANGE selection = {};
    POINT scroll = {};
    if (preservePosition) {
        SendMessageW(gGuideText, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&selection));
        SendMessageW(gGuideText, EM_GETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&scroll));
    }
    CHARFORMAT2W character = {};
    character.cbSize = sizeof(character);
    character.dwMask = CFM_FACE | CFM_SIZE;
    character.yHeight = gGuideDisplaySettings.fontSize;
    wcscpy_s(character.szFaceName, L"Microsoft YaHei UI");
    PARAFORMAT2 format = {};
    format.cbSize = sizeof(format);
    format.dwMask = PFM_SPACEAFTER;
    format.bLineSpacingRule = 1;
    format.dyLineSpacing = 0;
    format.dySpaceAfter = gGuideDisplaySettings.lineSpacing;
    SendMessageW(gGuideText, EM_SETSEL, 0, -1);
    SendMessageW(gGuideText, EM_SETCHARFORMAT, SCF_SELECTION,
        reinterpret_cast<LPARAM>(&character));
    SendMessageW(gGuideText, EM_SETPARAFORMAT, 0, reinterpret_cast<LPARAM>(&format));
    if (preservePosition) {
        SendMessageW(gGuideText, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&selection));
        SendMessageW(gGuideText, EM_SETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&scroll));
    } else {
        SendMessageW(gGuideText, EM_SETSEL, 0, 0);
        SendMessageW(gGuideText, EM_SCROLLCARET, 0, 0);
    }
}

void ApplyGuideDisplaySettingsFromControls(bool persist, bool normalizeInvalid) {
    if (!gGuideDisplaySettingsReady) return;
    int fontSize = 0;
    int lineSpacing = 0;
    const bool fontValid = ReadGuideDisplayValue(gGuideFontSize,
        kGuideFontSizeMinimum, kGuideFontSizeMaximum, fontSize);
    const bool spacingValid = !gGuideUsesRichEdit || ReadGuideDisplayValue(gGuideLineSpacing,
        kGuideLineSpacingMinimum, kGuideLineSpacingMaximum, lineSpacing);
    if (!gGuideUsesRichEdit) lineSpacing = gGuideDisplaySettings.lineSpacing;
    if (!fontValid || !spacingValid) {
        if (normalizeInvalid) WriteGuideDisplayControls();
        return;
    }
    const bool changed = fontSize != gGuideDisplaySettings.fontSize ||
        lineSpacing != gGuideDisplaySettings.lineSpacing;
    const GuideDisplaySettings previous = gGuideDisplaySettings;
    gGuideDisplaySettings.fontSize = fontSize;
    gGuideDisplaySettings.lineSpacing = lineSpacing;
    if (changed && persist && !SaveGuideDisplaySettings()) {
        gGuideDisplaySettings = previous;
        gGuideDisplaySettingsReady = false;
        WriteGuideDisplayControls();
        gGuideDisplaySettingsReady = true;
        return;
    }
    if (changed) ApplyGuideTextFormat(true);
}

void SetGuideText(const std::wstring& text) {
    if (!gGuideText) return;
    SendMessageW(gGuideText, EM_SETLIMITTEXT,
        static_cast<WPARAM>(std::max(kGuideTextCharacters, text.size())), 0);
    SetWindowTextW(gGuideText, text.c_str());
    ApplyGuideTextFormat();
}

std::wstring RenderGuideText(const GuideResult& result, GuideFilter filter,
    size_t maximum = kGuideTextCharacters) {
    if (result.authored) return result.title + L"\r\n" + result.authoredBody;
    std::wstring output = result.title + L"\r\n";
    if (!result.readStatus.empty()) output += result.readStatus + L"\r\n";
    const GuideFilter filters[] = {GuideFilter::Story, GuideFilter::Dialog,
        GuideFilter::Duel, GuideFilter::Status, GuideFilter::Items};
    const wchar_t* headings[] = {L"一、剧情：", L"二、对话：", L"三、单挑：",
        L"四、状态变更：", L"五、道具获取："};
    bool any = false;
    for (size_t group = 0; group < _countof(filters); ++group) {
        if (filter != GuideFilter::All && filter != filters[group]) continue;
        std::vector<std::wstring> lines;
        for (const GuideEntry& entry : result.entries) {
            if (entry.filter == filters[group]) lines.push_back(entry.text);
        }
        if (lines.empty()) continue;
        std::wstring section = std::wstring(headings[group]);
        if (filters[group] == GuideFilter::Dialog || filters[group] == GuideFilter::Duel) {
            std::wstring joined;
            for (const std::wstring& line : lines) {
                if (!joined.empty()) joined += L"   ";
                joined += line;
            }
            section += L" " + joined + L"\r\n";
        } else {
            section += L"\r\n";
            for (const std::wstring& line : lines) {
                const std::wstring rendered = L" " + line + L"\r\n";
                if (output.size() + section.size() + rendered.size() + 2 > maximum) break;
                section += rendered;
            }
        }
        if (section.size() <= std::wstring(headings[group]).size() + 1) continue;
        if (output.size() + section.size() + 2 > maximum) break;
        any = true;
        output += section;
    }
    if (!any) output += L"本关暂无可整理的攻略信息。";
    return output;
}

std::wstring RenderGuideBody(const GuideResult& result) {
    if (result.authored) return result.authoredBody;
    const std::wstring rendered = RenderGuideText(result, GuideFilter::All, kGuideBookBytes);
    const std::wstring prefix = result.title + L"\r\n";
    if (rendered.compare(0, prefix.size(), prefix) == 0) return rendered.substr(prefix.size());
    return rendered;
}

void RenderGuide() {
    SetGuideText(RenderGuideText(gGuideResult, GuideFilter::All));
}

void SetGuideBusy(bool busy) {
    EnableWindow(gGuideScenarioBox, busy ? FALSE : TRUE);
    EnableWindow(gGuideExport, busy ? FALSE : TRUE);
    EnableWindow(gGuideFontSize, busy ? FALSE : TRUE);
    EnableWindow(gGuideLineSpacing, busy ? FALSE : TRUE);
    SetWindowTextW(gGuideExport, busy ? L"导出中……" : L"导出攻略");
}

void StartRead() {
    if (!gGuideWindow || gGuideFiles.empty() || !gGuideScenarioBox ||
        (gGuideTask && gGuideTask->exporting)) return;
    const int index = static_cast<int>(SendMessageW(gGuideScenarioBox, CB_GETCURSEL, 0, 0));
    if (index < 0 || static_cast<size_t>(index) >= gGuideFiles.size()) return;
    if (gGuideTask) gGuideTask->cancelled.store(true);
    auto state = std::make_shared<GuideTaskState>();
    state->window = gGuideWindow;
    state->request = ++gGuideRequest;
    const unsigned request = state->request;
    const GuideFile file = gGuideFiles[static_cast<size_t>(index)];
    const std::wstring root = gGuideRoot;
    gGuideTask = state;
    EnableWindow(gGuideExport, FALSE);
    gGuideResult = GuideResult();
    gGuideResult.title = FileTitle(file.battlefieldPath, file.battlefieldNumber) + L"简易攻略";
    SetGuideText(L"正在整理本关攻略……");
    try {
        std::thread([state, request, file, root]() {
            try {
                state->result = ReadGuideDisplay(file, root, state->cancelled);
            } catch (...) {
                state->result = GuideResult();
                state->result.title = FileTitle(file.battlefieldPath, file.battlefieldNumber) + L"简易攻略";
            }
            if (state->cancelled.load()) return;
            state->completed.store(true, std::memory_order_release);
            if (IsWindow(state->window)) PostMessageW(state->window, kGuideReadComplete, request, 0);
        }).detach();
    } catch (...) {
        state->cancelled.store(true);
        gGuideTask.reset();
        EnableWindow(gGuideExport, TRUE);
        RenderGuide();
    }
}

void StartExport() {
    if (!gGuideWindow || gGuideRoot.empty() || gGuideTask) return;
    const HWND window = gGuideWindow;
    const std::wstring root = gGuideRoot;
    const unsigned beforeConfirmation = gGuideRequest;
    const std::wstring target = root + L"\\简易攻略.txt";
    WIN32_FILE_ATTRIBUTE_DATA existing = {};
    const bool exists = GetFileAttributesExW(target.c_str(), GetFileExInfoStandard, &existing) != FALSE;
    const DWORD attributesError = exists ? ERROR_SUCCESS : GetLastError();
    if (!exists && attributesError != ERROR_FILE_NOT_FOUND && attributesError != ERROR_PATH_NOT_FOUND) {
        const std::wstring error = GuideSystemError(L"无法检查现有简易攻略.txt。", attributesError);
        MessageBoxW(gGuideWindow, error.c_str(), L"导出攻略失败", MB_OK | MB_ICONERROR);
        return;
    }
    if (exists && (existing.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        MessageBoxW(gGuideWindow, L"简易攻略.txt 是一个文件夹，无法导出。", L"导出攻略失败", MB_OK | MB_ICONERROR);
        return;
    }
    if (exists && (existing.nFileSizeHigh || existing.nFileSizeLow)) {
        const int response = MessageBoxW(gGuideWindow,
            L"当前目录已有简易攻略.txt，导出将覆盖作者内容。\n是否继续？",
            L"导出攻略", MB_OKCANCEL | MB_ICONWARNING | MB_DEFBUTTON2);
        if (response != IDOK) return;
    }
    // MessageBox runs a nested loop. A confirmation belongs only to the
    // window and request for which it was shown.
    if (gGuideWindow != window || !IsWindow(window) || gGuideRoot != root ||
        gGuideRequest != beforeConfirmation || gGuideTask) return;
    auto state = std::make_shared<GuideTaskState>();
    state->window = gGuideWindow;
    state->request = ++gGuideRequest;
    state->exporting = true;
    const unsigned request = state->request;
    gGuideTask = state;
    SetGuideBusy(true);
    try {
        std::thread([state, request, root]() {
            try {
                if (!BuildGuideExportForRoot(root, state->exportText, state->exportSkipped,
                    state->exportSuccess, state->exportError, &state->cancelled, &state->result.resources) && state->exportError.empty())
                    state->exportError = L"导出已取消。";
                if (state->exportError.empty() && !state->cancelled.load()) {
                    std::wstring writeError;
                    if (!IsBattleResourceSnapshotCurrent(state->result.resources))
                        state->exportError = L"运行时名称已变化，请重新导出。";
                    else if (!WriteGuideBookFile(root, state->exportText, writeError, &state->cancelled,
                        &state->result.resources))
                        state->exportError = writeError;
                }
            } catch (...) {
                state->exportError = L"导出攻略时发生未知错误。";
            }
            if (state->cancelled.load()) return;
            state->completed.store(true, std::memory_order_release);
            if (IsWindow(state->window)) PostMessageW(state->window, kGuideReadComplete, request, 0);
        }).detach();
    } catch (...) {
        state->cancelled.store(true);
        gGuideTask.reset();
        SetGuideBusy(false);
        RenderGuide();
        MessageBoxW(gGuideWindow, L"无法启动导出任务。", L"导出攻略失败", MB_OK | MB_ICONERROR);
    }
}

int GuideScale(HWND window, int value) {
    int dpi = 96;
    HDC dc = GetDC(window);
    if (dc) {
        const int detected = GetDeviceCaps(dc, LOGPIXELSY);
        if (detected > 0) dpi = detected;
        ReleaseDC(window, dc);
    }
    return MulDiv(value, dpi, 96);
}

void LayoutGuide(HWND window) {
    RECT client = {};
    GetClientRect(window, &client);
    const int width = client.right - client.left;
    const int height = client.bottom - client.top;
    const int margin = GuideScale(window, 10);
    const int exportWidth = GuideScale(window, 78);
    const int valueWidth = GuideScale(window, 60);
    const int labelWidth = GuideScale(window, 76);
    const int gap = GuideScale(window, 6);
    const int controlHeight = GuideScale(window, 24);
    const int labelTop = margin + GuideScale(window, 3);
    const int exportLeft = width - margin - exportWidth;
    const int scenarioLeft = margin + GuideScale(window, 52);
    // Keep the scenario selector compact while leaving enough room for the
    // longest localized title at 96 DPI.  It no longer expands with the
    // window; the remaining toolbar space is reserved for the two native
    // display parameters and export action.
    const int scenarioWidth = GuideScale(window, 240);
    const int fontLabelLeft = scenarioLeft + scenarioWidth + gap;
    const int fontValueLeft = fontLabelLeft + labelWidth;
    const int spacingLabelLeft = fontValueLeft + valueWidth + gap;
    const int spacingValueLeft = spacingLabelLeft + labelWidth;
    MoveWindow(gGuideLevelLabel, margin, labelTop, GuideScale(window, 52), GuideScale(window, 20), TRUE);
    MoveWindow(gGuideScenarioBox, scenarioLeft, margin, scenarioWidth, controlHeight, TRUE);
    MoveWindow(gGuideExport, exportLeft, margin, exportWidth, controlHeight, TRUE);
    MoveWindow(gGuideFontLabel, fontLabelLeft, labelTop, labelWidth, GuideScale(window, 20), TRUE);
    MoveWindow(gGuideFontSize, fontValueLeft, margin, valueWidth, controlHeight, TRUE);
    MoveWindow(gGuideSpacingLabel, spacingLabelLeft, labelTop, labelWidth, GuideScale(window, 20), TRUE);
    MoveWindow(gGuideLineSpacing, spacingValueLeft, margin, valueWidth, controlHeight, TRUE);
    const int bodyTop = GuideScale(window, 44);
    MoveWindow(gGuideText, margin, bodyTop, std::max(100, width - 2 * margin),
        std::max(80, height - bodyTop - margin), TRUE);
    if (gGuideText && gGuideUsesRichEdit) {
        RECT textRect = {};
        GetClientRect(gGuideText, &textRect);
        textRect.left += 10;
        textRect.right = std::max(textRect.left + 1, textRect.right - 10);
        SendMessageW(gGuideText, EM_SETRECT, 0, reinterpret_cast<LPARAM>(&textRect));
    }
}

void SetGuideIcon(HWND window) {
    HICON large = static_cast<HICON>(LoadImageW(gInstance, MAKEINTRESOURCEW(IDI_DORO_WHITE), IMAGE_ICON,
        GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR | LR_SHARED));
    HICON smallIcon = static_cast<HICON>(LoadImageW(gInstance, MAKEINTRESOURCEW(IDI_DORO_WHITE), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR | LR_SHARED));
    if (large) SendMessageW(window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(large));
    if (smallIcon) SendMessageW(window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(smallIcon));
}

HFONT CreateGuideFont(HWND window) {
    int dpi = 96;
    HDC dc = GetDC(window);
    if (dc) {
        const int detected = GetDeviceCaps(dc, LOGPIXELSY);
        if (detected > 0) dpi = detected;
        ReleaseDC(window, dc);
    }
    return CreateFontW(-MulDiv(11, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
}

LRESULT CALLBACK GuideProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == kGuideReadComplete) {
        const unsigned request = static_cast<unsigned>(wParam);
        if (request == gGuideRequest && gGuideTask && gGuideTask->request == request &&
            gGuideTask->completed.load(std::memory_order_acquire)) {
            if (gGuideTask->exporting) {
                const std::wstring error = gGuideTask->exportError;
                const size_t success = gGuideTask->exportSuccess;
                const std::vector<int> skipped = gGuideTask->exportSkipped;
                gGuideTask.reset();
                SetGuideBusy(false);
                if (!error.empty()) {
                    RenderGuide();
                    MessageBoxW(window, error.c_str(), L"导出攻略失败", MB_OK | MB_ICONERROR);
                } else {
                    std::wstring messageText = L"已导出到：\n" + gGuideRoot +
                        L"\\简易攻略.txt\n成功生成 " + std::to_wstring(success) +
                        L" 关，跳过 " + std::to_wstring(skipped.size()) + L" 关。";
                    if (!skipped.empty()) {
                        messageText += L"，跳过关卡：";
                        for (size_t index = 0; index < skipped.size(); ++index) {
                            if (index) messageText += L"、";
                            messageText += std::to_wstring(skipped[index]);
                        }
                    }
                    StartRead();
                    MessageBoxW(window, messageText.c_str(), L"导出攻略", MB_OK | MB_ICONINFORMATION);
                }
                return 0;
            }
            if (gGuideTask->result.hasResources &&
                !IsBattleResourceSnapshotCurrent(gGuideTask->result.resources)) {
                gGuideTask.reset();
                StartRead();
                return 0;
            }
            gGuideResult = std::move(gGuideTask->result);
            gGuideTask.reset();
            EnableWindow(gGuideExport, TRUE);
            RenderGuide();
        }
        return 0;
    }
    switch (message) {
    case WM_CREATE: {
        gGuideWindow = window;
        SetGuideIcon(window);
        gGuideLevelLabel = CreateWindowExW(0, WC_STATICW, L"剧本：",
            WS_CHILD | WS_VISIBLE, 0, 0, 52, 20, window, nullptr, gInstance, nullptr);
        gGuideScenarioBox = CreateWindowExW(0, WC_COMBOBOXW, nullptr,
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST, 0, 0, 100, 24, window,
            reinterpret_cast<HMENU>(kGuideScenario), gInstance, nullptr);
        gGuideFontLabel = CreateWindowExW(0, WC_STATICW, L"字体大小：",
            WS_CHILD | WS_VISIBLE, 0, 0, 42, 20, window, nullptr, gInstance, nullptr);
        gGuideFontSize = CreateWindowExW(WS_EX_CLIENTEDGE, WC_EDITW, nullptr,
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_NUMBER | ES_RIGHT | ES_AUTOHSCROLL,
            0, 0, 42, 24, window, reinterpret_cast<HMENU>(kGuideFontSize), gInstance, nullptr);
        gGuideSpacingLabel = CreateWindowExW(0, WC_STATICW, L"行间距：",
            WS_CHILD | WS_VISIBLE, 0, 0, 42, 20, window, nullptr, gInstance, nullptr);
        gGuideLineSpacing = CreateWindowExW(WS_EX_CLIENTEDGE, WC_EDITW, nullptr,
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_NUMBER | ES_RIGHT | ES_AUTOHSCROLL,
            0, 0, 42, 24, window, reinterpret_cast<HMENU>(kGuideLineSpacing), gInstance, nullptr);
        gGuideExport = CreateWindowExW(0, WC_BUTTONW, L"导出攻略",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 64, 24, window,
            reinterpret_cast<HMENU>(kGuideExport), gInstance, nullptr);
        gGuideRichEditModule = LoadLibraryW(L"Riched20.dll");
        gGuideUsesRichEdit = gGuideRichEditModule != nullptr;
        gGuideText = CreateWindowExW(WS_EX_CLIENTEDGE,
            gGuideUsesRichEdit ? RICHEDIT_CLASSW : WC_EDITW, nullptr,
            WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY,
            0, 0, 100, 100, window, nullptr, gInstance, nullptr);
        if (!gGuideText && gGuideUsesRichEdit) {
            FreeLibrary(gGuideRichEditModule);
            gGuideRichEditModule = nullptr;
            gGuideUsesRichEdit = false;
            gGuideText = CreateWindowExW(WS_EX_CLIENTEDGE, WC_EDITW, nullptr,
                WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY,
                0, 0, 100, 100, window, nullptr, gInstance, nullptr);
        }
        gGuideFont = CreateGuideFont(window);
        gGuideFontOwned = gGuideFont != nullptr;
        if (!gGuideFont) gGuideFont = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
        SendMessageW(gGuideText, EM_SETLIMITTEXT, static_cast<WPARAM>(kGuideTextCharacters), 0);
        if (!gGuideUsesRichEdit)
            SendMessageW(gGuideText, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(10, 10));
        SendMessageW(gGuideLevelLabel, WM_SETFONT, reinterpret_cast<WPARAM>(gGuideFont), TRUE);
        SendMessageW(gGuideText, WM_SETFONT, reinterpret_cast<WPARAM>(gGuideFont), TRUE);
        SendMessageW(gGuideScenarioBox, WM_SETFONT, reinterpret_cast<WPARAM>(gGuideFont), TRUE);
        SendMessageW(gGuideFontLabel, WM_SETFONT, reinterpret_cast<WPARAM>(gGuideFont), TRUE);
        SendMessageW(gGuideFontSize, WM_SETFONT, reinterpret_cast<WPARAM>(gGuideFont), TRUE);
        SendMessageW(gGuideSpacingLabel, WM_SETFONT, reinterpret_cast<WPARAM>(gGuideFont), TRUE);
        SendMessageW(gGuideLineSpacing, WM_SETFONT, reinterpret_cast<WPARAM>(gGuideFont), TRUE);
        SendMessageW(gGuideFontSize, EM_SETLIMITTEXT, 6, 0);
        SendMessageW(gGuideLineSpacing, EM_SETLIMITTEXT, 6, 0);
        SendMessageW(gGuideExport, WM_SETFONT, reinterpret_cast<WPARAM>(gGuideFont), TRUE);
        LoadGuideDisplaySettings();
        WriteGuideDisplayControls();
        if (!gGuideUsesRichEdit) {
            EnableWindow(gGuideLineSpacing, FALSE);
            HWND tooltip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
                WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, CW_USEDEFAULT, CW_USEDEFAULT,
                CW_USEDEFAULT, CW_USEDEFAULT, window, nullptr, gInstance, nullptr);
            if (tooltip) {
                TOOLINFOW tool = {sizeof(tool)};
                tool.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
                tool.hwnd = window;
                tool.uId = reinterpret_cast<UINT_PTR>(gGuideSpacingLabel);
                tool.lpszText = const_cast<wchar_t*>(
                    L"当前系统使用兼容文本控件，不支持行间距调整；字体大小仍可调整。");
                SendMessageW(tooltip, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
            }
        }
        gGuideDisplaySettingsReady = true;
        ScanFiles();
        for (const GuideFile& file : gGuideFiles)
            SendMessageW(gGuideScenarioBox, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(file.title.c_str()));
        if (!gGuideFiles.empty()) {
            SendMessageW(gGuideScenarioBox, CB_SETCURSEL, DefaultScenarioIndex(), 0);
            StartRead();
        } else SetGuideText(L"本关暂无可整理的攻略信息。");
        SetGuideBusy(false);
        LayoutGuide(window);
        return 0;
    }
    case WM_SIZE:
        LayoutGuide(window);
        return 0;
    case WM_GETMINMAXINFO: {
        auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
        info->ptMinTrackSize.x = GuideScale(window, 700);
        info->ptMinTrackSize.y = GuideScale(window, 240);
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wParam) == kGuideExport && HIWORD(wParam) == BN_CLICKED) {
            StartExport();
            return 0;
        }
        if (LOWORD(wParam) == kGuideScenario && HIWORD(wParam) == CBN_SELCHANGE) {
            if (gGuideTask && gGuideTask->exporting) return 0;
            StartRead();
            return 0;
        }
        if ((LOWORD(wParam) == kGuideFontSize || LOWORD(wParam) == kGuideLineSpacing) &&
            (HIWORD(wParam) == EN_CHANGE || HIWORD(wParam) == EN_KILLFOCUS)) {
            ApplyGuideDisplaySettingsFromControls(true, HIWORD(wParam) == EN_KILLFOCUS);
            return 0;
        }
        break;
    case WM_CLOSE:
        DestroyWindow(window);
        return 0;
    case WM_NCDESTROY:
        if (gGuideTask) gGuideTask->cancelled.store(true);
        ++gGuideRequest;
        gGuideTask.reset();
        gGuideWindow = nullptr;
        gGuideLevelLabel = nullptr;
        gGuideScenarioBox = nullptr;
        gGuideExport = nullptr;
        gGuideFontLabel = nullptr;
        gGuideFontSize = nullptr;
        gGuideSpacingLabel = nullptr;
        gGuideLineSpacing = nullptr;
        gGuideText = nullptr;
        gGuideDisplaySettingsReady = false;
        if (gGuideFontOwned && gGuideFont) DeleteObject(gGuideFont);
        gGuideFont = nullptr;
        gGuideFontOwned = false;
        if (gGuideBodyFont) DeleteObject(gGuideBodyFont);
        gGuideBodyFont = nullptr;
        if (gGuideRichEditModule) FreeLibrary(gGuideRichEditModule);
        gGuideRichEditModule = nullptr;
        gGuideUsesRichEdit = false;
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

bool RegisterGuideClass() {
    static bool registered = false;
    if (registered) return true;
    WNDCLASSEXW klass = {sizeof(klass)};
    klass.hInstance = gInstance;
    klass.lpfnWndProc = GuideProcedure;
    klass.lpszClassName = L"XiaoAn66GuideWindow";
    klass.hCursor = LoadCursor(nullptr, IDC_ARROW);
    klass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    klass.hIcon = static_cast<HICON>(LoadImageW(gInstance, MAKEINTRESOURCEW(IDI_DORO_WHITE), IMAGE_ICON,
        0, 0, LR_DEFAULTSIZE | LR_SHARED));
    klass.hIconSm = klass.hIcon;
    if (!RegisterClassExW(&klass)) return GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    registered = true;
    return true;
}

} // namespace

void ConfigureGuideConditionalExtension(bool enabled) noexcept {
    gGuideConditionalExtension.store(enabled, std::memory_order_release);
}

bool OpenGuide(HWND owner, const wchar_t* gameRoot) {
    if (gGuideWindow && IsWindow(gGuideWindow)) {
        ShowWindow(gGuideWindow, SW_RESTORE);
        SetForegroundWindow(gGuideWindow);
        return true;
    }
    if (!gameRoot || !*gameRoot || !RegisterGuideClass()) return false;
    gGuideRoot = gameRoot;
    gGuideResult = GuideResult();
    RECT ownerRect = {};
    if (!GetWindowRect(owner, &ownerRect)) SetRect(&ownerRect, 100, 100, 900, 700);
    const int width = GuideScale(owner, 760);
    const int height = GuideScale(owner, 480);
    int x = ownerRect.right + 8;
    int y = ownerRect.top;
    HMONITOR monitor = MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info = {sizeof(info)};
    if (GetMonitorInfoW(monitor, &info)) {
        if (x + width > info.rcWork.right) {
            x = ownerRect.left;
            y = ownerRect.bottom + 8;
        }
        if (y + height > info.rcWork.bottom) y = info.rcWork.bottom - height;
        x = Bound(x, info.rcWork.left, info.rcWork.right - width);
        y = Bound(y, info.rcWork.top, info.rcWork.bottom - height);
    }
    HWND window = CreateWindowExW(WS_EX_TOOLWINDOW, L"XiaoAn66GuideWindow", L"简易攻略",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, x, y, width, height, owner, nullptr, gInstance, nullptr);
    if (!window) return false;
    ShowWindow(window, SW_SHOW);
    UpdateWindow(window);
    return true;
}

void CloseGuide() {
    if (gGuideTask) gGuideTask->cancelled.store(true);
    if (gGuideWindow && IsWindow(gGuideWindow)) DestroyWindow(gGuideWindow);
    gGuideWindow = nullptr;
}

bool IsGuideWindow(HWND window) {
    return window && gGuideWindow && (window == gGuideWindow || IsChild(gGuideWindow, window));
}

bool HandleGuideMessage(MSG* message) {
    if (!message || !IsGuideWindow(message->hwnd)) return false;
    return IsDialogMessageW(gGuideWindow, message) != FALSE;
}

void ObserveGuideScenarioPathA(const char* path) {
    if (!path || !*path) return;
    const int length = MultiByteToWideChar(CP_ACP, 0, path, -1, nullptr, 0);
    if (length <= 1 || length > 32768) return;
    std::wstring wide(static_cast<size_t>(length), L'\0');
    if (!MultiByteToWideChar(CP_ACP, 0, path, -1, wide.data(), length)) return;
    wide.resize(static_cast<size_t>(length - 1));
    wchar_t kind = 0;
    int number = 0;
    if (!ParseScenarioName(wide, kind, number)) return;
    wchar_t canonical[32] = {};
    swprintf_s(canonical, L"%c_%02d.eex", kind, number);
    AcquireSRWLockExclusive(&gObservedScenarioLock);
    gObservedScenarioName = canonical;
    ReleaseSRWLockExclusive(&gObservedScenarioLock);
}

bool GetObservedGuideScenario(std::wstring& name) {
    name = ObservedScenarioName();
    return !name.empty();
}

bool BuildGuideTextForTest(const wchar_t* scenarioPath, const wchar_t* gameRoot, std::wstring& text) {
    if (!scenarioPath || !gameRoot || !*scenarioPath || !*gameRoot) return false;
    GuideFile file;
    if (!BuildGuideFile(scenarioPath, gameRoot, file)) return false;
    std::atomic<bool> cancelled(false);
    GuideResult result = AnalyzeScenario(file, gameRoot, cancelled, false);
    if (result.title.empty()) return false;
    text = RenderGuideText(result, GuideFilter::All);
    return true;
}

std::wstring NormalizeGuideTestText(const std::wstring& input) {
    std::wstring normalized;
    normalized.reserve(input.size() + 16);
    for (size_t index = 0; index < input.size(); ++index) {
        if (input[index] == L'\r') {
            normalized += L"\r\n";
            if (index + 1 < input.size() && input[index + 1] == L'\n') ++index;
        } else if (input[index] == L'\n') {
            normalized += L"\r\n";
        } else {
            normalized.push_back(input[index]);
        }
    }
    return normalized;
}

bool ParseGuideAuthorTextForTest(const wchar_t* source,
    std::vector<GuideAuthorSectionTest>& sections) {
    sections.clear();
    if (!source) return false;
    GuideBook book;
    if (!ParseGuideDocument(NormalizeGuideTestText(source), book)) return false;
    for (const auto& item : book.sections) sections.push_back({item.first, item.second});
    std::sort(sections.begin(), sections.end(), [](const GuideAuthorSectionTest& left,
        const GuideAuthorSectionTest& right) { return left.number < right.number; });
    return true;
}

bool SelectGuideAuthorTextForTest(const wchar_t* source, int battlefieldNumber,
    std::wstring& text) {
    text.clear();
    if (!source || battlefieldNumber < 0 || battlefieldNumber > 999) return false;
    GuideBook book;
    if (!ParseGuideDocument(NormalizeGuideTestText(source), book)) return false;
    return GetAuthoredGuideBody(book, battlefieldNumber, text);
}

bool BuildGuideExportTextForTest(const std::vector<GuideExportSectionTest>& sections,
    std::wstring& text) {
    text.clear();
    std::unordered_map<int, GuideExportPiece> unique;
    for (const GuideExportSectionTest& section : sections) {
        if (section.number < 0 || section.number > 999) return false;
        unique[section.number] = {section.number, NormalizeGuideTestText(section.body)};
    }
    std::vector<GuideExportPiece> pieces;
    pieces.reserve(unique.size());
    for (auto& item : unique) pieces.push_back(std::move(item.second));
    std::sort(pieces.begin(), pieces.end(), [](const GuideExportPiece& left,
        const GuideExportPiece& right) { return left.number < right.number; });
    text = BuildGuideExportText(pieces);
    return !text.empty();
}

bool BuildGuideDisplayTextForTest(const wchar_t* scenarioPath, const wchar_t* gameRoot,
    std::wstring& text, bool& authored) {
    text.clear();
    authored = false;
    if (!scenarioPath || !gameRoot || !*scenarioPath || !*gameRoot) return false;
    GuideFile file;
    if (!BuildGuideFile(scenarioPath, gameRoot, file)) return false;
    const std::atomic<bool> cancelled(false);
    const GuideResult result = ReadGuideDisplay(file, gameRoot, cancelled);
    authored = result.authored;
    text = RenderGuideText(result, GuideFilter::All);
    return !text.empty();
}

bool ExportGuideBookForTest(const wchar_t* root, size_t& success,
    std::vector<int>& skipped, std::wstring& error) {
    success = 0;
    skipped.clear();
    error.clear();
    if (!root || !*root) return false;
    std::wstring text;
    BattleResourceSnapshot resources;
    return BuildGuideExportForRoot(root, text, skipped, success, error, nullptr, &resources) &&
        WriteGuideBookFile(root, text, error, nullptr, &resources);
}

bool DecodeGuideDocumentForTest(const std::vector<unsigned char>& bytes, std::wstring& text) {
    return DecodeGuideDocument(bytes, text);
}

bool ResolveGuideScenarioForTest(const wchar_t* scenarioPath, const wchar_t* gameRoot,
    std::wstring& battlefieldPath) {
    if (!scenarioPath || !gameRoot || !*scenarioPath || !*gameRoot) return false;
    int number = 0;
    return ResolveBattlefieldPath(scenarioPath, gameRoot, battlefieldPath, number);
}

bool ListGuideScenarioJumpsForTest(const wchar_t* scenarioPath, std::vector<std::wstring>& targets) {
    if (!scenarioPath || !*scenarioPath) return false;
    return ReadScenarioJumpNames(scenarioPath, targets);
}

bool FormatGuideScenarioJumpForTest(int rawValue, std::wstring& target) {
    target.clear();
    return ScenarioJumpName(rawValue, target);
}

bool EnumerateGuideScenariosForTest(const wchar_t* gameRoot, std::vector<std::wstring>& names) {
    names.clear();
    if (!gameRoot || !*gameRoot) return false;
    const std::wstring previousRoot = gGuideRoot;
    std::vector<GuideFile> previousFiles = std::move(gGuideFiles);
    gGuideRoot = gameRoot;
    ScanFiles();
    for (const GuideFile& file : gGuideFiles) names.push_back(file.name);
    gGuideFiles = std::move(previousFiles);
    gGuideRoot = previousRoot;
    return !names.empty();
}

bool SelectObservedGuideScenarioForTest(const wchar_t* gameRoot, std::wstring& selectedName,
    std::wstring& battlefieldPath) {
    selectedName.clear();
    battlefieldPath.clear();
    if (!gameRoot || !*gameRoot) return false;
    const std::wstring previousRoot = gGuideRoot;
    std::vector<GuideFile> previousFiles = std::move(gGuideFiles);
    gGuideRoot = gameRoot;
    ScanFiles();
    const int selected = DefaultScenarioIndex();
    if (selected >= 0 && static_cast<size_t>(selected) < gGuideFiles.size()) {
        selectedName = gGuideFiles[static_cast<size_t>(selected)].name;
        battlefieldPath = gGuideFiles[static_cast<size_t>(selected)].battlefieldPath;
    }
    gGuideFiles = std::move(previousFiles);
    gGuideRoot = previousRoot;
    return !selectedName.empty() && !battlefieldPath.empty();
}

bool FormatGuideStateSummaryForTest(unsigned attributeMask, int change, int abnormalMask,
    int hpLoss, int mpLoss, std::wstring& text) {
    if (change < 0 || change > 2) return false;
    unsigned changes[3] = {};
    changes[change] = attributeMask & 0x3Fu;
    const unsigned abnormal = abnormalMask > 0 ? static_cast<unsigned>(abnormalMask) : 0u;
    const unsigned bits = abnormal & 0x7Eu;
    text = FormatStateSummary(changes[0], changes[1], changes[2],
        abnormal & 0x80 ? 0u : bits, abnormal & 0x80 ? bits : 0u, hpLoss, mpLoss);
    return !text.empty();
}

bool BuildGuideStatsForTest(const wchar_t* scenarioPath, const wchar_t* gameRoot, GuideTestStats& stats) {
    stats = GuideTestStats();
    if (!scenarioPath || !gameRoot || !*scenarioPath || !*gameRoot) return false;
    std::vector<unsigned char> bytes;
    GuideContext context;
    if (!ReadFileBytes(scenarioPath, bytes) || !ParseEex(bytes, context.commands)) return false;
    LoadNames(gameRoot, context);
    CollectDeployments(context, context.units);
    stats.commands = context.commands.size();
    for (const GuideCommand& command : context.commands) {
        if (command.id == 0x4C) {
            ++stats.ambushCommands;
            for (const GuideCondition& condition : command.conditions)
                if (condition.id < _countof(stats.ambushConditions)) ++stats.ambushConditions[condition.id];
            std::wstring conditions;
            bool simpleAdjacent = false;
            std::pair<int, int> adjacent;
            if (RenderConditions(context, command.conditions, conditions, simpleAdjacent, adjacent, &command)) {
                ++stats.conditionedAmbushCommands;
                bool matched = false;
                for (const GuideUnit& unit : context.units) {
                    if (unit.camp != GuideUnit::Camp::Enemy || !unit.hidden) continue;
                    if ((command.values.size() >= 2 && command.values[0] == 0 && unit.id == command.values[1]) ||
                        (command.values.size() >= 3 && command.values[0] == 1 &&
                            unit.battlefieldNumber == command.values[2])) matched = true;
                }
                if (matched) ++stats.matchedAmbushCommands;
            }
        }
    }
    for (const GuideAiChange& change : CollectGuideAiChanges(context)) {
        const GuideCommand& command = *change.command;
        ++stats.aiCommands;
        for (const GuideCondition& condition : command.conditions)
            if (condition.id < _countof(stats.aiConditions)) ++stats.aiConditions[condition.id];
        if (!command.conditions.empty()) ++stats.conditionedAiCommands;
        if (change.targetResolved) ++stats.matchedAiCommands;
        ++stats.changingAiCommands;
    }
    GuideResult result;
    AddDialogEntries(context, result);
    AddAmbushEntries(context, result);
    AddAiEntries(context, result);
    AddRewardEntries(context, result);
    AttachNarrativeNotes(result);
    MergeChapterEntries(result);
    MergeAlternativeChapterEntries(result);
    SortChapterEntries(result);
    for (const GuideEntry& entry : result.entries) {
        if (entry.filter == GuideFilter::Dialog) ++stats.dialogEntries;
        if (entry.filter == GuideFilter::Duel) ++stats.duelEntries;
        if (entry.filter == GuideFilter::Status) ++stats.statusEntries;
        if (entry.filter == GuideFilter::Items) ++stats.itemEntries;
    }
    wchar_t storyKind = 0;
    int storyNumber = -1;
    if (ParseScenarioName(scenarioPath, storyKind, storyNumber) && storyKind == L'S') {
        GuideFile storyFile;
        storyFile.path = scenarioPath;
        storyFile.battlefieldPath = scenarioPath;
        storyFile.battlefieldNumber = storyNumber;
        storyFile.isBattlefield = true;
        std::atomic<bool> neverCancelled{false};
        AddRStoryForBattlefield(storyFile, gameRoot, result, neverCancelled, nullptr);
        MergeAlternativeChapterEntries(result);
        SortChapterEntries(result);
        for (const GuideEntry& entry : result.entries)
            if (entry.filter == GuideFilter::Story) ++stats.storyEntries;
    }
    stats.stateEntries = stats.statusEntries;
    stats.rewardEntries = stats.itemEntries;
    return true;
}


bool BuildGuideScriptTextForTest(const std::vector<unsigned char>& bytes,
    const std::vector<std::wstring>& people, std::wstring& text, std::wstring& diagnostics) {
    text.clear();
    diagnostics.clear();
    GuideContext context;
    context.sourcePath = L"synthetic.eex";
    context.diagnostics = &diagnostics;
    context.conditionalExtension = gGuideConditionalExtension.load(std::memory_order_acquire);
    if (!ParseScenarioScript(bytes, context.commands, nullptr, &diagnostics)) return false;
    for (size_t i = 0; i < people.size(); ++i) if (!people[i].empty())
        context.people[static_cast<int>(i)] = people[i];
    context.scenarioNumber = -1;
    context.scenarioKind = L'S';
    auto variableIndex = std::make_shared<GuideVariableIndex>();
    BuildGuideVariableIndexFromCommands(context.commands, L'S', -1, context, *variableIndex);
    FinalizeGuideVariableIndex(*variableIndex);
    context.variableIndex = variableIndex;
    RecordUnknownGuideConditions(context);
    GuideResult result;
    result.title = L"简易攻略";
    CollectDeployments(context, context.units);
    AddDialogEntries(context, result);
    AddAmbushEntries(context, result);
    AddAiEntries(context, result);
    AddRewardEntries(context, result);
    AttachNarrativeNotes(result);
    MergeChapterEntries(result);
    MergeAlternativeChapterEntries(result);
    SortChapterEntries(result);
    text = RenderGuideText(result, GuideFilter::All);
    return true;
}

#ifdef XA66_TEST
bool CaptureGuideResourcesForTest(const wchar_t* root, BattleResourceSnapshot& snapshot) {
    if (!root) return false;
    snapshot = CaptureGuideResources(root);
    return snapshot.peopleReady || snapshot.itemsReady;
}

bool BuildGuideRStoryTextForTest(const std::vector<unsigned char>& bytes,
    const std::vector<std::wstring>& people, const std::vector<std::wstring>& items,
    std::wstring& text, std::wstring& diagnostics, const std::vector<int>* itemKinds) {
    text.clear();
    diagnostics.clear();
    GuideContext context;
    context.sourcePath = L"synthetic-r.eex";
    context.diagnostics = &diagnostics;
    if (!ParseScenarioScript(bytes, context.commands, nullptr, &diagnostics)) return false;
    for (size_t i = 0; i < people.size(); ++i)
        if (!people[i].empty()) context.people[static_cast<int>(i)] = people[i];
    for (size_t i = 0; i < items.size(); ++i)
        if (!items[i].empty()) context.items[static_cast<int>(i)] = items[i];
    if (itemKinds) {
        for (size_t i = 0; i < itemKinds->size(); ++i) {
            GuideItemFlags flags;
            flags.known = true;
            const int kind = (*itemKinds)[i];
            flags.treasure = kind == 1 || kind == 4;
            flags.auxiliary = kind == 2;
            flags.consumable = kind == 4;
            context.itemFlags[static_cast<int>(i)] = flags;
        }
    }
    context.scenarioNumber = -1;
    context.scenarioKind = L'R';
    auto variableIndex = std::make_shared<GuideVariableIndex>();
    BuildGuideVariableIndexFromCommands(context.commands, L'R', -1, context, *variableIndex);
    FinalizeGuideVariableIndex(*variableIndex);
    context.variableIndex = variableIndex;
    GuideResult result;
    result.title = L"简易攻略";
    AddRStoryEntries(context, result);
    MergeAlternativeChapterEntries(result);
    text = RenderGuideText(result, GuideFilter::All);
    return true;
}
#endif
