#include "agent/question_box.h"
#include "agent/agent_words.h"
#include "agent/draw_markdown.h"
#include "agent/look.h"
#include "agent/tool_look.h"
#include "app/app.h"
#include "ui/icons.h"
#include "ui/item_names.h"
#include "ui/widgets.h"
#include <algorithm>
#include <format>
#include <imgui_internal.h>
#include <imgui_stdlib.h>

namespace uz::editor {
namespace {

constexpr float kPadding = 9;
constexpr float kFold = 24;
constexpr float kMostDetail = 240;
/// A key that was on its way to a message does not answer a question that appeared meanwhile.
constexpr double kDeafFor = 0.4;

bool IsShell(const std::string& tool) { return tool == "Bash" || tool == "PowerShell"; }

Json ModeRule(const char* mode) { return Json::array({{{"type", "setMode"}, {"mode", mode}, {"destination", "session"}}}); }

/// "Bash(npm test:*)" for each thing that the rules allow.
std::string NamesOf(const App& app, const Json& rule) {
    std::string names;
    for (const Json& each : PartOf(rule, "rules")) {
        const std::string tool = TextOf(each, "toolName"), content = TextOf(each, "ruleContent");
        std::string name = !content.empty() ? content : IsOwnTool(tool) ? "\"" + DescribeUse(app, tool, Json::object()).title + "\"" : tool;
        if (tool.starts_with("mcp__") && !IsOwnTool(tool)) name = tool.substr(5, tool.rfind("__") - 5) + ": " + tool.substr(tool.rfind("__") + 2);
        names += (names.empty() ? "" : ", ") + name;
    }
    return names;
}

/// What the second answer allows, in words. Empty when Claude Code gave no rule.
std::string RulesText(const App& app, const Json& rules) {
    std::string names, where;
    const auto add = [&](const std::string& name) { names += (names.empty() ? "" : ", ") + name; };
    for (const Json& rule : rules) {
        const std::string type = TextOf(rule, "type"), to = TextOf(rule, "destination");
        where = to == "session" ? "this session" : to == "userSettings" ? "all projects" : to == "projectSettings" ? "this project (shared)" : "this project (just you)";
        if (type == "setMode") return TextOf(rule, "mode") == "acceptEdits" ? "Yes, allow all edits this session" : "Yes, and go on in the mode " + TextOf(rule, "mode");
        if (type == "addRules") add(NamesOf(app, rule));
        if (type == "addDirectories")
            for (const Json& folder : PartOf(rule, "directories")) add("access to " + (folder.is_string() ? folder.get<std::string>() : ""));
    }
    return names.empty() ? "" : "Yes, allow " + names + " for " + where;
}

int PressedNumber() {
    for (int i = 0; i < 9; ++i)
        if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(ImGuiKey_1 + i), false) || ImGui::IsKeyPressed(static_cast<ImGuiKey>(ImGuiKey_Keypad1 + i), false)) return i;
    return -1;
}

bool HasFocus() { return ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId); }

/// The keys that move in the list, taken from the rest of the window.
bool TakeKey(ImGuiKey key) {
    const bool isPressed = ImGui::IsKeyPressed(key);
    ImGui::SetKeyOwner(key, ImGui::GetID("##question"), ImGuiInputFlags_LockThisFrame);
    return isPressed;
}

/// Around each answer, and the color of the one that is marked.
void Plate(ImVec2 from, ImVec2 to, bool isMarked, bool isOver) {
    ImDrawList* draw = ImGui::GetWindowDrawList();
    if (isMarked || isOver) draw->AddRectFilled(from, to, isMarked ? look::kButton : look::kHover, Px(metric::kSmallCorner));
    draw->AddRect(from, to, look::kThinLine, Px(metric::kSmallCorner));
}

