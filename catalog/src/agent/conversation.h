#pragma once
#include "agent/elsewhere.h"
#include "agent/accounts.h"
#include "agent/claude_link.h"
#include "agent/timeline.h"
#include "agent/transcripts.h"
#include "platform/later.h"
#include <filesystem>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace uz::editor {

class App;

/// A command that begins with "/", of Claude Code, of a skill or of the project.
struct SlashCommand {
    std::string name;
    std::string detail;
    std::string hint;
};

struct ModelChoice {
    /// What Claude Code takes, such as "opus".
    std::string value;
    std::string name;
    std::string detail;
    /// How much it can think, empty when it has only one way.
    std::vector<std::string> efforts;
    bool hasAuto = false;
    /// The model behind `value`, such as "claude-opus-5-6".
    std::string resolved;
};
/// The models in the answer to "initialize".
std::vector<ModelChoice> ModelsFrom(const Json& answer);

/// What all the conversations of the editor share.
struct AgentShared {
    /// The conversations that other programs of this computer have open.
    LiveSessions elsewhere;
    /// Claude Code, empty on a computer without it.
    std::filesystem::path program;
    /// The script with the commands of this window, for every conversation.
    std::filesystem::path server;
    Accounts accounts;
    /// What the conversations say about the last change of the account.
    std::string accountNews;
    /// What the newest process said that it can do.
    std::vector<SlashCommand> commands;
    std::vector<ModelChoice> models;
    /// The conversations that this editor wrote to. Another program can be in the middle of any of the rest.
    std::set<std::string> written;
    /// Something that the file of the editor keeps has changed.
    bool hasChanged = false;
};

/// A message that is being written, or was not sent yet.
struct Draft {
    std::string text;
    std::vector<Attachment> attachments;
    /// What is open in the editor, which goes in front of the message and is not shown as part of it.
    std::string seen;
    bool IsEmpty() const { return attachments.empty() && text.find_first_not_of(" \t\r\n") == std::string::npos; }
};

/// Something that Claude Code asks before it goes on. It waits for as long as the person needs.
struct Question {
    std::string request;
    /// The use of the tool that it is about.
    std::string id;
    std::string tool;
    Json input;
    /// What "do not ask again" would allow, as Claude Code gave it.
    Json rules;
    std::string reason;

    // What the person did with it until now.
    std::string message;
    /// Of a question with options: the ones that are chosen, and the text of "Other", for each part.
    std::vector<std::vector<bool>> chosen;
    std::vector<std::string> others;
    size_t part = 0;
    int marked = 0;
};

/// How much of the memory of the model is used.
struct ContextUse {
    double used = 0;
    double most = 0;
    std::vector<std::pair<std::string, double>> parts;
    double Share() const { return most > 0 ? used / most : 0; }
};

struct ServerState {
    std::string name;
    std::string state;
    std::string problem;
    std::string scope;
};

/// One conversation with Claude Code. It has a process of its own from the first message on, goes on after the editor was
/// closed, and goes on with another account without losing what was said.
class Conversation {
public:
    Conversation(AgentShared& shared, std::filesystem::path folder) : m_shared(shared), m_folder(std::move(folder)) {}

    // ─── What it is ──────────────────────────────────────────────────────
    const std::filesystem::path& Folder() const { return m_folder; }
    const std::string& Session() const { return m_session; }
    const std::string& Title() const { return m_title; }
    void Rename(const std::string& title);
    /// The conversations that went on as this one, with another account or from an earlier message.
    const std::vector<std::string>& Earlier() const { return m_earlier; }
    /// Name of the account that has its file, empty for a new one.
    const std::string& AccountId() const { return m_account; }
    bool IsNew() const { return m_timeline.Entries().empty() && m_session.empty() && m_relayed.empty() && !IsReading(); }
    Json Saved() const;
    void Restore(const Json& saved);
    /// It was cut off in the middle of its work when the program ended: it goes on by itself as soon as its messages are read.
    void GoOnAfterCut() { m_goesOnAfterCut = m_wasCutOff; }

