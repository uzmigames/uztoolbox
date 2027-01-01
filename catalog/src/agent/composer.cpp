#include "agent/composer.h"
#include "agent/assistant.h"
#include "agent/draw_entries.h"
#include "agent/look.h"
#include "agent/text_page.h"
#include "app/app.h"
#include "platform/clipboard.h"
#include "platform/files.h"
#include "platform/host.h"
#include "settings/settings.h"
#include "ui/icons.h"
#include "ui/item_names.h"
#include "ui/widgets.h"
#include <algorithm>
#include <cctype>
#include <format>
#include <imgui_internal.h>
#include <imgui_stdlib.h>

namespace uz::editor {
namespace {

// Measures of the extension: a footer of 26 with 5 around it, a send button with a corner of 5.
constexpr float kListHeight = 341;
constexpr float kLongestField = 200;
constexpr float kFooterPadding = 5;
constexpr size_t kMostMentions = 50;

struct Native {
    ChatCommand command;
    const char* group;
    const char* title;
    /// The word after "/", as in Claude Code.
    const char* word;
    const char* detail;
};
constexpr Native kNatives[] = {
    {ChatCommand::AttachFile, "Context", "Attach file", "attach", ""},
    {ChatCommand::AttachFolder, "Context", "Attach folder", "folder", ""},
    {ChatCommand::Mention, "Context", "Mention file from this project", "mention", ""},
    {ChatCommand::Clear, "Context", "Clear session", "clear", ""},
    {ChatCommand::History, "Context", "Resume another session", "resume", ""},
    {ChatCommand::Rewind, "Context", "Rewind", "rewind", ""},
    {ChatCommand::Fork, "Context", "Fork session", "fork", ""},
    {ChatCommand::Rename, "Context", "Rename session", "rename", ""},
    {ChatCommand::Copy, "Context", "Copy the last answer", "copy", ""},
    {ChatCommand::Export, "Context", "Export session", "export", "To the clipboard, as Markdown"},
    {ChatCommand::Aside, "Context", "Ask beside the session", "btw", ""},
    {ChatCommand::Context, "Context", "Context usage", "context", ""},
    {ChatCommand::Model, "Model", "Switch model", "model", ""},
    {ChatCommand::Effort, "Model", "Effort", "effort", ""},
    {ChatCommand::Mode, "Model", "Switch mode", "permissions", ""},
    {ChatCommand::Accounts, "Model", "Account & usage", "login", ""},
    {ChatCommand::Servers, "Customize", "MCP servers", "mcp", ""},
    {ChatCommand::Center, "Settings", "Open in the middle", "window", ""},
    {ChatCommand::Settings, "Settings", "General config", "config", ""},
    {ChatCommand::FocusView, "Settings", "Focus view", "focus", ""},
    {ChatCommand::Trust, "Settings", "Trust this project", "trust", "Claude in other windows can send messages here"},
};
/// Other words of Claude Code for the same.
constexpr std::pair<std::string_view, ChatCommand> kAliases[] = {{"new", ChatCommand::Clear}, {"reset", ChatCommand::Clear}, {"continue", ChatCommand::History}, {"logout", ChatCommand::Accounts}, {"usage", ChatCommand::Accounts},
                                                                 {"checkpoint", ChatCommand::Rewind}, {"branch", ChatCommand::Fork}, {"settings", ChatCommand::Settings}, {"plan", ChatCommand::Mode}};

std::string Lower(std::string_view text) {
    std::string lower(text);
    for (char& letter : lower) letter = static_cast<char>(std::tolower(static_cast<unsigned char>(letter)));
    return lower;
}

std::string FirstLine(const std::string& text) { return text.substr(0, text.find('\n')); }

ChatCommand NativeOf(std::string_view word) {
    const auto native = std::ranges::find(kNatives, word, [](const Native& each) { return std::string_view(each.word); });
    if (native != std::end(kNatives)) return native->command;
    const auto alias = std::ranges::find(kAliases, word, &std::pair<std::string_view, ChatCommand>::first);
    return alias == std::end(kAliases) ? ChatCommand::None : alias->second;
}

const AgentMode& ModeOf(const std::string& id) {
    const auto found = std::ranges::find(AgentModes(), id, [](const AgentMode& mode) { return std::string(mode.id); });
    return found == AgentModes().end() ? AgentModes().front() : *found;
}

/// A button of the footer: no plate until the mouse is over it, and 26 high. An icon alone is in the middle of a square.
bool FooterButton(const char* id, const std::string& text, const char* tooltip, bool isIcon, ImU32 tint = look::kText) {
    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32_BLACK_TRANS);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, look::kHover);
    ImGui::PushStyleColor(ImGuiCol_Text, tint);
    PushText(nullptr, isIcon ? look::kFooterIcon : metric::kTinyText);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(isIcon ? 0 : Px(4), 0));
    const bool pressed = ImGui::Button((text + "###" + id).c_str(), {isIcon ? Px(metric::kField) : 0, Px(metric::kField)});
    ImGui::PopStyleVar();
    ImGui::PopFont();
    ImGui::PopStyleColor(3);
    Tooltip(tooltip);
    return pressed;
}

