#include "agent/assistant_view.h"
#include "agent/view_parts.h"

namespace uz::editor {

// ─── The other pages ────────────────────────────────────────────────────────

void AssistantView::DrawPageTitle(const char* title) {
    ImGui::SetCursorPos({ImGui::GetCursorPosX() + Px(metric::kMargin), ImGui::GetCursorPosY() + Px((metric::kPanelTitle - metric::kAction) / 2 - 1)});
    if (IconButton("back", icon::kArrowLeft, "Back to the conversation  (Esc)")) m_page = Page::Chat;
    ImGui::SameLine(0, Px(6));
    PushText(GetFonts().bold, metric::kSmallText);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + ImFloor((Px(metric::kAction) - ImGui::GetFontSize()) / 2));
    ImGui::TextUnformatted(title);
    ImGui::PopFont();
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::IsAnyItemActive() && ImGui::IsKeyPressed(ImGuiKey_Escape)) m_page = Page::Chat;
}

void AssistantView::DrawServers(App& app, Assistant& assistant) {
    Conversation& tab = assistant.Active();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Px(metric::kWideMargin), Px(metric::kMargin)));
    ImGui::BeginChild("##servers", {0, 0}, ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();
    Wrapped("Programs that give Claude more tools. The one of the catalogue is always there, with nothing to set up.", look::kMuted, metric::kSmallText);
    if (TextButton(icon::kRefreshCw, "Look again")) tab.AskServers(app);
    ImGui::Spacing();
    if (tab.Servers().empty()) Muted("Asking Claude Code...");
    for (const ServerState& server : tab.Servers()) {
        const Card card(server.name.c_str(), ImGui::GetContentRegionAvail().x);
        const bool isOn = server.state != "disabled", isGood = server.state == "connected", isBad = server.state == "failed" || server.state == "needs-auth";
        PushText(GetFonts().bold, metric::kText);
        ImGui::TextUnformatted(server.name.c_str());
        ImGui::PopFont();
        ImGui::SameLine();
        Tinted((server.state == "needs-auth" ? "needs a login, with /mcp in the terminal of Claude Code" : server.state).c_str(), isGood ? color::kGreen : isBad ? color::kGold : look::kFaint);
        if (!server.problem.empty()) Wrapped(server.problem, color::kRed, metric::kSmallText);
        if (server.name == "uzcatalog") continue;
        if (TextButton(isOn ? icon::kEyeOff : icon::kEye, isOn ? "Turn off" : "Turn on")) tab.ChangeServer(server.name, !isOn), tab.AskServers(app);
        ImGui::SameLine();
        if (isOn && TextButton(icon::kRefreshCw, "Connect again")) tab.ReconnectServer(server.name), tab.AskServers(app);
    }
    ImGui::EndChild();
}

void AssistantView::DrawContext(App& app, Assistant& assistant) {
    Conversation& tab = assistant.Active();
    const ContextUse& context = tab.Context();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Px(metric::kWideMargin), Px(metric::kMargin)));
    ImGui::BeginChild("##context", {0, 0}, ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();
    if (context.most <= 0) {
        Wrapped("Claude Code tells this after the first answer.", look::kMuted);
    } else {
        Wrapped(std::format("{} of {} tokens, {:.0f}%", TokensText(context.used), TokensText(context.most), context.Share() * 100), look::kText);
        const float width = ImGui::GetContentRegionAvail().x;
        const ImVec2 from = ImGui::GetCursorScreenPos();
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(from, {from.x + width, from.y + Px(8)}, look::kLine, Px(3));
        draw->AddRectFilled(from, {from.x + width * static_cast<float>(std::min(context.Share(), 1.0)), from.y + Px(8)}, context.Share() > 0.85 ? color::kGold : color::kBlue, Px(3));
        ImGui::Dummy({0, Px(14)});
        for (const auto& [name, tokens] : context.parts) {
            Tinted(name.c_str(), look::kMuted);
            ImGui::SameLine(width * 0.7f);
            Tinted(TokensText(tokens).c_str(), look::kText);
        }
    }
    ImGui::Spacing();
    Wrapped("When it is full, Claude Code makes a summary of what was said and goes on with it. You can ask for that now.", look::kFaint, metric::kSmallText);
    ImGui::BeginDisabled(tab.IsWorking() || tab.IsNew());
    if (TextButton(icon::kLayers, "Make a summary now")) tab.Say(app, {"/compact", {}, ""}), m_page = Page::Chat;
    ImGui::EndDisabled();
    ImGui::EndChild();
}

void AssistantView::DrawRewind(App& app, Assistant& assistant) {
    Conversation& tab = assistant.Active();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Px(metric::kWideMargin), Px(metric::kMargin)));
    ImGui::BeginChild("##rewind", {0, 0}, ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();
    Wrapped("Choose the message to go back to. Files are those that Claude changed with its own tools.", look::kMuted, metric::kSmallText);
    EntryAction action;
    const std::vector<ChatEntry>& entries = tab.Lines().Entries();
    for (size_t i = entries.size(); i-- > 0;) {
        if (entries[i].kind != Kind::Person) continue;
        const Card card(std::format("##message{}", i).c_str(), ImGui::GetContentRegionAvail().x);
        ClippedText(entries[i].text.substr(0, entries[i].text.find('\n')).c_str(), ImGui::GetContentRegionAvail().x, look::kText);
        if (TextButton(icon::kMessageSquare, "Conversation")) action = {EntryAction::Kind::Rewind, "", i};
        ImGui::SameLine();
        if (TextButton(icon::kFiles, "Files")) action = {EntryAction::Kind::RewindFiles, "", i};
        ImGui::SameLine();
        if (TextButton(icon::kHistory, "Both")) action = {EntryAction::Kind::RewindBoth, "", i};
    }
    ImGui::EndChild();
    if (action.kind != EntryAction::Kind::None) m_page = Page::Chat;
    Do(app, assistant, action);
}

} // namespace uz::editor
