#pragma once
#include "platform/json_text.h"
#include "platform/process.h"
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace uz::editor {

/// Value of a field when it is text, and empty for anything else.
std::string TextOf(const Json& json, const char* name);
/// True only for a field that is there and is true.
bool FlagOf(const Json& json, const char* name);
/// The field, or null when there is none.
const Json& PartOf(const Json& json, const char* name);
double NumberOf(const Json& json, const char* name, double standard = 0);
/// JSON in one line, also when a text of it is not valid UTF-8.
std::string OneLine(const Json& json);

/// How Claude Code starts.
struct ClaudeStart {
    /// The program, or a script in Python that speaks as it does, for the checks.
    std::filesystem::path program;
    /// Folder of the account. Empty is the one that Claude Code uses by itself.
    std::filesystem::path account;
    /// Where it works, and the other folders that it can reach.
    std::filesystem::path folder;
    std::vector<std::filesystem::path> moreFolders;
    /// The MCP server of the catalogue, a script in Python. Empty while there is none.
    std::filesystem::path server;
    /// A process that only answers questions about the account.
    bool asksOnly = false;
    std::string model;
    std::string effort;
    std::string mode;
    /// The person allowed the mode that never asks.
    bool canBypass = false;
    bool suggests = false;
    /// Conversation of this process, a new one.
    std::string session;
    /// File of a conversation that it goes on with. Its history is copied to `session` and the file stays as it is.
    std::filesystem::path from;
    /// Goes on with `session` itself, which this account has.
    bool goesOn = false;
    /// Last message of the history that counts, empty for all of it.
    std::string until;
};

/// Claude Code of the person, in a process of its own that ends with the editor. It speaks by lines of JSON, as the public
/// SDK of its agents. The editor starts the program as it is and never sees a login.
class ClaudeLink {
public:
    /// What came back, and why it did not work, which is empty when it did.
    using Reply = std::function<void(const Json& answer, const std::string& problem)>;

    /// The newest of the programs on this computer, empty when there is none. An older one does not know the last models.
    static std::filesystem::path Find();
    /// Where Claude Code can be for a person with this folder: from its installer, and inside of its extension.
    static std::vector<std::filesystem::path> Installed(const std::filesystem::path& home);
    static std::filesystem::path Newest(const std::vector<std::filesystem::path>& programs);
    /// Returns why it did not start, empty when it did.
    std::string Start(const ClaudeStart& start);
    bool IsRunning() const { return m_process.IsRunning(); }
    /// It told what it can do, so it reads what it gets.
    bool IsReady() const { return m_isReady; }
    /// Ends it in the middle of what it does. The conversation stays in its file.
    void End();
    unsigned long ExitCode() const { return m_process.ExitCode(); }
    /// What it said outside of JSON, for when it ends with a problem.
    const std::string& LastWords() const { return m_lastWords; }

    /// What is sent before it is ready waits, so that a picture never fills the pipe of a program that does not read yet.
    void Send(const Json& message);
    /// Asks for something of the program, such as another model.
    void Ask(Json request, Reply reply = {});
    /// Answers what the program asked.
    void Answer(const std::string& request, const Json& answer);
    /// What it said since the last time, without the answers to Ask, which go to their Reply.
    std::vector<Json> Read();

private:
    void TakeAnswer(const Json& response);

    ChildProcess m_process;
    std::map<std::string, Reply> m_replies;
    std::vector<std::string> m_waiting;
    std::string m_lastWords;
    int m_requests = 0;
    bool m_isReady = false;
};

/// Runs `claude auth login` or `claude auth logout` in a terminal of its own, where the person types what it asks.
bool OpenLogin(ChildProcess& process, const std::filesystem::path& program, const std::filesystem::path& account, bool isLogin);
/// Asks who is logged in with a folder. It answers with one JSON and ends.
bool AskStatus(ChildProcess& process, const std::filesystem::path& program, const std::filesystem::path& account);
/// A new name for a conversation or a message.
std::string NewUuid();

} // namespace uz::editor