/// The name of the model, over a plate with round ends.
bool ModelPill(const std::string& name) {
    const float height = Px(metric::kField), plate = Px(look::kPillHeight), pad = Px(metric::kMargin), size = TextPx(metric::kTinyText);
    const float width = GetFonts().body->CalcTextSizeA(size, FLT_MAX, 0, name.c_str()).x + 2 * pad;
    const ImVec2 from = ImGui::GetCursorScreenPos();
    const bool isPressed = ImGui::InvisibleButton("##pill", {width, height});
    Tooltip("Switch model");
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float top = from.y + (height - plate) / 2;
    draw->AddRectFilled({from.x, top}, {from.x + width, top + plate}, ImGui::IsItemHovered() ? look::kSelection : look::kPill, plate / 2);
    draw->AddText(GetFonts().body, size, {from.x + pad, from.y + ImFloor((height - size) / 2)}, look::kText, name.c_str());
    return isPressed;
}

float FooterWidth(const std::string& text) { return GetFonts().body->CalcTextSizeA(TextPx(metric::kTinyText), FLT_MAX, 0, text.c_str()).x + 2 * Px(4); }

/// Part of the memory of the model that is used, as a ring that fills.
void Ring(ImVec2 center, float share) {
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float radius = Px(6), start = -IM_PI / 2;
    draw->AddCircle(center, radius, look::kLine, 0, Px(2));
    draw->PathArcTo(center, radius, start, start + 2 * IM_PI * std::clamp(share, 0.02f, 1.0f));
    draw->PathStroke(share > 0.85f ? color::kGold : look::kMuted, Px(2));
}

} // namespace

// ─── The text ───────────────────────────────────────────────────────────────

int Composer::Callback(ImGuiInputTextCallbackData* data) {
    auto& composer = *static_cast<Composer*>(data->UserData);
    if (data->EventFlag == ImGuiInputTextFlags_CallbackCharFilter) return data->EventChar == '\t' && composer.m_dropsTab;
    if (composer.m_edit) {
        const Edit edit = std::move(*composer.m_edit);
        composer.m_edit.reset();
        const int from = std::clamp(edit.from, 0, data->BufTextLen), to = std::clamp(edit.to, from, data->BufTextLen);
        data->DeleteChars(from, to - from);
        data->InsertChars(from, edit.text.c_str());
        data->CursorPos = data->SelectionStart = data->SelectionEnd = from + static_cast<int>(edit.text.size());
    }
    composer.m_cursor = data->CursorPos;
    return 0;
}

void Composer::Change(std::string& text, Edit edit) {
    m_wantsFocus = true;
    if (m_isActive) return void(m_edit = std::move(edit)); // ImGui has its own copy of the text while it is being written
    const size_t from = std::min(static_cast<size_t>(edit.from), text.size()), to = std::clamp(static_cast<size_t>(edit.to), from, text.size());
    text.replace(from, to - from, edit.text);
    m_cursor = static_cast<int>(from + edit.text.size());
}

std::string_view Composer::WordAtCursor(const std::string& text) const {
    const size_t cursor = std::min(static_cast<size_t>(m_cursor), text.size());
    size_t start = cursor;
    while (start > 0 && !std::isspace(static_cast<unsigned char>(text[start - 1]))) --start;
    const std::string_view word = std::string_view(text).substr(start, cursor - start);
    if (word.starts_with('@') || (word.starts_with('/') && start == 0)) return word;
    return {};
}

void Composer::OpenList(Assistant& assistant, const char* start) {
    std::string& text = assistant.Active().draft.text;
    const bool isSlash = *start == '/';
    if (isSlash && !text.empty()) return Change(text, {0, 0, start});
    const int at = std::min(m_cursor, static_cast<int>(text.size()));
    const bool needsSpace = at > 0 && !std::isspace(static_cast<unsigned char>(text[static_cast<size_t>(at) - 1]));
    Change(text, {at, at, (needsSpace ? " " : "") + std::string(start)});
}

