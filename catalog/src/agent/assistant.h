#pragma once
#include "agent/account_change.h"
#include "agent/conversation.h"
#include "platform/later.h"
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace uz::editor {

class App;
class AssistantView;

/// Where the assistant finds what it needs. A check gives its own places and never sees those of the person.
struct AssistantPlaces {
    /// Claude Code, or what stands for it. Empty looks for the one of this computer.
    std::filesystem::path program;
    /// There is none, whatever this computer has.
    bool hasNone = false;
    /// Folder with the accounts. Empty is none.
    std::filesystem::path home;
    /// It is the real one of the person.
    bool isOwnHome = false;
    /// Folder of what the editor remembers. Empty remembers nothing.
    std::filesystem::path store;
    /// The script that gives every conversation the commands of this window. Empty gives none.
    std::filesystem::path server;
};

/// The assistant of a project: the accounts, the conversations that are open and the ones of before. The language model is
/// the Claude Code of the person. Nothing here draws.
class Assistant {
public:
    Assistant();
    ~Assistant();
    void Open(const App& app, const AssistantPlaces& places);
    void Update(App& app);
    void Draw(App& app);
    /// Members of a JSON object for the checks.
    std::string State() const;

    // ─── Where it is seen ────────────────────────────────────────────────
    /// Shows the panel or hides it. The work goes on without it.
    void Toggle(App& app);
    /// Shows it with the keyboard in the box of the message.
    void Focus(App& app);
    /// Writes a text into the box of the message, which the person sends.
    void Propose(App& app, const std::string& text);
    /// It is on the screen, and not closed or behind another tab.
    bool IsSeen() const;
    /// Files dropped on the panel go with the message. False when they were dropped somewhere else.
    bool TakeDropped(App& app, const std::vector<std::filesystem::path>& files);

    bool HasProgram() const { return !shared.program.empty(); }
    /// Looks for Claude Code again, after the person installed it.
    void FindProgram();

    // ─── Conversations ───────────────────────────────────────────────────
    const std::vector<std::unique_ptr<Conversation>>& Tabs() const { return m_tabs; }
    size_t ActiveIndex() const { return m_active; }
    Conversation& Active() { return *m_tabs[m_active]; }
    const Conversation& Active() const { return *m_tabs[m_active]; }
    void Show(size_t index);
    /// Folder where a new conversation works, from the settings.
    std::filesystem::path NewFolder() const;
    /// The folders whose conversations are in the list.
    std::vector<std::filesystem::path> Folders() const;
    Conversation& New() { return New(NewFolder()); }
    Conversation& New(const std::filesystem::path& folder);
    /// Closes a tab. Its conversation stays in the list.
    void Close(size_t index);
    bool CanReopen() const { return !m_closed.empty(); }
    void Reopen();
    /// False when another program of this computer has it open at this moment: two would write the same file.
    bool Open(const PastConversation& past, const std::filesystem::path& folder);
    bool IsOpenElsewhere(const std::string& session) const;
    void Fork(size_t entry);

    // ─── The ones of before ──────────────────────────────────────────────
    struct Past {
        PastConversation conversation;
        std::filesystem::path folder;
        bool isArchived = false;
    };
    const std::vector<Past>& History() const { return m_history; }
    bool IsLooking() const { return m_looking.IsWorking(); }
    void LookAtHistory();
    /// Out of the list, or back in it. The file of Claude Code stays where it is.
    void Archive(const std::string& session, bool isArchived);
    void Rename(const std::string& session, const std::string& title);

    // ─── What the person asks ────────────────────────────────────────────
    /// Sends what is written, with what is open in the editor.
    void Send(App& app);
    /// The words that tell Claude what is open, and nothing when the person does not want that.
    std::string Seen(App& app) const;
    /// The project has settings of Claude Code that run programs, and the person did not say yet that it may.
    bool MustAskTrust(const Conversation& conversation) const;
    void Trust(const std::filesystem::path& folder);

    // ─── Accounts ────────────────────────────────────────────────────────
    /// Changes the account of all the conversations. What is being answered ends first, unless it has to be `now`. `why` is
    /// for a change that the person did not make at this moment, and is what the conversations say about it.
    void UseAccount(App& app, const Account& account, bool now, const std::string& why = {});
    /// Another account is being looked for, because the one in use reached its limit.
    bool IsLookingForAccount() const { return m_change.IsLooking(); }

    AgentShared shared;
    /// The panel was asked to put the keyboard in the field of the message.
    bool wantsFocus = false;
    /// A message was sent, so the screen goes to it wherever the person was reading.
    bool showsEnd = false;

private:
    /// What the editor remembers of a conversation, besides the file of Claude Code.
    struct Note {
        std::string name;
        bool isArchived = false;
        /// It went on under another name, so only the last one of them is in the list.
        bool isReplaced = false;
    };
    struct Watched {
        bool wasWorking = false;
        bool wasAsking = false;
    };
    Note& NoteOf(const std::string& session);
    void Save();
    void ReadStore(const App& app);
    /// From something with a list "models", as Claude Code gives it.
    void TakeModels(const Json& answer);
    void FollowNews(App& app);
    AccountFolders AllFolders() const;

    std::unique_ptr<AssistantView> m_view;
    AssistantPlaces m_places;
    std::filesystem::path m_project;
    std::vector<std::unique_ptr<Conversation>> m_tabs;
    size_t m_active = 0;
    int m_drawnFrame = -2;
    bool m_hasAsked = false;
    bool m_hasAskedModels = false;
    std::vector<Json> m_closed;
    std::vector<Past> m_history;
    Later<std::vector<Past>> m_looking;

    // What the file of the editor keeps.
    Json m_store = Json::object();
    std::set<std::string> m_trusted;
    /// The accounts as they were last read or written.
    Json m_accounts;
    /// As Claude Code gave them, for the next start.
    Json m_models;
    std::map<std::string, Note> m_notes;
    /// Those that changed since the file was written.
    std::set<std::string> m_noted;
    std::map<const Conversation*, Watched> m_watched;
    double m_nextSave = 0;
    AccountChange m_change;
    bool m_isOpen = false;
};

} // namespace uz::editor