/// An answer with its number at the left. The text goes on in more lines when it is long.
bool Row(int number, const std::string& text, const std::string& detail, bool isMarked, const char* sign, float width) {
    const float left = ImGui::GetCursorPosX(), start = Px(metric::kMargin + 15 + (*sign ? 22 : 0)), wrap = width - start - Px(metric::kMargin);
    PushText(nullptr, metric::kSmallText);
    const float small = detail.empty() ? 0 : ImGui::CalcTextSize(detail.c_str(), nullptr, false, wrap).y + Px(2);
    ImGui::PopFont();
    ImFont* face = isMarked ? GetFonts().bold : GetFonts().body;
    const float size = ImGui::GetFontSize(), tall = face->CalcTextSizeA(size, FLT_MAX, wrap, text.c_str()).y, height = std::max(tall + small + Px(12), Px(look::kAnswer));
    const ImVec2 from = ImGui::GetCursorScreenPos();
    ImGui::PushID(number);
    const bool pressed = ImGui::InvisibleButton("##row", {width, height});
    NameItem(text);
    const bool isOver = ImGui::IsItemHovered();
    ImGui::PopID();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    Plate(from, {from.x + width, from.y + height}, isMarked, isOver);
    const float y = from.y + ImFloor((height - tall - small) / 2);
    const ImU32 tint = isMarked ? IM_COL32_WHITE : look::kText;
    draw->AddText(face, size, {from.x + Px(metric::kMargin), y}, ImGui::GetColorU32(tint, 0.6f), std::to_string(number).c_str());
    if (*sign) draw->AddText({from.x + Px(metric::kMargin + 15), y}, tint, sign);
    draw->AddText(face, size, {from.x + start, y}, tint, text.c_str(), nullptr, wrap);
    PushText(nullptr, metric::kSmallText);
    if (!detail.empty()) draw->AddText(nullptr, 0, {from.x + start, y + tall + Px(2)}, isMarked ? ImGui::GetColorU32(tint, 0.8f) : look::kMuted, detail.c_str(), nullptr, wrap);
    ImGui::PopFont();
    ImGui::SetCursorPosX(left);
    return pressed;
}

} // namespace

// ─── What it is about ───────────────────────────────────────────────────────

void QuestionBox::Prepare(const App& app, const Question& question) {
    if (m_shown == question.request) return;
    m_shown = question.request, m_since = ImGui::GetTime(), m_isOnField = m_isFolded = false, m_detailHeight = 0;
    m_title = m_link = m_folder = m_detail = m_warning = "";
    std::string language;
    m_diff.clear(), m_lines.clear(), m_tokens.clear(), m_choices.clear(), m_page.Clear();
    ToolUse use;
    use.name = question.tool, use.input = question.input, use.state = ToolUse::State::Asking;
    const ToolLook look = LookOf(app, use, question.input);
    const AgentUse words = DescribeUse(app, question.tool, question.input);
    m_warning = words.warning;
    if (ChangesFile(question.tool)) {
        m_diff = ChangeOf(app, use, question.input);
        const bool isNew = question.tool == "Write" && CountOf(m_diff, DiffLine::Kind::Removed) + CountOf(m_diff, DiffLine::Kind::Same) == 0;
        m_title = isNew ? "Create " : "Make this edit to ", m_link = FileOf(question.input), m_folder = look.note;
    } else if (IsShell(question.tool)) {
        m_title = question.tool == "Bash" ? "Allow this bash command?" : "Allow this PowerShell command?";
        m_detail = TextOf(question.input, "description"), m_lines = LinesOf(TextOf(question.input, "command")), language = question.tool == "Bash" ? "bash" : "powershell";
    } else if (question.tool == "ExitPlanMode") {
        m_title = "Accept this plan?";
    } else if (question.tool == "Read") {
        m_title = "Allow reading from ", m_link = FileOf(question.input), m_folder = look.note;
    } else if (IsOwnTool(question.tool)) {
        m_title = words.title + "?", m_lines = words.lines;
        if (question.tool.ends_with("__python")) language = "python", m_lines = LinesOf(TextOf(question.input, "code"));
    } else {
        m_title = "Allow " + (look.name == question.tool || look.what.empty() ? look.name : look.name + ", " + look.what) + "?";
        for (const std::string& line : words.lines) m_lines.push_back(line.starts_with("  ") ? line.substr(2) : line);
    }
    if (!language.empty()) m_tokens = Tokenize(LanguageNamed(language), m_lines);
    if (question.tool == "ExitPlanMode") {
        m_choices = {{Choice::Kind::Yes, "Yes, and edit automatically", ModeRule("acceptEdits")}, {Choice::Kind::Yes, "Yes, and ask before each edit", ModeRule("default")}, {Choice::Kind::No, "No, keep planning", {}}, {Choice::Kind::Tell, "", {}}};
        return;
    }
    m_choices.push_back({Choice::Kind::Yes, "Yes", {}});
    const bool isSceneChange = IsOwnTool(question.tool) && EffectOf(question.tool, question.input) == AgentEffect::Changes;
    const Json rules = isSceneChange ? ModeRule("acceptEdits") : question.rules;
    if (std::string text = RulesText(app, rules); !text.empty()) m_choices.push_back({Choice::Kind::Yes, std::move(text), rules});
    m_choices.push_back({Choice::Kind::No, "No", {}});
    m_choices.push_back({Choice::Kind::Tell, "", {}});
}