void Composer::Attach(App& app, Assistant& assistant, const std::vector<std::filesystem::path>& files) {
    std::vector<Attachment>& attachments = assistant.Active().draft.attachments;
    for (const std::filesystem::path& file : files) {
        std::error_code problem;
        if (file.empty()) continue;
        if (CanSeeFile(file))
            if (std::optional<Attachment> picture = PictureFromFile(file)) {
                attachments.push_back(std::move(*picture));
                continue;
            }
        if (!std::filesystem::exists(file, problem)) {
            app.Notify(LogLevel::Warning, "Agent", PathText(file) + " was not found");
            continue;
        }
        attachments.push_back({Attachment::Kind::File, PathText(file.filename()), PathText(file), "", ""});
    }
    m_wantsFocus = true;
}

void Composer::HandlePaste(App& app, Assistant& assistant) {
    if (!m_isActive || !ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_V)) return;
    if (const std::vector<std::filesystem::path> files = ClipboardFiles(); !files.empty()) return Attach(app, assistant, files);
    if (const char* text = ImGui::GetClipboardText(); text && *text) return;
    if (std::optional<Attachment> picture = PictureFromBytes(ClipboardPicture(), "Pasted picture")) assistant.Active().draft.attachments.push_back(std::move(*picture));
}

Composer::Asked Composer::Send(App& app, Assistant& assistant) {
    Draft& draft = assistant.Active().draft;
    if (draft.text.starts_with('/')) {
        const size_t end = draft.text.find_first_of(" \n");
        const std::string rest = end == std::string::npos ? "" : draft.text.substr(end + 1);
        if (const ChatCommand command = NativeOf(std::string_view(draft.text).substr(1, end == std::string::npos ? end : end - 1)); command != ChatCommand::None) {
            draft.text.clear();
            return {command, rest};
        }
    }
    assistant.Send(app);
    return {};
}

// ─── The list over the box ──────────────────────────────────────────────────

std::vector<Composer::Item> Composer::SlashItems(const Assistant& assistant, std::string_view query) const {
    const std::string wanted = Lower(query);
    std::vector<Item> items;
    const auto hasAlias = [&](ChatCommand command) { return !wanted.empty() && std::ranges::any_of(kAliases, [&](const auto& alias) { return alias.second == command && alias.first.starts_with(wanted); }); };
    for (const Native& each : kNatives)
        if (Lower(each.title).contains(wanted) || std::string_view(each.word).contains(wanted) || hasAlias(each.command))
            items.push_back({"", each.title, each.command == ChatCommand::Model ? ModelName(assistant) : each.command == ChatCommand::Effort ? EffortName(assistant.Active()) : each.detail, each.group, each.command, "", {}});
    std::vector<Item> theirs;
    for (const SlashCommand& each : assistant.shared.commands)
        if (NativeOf(each.name) == ChatCommand::None && Lower(each.name).contains(wanted)) theirs.push_back({"", "/" + each.name, each.detail.substr(0, each.detail.find('\n')), "Slash commands", ChatCommand::None, "/" + each.name + " ", {}});
    std::ranges::stable_sort(theirs, std::greater(), [&](const Item& item) { return Lower(item.name).starts_with("/" + wanted); });
    std::ranges::move(theirs, std::back_inserter(items));
    return items;
}

void Composer::FillList(App& app, Assistant& assistant) {
    const std::string word(WordAtCursor(assistant.Active().draft.text));
    if (word != m_query) m_isRefused = false;
    const size_t known = m_files.All().size() + assistant.shared.commands.size();
    if (word.starts_with('@')) m_files.Update(assistant.Active().Folder());
    m_hasList = !word.empty() && !m_isRefused && m_isActive;
    if (word == m_query && known == m_known) return m_hasList = m_hasList && !m_items.empty(), void();
    m_query = word, m_known = known, m_marked = 0, m_scrolls = true;
    m_items.clear();
    if (word.starts_with('/')) {
        m_items = SlashItems(assistant, std::string_view(word).substr(1));
        // The one with exactly this word, also when others that only contain it come before.
        const ChatCommand meant = NativeOf(std::string_view(word).substr(1));
        if (const auto exact = std::ranges::find(m_items, meant, &Item::command); meant != ChatCommand::None && exact != m_items.end()) m_marked = static_cast<size_t>(exact - m_items.begin());
    }
    if (word.starts_with('@'))
        for (Mention& each : FindMentions(app, m_files, std::string_view(word).substr(word.starts_with("@\"") ? 2 : 1), kMostMentions))
            m_items.push_back({each.icon, each.name, each.detail, "", ChatCommand::None, each.text, each.text.empty() ? std::optional(std::move(each.attachment)) : std::nullopt});
    m_hasList = m_hasList && !m_items.empty();
}