    /// Takes one from the list. Its messages are read on another thread.
    void Open(const PastConversation& past);
    /// Reads what was left out of a long one.
    void ReadAll();
    bool IsReading() const { return m_reading.IsWorking(); }
    bool IsCut() const { return m_isCut; }

    // ─── The work ────────────────────────────────────────────────────────
    void Update(App& app);
    /// Sends a message, or puts it in line while something is being answered.
    void Say(App& app, Draft draft);
    /// A message of a conversation in the window of another project, `from`. The person did not write it: Claude is told so, and on
    /// the screen it is not one of the person. It goes in line as those do. False when Claude Code does not start.
    bool Relay(App& app, const std::string& from, const std::string& text);
    /// Ends the turn. What waited in line goes back to `draft`, and what came from other windows is read after it.
    void Stop();
    /// Sends the request that did not end once more, without repeating what was already done.
    void Continue(App& app) { Repeat(app, ""); }
    /// The account in use is another one now. What is being answered ends first, unless it has to be `now`.
    void FollowAccount(App& app, bool now);
    /// Takes a message out of the line.
    void TakeBack(size_t index);
    /// Ends the process. The next message starts another one.
    void Rest() { CloseProcess(); }

    bool IsWorking() const { return m_isWorking; }
    /// Claude is there, and can speak by itself when something in the background ends.
    bool HasProcess() const { return m_process.IsRunning(); }
    bool IsStopping() const { return m_stopBy > 0; }
    /// Ends its answer before it goes on with the account in use.
    bool WillLeave() const { return m_leaves; }
    /// The limit of the account ended in the middle of a request.
    bool IsBlocked() const { return m_isBlocked; }
    /// The last request ended with a problem and can be sent again.
    bool CanContinue() const { return !m_isWorking && !m_open.empty(); }
    /// The editor ended in the middle of its work, and nothing was sent since then.
    bool WasCutOff() const { return m_wasCutOff; }
    double WorkingSeconds() const;
    /// It changed while the person looked at another one.
    bool hasNews = false;

    // ─── Questions ───────────────────────────────────────────────────────
    std::vector<Question>& Questions() { return m_questions; }
    const std::vector<Question>& Questions() const { return m_questions; }
    /// Yes. `rules` are what is allowed from now on too, null for only this time.
    void Allow(size_t index, const Json& rules, const Json& input);
    /// No. With a message it goes on in another way, and without one it stops and waits.
    void Refuse(size_t index, const std::string& message);

    // ─── What can be changed in the middle ───────────────────────────────
    /// Name of Claude Code, such as "acceptEdits".
    const std::string& Mode() const { return m_mode; }
    void SetMode(const std::string& mode);
    /// Empty is what Claude Code chooses.
    const std::string& Model() const { return m_model; }
    const std::string& ModelInUse() const { return m_modelInUse; }
    void SetModel(const std::string& model);
    const std::string& Effort() const { return m_effort; }
    void SetEffort(const std::string& effort);

    // ─── Going back ──────────────────────────────────────────────────────
    /// Puts the files as they were before this message, and then the conversation too when it `isAll`.
    void RewindFiles(App& app, size_t index, bool isAll);
    /// Forgets this message and what came after it, and gives the message back to be written again.
    Draft RewindTo(size_t index);
    /// Another conversation that has only what came before this message.
    std::unique_ptr<Conversation> ForkAt(size_t index) const;

    // ─── The rest of what Claude Code tells ──────────────────────────────
    Timeline& Lines() { return m_timeline; }
    const Timeline& Lines() const { return m_timeline; }
    struct Queued {
        std::string id;
        Json content;
        Draft draft;
        /// Not in the hands of Claude Code any more, because the account changes.
        bool isHeld = false;
        /// The project of the window that it came from, empty for one of the person. The draft then has all that Claude gets.
        std::string from;
    };
    const std::vector<Queued>& Queue() const { return m_queue; }
    const ContextUse& Context() const { return m_context; }
    const std::string& Suggestion() const { return m_suggestion; }
    /// What it does besides writing, such as "compacting".
    const std::string& Status() const { return m_status; }
    const std::vector<ServerState>& Servers() const { return m_servers; }
    void AskServers(App& app);
    void ChangeServer(const std::string& name, bool isOn);
    void ReconnectServer(const std::string& name);
    void StopTask(const std::string& task);
    /// Asks something beside the conversation. The answer is not part of it.
    void AskAside(App& app, const std::string& text);