void QuestionBox::DrawTitle(App& app, const Conversation& tab, float width) {
    const float left = ImGui::GetCursorPosX(), counter = Px(kFold) + (tab.Questions().size() > 1 ? Px(48) : 0);
    const std::string file = m_link.empty() ? "" : m_link.substr(m_link.find_last_of("/\\") == std::string::npos ? 0 : m_link.find_last_of("/\\") + 1);
    const std::string added = std::format("  +{}", CountOf(m_diff, DiffLine::Kind::Added)), removed = std::format("  -{}", CountOf(m_diff, DiffLine::Kind::Removed));
    std::vector<TextPiece> pieces = {{.text = m_title, .face = GetFonts().bold, .size = look::kTitle}};
    if (!file.empty()) pieces.push_back({.text = file, .tint = look::kLink, .face = GetFonts().bold, .size = look::kTitle, .link = m_link}), pieces.push_back({.text = "?", .face = GetFonts().bold, .size = look::kTitle});
    if (!m_folder.empty()) pieces.push_back({.text = "  "}), pieces.push_back({.text = m_folder, .tint = look::kFaint, .size = metric::kSmallText});
    if (CountOf(m_diff, DiffLine::Kind::Added)) pieces.push_back({.text = added, .tint = color::kGreen, .size = metric::kSmallText});
    if (CountOf(m_diff, DiffLine::Kind::Removed)) pieces.push_back({.text = removed, .tint = color::kRed, .size = metric::kSmallText});
    const ImVec2 from = ImGui::GetCursorScreenPos();
    OpenLink(app, m_page.Draw(pieces, width - counter));
    if (tab.Questions().size() > 1) {
        const std::string text = std::format("1 of {}", tab.Questions().size());
        ImGui::GetWindowDrawList()->AddText(GetFonts().body, TextPx(metric::kTinyText), {from.x + width - Px(36 + kFold), from.y + Px(2)}, look::kFaint, text.c_str());
    }
    ImGui::SetCursorPosX(left);
    const std::string warning = m_warning.empty() ? "" : Labeled(icon::kTriangleAlert, m_warning);
    if (!m_warning.empty()) m_page.Draw({{.text = warning, .tint = color::kGold}}, width);
    ImGui::SetCursorPosX(left);
}

void QuestionBox::DrawDetail(float width) {
    if (m_diff.empty() && m_lines.empty()) return;
    const float left = ImGui::GetCursorPosX(), most = Px(kMostDetail), height = m_detailHeight > 0 ? std::min(m_detailHeight, most) : most;
    ImGui::BeginChild("##detail", {width, height}, 0, m_detailHeight > most ? 0 : ImGuiWindowFlags_NoScrollWithMouse);
    const float top = ImGui::GetCursorPosY(), inner = ImGui::GetContentRegionAvail().x;
    if (!m_diff.empty()) {
        DrawDiff(m_page, "##diff", m_diff, LanguageOf(m_link), 0, inner);
    } else {
        DrawCode(m_page, "##code", {.lines = &m_lines, .tokens = m_tokens.empty() ? nullptr : &m_tokens, .hasEdge = false, .back = IM_COL32_BLACK_TRANS, .padding = {0, 2}}, inner);
    }
    m_detailHeight = ImGui::GetCursorPosY() - top - ImGui::GetStyle().ItemSpacing.y;
    ImGui::EndChild();
    ImGui::SetCursorPosX(left);
}

// ─── The answers ────────────────────────────────────────────────────────────