Composer::Asked Composer::Choose(Assistant& assistant, const Item& item) {
    Draft& draft = assistant.Active().draft;
    const int end = std::min(m_cursor, static_cast<int>(draft.text.size()));
    if (item.attachment) draft.attachments.push_back(*item.attachment);
    Change(draft.text, {end - static_cast<int>(m_query.size()), end, item.text});
    m_hasList = false;
    return {item.command, ""};
}

Composer::Asked Composer::DrawList(Assistant& assistant, float left, float bottom, float width) {
    Asked asked;
    std::optional<size_t> chosen;
    // These keys belong to the list while it is open, and not to the text.
    for (const ImGuiKey key : {ImGuiKey_UpArrow, ImGuiKey_DownArrow, ImGuiKey_Enter, ImGuiKey_KeypadEnter, ImGuiKey_Tab, ImGuiKey_Escape}) {
        if (ImGui::IsKeyPressed(key)) {
            const size_t count = m_items.size();
            if (key == ImGuiKey_UpArrow) m_marked = (m_marked + count - 1) % count, m_scrolls = true;
            else if (key == ImGuiKey_DownArrow) m_marked = (m_marked + 1) % count, m_scrolls = true;
            else if (key == ImGuiKey_Escape) m_isRefused = true, m_hasList = false;
            else chosen = m_marked;
        }
        ImGui::SetKeyOwner(key, ImGui::GetID("##list"), ImGuiInputFlags_LockThisFrame);
    }
    size_t groups = 0;
    const auto begins = [&](size_t i) { return !m_items[i].group.empty() && (!i || m_items[i - 1].group != m_items[i].group); };
    for (size_t i = 0; i < m_items.size(); ++i) groups += begins(i);
    const float row = Px(look::kMenuRow), pad = Px(metric::kGap), height = std::min(row * static_cast<float>(m_items.size() + groups) + 2 * pad, Px(kListHeight));
    ImGui::SetNextWindowPos({left, bottom - height - Px(6)});
    ImGui::SetNextWindowSize({width, height});
    ImGui::PushStyleColor(ImGuiCol_WindowBg, look::kMenu);
    ImGui::PushStyleColor(ImGuiCol_Border, look::kLine);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, pad));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    ImGui::Begin("##agent-list", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
    ImDrawList* draw = ImGui::GetWindowDrawList();
    for (size_t i = 0; i < m_items.size(); ++i) {
        const Item& item = m_items[i];
        if (begins(i)) {
            const ImVec2 corner = ImGui::GetCursorScreenPos();
            if (i) draw->AddRectFilled({ImGui::GetWindowPos().x, corner.y + Px(2)}, {ImGui::GetWindowPos().x + width, corner.y + Px(2) + 1}, look::kLine);
            draw->AddText(GetFonts().body, TextPx(metric::kSmallText), {corner.x + Px(metric::kMargin), corner.y + Px(7)}, look::kFaint, item.group.c_str());
            ImGui::Dummy({0, row});
        }
        ImGui::PushID(static_cast<int>(i));
        const ImVec2 from = ImGui::GetCursorScreenPos();
        const float wide = ImGui::GetContentRegionAvail().x, y = from.y + ImFloor((row - ImGui::GetFontSize()) / 2);
        if (ImGui::InvisibleButton("##item", {wide, row})) chosen = i;
        NameItem(item.name);
        if (ImGui::IsItemHovered() && ImGui::GetIO().MouseDelta.y != 0) m_marked = i;
        const bool isMarked = i == m_marked;
        if (isMarked) {
            draw->AddRectFilled(from, {from.x + wide, from.y + row}, look::kSelection, Px(metric::kSmallCorner));
            if (std::exchange(m_scrolls, false)) ImGui::SetScrollHereY(0.5f);
        }
        const float text = from.x + Px(*item.icon ? metric::kMargin + 24 : metric::kMargin), end = from.x + wide - Px(metric::kMargin);
        if (*item.icon) draw->AddText({from.x + Px(metric::kMargin), y}, look::kMuted, item.icon);
        draw->AddText({text, y}, isMarked ? look::kBright : look::kText, item.name.c_str());
        PushText(nullptr, metric::kSmallText);
        const float own = ImGui::CalcTextSize(item.detail.c_str()).x, after = text + GetFonts().body->CalcTextSizeA(TextPx(metric::kText), FLT_MAX, 0, item.name.c_str()).x + Px(metric::kWideMargin);
        ImGui::PushStyleColor(ImGuiCol_Text, look::kFaint);
        if (after < end) ImGui::RenderTextEllipsis(draw, {std::max(after, end - own), y + Px(1)}, {end + 1, from.y + row}, end + 1, item.detail.c_str(), nullptr, nullptr);
        ImGui::PopFont();
        ImGui::PopStyleColor();
        ImGui::PopID();
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
    if (chosen && *chosen < m_items.size()) asked = Choose(assistant, Item(m_items[*chosen]));
    return asked;
}

// ─── The parts of the box ───────────────────────────────────────────────────

Composer::Asked Composer::DrawField(App& app, Assistant& assistant, float width, bool hasQuestion) {
    Conversation& tab = assistant.Active();
    std::string& text = tab.draft.text;
    Asked asked;
    const ImVec2 padding{Px(14), Px(10)};
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, padding);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32_BLACK_TRANS);
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32_BLACK_TRANS);
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32_BLACK_TRANS);
    ImGui::PushStyleColor(ImGuiCol_NavCursor, IM_COL32_BLACK_TRANS); // the box shows by its edge that it has the keyboard
    const float line = ImGui::GetTextLineHeight(), wrap = width - 2 * padding.x - ImGui::GetStyle().ScrollbarSize;
    const std::string measured = text.ends_with('\n') || text.empty() ? text + " " : text;
    const float height = std::clamp(ImGui::CalcTextSize(measured.c_str(), nullptr, false, wrap).y, line, Px(kLongestField)) + 2 * padding.y;
    const bool isQuestionNew = hasQuestion && !std::exchange(m_hadQuestion, hasQuestion);
    m_hadQuestion = hasQuestion;
    // Its keys are for the question, until the person comes back to the message.
    if (isQuestionNew && m_isActive) ImGui::ClearActiveID();
    if (isQuestionNew) assistant.wantsFocus = m_wantsFocus = false;
    if (std::exchange(assistant.wantsFocus, false) || std::exchange(m_wantsFocus, false)) ImGui::SetKeyboardFocusHere();
    m_dropsTab = ImGui::IsKeyPressed(ImGuiKey_Tab);
    if (m_isActive && !m_hasList && m_dropsTab) {
        if (ImGui::GetIO().KeyShift) {
            const auto& modes = AgentModes();
            const size_t now = static_cast<size_t>(&ModeOf(tab.Mode()) - modes.data()), count = 3; // the ones that are always there
            tab.SetMode(modes[(now + 1) % count].id);
        } else if (text.empty() && !tab.Suggestion().empty()) {
            Change(text, {0, 0, tab.Suggestion()});
        }
    }
    ImGuiInputTextFlags flags = ImGuiInputTextFlags_WordWrap | ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackAlways | ImGuiInputTextFlags_CallbackCharFilter | ImGuiInputTextFlags_AllowTabInput | ImGuiInputTextFlags_NoHorizontalScroll;
    if (!GetSettings().On("agent.send-with-ctrl")) flags |= ImGuiInputTextFlags_CtrlEnterForNewLine;
    if (m_isActive) {
        // ImGui has its own copy of the text while it is being written, and Escape would bring back an older one.
        if (ImGuiInputTextState* state = ImGui::GetInputTextState(m_field); state && text != m_text) state->ReloadUserBufAndMoveToEnd();
        const bool leaves = ImGui::IsKeyPressed(ImGuiKey_Escape, false);
        ImGui::SetKeyOwner(ImGuiKey_Escape, m_field, ImGuiInputFlags_LockThisFrame);
        if (leaves && !m_wantsFocus) ImGui::ClearActiveID();
    } else if (text != m_text) {
        m_goesToEnd = true;
    }
    ImGui::PushID(&tab); // each conversation has its own undo
    const ImVec2 from = ImGui::GetCursorScreenPos();
    const bool sends = ImGui::InputTextMultiline("##message", &text, {width, height}, flags, Callback, this);
    m_isActive = ImGui::IsItemActive(), m_field = ImGui::GetItemID(), m_text = text;
    if (m_isActive && std::exchange(m_goesToEnd, false) && !ImGui::IsMouseClicked(ImGuiMouseButton_Left)) // ImGui would write at the place of before
        if (ImGuiInputTextState* state = ImGui::GetInputTextState(m_field)) state->ReloadUserBufAndMoveToEnd();
    ImGui::PopID();
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar();
    if (text.empty()) {
        const std::string& suggestion = tab.Suggestion();
        const std::string hint = tab.IsWorking() ? "Queue another message\xE2\x80\xA6" : !suggestion.empty() ? suggestion + "  (Tab)" : "Ask Claude to edit\xE2\x80\xA6";
        ImGui::PushStyleColor(ImGuiCol_Text, look::kHint);
        ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(), {from.x + padding.x, from.y + padding.y}, {from.x + width - padding.x, from.y + height}, from.x + width - padding.x, hint.c_str(), nullptr, nullptr);
        ImGui::PopStyleColor();
    }
    if (sends) asked = Send(app, assistant), m_wantsFocus = true;
    return asked;
}

