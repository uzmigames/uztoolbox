#include "agent/history_list.h"
#include "agent/assistant.h"
#include "agent/look.h"
#include "app/app.h"
#include "platform/files.h"
#include "ui/icons.h"
#include "ui/item_names.h"
#include "ui/widgets.h"
#include <algorithm>
#include <format>
#include <imgui_internal.h>
#include <imgui_stdlib.h>
#include <optional>
#include <vector>

namespace uz::editor {
namespace {

constexpr const char* kPopup = "##history";
constexpr float kMostHeight = 420;
constexpr float kRowHeight = 28;

} // namespace

void HistoryList::Open(Assistant& assistant) {
    m_opens = true, m_query.clear(), m_marked = 0, m_renamed.clear();
    assistant.LookAtHistory();
}

void HistoryList::DrawRename(Assistant& assistant, size_t index, float width) {
    const std::string session = assistant.History()[index].conversation.session;
    ImGui::SetNextItemWidth(width);
    if (std::exchange(m_wantsName, false)) ImGui::SetKeyboardFocusHere();
    const FieldRow field;
    const bool ends = ImGui::InputText("##name", &m_name, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    if (!ends && !ImGui::IsItemDeactivated()) return;
    if (!m_name.empty() && !ImGui::IsKeyPressed(ImGuiKey_Escape)) assistant.Rename(session, m_name);
    m_renamed.clear();
}

namespace {

/// The name on its tab when it is open, which is newer than what was read of the files.
std::string TitleOf(const Assistant& assistant, const PastConversation& past) {
    const auto tab = std::ranges::find_if(assistant.Tabs(), [&](const auto& each) { return each->Session() == past.session; });
    return tab == assistant.Tabs().end() || (*tab)->Title().empty() ? past.title : (*tab)->Title();
}

} // namespace

bool HistoryList::DrawRow(Assistant& assistant, size_t index, bool isMarked, float width) {
    const Assistant::Past& past = assistant.History()[index];
    const PastConversation& conversation = past.conversation;
    const std::string title = TitleOf(assistant, conversation);
    const float height = Px(kRowHeight), left = ImGui::GetCursorPosX(), top = ImGui::GetCursorPosY();
    const ImVec2 from = ImGui::GetCursorScreenPos(), to{from.x + width, from.y + height};
    ImGui::SetNextItemAllowOverlap();
    const bool pressed = ImGui::InvisibleButton("##row", {width, height});
    NameItem(title);
    const bool isOver = ImGui::IsMouseHoveringRect(from, to) && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem); // also while one of its buttons is held down
    ImDrawList* draw = ImGui::GetWindowDrawList();
    if (isMarked || isOver) draw->AddRectFilled(from, to, isMarked ? look::kSelection : look::kHover, Px(metric::kSmallCorner));
    const auto tab = std::ranges::find_if(assistant.Tabs(), [&](const auto& each) { return each->Session() == conversation.session; });
    const bool isOpen = tab != assistant.Tabs().end(), isElsewhere = !isOpen && assistant.IsOpenElsewhere(conversation.session);
    const float y = from.y + ImFloor((height - ImGui::GetFontSize()) / 2);
    if (isOpen) draw->AddCircleFilled({from.x + Px(7), from.y + height / 2}, Px(3), (*tab)->IsWorking() ? color::kBlue : look::kFaint);
    float right = to.x - Px(metric::kMargin);
    if (isOver) {
        right = to.x - Px(2 * metric::kAction + 8);
        ImGui::SetCursorPos({left + width - Px(2 * metric::kAction + 6), top + (height - ImGui::GetFrameHeight()) / 2});
        if (IconButton("rename", icon::kPencil, "Rename")) m_renamed = conversation.session, m_name = title, m_wantsName = true;
        ImGui::SameLine(0, Px(2));
        if (IconButton("archive", past.isArchived ? icon::kArchiveRestore : icon::kArchive, past.isArchived ? "Put it back in the list" : "Archive. Nothing is deleted")) assistant.Archive(conversation.session, !past.isArchived);
        ImGui::SetCursorPos({left, top + height});
        ImGui::Dummy({0, 0});
    } else {
        const std::string ago = isElsewhere ? std::string("open in another window") : AgoText(conversation.time);
        PushText(nullptr, metric::kTinyText);
        right -= ImGui::CalcTextSize(ago.c_str()).x;
        draw->AddText({right, y + Px(1)}, isElsewhere ? color::kGold : look::kFaint, ago.c_str());
        ImGui::PopFont();
        right -= Px(metric::kMargin);
    }
    ImGui::PushStyleColor(ImGuiCol_Text, past.isArchived ? look::kFaint : look::kText);
    ImGui::RenderTextEllipsis(draw, {from.x + Px(16), y}, {right, to.y}, right, title.c_str(), nullptr, nullptr);
    ImGui::PopStyleColor();
    return pressed;
}

void HistoryList::Draw(App& app, Assistant& assistant, float right, float top, float width) {
    if (std::exchange(m_opens, false)) ImGui::OpenPopup(kPopup);
    ImGui::SetNextWindowPos({right - width, top});
    ImGui::SetNextWindowSizeConstraints({width, 0}, {width, Px(kMostHeight)});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Px(metric::kMargin), Px(metric::kMargin)));
    const bool isOpen = ImGui::BeginPopup(kPopup, ImGuiWindowFlags_NoMove);
    ImGui::PopStyleVar();
    if (!isOpen) return;
    const float inner = ImGui::GetContentRegionAvail().x;
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    const std::string before = m_query;
    {
        const FieldRow field;
        SearchField("##search", "Search conversations...", m_query, inner);
    }
    std::vector<size_t> shown;
    size_t archived = 0;
    const std::vector<Assistant::Past>& all = assistant.History();
    for (size_t i = 0; i < all.size(); ++i) {
        archived += all[i].isArchived;
        if ((!all[i].isArchived || m_showsArchived) && Matches(TitleOf(assistant, all[i].conversation), m_query)) shown.push_back(i);
    }
    if (m_query != before) m_marked = 0;
    if (!shown.empty() && m_renamed.empty()) {
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) m_marked = (m_marked + 1) % shown.size();
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) m_marked = (m_marked + shown.size() - 1) % shown.size();
    }
    std::optional<size_t> chosen;
    if (m_marked < shown.size() && m_renamed.empty() && ImGui::IsKeyPressed(ImGuiKey_Enter)) chosen = shown[m_marked];
    ImGui::Dummy({0, 0});
    const float rows = Px(kRowHeight) * static_cast<float>(std::max<size_t>(shown.size(), 1));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    ImGui::BeginChild("##rows", {inner, std::min(rows, Px(kMostHeight - 90))});
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(shown.size()), Px(kRowHeight));
    while (clipper.Step())
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
            const size_t index = shown[static_cast<size_t>(row)];
            ImGui::PushID(all[index].conversation.session.c_str());
            if (m_renamed == all[index].conversation.session) DrawRename(assistant, index, ImGui::GetContentRegionAvail().x);
            else if (DrawRow(assistant, index, static_cast<size_t>(row) == m_marked, ImGui::GetContentRegionAvail().x)) chosen = index;
            ImGui::PopID();
        }
    if (shown.empty()) Muted(assistant.IsLooking() ? "Reading the conversations..." : m_query.empty() ? "There is none in this project yet" : "None has these words in its title");
    ImGui::EndChild();
    ImGui::PopStyleVar();
    if (archived) Checkbox(std::format("Show the archived too ({})", archived).c_str(), &m_showsArchived);
    if (chosen) {
        const Assistant::Past past = all[*chosen];
        if (assistant.Open(past.conversation, past.folder)) assistant.wantsFocus = true;
        else app.Notify(LogLevel::Warning, "Agent", "This conversation is open in another window. Close it there first");
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

} // namespace uz::editor
