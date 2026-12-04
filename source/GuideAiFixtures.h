#pragma once

// Shared semantic regressions for the proxy and the standalone generator.
// This file deliberately uses only the C++ standard library. Keep the copy in
// the standalone source package identical, so that package builds in isolation.
#include <array>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

namespace GuideAiFixtures {
using Bytes = std::vector<unsigned char>;

inline void Word(Bytes& bytes, unsigned value) {
    bytes.push_back(static_cast<unsigned char>(value));
    bytes.push_back(static_cast<unsigned char>(value >> 8));
}
inline void Dword(Bytes& bytes, int32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8)
        bytes.push_back(static_cast<unsigned char>(static_cast<uint32_t>(value) >> shift));
}
inline void Append(Bytes& bytes, const Bytes& suffix) {
    bytes.insert(bytes.end(), suffix.begin(), suffix.end());
}
template<size_t N>
inline void Command(Bytes& bytes, unsigned opcode, const std::array<unsigned, N>& tags,
    const std::array<int, N>& values, unsigned dwords = 0) {
    Word(bytes, opcode);
    for (size_t slot = 0; slot < N; ++slot) {
        Word(bytes, tags[slot]);
        if (dwords & (1u << slot)) Dword(bytes, values[slot]);
        else Word(bytes, static_cast<unsigned>(values[slot]));
    }
}
inline void Text(Bytes& bytes, unsigned opcode, const char* utf8) {
    Word(bytes, opcode); Word(bytes, 5);
    while (*utf8) bytes.push_back(static_cast<unsigned char>(*utf8++));
    bytes.push_back(0);
}
inline void Dialogue(Bytes& bytes, const char* speaker = "ParentSpeaker") {
    std::string text = "&"; text += speaker; text += "\nFixture dialogue.";
    Text(bytes, 0x14, text.c_str());
}
inline Bytes Adjacent(int first = 0, int second = 1) {
    Bytes bytes;
    Command(bytes, 0x2E, std::array<unsigned, 3>{2, 2, 0x26},
        std::array<int, 3>{first, second, 1});
    return bytes;
}
inline Bytes Turn(int turn) {
    Bytes bytes;
    Command(bytes, 0x3F, std::array<unsigned, 2>{4, 0x24},
        std::array<int, 2>{turn, 0}, 1);
    return bytes;
}
inline Bytes Phase(int phase) {
    Bytes bytes;
    Command(bytes, 0x40, std::array<unsigned, 1>{4}, std::array<int, 1>{phase});
    return bytes;
}
inline Bytes VariableCompare(const std::vector<int>& left, const std::vector<int>& right) {
    Bytes bytes;
    Word(bytes, 0x05);
    for (const std::vector<int>* side : {&left, &right}) {
        Word(bytes, 4); // The 0x05 array reader ignores the parameter tag.
        Word(bytes, static_cast<unsigned>(side->size()));
        for (int value : *side) Word(bytes, static_cast<unsigned>(value));
    }
    return bytes;
}
inline void Child(Bytes& parent, const Bytes& body, const Bytes& condition = {}) {
    Word(parent, 1);
    if (condition.empty()) Text(parent, 2, "fixture child");
    else Append(parent, condition);
    Word(parent, static_cast<unsigned>(body.size()));
    Append(parent, body);
}
inline Bytes Event(const Bytes& body, const Bytes& conditions = {}) {
    Bytes section = conditions;
    Word(section, 0); Word(section, static_cast<unsigned>(body.size()));
    Append(section, body);
    return section;
}
inline Bytes Scenario(const std::vector<Bytes>& sections) {
    Bytes bytes = {'E', 'E', 'X', 0, 0, 0, 0, 0, 0, 0};
    Dword(bytes, 14);
    Word(bytes, static_cast<unsigned>(sections.size()));
    for (const Bytes& section : sections) {
        Word(bytes, static_cast<unsigned>(section.size())); Append(bytes, section);
    }
    return bytes;
}
inline Bytes Scenario(const Bytes& actions, const Bytes& conditions = {}) {
    return Scenario(std::vector<Bytes>{Event(actions, conditions)});
}