void Composer::DrawContext(Assistant& assistant, Asked& asked) {
    const ContextUse& context = assistant.Active().Context();
    if (context.Share() * 100 < static_cast<double>(GetSettings().Number("agent.context-warning"))) return;
    ImGui::SameLine(0, Px(2));
    const ImVec2 from = ImGui::GetCursorScreenPos();
    const float size = Px(metric::kField);
    if (ImGui::InvisibleButton("##context", {size, size})) asked = {ChatCommand::Context, ""};
    Ring({from.x + size / 2, from.y + size / 2}, static_cast<float>(context.Share()));
    Tooltip(std::format("{:.0f}% of the memory of the model is used. Click for more", context.Share() * 100).c_str());
}

Composer::Asked Composer::DrawFooter(App& app, Assistant& assistant, ImVec2 corner, float width) {
    Asked asked;
    Conversation& tab = assistant.Active();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float left = ImGui::GetCursorPosX(), pad = Px(kFooterPadding), top = ImGui::GetCursorPosY() + pad + 1, field = Px(metric::kField), footer = ImGui::GetCursorScreenPos().y;
    draw->AddRectFilled({corner.x, footer}, {corner.x + width, footer + 1}, look::kLine);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(Px(2), 0));
    ImGui::SetCursorPos({left + pad, top});
    if (FooterButton("add", icon::kPlus, "Add", true)) ImGui::OpenPopup("##add");
    ImGui::SetNextWindowPos({corner.x + pad, footer}, ImGuiCond_Always, {0, 1});
    if (BeginMenuPopup("##add")) {
        if (MenuEntry("Attach file", icon::kImage)) asked.command = ChatCommand::AttachFile;
        if (MenuEntry("Attach folder", icon::kFolder)) asked.command = ChatCommand::AttachFolder;
        if (MenuEntry("Mention file", icon::kFileText, "@")) OpenList(assistant, "@");
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (FooterButton("slash", icon::kSquareSlash, "Show command menu (/)", true)) OpenList(assistant, "/");
    if (app.askPicture) {
        ImGui::SameLine();
        if (FooterButton("camera", icon::kCamera, "Picture of the view (F7)", true)) app.askPicture(false);
        if (app.hasClip && app.hasClip()) {
            ImGui::SameLine();
            if (FooterButton("strip", icon::kImage, "Strip of the clip round this moment (Shift+F7)", true)) app.askPicture(true);
        }
    }
    ImGui::SameLine(0, Px(metric::kMargin));
    if (ModelPill(ModelName(assistant)) || std::exchange(m_opensModel, false)) ImGui::OpenPopup("##model");
    DrawModelMenu(assistant, corner, width);

    const AgentMode& mode = ModeOf(tab.Mode());
    const float right = field + pad + Px(8) + FooterWidth(mode.title) + field;
    // What goes with the message by itself, in what is left between the two sides.
    const bool attaches = GetSettings().On("agent.attach");
    const std::string sees = Labeled(attaches ? icon::kEye : icon::kEyeOff, app.seenShort ? app.seenShort() : std::string("The view"));
    ImGui::SameLine(0, Px(metric::kGap));
    const float room = left + width - right - ImGui::GetCursorPosX() - Px(34);
    if (room > Px(30)) {
        const std::string shown = FooterWidth(sees) <= room ? sees : attaches ? icon::kEye : icon::kEyeOff;
        const std::string words = attaches ? "Goes with each message:\n" + (app.seen ? app.seen() : std::string()) + "\nClick to keep it out" : "Claude does not know what is in the view. Click to tell it";
        if (FooterButton("sees", shown, words.c_str(), false, attaches ? look::kMuted : look::kFaint)) GetSettings().layers.editor["agent.attach"] = !attaches;
    }
    DrawContext(assistant, asked);
    ImGui::SetCursorPos({std::max(ImGui::GetCursorPosX(), left + width - right), top});
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float modeWidth = field + FooterWidth(mode.title);
    if (ImGui::InvisibleButton("##mode-button", {modeWidth, field}) || std::exchange(m_opensMode, false)) ImGui::OpenPopup("##mode");
    NameItem("Mode");
    Tooltip((std::string(mode.detail) + ". Click to change, or press Shift+Tab to switch.").c_str());
    const ImU32 modeTint = tab.Mode() == "bypassPermissions" ? look::kFailed : look::kText;
    if (ImGui::IsItemHovered()) draw->AddRectFilled(at, {at.x + modeWidth, at.y + field}, look::kHover, Px(metric::kSmallCorner));
    const float glyph = TextPx(look::kModeIcon), words = TextPx(metric::kTinyText);
    draw->AddText(GetFonts().body, glyph, {at.x + (field - glyph) / 2, at.y + (field - glyph) / 2}, modeTint, ModeIcon(tab.Mode()));
    draw->AddText(GetFonts().body, words, {at.x + field, at.y + ImFloor((field - words) / 2)}, modeTint, mode.title);
    DrawModeMenu(assistant, {at.x + modeWidth + Px(4), footer - Px(4)});

    ImGui::SetCursorPos({left + width - field - pad, top});
    const bool stops = tab.IsWorking() && tab.draft.IsEmpty(), canSend = !tab.draft.IsEmpty() && assistant.HasProgram();
    const ImVec2 from = ImGui::GetCursorScreenPos();
    ImGui::BeginDisabled(!stops && !canSend);
    const bool pressed = ImGui::InvisibleButton("##send", {field, field});
    const bool isOver = ImGui::IsItemHovered();
    ImGui::EndDisabled();
    const float shade = stops || canSend ? 1 : 0.4f, middle = field / 2, sign = TextPx(look::kFooterIcon);
    draw->AddRectFilled(from, {from.x + field, from.y + field}, ImGui::GetColorU32(isOver ? look::kSendHover : look::kSend, shade), Px(5));
    if (stops) draw->AddRectFilled({from.x + middle - Px(5), from.y + middle - Px(5)}, {from.x + middle + Px(5), from.y + middle + Px(5)}, IM_COL32_WHITE, Px(2));
    else draw->AddText(GetFonts().body, sign, {from.x + middle - sign / 2, from.y + middle - sign / 2}, ImGui::GetColorU32(IM_COL32_WHITE, shade), icon::kArrowUp);
    Tooltip(stops ? GetSettings().On("agent.escape-stops") ? "Stop  (Esc)" : "Stop" : tab.IsWorking() ? "Put it in line  (Enter)" : "Send message  (Enter)");
    if (pressed && stops) tab.Stop();
    else if (pressed) asked = Send(app, assistant), m_wantsFocus = true;
    ImGui::PopStyleVar();
    ImGui::SetCursorPos({left, top + field + pad});
    ImGui::Dummy({0, 0});
    return asked;
}

