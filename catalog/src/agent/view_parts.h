#pragma once
// Small parts that the files of the panel draw with.
#include "agent/assistant.h"
#include "agent/look.h"
#include "agent/tool_look.h"
#include "app/app.h"
#include "platform/files.h"
#include "platform/host.h"
#include "settings/settings.h"
#include "ui/icons.h"
#include "ui/item_names.h"
#include "ui/widgets.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <imgui_internal.h>
#include <imgui_stdlib.h>
#include <ranges>

namespace uz::editor {

using Kind = ChatEntry::Kind;

// Measures of the extension: messages with 20 around them and never wider than 680, the box of the message 16 from the edges.
constexpr float kMostWide = 680;
constexpr float kTab = 28;
constexpr float kTabsTop = (metric::kPanelTitle - kTab) / 2 - 1; // in line with the titles of the other panels, which have no edge over them
constexpr float kShortestTab = 72;
constexpr float kLongestTab = 180;
constexpr float kAgentRow = 40; // two lines, as in the lists of VS Code that have a detail
constexpr size_t kShownAgents = 4;
constexpr double kAskOthersEvery = 300;
constexpr const char* kSite = "https://claude.com/claude-code";
constexpr const char* kWords[] = {"Working", "Brewing", "Calculating", "Cooking", "Crafting", "Considering", "Computing", "Contemplating"};
/// In the middle of a conversation without messages, one after the other.
constexpr const char* kFirstWords[] = {"Ask about what is in the view: each message says which entry, clip and second it is.", "Type / to see all that the agent can do.", "Paste or drop a picture here, and it goes with the message.", "Press Shift+Tab to switch modes.", "Stop the clip where it looks wrong, and say what to change."};
constexpr float kFirstWidth = 280;
constexpr float kFirstIcon = 46;
constexpr double kFirstWordsFor = 600;
constexpr double kTellsTimeAfter = 10;

inline void Wrapped(const std::string& text, ImU32 tint, float size = metric::kText) {
    PushText(nullptr, size);
    ImGui::PushTextWrapPos(0);
    Tinted(text.c_str(), tint);
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
}

/// A box over the message with something to decide. Its height is that of what is inside.
struct Card {
    explicit Card(const char* id, float width, ImU32 edge = look::kLine) {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Px(10), Px(metric::kMargin)));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, Px(metric::kLargeCorner));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, look::kBox);
        ImGui::PushStyleColor(ImGuiCol_Border, edge);
        ImGui::BeginChild(id, {width, 0}, ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(2);
    }
    ~Card() { ImGui::EndChild(); }
    Card(const Card&) = delete;
    Card& operator=(const Card&) = delete;
};

inline void Spinner(ImVec2 center, float radius, ImU32 tint) {
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float turn = static_cast<float>(std::fmod(ImGui::GetTime() * 5, 2 * IM_PI));
    draw->AddCircle(center, radius, look::kLine, 0, Px(1.5f));
    draw->PathArcTo(center, radius, turn, turn + 1.8f);
    draw->PathStroke(tint, Px(1.5f));
}

/// Rays that grow and shrink while the agent works.
inline void Star(ImVec2 center) {
    const float reach = Px(3 + 3 * static_cast<float>(std::abs(std::sin(ImGui::GetTime() * 2.5))));
    for (int i = 0; i < 6; ++i) {
        const float turn = IM_PI / 3 * static_cast<float>(i) - IM_PI / 2;
        ImGui::GetWindowDrawList()->AddLine(center, {center.x + reach * std::cos(turn), center.y + reach * std::sin(turn)}, look::kOrange, Px(1.5f));
    }
}

inline std::string TitleOf(const Conversation& tab) { return !tab.Title().empty() ? tab.Title() : tab.IsReading() ? "Opening..." : "New conversation"; }

inline void GiveName(Assistant& assistant, Conversation& tab, const std::string& name) {
    if (tab.Session().empty()) tab.Rename(name);
    else assistant.Rename(tab.Session(), name);
}

inline std::string TimeText(double seconds) { return seconds >= 60 ? std::format("{:.0f}m {:.0f}s", std::floor(seconds / 60), std::fmod(seconds, 60)) : std::format("{:.0f}s", seconds); }

/// What an agent does now: its last tool, as its card tells it.
inline std::string DoingOf(const App& app, const RunningAgent& agent, const ChatEntry* entry) {
    if (agent.isStopping) return "Stopping...";
    if (entry)
        for (const ChatEntry& step : entry->tool.steps | std::views::reverse) {
            if (step.kind != Kind::Tool) continue;
            if (step.tool.state == ToolUse::State::Asking) return "Waits for your answer";
            const ToolLook look = LookOf(app, step.tool, step.tool.input);
            return look.what.empty() ? look.name : look.name + "  " + look.what;
        }
    return agent.doing.empty() ? "Starting..." : agent.doing;
}

inline std::string TokensText(double tokens) { return tokens >= 1e6 ? std::format("{:.1f}M", tokens / 1e6) : tokens >= 1000 ? std::format("{:.0f}k", tokens / 1000) : std::format("{:.0f}", tokens); }

/// "43% of the session is used", in as few letters as possible.
inline std::string RoomText(const Account& account) {
    if (const int64_t until = account.FullUntil(Now())) return "full until " + ClockText(until);
    const AccountLimit* fullest = account.Fullest(Now());
    return fullest ? std::format("{:.0f}% used", fullest->used * 100) : "";
}

/// The text as a quote of Markdown, with room for what the person writes about it.
inline std::string QuoteOf(const std::string& text) {
    std::string quote = "> ";
    for (const char letter : text.substr(0, text.find_last_not_of('\n') + 1)) quote += letter == '\n' ? std::string("\n> ") : std::string(1, letter);
    return quote + "\n\n";
}

/// How the conversation is named by `claude --resume`.
inline void CopyId(App& app, const Conversation& tab) {
    ImGui::SetClipboardText(tab.Session().c_str());
    app.Notify(LogLevel::Info, "Agent", "The id is in the clipboard. In a terminal, claude --resume takes it");
}

inline std::string LastAnswer(const Conversation& tab) {
    const std::vector<ChatEntry>& entries = tab.Lines().Entries();
    const auto last = std::ranges::find_if(entries.rbegin(), entries.rend(), [](const ChatEntry& entry) { return entry.kind == Kind::Text; });
    return last == entries.rend() ? "" : last->text;
}

} // namespace uz::editor
