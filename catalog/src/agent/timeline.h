#pragma once
#include "agent/diff.h"
#include "agent/markdown.h"
#include "platform/json_text.h"
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace uz::editor {

struct ChatEntry;

/// Something that goes with a message besides its text.
struct Attachment {
    enum class Kind {
        /// A file or folder, by its path. Claude Code reads it.
        File,
        /// A picture that is sent whole.
        Picture,
        /// Text that is sent with the message, such as a selection.
        Text,
    };
    Kind kind = Kind::File;
    std::string name;
    /// The path of a file, or the text.
    std::string text;
    /// Of a picture, in base64.
    std::string data;
    std::string media;
};

/// One step of the list that the agent makes for itself.
struct TodoStep {
    enum class State { Waiting, Working, Done };
    std::string id;
    std::string text;
    State state = State::Waiting;
};

/// A tool that was used, from the first letter of its input to its answer.
struct ToolUse {
    enum class State { Writing, Working, Asking, Done, Failed, Refused };
    std::string id;
    std::string name;
    Json input = Json::object();
    /// The input while it arrives.
    std::string arriving;
    State state = State::Writing;
    std::string output;
    /// Pictures of the answer, in base64.
    std::vector<std::string> pictures;
    /// What Claude Code tells about the answer besides its text, such as the lines that changed.
    Json details;
    /// What a subagent said and did.
    std::vector<ChatEntry> steps;
    /// What a long task does now.
    std::string progress;
    /// Of a task that goes on by itself, to stop it.
    std::string task;
    int64_t started = 0;
};

/// An agent that Claude started and that works now, in front of the answer or behind it.
struct RunningAgent {
    /// To stop it.
    std::string task;
    /// The use of the tool that started it, which has what it says and does.
    std::string tool;
    std::string name;
    /// Such as "Explore".
    std::string kind;
    /// As Claude Code tells it.
    std::string doing;
    int64_t started = 0;
    /// It goes on after the answer ends.
    bool isBackground = false;
    bool isStopping = false;
};

/// The use of a tool in one line, as the extension of VS Code tells it.
struct ToolLook {
    /// "Read", "Bash", or the server of a tool that is not of Claude Code.
    std::string name;
    /// The file, the command in words, or what was searched.
    std::string what;
    /// Paler, such as the folder of the file.
    std::string note;
    /// File that a click on it opens, with ":12" for a line. Empty for none.
    std::string link;
    /// If there is nothing to see until the person asks.
    bool isClosed = true;
};

/// One line of a conversation, as it is shown.
struct ChatEntry {
    enum class Kind {
        /// What the person wrote.
        Person,
        Text,
        Thinking,
        Tool,
        /// The answer of a command such as /context, in Markdown.
        Local,
        /// Something that happened to the conversation, such as another account.
        Notice,
        Problem,
        /// A message of a conversation in another window, which the person did not write.
        Relayed,
    };
    Kind kind = Kind::Text;
    std::string text;
    /// The project that a relayed message came from.
    std::string from;
    /// Of the message in the file of the conversation.
    std::string id;
    /// The last message before this one, where the conversation can be cut. Only for what the person wrote.
    std::string before;
    /// Seconds since 1970.
    int64_t time = 0;
    /// How long the thinking took.
    double seconds = 0;
    std::vector<Attachment> attachments;
    ToolUse tool;
    /// Still being written.
    bool isLive = false;
    /// Opened or closed by the person, over what it would be by itself.
    enum class Fold { Own, Open, Closed };
    Fold fold = Fold::Own;
    /// Changes with what is shown.
    int revision = 0;

    /// What the screen made of it, for as long as nothing changes.
    struct Drawn {
        int revision = -1;
        std::vector<MarkBlock> blocks;
        Json input;
        ToolLook look;
        std::vector<DiffLine> diff;
        /// What a tool was asked and what it answered, in lines.
        std::vector<std::string> code;
        std::vector<std::string> output;
        /// Of the whole entry in a panel of this width, 0 before it was measured.
        float width = 0;
        float height = 0;
        int measured = -1;
    };
    Drawn drawn;
};

/// The messages of a conversation turned into what is shown. It takes them live, from Claude Code, and from the file of an
/// older one: both have the same shape.
class Timeline {
public:
    /// What a message meant for the turn.
    struct News {
        /// Something was answered or done, so the request cannot simply be sent again.
        bool didSomething = false;
        bool changedFiles = false;
    };

    std::vector<ChatEntry>& Entries() { return m_entries; }
    const std::vector<ChatEntry>& Entries() const { return m_entries; }
    const std::vector<TodoStep>& Todos() const { return m_todos; }
    std::vector<RunningAgent>& Agents() { return m_agents; }
    const std::vector<RunningAgent>& Agents() const { return m_agents; }
    /// The last message that belongs to the conversation, to cut it there.
    const std::string& Last() const { return m_last; }
    void SetLast(std::string id) { m_last = std::move(id); }

    ChatEntry& Add(ChatEntry::Kind kind, std::string text);
    /// Takes a message of the stream or a line of the file.
    News Take(const Json& message, bool isPast);
    /// The use of a tool, also inside of a subagent. Null when nobody told of it.
    ChatEntry* FindTool(const std::string& id);
    /// The same, made now when the question about it comes before it.
    ChatEntry& ToolOf(const std::string& id, const std::string& name, const Json& input);
    /// Ends what was still open, when nobody will finish it. The agents behind the answer go on.
    void EndTurn();
    /// The same for a process that ended, and everything ends with it. Returns the names of the agents that were working.
    std::vector<std::string> EndProcess();
    /// Takes away this entry and what comes after it.
    void CutFrom(size_t index);
    void Clear();

private:
    std::vector<ChatEntry>& PlaceOf(const Json& message);
    void TakePiece(const Json& event);
    void TakeAssistant(const Json& message, std::vector<ChatEntry>& place, News& news);
    void TakeUser(const Json& message, bool isInner, News& news);
    void TakeResult(const Json& part, const Json& message, News& news);
    void TakePerson(const Json& message, const Json& content);
    void TakeSystem(const Json& message, bool isPast);
    void TakeTask(const Json& message, const std::string& subtype);
    void TakeAgent(const Json& message, const std::string& subtype, bool isOver);
    void FollowTodos(const ToolUse& tool);

    std::vector<ChatEntry> m_entries;
    std::vector<TodoStep> m_todos;
    std::vector<RunningAgent> m_agents;
    /// The use of the tool that began each agent. One that is called again goes on in the same place.
    std::map<std::string, std::string> m_begun;
    std::string m_last;
    /// Place in m_entries of each block of the message that is being written.
    std::vector<std::pair<int, size_t>> m_live;
};

/// The text of the answer of a tool, which is one string or a list of parts.
std::string AnswerText(const Json& content);
/// The line between brackets in front of a message, that says what is open in the editor.
inline constexpr const char* kSeenStart = "[In the catalogue: ";
/// How a message from the window of another project begins, here and in NextEditor. It ends with the message in <agent-message from="...">,
/// which names the project.
inline constexpr const char* kFromWindow = "Another Claude session sent this, from the window of the project ";
/// The message in there, as that session wrote it. All of the text when it is not there.
std::string RelayedText(const std::string& text);
/// What the editor says for the person when a request goes on in another process. A notice stands for it on the screen.
inline constexpr const char* kGoOn =
    "Continue from where you left off. The conversation was moved to another process in the middle of your answer, so the last tool may or may not have run: "
    "look at the state before you repeat a change.";

} // namespace uz::editor