void Composer::DrawQueue(Assistant& assistant, float width) {
    Conversation& tab = assistant.Active();
    std::optional<size_t> taken;
    bool writesAgain = false;
    for (size_t i = 0; i < tab.Queue().size(); ++i) {
        const Conversation::Queued& message = tab.Queue()[i];
        ImGui::PushID(static_cast<int>(i));
        const ImVec2 from = ImGui::GetCursorScreenPos();
        const float row = Px(metric::kField), y = from.y + ImFloor((row - ImGui::GetFontSize()) / 2), left = ImGui::GetCursorPosX(), top = ImGui::GetCursorPosY(), buttons = Px(2 * metric::kAction + 6), end = from.x + width - buttons;
        ImGui::GetWindowDrawList()->AddRectFilled(from, {from.x + width, from.y + row}, look::kBox, Px(metric::kSmallCorner));
        ImGui::GetWindowDrawList()->AddText({from.x + Px(metric::kMargin), y}, look::kFaint, icon::kCornerDownRight);
        const bool isOfPerson = message.from.empty();
        const std::string text = !isOfPerson ? "From " + message.from + ": " + FirstLine(RelayedText(message.draft.text)) : message.draft.text.empty() ? std::format("{} attached", message.draft.attachments.size()) : FirstLine(message.draft.text);
        ImGui::PushStyleColor(ImGuiCol_Text, look::kMuted);
        ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(), {from.x + Px(metric::kMargin + 22), y}, {end, from.y + row}, end, text.c_str(), nullptr, nullptr);
        ImGui::PopStyleColor();
        ImGui::SetCursorPos({left + width - buttons + (isOfPerson ? 0 : Px(metric::kAction + 2)), top + (row - ImGui::GetFrameHeight()) / 2});
        if (isOfPerson) {
            if (IconButton("edit", icon::kPencil, "Write it again")) taken = i, writesAgain = true;
            ImGui::SameLine(0, Px(2));
        }
        if (IconButton("remove", icon::kX, "Take it out of the line")) taken = i;
        ImGui::SetCursorPos({left, top + row + Px(metric::kGap)});
        ImGui::PopID();
    }
    if (!taken) return;
    if (writesAgain) tab.GiveBack(tab.Queue()[*taken].draft), m_wantsFocus = true;
    tab.TakeBack(*taken);
}