bool QuestionBox::DrawTell(Question& question, int number, float width) {
    const float left = ImGui::GetCursorPosX(), row = Px(32), column = Px(metric::kMargin);
    const ImVec2 from = ImGui::GetCursorScreenPos();
    const bool isMarked = question.marked == number - 1;
    ImGui::SetNextItemWidth(width);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32_BLACK_TRANS);
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32_BLACK_TRANS);
    ImGui::PushStyleColor(ImGuiCol_NavCursor, IM_COL32_BLACK_TRANS); // the edge shows that it has the keyboard
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(column, ImFloor((row - ImGui::GetFontSize()) / 2)));
    if (isMarked && !m_isOnField) ImGui::SetKeyboardFocusHere();
    const bool sends = ImGui::InputTextWithHint("##tell", question.tool == "AskUserQuestion" ? "Other..." : "Tell Claude what to do instead", &question.message, ImGuiInputTextFlags_EnterReturnsTrue);
    if (ImGui::IsItemActivated()) question.marked = number - 1;
    m_isOnField = ImGui::IsItemActive();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(3);
    ImGui::GetWindowDrawList()->AddRect(from, {from.x + width, from.y + row}, isMarked ? look::kButton : look::kThinLine, Px(metric::kSmallCorner));
    ImGui::SetCursorPosX(left);
    return sends && !question.message.empty();
}

int QuestionBox::DrawChoices(Question& question, float width) {
    const int count = static_cast<int>(m_choices.size());
    int pressed = -1;
    if (HasFocus() && !m_isWriting && ImGui::GetTime() - m_since > kDeafFor) {
        if (TakeKey(ImGuiKey_UpArrow)) question.marked = (question.marked + count - 1) % count;
        if (TakeKey(ImGuiKey_DownArrow)) question.marked = (question.marked + 1) % count;
        const bool isTelling = m_choices[static_cast<size_t>(question.marked)].kind == Choice::Kind::Tell;
        if (!isTelling && m_isOnField) ImGui::ClearActiveID(), m_isOnField = false;
        if (!isTelling) {
            if (TakeKey(ImGuiKey_Enter)) pressed = question.marked;
            if (const int number = PressedNumber(); number >= 0 && number < count) {
                question.marked = number;
                if (m_choices[static_cast<size_t>(number)].kind != Choice::Kind::Tell) pressed = number;
            }
        }
    }
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, Px(look::kAnswerGap)));
    for (int i = 0; i < count; ++i) {
        const Choice& choice = m_choices[static_cast<size_t>(i)];
        if (choice.kind == Choice::Kind::Tell ? DrawTell(question, i + 1, width) : Row(i + 1, choice.text, "", question.marked == i, "", width)) pressed = i;
    }
    ImGui::PopStyleVar();
    return pressed;
}

void QuestionBox::DrawPermission(App& app, Conversation& tab, float width) {
    Question& question = tab.Questions().front();
    DrawTitle(app, tab, width);
    if (m_isFolded) return;
    DrawDetail(width);
    if (!m_detail.empty()) m_page.Draw({{.text = m_detail, .tint = look::kMuted}}, width);
    ImGui::Dummy({0, Px(6)});
    const int pressed = DrawChoices(question, width);
    if (pressed < 0) return;
    const Choice& choice = m_choices[static_cast<size_t>(pressed)];
    if (choice.kind == Choice::Kind::Yes) tab.Allow(0, choice.rules, nullptr);
    else tab.Refuse(0, choice.kind == Choice::Kind::Tell ? question.message : "");
}

// ─── A question with options ────────────────────────────────────────────────

bool QuestionBox::IsAnswered(const Question& question, size_t part) { return std::ranges::contains(question.chosen[part], true) || !question.others[part].empty(); }

Json QuestionBox::AnswerOf(const Question& question, const Json& parts) {
    Json answers = Json::object();
    for (size_t i = 0; i < parts.size(); ++i) {
        std::string text;
        const Json& options = PartOf(parts[i], "options");
        for (size_t option = 0; option < options.size(); ++option)
            if (question.chosen[i][option]) text += (text.empty() ? "" : ", ") + TextOf(options[option], "label");
        if (!question.others[i].empty()) text += (text.empty() ? "" : ", ") + question.others[i];
        answers[TextOf(parts[i], "question")] = text;
    }
    Json input = question.input;
    input["answers"] = std::move(answers);
    return input;
}