    /// What is being written for this one.
    Draft draft;
    /// Gets back what was not sent, over what is written there.
    void GiveBack(Draft given);

private:
    /// Starts the process if there is none. Returns if there is one.
    bool Start(App& app);
    void AskAbilities();
    void Send(App& app, std::vector<Queued> messages);
    void Take(App& app, const Json& message);
    void TakePast(ReadConversation read);
    void BeginTurn();
    /// Claude Code began to read what was in line, up to this message.
    void TakeReplay(const Json& message);
    void TakeLimit(const Json& info);
    void TakeRequest(App& app, const Json& message);
    void TakeResult(const Json& result);
    /// If this process wrote its file, that file is the conversation from now on.
    void KeepFile();
    void Interrupt();
    void EndTurn();
    /// Ends the process, with its file as the conversation of now.
    void CloseProcess();
    /// Shows messages that go out now.
    void Show(const Queued& message);
    /// Sends a message, or keeps it for the next account.
    void Deliver(App& app, Queued message);
    /// Continue, with a word about what changed.
    void Repeat(App& app, const std::string& notice);
    /// Leaves the process of the old account and does what waited for that.
    void Leave(App& app);
    void TryGoOnAfterCut(App& app);
    void SendHeld(App& app);
    void AskMeters();
    void AskTitle(const std::string& text);
    void Changed() { m_shared.hasChanged = true; }

    AgentShared& m_shared;
    std::filesystem::path m_folder;
    ClaudeLink m_process;
    Timeline m_timeline;
    Later<ReadConversation> m_reading;
    bool m_isCut = false;

    /// The conversation as it is on the disk: its name, the account that has it and the file.
    std::string m_session;
    std::string m_account;
    std::filesystem::path m_file;
    std::vector<std::string> m_earlier;
    std::string m_title;
    bool m_isNamed = false;
    /// What the process of now writes, until its file is there.
    std::string m_nextSession;
    /// The account of the process of now.
    std::string m_processAccount;
    bool m_canBypass = false;
    /// The next process goes on only from this message, and from nothing when it is empty.
    std::optional<std::string> m_cut;
    /// The files are back, and the conversation goes to this message in the next frame.
    std::optional<size_t> m_rewinds;

    /// The messages of the turn of now, or of the one that did not end.
    std::vector<Queued> m_open;
    std::vector<Queued> m_queue;
    /// Agents that ended with their process in the middle of the work. The next message tells it to Claude.
    std::vector<std::string> m_lostAgents;
    /// From other windows, for when the messages of before are read or the turn ended: the project and the whole text.
    std::vector<std::pair<std::string, std::string>> m_relayed;
    bool m_wasCutOff = false;
    bool m_goesOnAfterCut = false;
    double m_goesOnBy = 0;
    std::vector<Question> m_questions;
    bool m_isWorking = false;
    bool m_didSomething = false;
    bool m_isInterrupted = false;
    bool m_isBlocked = false;
    bool m_isLimited = false;
    bool m_leaves = false;
    bool m_goesOnThere = false;
    double m_workingSince = 0;
    double m_stopBy = 0;

    std::string m_mode;
    std::string m_model;
    std::string m_modelInUse;
    std::string m_effort;
    std::string m_status;
    std::string m_suggestion;
    ContextUse m_context;
    std::vector<ServerState> m_servers;
};

/// The way in which the permissions work, for people.
struct AgentMode {
    /// Name of Claude Code.
    const char* id;
    const char* title;
    const char* detail;
};
const std::vector<AgentMode>& AgentModes();

} // namespace uz::editor
