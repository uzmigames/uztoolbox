#pragma once
#include "agent/accounts_page.h"
#include "agent/composer.h"
#include "agent/draw_entries.h"
#include "agent/history_list.h"
#include "agent/pictures.h"
#include "agent/question_box.h"
#include "agent/text_page.h"
#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <string>

namespace uz::editor {

class App;
class Assistant;
class Conversation;

/// The panel of the assistant. It is the same at the side of the window and in the middle, as a document.
class AssistantView {
public:
    void Draw(App& app, Assistant& assistant);
    /// The conversation is about to be closed.
    void Forget(const Conversation& tab) { m_places.erase(&tab); }
    /// Files that were dropped on the panel go with the message.
    void Attach(App& app, Assistant& assistant, const std::vector<std::filesystem::path>& files) { m_composer.Attach(app, assistant, files); }
    /// If this point of the screen is over the panel, as it was last drawn.
    bool IsOver(ImVec2 point) const { return m_seen + 1 >= ImGui::GetFrameCount() && point.x >= m_from.x && point.y >= m_from.y && point.x < m_to.x && point.y < m_to.y; }
    /// Puts "@" in the message, or what is selected in the editor.
    void Mention(Assistant& assistant) { m_composer.OpenList(assistant, "@"); }
    std::string State() const;

private:
    enum class Page { Chat, Accounts, Servers, Context, Rewind, Agent };
    /// What the screen remembers of each conversation.
    struct Place {
        TextPage page;
        /// Goes down with the answer, until the person scrolls up to read.
        bool isAtEnd = true;
        /// Entry to scroll to in the next frame.
        std::optional<size_t> goal;
        /// The one that the keys went to last.
        size_t prompt = 0;
        bool showsTodos = false;
        /// What is quoted goes to a question beside the conversation, and not to the next message.
        bool asksAside = false;
    };

    void DrawHeader(App& app, Assistant& assistant);
    void DrawTabs(App& app, Assistant& assistant, float width);
    void DrawMenu(App& app, Assistant& assistant);
    /// What the right button offers on a tab. True when it has to close.
    bool DrawTabMenu(App& app, Assistant& assistant, size_t index);
    void DrawRename(Assistant& assistant);
    void DrawAccountRow(App& app, Assistant& assistant);
    void DrawAccountMenu(App& app, Assistant& assistant);

    void DrawChat(App& app, Assistant& assistant);
    void DrawMessages(App& app, Assistant& assistant, Place& place, float height);
    /// The message whose answer is being read, over the top of it when it is out of sight.
    void DrawPinned(Place& place, const std::vector<ChatEntry>& entries, float left, float width, float top);
    void DrawWelcome(Assistant& assistant, float width);
    void DrawWorking(const Conversation& tab, float left);
    void DrawJump(Place& place, ImVec2 from, ImVec2 to);
    /// The part under the messages: what has to be decided first, and then the box to write.
    void DrawBottom(App& app, Assistant& assistant, Place& place);
    void DrawLimitCard(App& app, Assistant& assistant);
    void DrawLoginCard(Assistant& assistant);
    void DrawTrustCard(Assistant& assistant);
    void DrawAgainCard(App& app, Conversation& tab);
    void DrawTodos(const Conversation& tab, Place& place, float width);
    /// The agents that work now: what each one does, for how long, and a button to stop it.
    void DrawAgents(App& app, Conversation& tab, float width);
    void DrawAgentRow(App& app, Conversation& tab, const RunningAgent& agent, float width);

    void DrawPageTitle(const char* title);
    void DrawServers(App& app, Assistant& assistant);
    void DrawContext(App& app, Assistant& assistant);
    void DrawRewind(App& app, Assistant& assistant);
    /// The conversation of one agent, while it works and after.
    void DrawAgent(App& app, Assistant& assistant);

    void Do(App& app, Assistant& assistant, const Composer::Asked& asked);
    void Do(App& app, Assistant& assistant, const EntryAction& action);
    void HandleKeys(App& app, Assistant& assistant, Place& place);
    void KeepKeys();
    void OpenPage(App& app, Assistant& assistant, Page page);

    std::map<const Conversation*, Place> m_places;
    Composer m_composer;
    QuestionBox m_question;
    AccountsPage m_accounts;
    HistoryList m_history;
    PictureShelf m_pictures;
    Page m_page = Page::Chat;
    /// The use of the tool that started the agent whose conversation is open.
    std::string m_agent;
    /// What is in it, for the checks of the editor.
    std::string m_agentLines;
    Place m_agentPlace;
    bool m_wasChat = true;
    double m_askOthersAt = 0;
    /// Height of what is under the messages, as it was in the frame before.
    float m_bottom = 120;
    bool m_opensRename = false;
    std::string m_name;
    size_t m_tabShown = 0;
    ImVec2 m_from;
    ImVec2 m_to;
    int m_seen = -10;
};

/// All of a conversation in Markdown.
std::string ConversationText(const Conversation& tab);

} // namespace uz::editor