void QuestionBox::DrawParts(Question& question, const Json& parts) {
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) ImGui::SameLine(0, Px(metric::kGap));
        const bool isNow = i == question.part;
        const std::string title = TextOf(parts[i], "header").empty() ? std::to_string(i + 1) : TextOf(parts[i], "header");
        ImGui::PushStyleColor(ImGuiCol_Button, isNow ? look::kSelection : IM_COL32_BLACK_TRANS);
        ImGui::PushStyleColor(ImGuiCol_Text, isNow ? look::kText : look::kMuted);
        ImGui::PushID(static_cast<int>(i));
        if (ImGui::Button((IsAnswered(question, i) ? Labeled(icon::kCheck, title) : title).c_str())) question.part = i, question.marked = 0;
        ImGui::PopID();
        ImGui::PopStyleColor(2);
    }
}

bool QuestionBox::DrawOptions(Question& question, const Json& part, float width) {
    const Json& options = PartOf(part, "options");
    std::vector<bool>& chosen = question.chosen[question.part];
    std::string& other = question.others[question.part];
    const bool isMulti = FlagOf(part, "multiSelect");
    const int count = static_cast<int>(options.size()), rows = count + 1;
    int pressed = -1;
    bool isAnswered = false;
    if (HasFocus() && !m_isWriting && ImGui::GetTime() - m_since > kDeafFor) {
        if (TakeKey(ImGuiKey_UpArrow)) question.marked = (question.marked + rows - 1) % rows;
        if (TakeKey(ImGuiKey_DownArrow)) question.marked = (question.marked + 1) % rows;
        const bool isTelling = question.marked == count;
        if (!isTelling && m_isOnField) ImGui::ClearActiveID(), m_isOnField = false;
        if (!isTelling) {
            if (isMulti && TakeKey(ImGuiKey_Space)) pressed = question.marked;
            if (TakeKey(ImGuiKey_Enter)) isMulti && std::ranges::contains(chosen, true) ? void(isAnswered = true) : void(pressed = question.marked);
            if (const int number = PressedNumber(); number >= 0 && number < rows) question.marked = number, pressed = number < count ? number : -1;
        }
    }
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, Px(look::kAnswerGap)));
    for (int i = 0; i < count; ++i) {
        const Json& option = options[static_cast<size_t>(i)];
        const bool isChosen = chosen[static_cast<size_t>(i)];
        const char* sign = isMulti ? (isChosen ? icon::kCheck : icon::kSquare) : isChosen ? icon::kCircleDot : icon::kCircle;
        if (Row(i + 1, TextOf(option, "label"), TextOf(option, "description"), question.marked == i, sign, width)) pressed = question.marked = i;
    }
    std::swap(question.message, other); // the field writes the answer of this part
    const bool sends = DrawTell(question, rows, width);
    std::swap(question.message, other);
    ImGui::PopStyleVar();
    if (!isMulti && question.marked == count && !other.empty()) std::ranges::fill(chosen, false);
    if (sends) return true;
    if (pressed < 0) return isAnswered;
    const size_t index = static_cast<size_t>(pressed);
    if (isMulti) return chosen[index] = !chosen[index], false;
    std::ranges::fill(chosen, false);
    chosen[index] = true;
    other.clear();
    return true;
}

void QuestionBox::DrawAsked(Conversation& tab, float width) {
    Question& question = tab.Questions().front();
    const Json parts = PartOf(question.input, "questions");
    if (question.chosen.size() != parts.size()) {
        question.chosen.clear();
        for (const Json& part : parts) question.chosen.emplace_back(PartOf(part, "options").size(), false);
        question.others.assign(parts.size(), "");
    }
    if (parts.empty()) return tab.Refuse(0, "The question came without its text. Ask it again.");
    const bool isOne = parts.size() == 1;
    if (!isOne) DrawParts(question, parts), ImGui::Dummy({0, Px(metric::kGap)});
    const float left = ImGui::GetCursorPosX();
    const Json& part = parts[question.part];
    const std::string text = TextOf(part, "question");
    m_page.Draw({{.text = text, .face = GetFonts().bold}}, width - Px(kFold));
    ImGui::SetCursorPosX(left);
    if (m_isFolded) return;
    if (FlagOf(part, "multiSelect")) m_page.Draw({{.text = "Choose as many as you want", .tint = look::kFaint, .size = metric::kSmallText}}, width);
    ImGui::Dummy({0, Px(metric::kGap)});
    ImGui::PushID(static_cast<int>(question.part));
    const bool isDone = DrawOptions(question, part, width);
    ImGui::PopID();
    const auto open = [&] {
        for (size_t i = 0; i < parts.size(); ++i)
            if (!IsAnswered(question, i)) return i;
        return parts.size();
    }();
    bool sends = isDone && open == parts.size() && (isOne || question.part + 1 == parts.size());
    if (isDone && !sends) question.part = open < parts.size() ? open : parts.size() - 1, question.marked = 0, m_since = ImGui::GetTime() - kDeafFor, m_isOnField = false;
    if (!isOne || FlagOf(part, "multiSelect")) {
        ImGui::Dummy({0, Px(metric::kGap)});
        ImGui::BeginDisabled(open < parts.size());
        sends |= TextButton(icon::kCheck, isOne ? "Send the answer" : "Send the answers", true);
        ImGui::EndDisabled();
    }
    if (sends) tab.Allow(0, nullptr, AnswerOf(question, parts));
}