// The engine reads exactly eleven slots for 4E, including unused target slots.
inline void Policy(Bytes& bytes, int person, int policy, int target = -1,
    int targetX = 0, int targetY = 0, unsigned personTag = 2) {
    Command(bytes, 0x4E, std::array<unsigned, 11>{0x2C, personTag, 4, 4, 4, 4, 3, 7, 2, 4, 4},
        std::array<int, 11>{0, person, 0, 0, 0, 0, 0, policy, target, targetX, targetY}, 1596);
}
inline void AreaPolicy(Bytes& bytes, int camp, int policy, int x1 = 1, int y1 = 2,
    int x2 = 3, int y2 = 4) {
    Command(bytes, 0x4E, std::array<unsigned, 11>{0x2C, 2, 4, 4, 4, 4, 3, 7, 2, 4, 4},
        std::array<int, 11>{1, -1, x1, y1, x2, y2, camp, policy, -1, 0, 0}, 1596);
}
inline void Assign(Bytes& bytes, int variable, int value, int operation = 2, int source = 0) {
    Command(bytes, 0x77, std::array<unsigned, 5>{0x51, 4, 0x53, 0x52, 4},
        std::array<int, 5>{2, variable, operation, source, value}, 18);
}
inline void Control(Bytes& bytes, int variable, int person, int mode = 1,
    int attribute = 32, unsigned personTag = 2) {
    Command(bytes, 0x78, std::array<unsigned, 4>{4, 0x54, personTag, 0x55},
        std::array<int, 4>{variable, mode, person, attribute}, 1);
}
inline void Call(Bytes& bytes) {
    // 72 branch 13 invokes a script function and may mutate integer variables.
    Word(bytes, 0x72); Word(bytes, 4); Dword(bytes, 13);
    Word(bytes, 5); bytes.push_back('0'); bytes.push_back(0);
}
inline void Duel(Bytes& bytes, int first = 0, int second = 1) {
    Command(bytes, 0x68, std::array<unsigned, 3>{2, 2, 0x4F},
        std::array<int, 3>{first, second, 24});
}
inline void StateChange(Bytes& bytes, int person, int attribute = 0, int change = 2,
    int abnormal = 0, int hpLoss = 0, int mpLoss = 0) {
    Command(bytes, 0x4D,
        std::array<unsigned, 13>{0x41, 2, 4, 4, 4, 4, 4, 3, 0x2F, 0x18, 0x30, 4, 4},
        std::array<int, 13>{0, person, 0, 0, 0, 0, 0, 0, attribute, change,
            abnormal, hpLoss, mpLoss}, 6268);
}
inline Bytes Complete() {
    Bytes bytes;
    Command(bytes, 0x41, std::array<unsigned, 8>{4, 4, 4, 4, 4, 4, 4, 4},
        std::array<int, 8>{2, 0, 2, 0, 0, 0, 0, 0}, 242);
    return bytes;
}
inline Bytes VariableTest(int variable, int value, int type = 1) {
    Bytes bytes;
    Command(bytes, 0x79, std::array<unsigned, 5>{0x52, 4, 0x56, 0x52, 4},
        std::array<int, 5>{4, variable, type, 0, value}, 18);
    return bytes;
}
inline Bytes StatusTest(int person, int amount, int comparison) {
    Bytes bytes;
    Command(bytes, 0x36, std::array<unsigned, 4>{2, 0x23, 4, 0x24},
        std::array<int, 4>{person, 7, amount, comparison}, 4);
    return bytes;
}
inline Bytes Retreat(Bytes& bytes, int person, bool death) {
    Command(bytes, 0x53, std::array<unsigned, 8>{2, 2, 4, 4, 4, 4, 4, 4},
        std::array<int, 8>{0, person, 0, 0, 0, 0, 0, death ? 1 : 0}, 60);
    return bytes;
}
inline Bytes ChoicePrompt(const char* text) {
    Bytes bytes;
    Text(bytes, 0x12, text);
    Word(bytes, 0);
    Word(bytes, 2);
    return bytes;
}
inline Bytes ChoiceBranch(int branch) {
    Bytes bytes;
    Command(bytes, 0x13, std::array<unsigned, 1>{4}, std::array<int, 1>{branch}, 1);
    return bytes;
}
inline void FriendDeployment(Bytes& bytes, int person = 1, int policy = 1) {
    Word(bytes, 0x46);
    const std::array<unsigned, 11> tags{2, 0x26, 4, 4, 0x2B, 0x3E, 0x45, 7, 2, 4, 4};
    for (int record = 0; record < 20; ++record) {
        const std::array<int, 11> values{record ? -1 : person, 0, 2, 3, 0, 0, 0,
            policy, -1, 0, 0};
        for (size_t slot = 0; slot < tags.size(); ++slot) {
            Word(bytes, tags[slot]);
            if (1548 & (1u << slot)) Dword(bytes, values[slot]);
            else Word(bytes, static_cast<unsigned>(values[slot]));
        }
    }
}
inline void AllyPosition(Bytes& bytes, int sortieOrder = 0) {
    Command(bytes, 0x4B, std::array<unsigned, 5>{4, 4, 4, 0x2B, 0x26},
        std::array<int, 5>{sortieOrder, 2, 3, 0, 0}, 7);
}
inline bool Has(const std::wstring& text, const wchar_t* needle) {
    return text.find(needle) != std::wstring::npos;
}
inline size_t Occurrences(const std::wstring& text, const std::wstring& needle) {
    if (needle.empty()) return 0;
    size_t count = 0;
    for (size_t at = 0; (at = text.find(needle, at)) != std::wstring::npos; at += needle.size())
        ++count;
    return count;
}
inline std::wstring Section(const std::wstring& text, const wchar_t* heading,
    const wchar_t* next) {
    const size_t begin = text.find(heading);
    if (begin == std::wstring::npos) return {};
    const size_t end = next && *next ? text.find(next, begin) : std::wstring::npos;
    return text.substr(begin, end == std::wstring::npos ? end : end - begin);
}
inline std::wstring Chapter(const std::wstring& text, const wchar_t* heading,
    const wchar_t* stop1, const wchar_t* stop2 = nullptr, const wchar_t* stop3 = nullptr) {
    const size_t begin = text.find(heading);
    if (begin == std::wstring::npos) return {};
    size_t end = std::wstring::npos;
    for (const wchar_t* stop : {stop1, stop2, stop3}) {
        if (!stop || !*stop) continue;
        const size_t found = text.find(stop, begin + 1);
        if (found != std::wstring::npos && found < end) end = found;
    }
    return text.substr(begin, end == std::wstring::npos ? end : end - begin);
}
inline std::wstring Story(const std::wstring& text) {
    return Chapter(text, L"一、剧情：", L"二、对话：", L"三、单挑：", L"四、状态变更：");
}
inline std::wstring Dialogues(const std::wstring& text) {
    return Chapter(text, L"二、对话：", L"三、单挑：", L"四、状态变更：", L"五、道具获取：");
}
inline std::wstring Duels(const std::wstring& text) {
    return Chapter(text, L"三、单挑：", L"四、状态变更：", L"五、道具获取：");
}
inline std::wstring Ai(const std::wstring& text) {
    return Chapter(text, L"四、状态变更：", L"五、道具获取：");
}
inline std::wstring Rewards(const std::wstring& text) {
    return Chapter(text, L"五、道具获取：", L"");
}
inline std::wstring Ambush(const std::wstring& text) {
    return Ai(text);
}
inline bool LineHas(const std::wstring& text, const wchar_t* first, const wchar_t* second) {
    for (size_t start = 0; start < text.size();) {
        const size_t end = text.find(L'\n', start);
        const std::wstring line = text.substr(start, end == std::wstring::npos ? end : end - start);
        if (Has(line, first) && Has(line, second)) return true;
        if (end == std::wstring::npos) break;
        start = end + 1;
    }
    return false;
}
inline bool Unknown(const std::wstring& text) {
    return Has(text, L"脚本变量") && Has(text, L"决定");
}
inline bool HasPositivePhrase(const std::wstring& text, const std::wstring& phrase) {
    for (size_t at = 0; (at = text.find(phrase, at)) != std::wstring::npos; at += phrase.size()) {
        if (text.compare(at + phrase.size(), 3, L"未发生") != 0) return true;
    }
    return false;
}
inline bool HasExclusiveConditionJoin(const std::wstring& text) {
    static const wchar_t* phases[] = {L"我军阶段开始", L"友军阶段开始", L"敌军阶段开始"};
    for (size_t start = 0; start <= text.size();) {
        const size_t end = text.find(L'\n', start);
        const std::wstring line = text.substr(start,
            end == std::wstring::npos ? std::wstring::npos : end - start);
        size_t alternativeStart = 0;
        while (alternativeStart <= line.size()) {
            const size_t alternativeEnd = line.find(L" 或 ", alternativeStart);
            const std::wstring alternative = line.substr(alternativeStart,
                alternativeEnd == std::wstring::npos ? std::wstring::npos : alternativeEnd - alternativeStart);
            int positivePhases = 0;
            for (const wchar_t* phase : phases)
                if (HasPositivePhrase(alternative, phase)) ++positivePhases;
            if (positivePhases > 1) return true;
            if (alternativeEnd == std::wstring::npos) break;
            alternativeStart = alternativeEnd + 4;
        }
        if (end == std::wstring::npos) break;
        start = end + 1;
    }
    for (int first = 1; first <= 99; ++first)
        for (int second = 1; second <= 99; ++second) {
            if (first == second) continue;
            if (HasPositivePhrase(text, L"第 " + std::to_wstring(first) + L" 回合且第 " +
                std::to_wstring(second) + L" 回合")) return true;
        }
    return false;
}