Composer::Asked Composer::Draw(App& app, Assistant& assistant, PictureShelf& pictures, float width, bool hasQuestion) {
    if (const auto picked = m_picked.Take()) Attach(app, assistant, *picked);
    if (const auto picked = m_pickedFolder.Take(); picked && !picked->empty()) Attach(app, assistant, {*picked});
    Asked asked;
    const auto keep = [&](Asked other) {
        // The name is typed in a small window, which closes when the message box takes the keyboard back.
        if (other.command == ChatCommand::Rename && other.text.empty()) m_wantsFocus = false;
        if (other.command != ChatCommand::None) asked = std::move(other);
    };
    HandlePaste(app, assistant);
    DrawQueue(assistant, width);
    FillList(app, assistant);
    const ImVec2 from = ImGui::GetCursorScreenPos();
    if (m_hasList) keep(DrawList(assistant, from.x, from.y, width));

    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->ChannelsSplit(2); // the box is behind, and its height is known only at the end
    draw->ChannelsSetCurrent(1);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0));
    const float left = ImGui::GetCursorPosX();
    std::vector<Attachment>& attachments = assistant.Active().draft.attachments;
    if (!attachments.empty()) {
        ImGui::SetCursorPos({left + Px(metric::kMargin), ImGui::GetCursorPosY() + Px(metric::kMargin)});
        if (const int removed = DrawAttachments(app, pictures, attachments, width - Px(2 * metric::kMargin), true); removed >= 0) attachments.erase(attachments.begin() + removed);
        ImGui::SetCursorPosX(left);
    }
    keep(DrawField(app, assistant, width, hasQuestion));
    ImGui::SetCursorPosX(left);
    keep(DrawFooter(app, assistant, from, width));
    ImGui::PopStyleVar();
    const ImVec2 to{from.x + width, ImGui::GetCursorScreenPos().y};
    draw->ChannelsSetCurrent(0);
    const float glow = Px(3);
    if (m_isActive) draw->AddRect({from.x - glow / 2, from.y - glow / 2}, {to.x + glow / 2, to.y + glow / 2}, look::kGlow, Px(metric::kLargeCorner) + glow / 2, glow);
    draw->AddRectFilled(from, to, look::kBox, Px(metric::kLargeCorner));
    draw->AddRect(from, to, m_isActive ? look::kOrange : look::kLine, Px(metric::kLargeCorner));
    draw->ChannelsMerge();

    if (asked.command == ChatCommand::AttachFile) app.host.PickFiles(m_picked, L"Files", L"*.*"), asked = {};
    if (asked.command == ChatCommand::AttachFolder) app.host.PickFolder(m_pickedFolder), asked = {};
    if (asked.command == ChatCommand::Mention) OpenList(assistant, "@"), asked = {};
    if (asked.command == ChatCommand::Model || asked.command == ChatCommand::Effort) OpenModel(), asked = {};
    if (asked.command == ChatCommand::Mode) OpenMode(), asked = {};
    return asked;
}

std::string Composer::State() const {
    std::string items;
    if (m_hasList)
        for (size_t i = 0; i < std::min<size_t>(m_items.size(), 12); ++i) items += (i ? "," : "") + Quoted(m_items[i].name);
    return "\"agentList\":[" + items + "]";
}

} // namespace uz::editor