void QuestionBox::DrawFold(ImVec2 corner) {
    const float size = Px(kFold), glyph = TextPx(look::kFooterIcon);
    ImGui::SetCursorScreenPos(corner);
    if (ImGui::InvisibleButton("##fold", {size, size})) m_isFolded = !m_isFolded;
    NameItem("Fold the question");
    Tooltip(m_isFolded ? "Show the question" : "Show only its title");
    ImDrawList* draw = ImGui::GetWindowDrawList();
    if (ImGui::IsItemHovered()) draw->AddRectFilled(corner, {corner.x + size, corner.y + size}, look::kHover, Px(metric::kSmallCorner));
    draw->AddText(GetFonts().body, glyph, {corner.x + ImFloor((size - glyph) / 2), corner.y + ImFloor((size - glyph) / 2)}, look::kMuted, m_isFolded ? icon::kChevronUp : icon::kChevronDown);
}

void QuestionBox::Draw(App& app, Conversation& tab, float width, bool isWriting) {
    m_isWriting = isWriting;
    if (tab.Questions().empty()) return void(m_shown.clear());
    const bool isAsked = tab.Questions().front().tool == "AskUserQuestion";
    Prepare(app, tab.Questions().front());
    const ImVec2 from = ImGui::GetCursorScreenPos();
    const float left = ImGui::GetCursorPosX(), padding = Px(kPadding);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->ChannelsSplit(2); // the box is behind, and its height is known only at the end
    draw->ChannelsSetCurrent(1);
    m_page.Begin();
    ImGui::SetCursorPos({left + padding, ImGui::GetCursorPosY() + padding});
    ImGui::BeginGroup();
    if (isAsked) DrawAsked(tab, width - 2 * padding);
    else DrawPermission(app, tab, width - 2 * padding);
    if (!m_isFolded) {
        PushText(nullptr, metric::kTinyText);
        Tinted("Esc to cancel", look::kMuted);
        ImGui::PopFont();
    }
    ImGui::EndGroup();
    m_page.End();
    const ImVec2 to{from.x + width, ImGui::GetItemRectMax().y + padding};
    draw->ChannelsSetCurrent(0);
    draw->AddRectFilled(from, to, look::kBox, Px(metric::kLargeCorner));
    draw->AddRect(from, to, look::kLine, Px(metric::kLargeCorner));
    draw->ChannelsMerge();
    DrawFold({to.x - Px(kFold + 4), from.y + Px(4)});
    ImGui::SetCursorScreenPos({from.x, to.y});
    ImGui::Dummy({0, 0});
    if (tab.Questions().empty() || tab.Questions().front().request != m_shown) return;
    if (HasFocus() && !m_isWriting && !m_isFolded && TakeKey(ImGuiKey_Escape)) tab.Refuse(0, "");
}

std::string QuestionBox::State() const {
    std::string text;
    if (!m_shown.empty())
        for (const Choice& choice : m_choices) text += (text.empty() ? "" : ",") + Quoted(choice.kind == Choice::Kind::Tell ? "..." : choice.text);
    return "\"agentHears\":" + std::string(!m_shown.empty() && ImGui::GetTime() - m_since > kDeafFor ? "true" : "false") + ",\"agentChoices\":[" + text + "],\"agentQuestion\":" + Quoted(m_shown.empty() ? "" : m_title);
}

} // namespace uz::editor