// Build and Check are injected by each executable; no production algorithm is
// duplicated here. Assert the four-chapter meanings and separators.
template<class Build, class Check>
inline bool Run(Build build, Check check) {
    bool okay = true;
    const std::vector<std::wstring> people{L"主角", L"友军甲", L"目标乙", L"无部署丙"};
    auto run = [&](const char* name, const Bytes& bytes, auto predicate) {
        std::wstring text, diagnostics;
        const bool parsed = build(bytes, people, text, diagnostics);
        const bool passed = parsed && predicate(text, diagnostics);
        check(passed, name, text, diagnostics);
        okay = passed && okay;
    };

    {
        Bytes actions; Dialogue(actions, "甲"); Dialogue(actions, "乙");
        Command(actions, 0x3A, std::array<unsigned, 3>{4, 4, 4},
            std::array<int, 3>{0, 1, 500}, 4);
        run("adjacent dialogue uses the dialog chapter and hides adjacency", Scenario(actions, Adjacent(0, 1)),
            [](const auto& t, const auto&) {
                return Has(Dialogues(t), L"甲-乙") && !Has(Dialogues(t), L"相邻") &&
                    LineHas(Rewards(t), L"触发甲-乙的对话后", L"获得 500 金钱");
            });
    }

    {
        Bytes actions; Dialogue(actions, "甲"); Dialogue(actions, "乙"); Duel(actions, 0, 1);
        run("same event dialogue and duel appear only in the duel chapter", Scenario(actions, Adjacent(0, 1)),
            [](const auto& t, const auto&) {
                return !Has(Dialogues(t), L"甲-乙") && Has(Duels(t), L"主角-友军甲") &&
                    !Has(Dialogues(t), L"单挑");
            });
    }

    {
        Bytes actions; Dialogue(actions, "甲"); StateChange(actions, 0, 0, 2);
        run("single-speaker dialogue uses the inherited turn condition",
            Scenario(std::vector<Bytes>{Event(actions, Turn(3))}),
            [](const auto& t, const auto&) {
                return !Has(Dialogues(t), L"甲") && !Has(Ai(t), L"触发甲的对话后") &&
                    LineHas(Ai(t), L"第 3 回合开始", L"主角攻击上升");
            });
    }

    {
        Bytes actions; Dialogue(actions, "甲"); StateChange(actions, 0, 0, 2);
        run("single-speaker adjacent dialogue is hidden from the dialog chapter",
            Scenario(actions, Adjacent(0, 1)),
            [](const auto& t, const auto&) {
                return !Has(Dialogues(t), L"甲") &&
                    LineHas(Ai(t), L"主角与友军甲相邻后", L"主角攻击上升");
            });
    }

    {
        Bytes actions; Dialogue(actions, "甲"); StateChange(actions, 0, 0, 2);
        run("single-speaker dialogue without inherited condition uses battle start",
            Scenario(actions),
            [](const auto& t, const auto&) {
                return !Has(Dialogues(t), L"甲") &&
                    LineHas(Ai(t), L"战斗开始时", L"主角攻击上升") &&
                    !Has(Ai(t), L"事件执行后") &&
                    !Has(Ai(t), L"触发甲的对话后");
            });
    }

    {
        Bytes first; Dialogue(first, "甲"); StateChange(first, 0, 0, 2);
        Bytes second; Dialogue(second, "乙"); StateChange(second, 0, 0, 2);
        run("unconditional identical changes merge under battle start",
            Scenario({Event(first), Event(second)}),
            [](const auto& t, const auto&) {
                return LineHas(Ai(t), L"战斗开始时", L"主角攻击上升") &&
                    Occurrences(Ai(t), L"主角攻击上升") == 1;
            });
    }

    {
        Bytes first; Dialogue(first, "甲"); StateChange(first, 0, 0, 2);
        Bytes second; Dialogue(second, "乙"); StateChange(second, 1, 0, 2);
        run("unconditional different changes use one battle start line",
            Scenario({Event(first), Event(second)}),
            [](const auto& t, const auto&) {
                return LineHas(Ai(t), L"战斗开始时", L"主角攻击上升；友军甲攻击上升");
            });
    }

    {
        Bytes firstItem;
        Command(firstItem, 0x3D, std::array<unsigned, 4>{2, 2, 2, 2},
            std::array<int, 4>{7, 0, 0, 0});
        Bytes secondItem;
        Command(secondItem, 0x3D, std::array<unsigned, 4>{2, 2, 2, 2},
            std::array<int, 4>{7, 0, 0, 0});
        run("same item with alternative conditions merges with or",
            Scenario({Event(firstItem, Turn(2)), Event(secondItem, Turn(3))}),
            [](const auto& t, const auto&) {
                return Occurrences(Rewards(t), L"获得道具 7") == 1 &&
                    LineHas(Rewards(t), L"第 2 回合开始", L" 或 ") &&
                    Has(Rewards(t), L"第 3 回合开始");
            });
    }

    {
        Bytes firstItem;
        Command(firstItem, 0x3D, std::array<unsigned, 4>{2, 2, 2, 2},
            std::array<int, 4>{7, 0, 0, 0});
        Bytes secondItem;
        Command(secondItem, 0x3D, std::array<unsigned, 4>{2, 2, 2, 2},
            std::array<int, 4>{8, 0, 0, 0});
        run("different items with different conditions stay separate",
            Scenario({Event(firstItem, Turn(2)), Event(secondItem, Turn(3))}),
            [](const auto& t, const auto&) {
                return Occurrences(Rewards(t), L"获得道具 7") == 1 &&
                    Occurrences(Rewards(t), L"获得道具 8") == 1 &&
                    !Has(Rewards(t), L" 或 ");
            });
    }

    {
        Bytes origin; Dialogue(origin, "甲"); Assign(origin, 20, 1);
        Bytes effects;
        Command(effects, 0x38, std::array<unsigned, 4>{2, 0x23, 0x34, 4},
            std::array<int, 4>{0, 0, 1, 10}, 8);
        run("variable origin from a single-speaker dialogue stays a dialogue condition",
            Scenario({Event(origin), Event(effects, VariableTest(20, 1))}),
            [](const auto& t, const auto&) {
                return !Has(Dialogues(t), L"甲") &&
                    LineHas(Ai(t), L"触发甲对话后", L"主角攻击提升 10 点");
            });
    }

    {
        Bytes actions; Dialogue(actions, "甲"); Dialogue(actions, "乙");
        StateChange(actions, 0, 0, 2);
        run("non-adjacent two-speaker dialogue uses the inherited turn condition",
            Scenario(actions, Turn(3)),
            [](const auto& t, const auto&) {
                return !Has(Dialogues(t), L"甲-乙") &&
                    LineHas(Ai(t), L"第 3 回合开始", L"主角攻击上升") &&
                    !Has(Ai(t), L"触发甲-乙的对话后");
            });
    }

    {
        Bytes actions; Duel(actions, 0, 1); StateChange(actions, 0, 0, 2);
        run("non-adjacent duel uses the inherited turn condition",
            Scenario(actions, Turn(3)),
            [](const auto& t, const auto&) {
                return LineHas(Ai(t), L"第 3 回合开始", L"主角攻击上升") &&
                    !Has(Ai(t), L"触发主角-友军甲的单挑后");
            });
    }

    {
        Bytes actions; Dialogue(actions, "甲"); Dialogue(actions, "乙");
        Bytes item;
        Command(item, 0x3D, std::array<unsigned, 4>{2, 2, 2, 2},
            std::array<int, 4>{7, 0, 0, 0});
        Child(actions, item, Complete());
        run("non-adjacent dialogue uses the child completion condition",
            Scenario(actions),
            [](const auto& t, const auto&) {
                return !Has(Dialogues(t), L"甲-乙") &&
                    LineHas(Rewards(t), L"全灭敌军后", L"获得道具 7") &&
                    !Has(Rewards(t), L"触发甲-乙的对话后");
            });
    }

    {
        Bytes actions; Dialogue(actions, "甲"); Dialogue(actions, "乙");
        StateChange(actions, 0, 0, 2);
        Bytes conditions = Adjacent(0, 1); Append(conditions, Turn(3));
        run("adjacent dialogue notes include inherited conditions without adjacency",
            Scenario(actions, conditions),
            [](const auto& t, const auto&) {
                return Has(Dialogues(t), L"甲-乙") &&
                    Has(Dialogues(t), L"第 3 回合开始") &&
                    !Has(Dialogues(t), L"相邻");
            });
    }

    {
        Bytes reward;
        Command(reward, 0x3A, std::array<unsigned, 3>{4, 4, 4},
            std::array<int, 3>{0, 1, 500}, 4);
        run("unresolved variable is described as a variable change",
            Scenario(reward, VariableTest(99, 1)),
            [](const auto& t, const auto&) {
                return LineHas(Rewards(t), L"变量99+1", L"获得 500 金钱");
            });
    }

    {
        Bytes choiceBody; Assign(choiceBody, 30, 1);
        Bytes choiceBranch; Child(choiceBranch, choiceBody, ChoiceBranch(1));
        Bytes choiceEvent; Child(choiceEvent, choiceBranch, ChoicePrompt("选项A\n选项B"));
        Bytes reward;
        Command(reward, 0x38, std::array<unsigned, 4>{2, 0x23, 0x34, 4},
            std::array<int, 4>{0, 0, 1, 10}, 8);
        run("choice variable uses the selected option as the condition",
            Scenario({Event(choiceEvent), Event(reward, VariableTest(30, 1))}),
            [](const auto& t, const auto&) {
                return LineHas(Ai(t), L"选择「选项A」后", L"主角攻击提升 10 点");
            });
    }

    {
        Bytes aliveBody; StateChange(aliveBody, 0, 0, 2);
        run("living general uses a status condition", Scenario(aliveBody, StatusTest(0, 1, 0)),
            [](const auto& t, const auto&) {
                return LineHas(Ai(t), L"主角存活后", L"主角攻击上升");
            });
    }

    {
        Bytes deathBody; Retreat(deathBody, 0, true); StateChange(deathBody, 0, 0, 2);
        run("dead general uses a death condition", Scenario(deathBody, StatusTest(0, 0, 2)),
            [](const auto& t, const auto&) {
                return LineHas(Ai(t), L"主角死亡后", L"主角攻击上升") &&
                    !Has(Ai(t), L"主角撤退后");
            });
    }

    {
        Bytes retreatBody; Retreat(retreatBody, 0, false); StateChange(retreatBody, 0, 0, 2);
        run("retreat uses a retreat condition", Scenario(retreatBody, StatusTest(0, 0, 2)),
            [](const auto& t, const auto&) {
                return LineHas(Ai(t), L"主角撤退后", L"主角攻击上升") &&
                    !Has(Ai(t), L"主角死亡后");
            });
    }

    {
        Bytes origin; Dialogue(origin, "甲"); Dialogue(origin, "乙"); Duel(origin, 0, 1); Assign(origin, 20, 1);
        Bytes firstReward;
        Command(firstReward, 0x38, std::array<unsigned, 4>{2, 0x23, 0x34, 4},
            std::array<int, 4>{0, 0, 1, 10}, 8);
        Bytes secondReward;
        Command(secondReward, 0x38, std::array<unsigned, 4>{2, 0x23, 0x34, 4},
            std::array<int, 4>{0, 1, 1, 20}, 8);
        Bytes effects = firstReward; Append(effects, secondReward);
        run("same variable origin merges status changes under one condition",
            Scenario({Event(origin, Adjacent(0, 1)), Event(effects, VariableTest(20, 1))}),
            [](const auto& t, const auto&) {
                return LineHas(Ai(t), L"触发主角与友军甲单挑后",
                    L"主角攻击提升 10 点；主角防御提升 20 点");
            });
    }

    {
        Bytes actions; Dialogue(actions, "甲");
        Command(actions, 0x3D, std::array<unsigned, 4>{2, 2, 2, 2},
            std::array<int, 4>{7, 0, 0, 0});
        run("item acquisition uses the item chapter", Scenario(actions, Adjacent(0, 1)),
            [](const auto& t, const auto&) {
                return !Has(Dialogues(t), L"甲") &&
                    LineHas(Rewards(t), L"主角与友军甲相邻后", L"获得道具 7");
            });
    }

    {
        Bytes first; Dialogue(first, "甲"); Dialogue(first, "乙");
        Bytes second; Dialogue(second, "丙"); Dialogue(second, "丁");
        run("dialog chapter separates entries by three spaces",
            Scenario({Event(first, Adjacent(0, 1)), Event(second, Adjacent(2, 3))}),
            [](const auto& t, const auto&) {
                return Has(Dialogues(t), L"甲-乙") && Has(Dialogues(t), L"丙-丁") &&
                    Has(Dialogues(t), L"   ");
            });
    }

    {
        Bytes first; Assign(first, 37, 1);
        Bytes second; Assign(second, 38, 1);
        Bytes actions; StateChange(actions, 0, 0, 2);
        run("variable comparison renders the cleared side as a negation",
            Scenario({Event(first, Phase(2)), Event(second, Phase(0)),
                Event(actions, VariableCompare({37}, {38}))}),
            [](const auto& t, const auto&) {
                return LineHas(Ai(t), L"已进入敌军阶段", L"我军阶段开始未发生") &&
                    !Has(t, L"我军阶段开始且敌军阶段开始");
            });
    }

    {
        Bytes origin; Assign(origin, 37, 1); Assign(origin, 38, 1);
        Bytes actions; StateChange(actions, 0, 0, 2);
        run("variable comparison drops a cleared duplicate of the same origin",
            Scenario({Event(origin, Phase(0)), Event(actions, VariableCompare({37}, {38}))}),
            [](const auto& t, const auto&) {
                return !Has(t, L"我军阶段开始且我军阶段开始") &&
                    !Has(t, L"我军阶段开始未发生") &&
                    Occurrences(Ai(t), L"已进入我军阶段") == 1;
            });
    }

    {
        Bytes first; StateChange(first, 0, 0, 2);
        Bytes second; StateChange(second, 0, 0, 2);
        run("adjacent alternative status triggers merge with or",
            Scenario({Event(first, Adjacent(0, 1)), Event(second, Turn(3))}),
            [](const auto& t, const auto&) {
                return Occurrences(Ai(t), L"主角攻击上升") == 1 &&
                    LineHas(Ai(t), L"主角与友军甲相邻", L"第 3 回合开始");
            });
    }

    {
        Bytes first; StateChange(first, 0, 0, 2);
        Bytes middle; StateChange(middle, 1, 0, 2);
        Bytes last; StateChange(last, 0, 0, 2);
        run("non-adjacent equal status effects stay separate",
            Scenario({Event(first, Adjacent(0, 1)), Event(middle, Turn(3)),
                Event(last, Turn(5))}),
            [](const auto& t, const auto&) {
                return Occurrences(Ai(t), L"主角攻击上升") == 2;
            });
    }

    {
        Bytes first; StateChange(first, 0, 0, 2);
        Bytes second; StateChange(second, 1, 0, 2);
        Bytes third; StateChange(third, 2, 0, 2);
        run("chapter entries sort turns in ascending order",
            Scenario({Event(first, Turn(5)), Event(second, Turn(2)), Event(third, Turn(3))}),
            [](const auto& t, const auto&) {
                const auto ai = Ai(t);
                const size_t turn2 = ai.find(L"第 2 回合开始");
                const size_t turn3 = ai.find(L"第 3 回合开始");
                const size_t turn5 = ai.find(L"第 5 回合开始");
                return turn2 != std::wstring::npos && turn3 != std::wstring::npos &&
                    turn5 != std::wstring::npos && turn2 < turn3 && turn3 < turn5;
            });
    }

    {
        Bytes first; StateChange(first, 0, 0, 2);
        Bytes untimed; StateChange(untimed, 1, 0, 2);
        Bytes last; StateChange(last, 2, 0, 2);
        run("untimed entries follow the largest turn seen so far",
            Scenario({Event(first, Turn(5)), Event(untimed, Adjacent(0, 1)),
                Event(last, Turn(2))}),
            [](const auto& t, const auto&) {
                const auto ai = Ai(t);
                const size_t turn2 = ai.find(L"第 2 回合开始");
                const size_t turn5 = ai.find(L"第 5 回合开始");
                const size_t adjacent = ai.find(L"主角与友军甲相邻");
                return turn2 != std::wstring::npos && turn5 != std::wstring::npos &&
                    adjacent != std::wstring::npos && turn2 < turn5 && turn5 < adjacent;
            });
    }

    {
        Bytes consumer; Retreat(consumer, 0, true); StateChange(consumer, 0, 0, 2);
        Bytes consumerConditions = StatusTest(0, 0, 2); Append(consumerConditions, Turn(1));
        Bytes producer; Retreat(producer, 0, true);
        run("death producer is ordered before the dependent event",
            Scenario({Event(consumer, consumerConditions),
                Event(producer, Turn(5))}),
            [](const auto& t, const auto&) {
                const auto ai = Ai(t);
                const size_t death = ai.find(L"第 5 回合开始：主角死亡");
                const size_t dependent = ai.find(L"主角死亡且第 1 回合开始");
                return death != std::wstring::npos && dependent != std::wstring::npos &&
                    death < dependent;
            });
    }

    {
        Bytes firstItem;
        Command(firstItem, 0x3D, std::array<unsigned, 4>{2, 2, 2, 2},
            std::array<int, 4>{7, 0, 0, 0});
        Bytes lastItem;
        Command(lastItem, 0x3D, std::array<unsigned, 4>{2, 2, 2, 2},
            std::array<int, 4>{8, 0, 0, 0});
        run("terminal rewards sort after turn rewards",
            Scenario({Event(firstItem, Turn(2)), Event(lastItem, Complete())}),
            [](const auto& t, const auto&) {
                const auto rewards = Rewards(t);
                const size_t turn = rewards.find(L"第 2 回合开始");
                const size_t terminal = rewards.find(L"全灭敌军");
                return turn != std::wstring::npos && terminal != std::wstring::npos &&
                    turn < terminal;
            });
    }

    {
        Bytes origin; Retreat(origin, 2, false); Assign(origin, 32, 1);
        Bytes actions; StateChange(actions, 0, 0, 2);
        run("variable comparison keeps a single readable origin side",
            Scenario({Event(origin, StatusTest(2, 0, 2)),
                Event(actions, VariableCompare({31, 61}, {32}))}),
            [](const auto& t, const auto&) {
                return LineHas(Ai(t), L"目标乙撤退未发生", L"主角攻击上升") &&
                    !Has(Ai(t), L"变量31") && !Has(Ai(t), L"变量61");
            });
    }

    return okay;
}

inline bool ValidateDaming(const std::wstring& text) {
    const auto dialogue = Dialogues(text), ai = Ai(text);
    // Real S_01 evidence: 78 offsets 26299 / 28388 / 28855. The source
    // dialogues live in their parents and are followed by named author notices.
    return LineHas(dialogue, L"梁必追", L"可由玩家控制") &&
        LineHas(dialogue, L"华云龙", L"可由玩家控制") &&
        LineHas(dialogue, L"费聚", L"可由玩家控制") &&
        LineHas(ai, L"梁必追", L"可由玩家控制") &&
        LineHas(ai, L"华云龙", L"可由玩家控制") &&
        LineHas(ai, L"费聚", L"可由玩家控制");
}

template<class Commands>
inline bool ValidateDamingStructure(const Commands& commands) {
    const size_t offsets[] = {26299, 28388, 28855};
    const int persons[] = {34, 239, 243};
    const size_t sections[] = {11, 15, 16};
    const size_t owners[] = {515, 604, 625};
    for (size_t i = 0; i < 3; ++i) {
        bool matched = false;
        for (const auto& command : commands) {
            if (command.offset != offsets[i]) continue;
            if (command.id != 0x78 || command.values != std::vector<int32_t>({0, 1, persons[i], 32}) ||
                command.parameterTags != std::vector<uint16_t>({4, 0x54, 2, 0x55}) ||
                command.section != sections[i] || command.parentBlock == SIZE_MAX ||
                command.blockOwnerOrdinal != owners[i]) return false;
            bool precedingParentDialogue = false, adjacent = false;
            for (const auto& previous : commands)
                if (previous.id == 0x14 && previous.block == command.parentBlock &&
                    previous.ordinal < command.blockOwnerOrdinal) precedingParentDialogue = true;
            for (const auto& condition : command.conditions)
                if (condition.id == 0x2E) adjacent = true;
            matched = precedingParentDialogue && adjacent;
        }
        if (!matched) return false;
    }
    return true;
}
} // namespace GuideAiFixtures
