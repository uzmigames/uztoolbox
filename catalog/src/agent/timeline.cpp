#include "agent/timeline.h"
#include "agent/accounts.h"
#include "agent/claude_link.h"
#include <algorithm>
#include <format>

namespace uz::editor {
namespace {

using Kind = ChatEntry::Kind;
using State = ToolUse::State;

/// What the programs around Claude Code put in a message of the person, for the model and not for people.
constexpr std::string_view kHidden[] = {"[Open in the editor: ", "<system-reminder>", "<ide_", "<local-command-caveat>", "<task-notification>", "<user-prompt-submit-hook>", "Caveat: The messages below"};
constexpr std::string_view kInterrupted = "[Request interrupted by user";

/// What is between <name> and </name>, empty when it is not there.
std::string Between(const std::string& text, const std::string& name) {
    const std::string open = "<" + name + ">", close = "</" + name + ">";
    const size_t from = text.find(open), to = text.find(close);
    return from == std::string::npos || to == std::string::npos || to < from ? "" : text.substr(from + open.size(), to - from - open.size());
}

/// The project in <agent-message from="...">.
std::string SenderOf(const std::string& text) {
    constexpr std::string_view kSender = "<agent-message from=\"";
    const size_t at = text.find(kSender), from = at + kSender.size(), end = at == std::string::npos ? at : text.find("\">", from);
    return end == std::string::npos ? "Another window" : text.substr(from, end - from);
}

/// Without the codes that colour the text of a terminal.
std::string WithoutColors(const std::string& text) {
    std::string plain;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '\x1b') {
            plain += text[i];
            continue;
        }
        if (i + 1 < text.size() && text[i + 1] == '[')
            for (i += 2; i < text.size() && !(text[i] >= '@' && text[i] <= '~');) ++i;
    }
    return plain;
}

std::vector<std::string> PicturesIn(const Json& content) {
    std::vector<std::string> pictures;
    if (content.is_array())
        for (const Json& part : content)
            if (TextOf(part, "type") == "image")
                if (std::string data = TextOf(PartOf(part, "source"), "data"); !data.empty()) pictures.push_back(std::move(data));
    return pictures;
}

TodoStep::State StateNamed(const std::string& name) {
    return name == "completed" ? TodoStep::State::Done : name == "in_progress" ? TodoStep::State::Working : TodoStep::State::Waiting;
}

ChatEntry* FindIn(std::vector<ChatEntry>& entries, const std::string& id) {
    for (auto entry = entries.rbegin(); entry != entries.rend(); ++entry) {
        if (entry->kind != Kind::Tool) continue;
        if (entry->tool.id == id) return &*entry;
        if (ChatEntry* inner = FindIn(entry->tool.steps, id)) return inner;
    }
    return nullptr;
}

/// What the agents that still work do is left alone.
void Finish(std::vector<ChatEntry>& entries, const std::vector<RunningAgent>& agents) {
    for (ChatEntry& entry : entries) {
        if (entry.isLive) entry.isLive = false, ++entry.revision;
        if (entry.kind != Kind::Tool || std::ranges::contains(agents, entry.tool.id, &RunningAgent::tool)) continue;
        Finish(entry.tool.steps, agents);
        const State state = entry.tool.state;
        if (state == State::Writing || state == State::Working || state == State::Asking) entry.tool.state = State::Refused, ++entry.revision;
    }
}

void ForgetTasks(std::vector<ChatEntry>& entries) {
    for (ChatEntry& entry : entries) {
        if (!entry.tool.task.empty()) entry.tool.task.clear(), ++entry.revision;
        ForgetTasks(entry.tool.steps);
    }
}

bool IsAgentTool(const std::string& name) { return name == "Agent" || name == "Task"; }

/// What an agent was told is part of its conversation. It is told by more than one message.
void AddOrder(ToolUse& tool, const std::string& order) {
    const auto isIt = [&](const ChatEntry& entry) { return entry.kind == Kind::Person && entry.text == order; };
    if (order.empty() || std::ranges::any_of(tool.steps, isIt)) return;
    ChatEntry& entry = tool.steps.emplace_back();
    entry.kind = Kind::Person, entry.text = order, entry.time = Now();
}

} // namespace

std::string AnswerText(const Json& content) {
    if (content.is_string()) return WithoutColors(content.get<std::string>());
    std::string text;
    if (content.is_array())
        for (const Json& part : content)
            if (const std::string piece = TextOf(part, "text"); !piece.empty()) text += (text.empty() ? "" : "\n") + piece;
    return WithoutColors(text);
}

ChatEntry& Timeline::Add(Kind kind, std::string text) {
    ChatEntry& entry = m_entries.emplace_back();
    entry.kind = kind;
    entry.text = std::move(text);
    entry.time = Now();
    entry.before = m_last;
    return entry;
}

ChatEntry* Timeline::FindTool(const std::string& id) { return id.empty() ? nullptr : FindIn(m_entries, id); }

ChatEntry& Timeline::ToolOf(const std::string& id, const std::string& name, const Json& input) {
    ChatEntry* found = FindTool(id);
    ChatEntry& entry = found ? *found : Add(Kind::Tool, "");
    entry.tool.id = id, entry.tool.name = name;
    if (input.is_object()) entry.tool.input = input;
    ++entry.revision;
    return entry;
}

std::vector<ChatEntry>& Timeline::PlaceOf(const Json& message) {
    ChatEntry* tool = FindTool(TextOf(message, "parent_tool_use_id"));
    return tool ? tool->tool.steps : m_entries;
}

// ─── The answer while it is written ─────────────────────────────────────────

void Timeline::TakePiece(const Json& event) {
    const std::string type = TextOf(event, "type");
    const int index = static_cast<int>(NumberOf(event, "index"));
    if (type == "message_start") return m_live.clear();
    if (type == "content_block_start") {
        const Json& block = PartOf(event, "content_block");
        const std::string kind = TextOf(block, "type");
        if (kind != "text" && kind != "thinking" && kind != "tool_use") return;
        ChatEntry& entry = Add(kind == "text" ? Kind::Text : kind == "thinking" ? Kind::Thinking : Kind::Tool, "");
        entry.isLive = true;
        entry.tool.id = TextOf(block, "id"), entry.tool.name = TextOf(block, "name");
        entry.tool.started = Now();
        m_live.emplace_back(index, m_entries.size() - 1);
        return;
    }
    const auto live = std::ranges::find(m_live, index, &std::pair<int, size_t>::first);
    if (type != "content_block_delta" || live == m_live.end() || live->second >= m_entries.size()) return;
    ChatEntry& entry = m_entries[live->second];
    const Json& delta = PartOf(event, "delta");
    entry.text += TextOf(delta, "text") + TextOf(delta, "thinking");
    entry.tool.arriving += TextOf(delta, "partial_json");
    entry.seconds = static_cast<double>(Now() - entry.time);
    ++entry.revision;
}

void Timeline::TakeAssistant(const Json& message, std::vector<ChatEntry>& place, News& news) {
    const bool isTop = &place == &m_entries;
    const bool isProblem = PartOf(message, "error").is_string() || FlagOf(message, "isApiErrorMessage");
    // The entry of this kind that is still being written, or a new one.
    const auto entryOf = [&](Kind kind) -> ChatEntry& {
        if (isTop)
            for (const auto& live : m_live)
                if (live.second < m_entries.size() && m_entries[live.second].isLive && m_entries[live.second].kind == kind) return m_entries[live.second];
        if (isTop) return Add(kind, "");
        ChatEntry& entry = place.emplace_back();
        entry.kind = kind, entry.time = Now();
        return entry;
    };
    for (const Json& part : PartOf(PartOf(message, "message"), "content")) {
        const std::string type = TextOf(part, "type"), text = TextOf(part, "text");
        if (type == "text" && !text.empty() && text != "No response requested." && text != "(no content)") {
            ChatEntry& entry = entryOf(isProblem ? Kind::Problem : Kind::Text);
            entry.text = text, entry.isLive = false, entry.id = TextOf(message, "uuid"), ++entry.revision;
            news.didSomething |= isTop && !isProblem;
        } else if (type == "thinking") {
            ChatEntry& entry = entryOf(Kind::Thinking);
            if (const std::string thought = TextOf(part, "thinking"); !thought.empty()) entry.text = thought;
            entry.isLive = false, ++entry.revision;
        } else if (type == "tool_use" || type == "server_tool_use") {
            const std::string id = TextOf(part, "id");
            ChatEntry* found = FindTool(id);
            ChatEntry& entry = found ? *found : entryOf(Kind::Tool);
            entry.isLive = false, entry.id = TextOf(message, "uuid"), ++entry.revision;
            entry.tool.id = id, entry.tool.name = TextOf(part, "name");
            entry.tool.input = PartOf(part, "input").is_object() ? PartOf(part, "input") : Json::object();
            entry.tool.arriving.clear();
            if (entry.tool.state == State::Writing) entry.tool.state = State::Working;
            if (!entry.tool.started) entry.tool.started = Now();
            news.didSomething = true;
        }
    }
}

// ─── What comes back ────────────────────────────────────────────────────────

void Timeline::TakeResult(const Json& part, const Json& message, News& news) {
    ChatEntry* entry = FindTool(TextOf(part, "tool_use_id"));
    if (!entry) return;
    ToolUse& tool = entry->tool;
    const Json& content = PartOf(part, "content");
    tool.output = AnswerText(content);
    tool.pictures = PicturesIn(content);
    const Json& details = PartOf(message, "tool_use_result");
    tool.details = details.is_null() ? PartOf(message, "toolUseResult") : details;
    if (tool.state != State::Refused) tool.state = FlagOf(part, "is_error") ? State::Failed : State::Done;
    if (tool.state == State::Failed && (tool.output.starts_with("The user doesn't want") || tool.output.starts_with("The tool use was rejected"))) tool.state = State::Refused;
    ++entry->revision;
    news.didSomething = true;
    news.changedFiles |= tool.state == State::Done && (tool.name == "Edit" || tool.name == "Write" || tool.name == "NotebookEdit" || tool.name == "Bash");
    if (tool.state == State::Done) FollowTodos(tool);
}

void Timeline::FollowTodos(const ToolUse& tool) {
    if (tool.name == "TodoWrite") {
        m_todos.clear();
        for (const Json& each : PartOf(tool.input, "todos")) m_todos.push_back({"", TextOf(each, "content"), StateNamed(TextOf(each, "status"))});
    } else if (tool.name == "TaskCreate") {
        std::string id = TextOf(PartOf(tool.details, "task"), "id");
        if (const size_t mark = tool.output.find('#'); id.empty() && mark != std::string::npos) id = tool.output.substr(mark + 1, tool.output.find_first_not_of("0123456789", mark + 1) - mark - 1);
        // What is done stays only until the next list begins.
        if (std::ranges::all_of(m_todos, [](const TodoStep& step) { return step.state == TodoStep::State::Done; })) m_todos.clear();
        m_todos.push_back({id, TextOf(tool.input, "subject"), TodoStep::State::Waiting});
    } else if (tool.name == "TaskUpdate") {
        const auto step = std::ranges::find(m_todos, TextOf(tool.input, "taskId"), &TodoStep::id);
        if (step == m_todos.end()) return;
        const std::string status = TextOf(tool.input, "status"), subject = TextOf(tool.input, "subject");
        if (!subject.empty()) step->text = subject;
        if (status == "deleted") m_todos.erase(step);
        else if (!status.empty()) step->state = StateNamed(status);
    }
}

namespace {

/// The parts of a message of the person that people wrote or chose.
struct Written {
    std::string text;
    std::vector<Attachment> attachments;

    void Take(const std::string& piece) {
        if (piece.starts_with(kSeenStart) || piece == kGoOn || std::ranges::any_of(kHidden, [&](std::string_view start) { return piece.starts_with(start); })) return;
        if (!piece.starts_with("<editor_context ")) return void(text += (text.empty() ? "" : "\n") + piece);
        const size_t name = piece.find("name=\""), end = piece.find("\">");
        if (name == std::string::npos || end == std::string::npos) return;
        const std::string inside = piece.substr(end + 2);
        attachments.push_back({Attachment::Kind::Text, piece.substr(name + 6, end - name - 6), inside.substr(0, inside.rfind("</editor_context>")), "", ""});
    }
};

Written ReadWritten(const Json& content) {
    Written written;
    if (content.is_string()) written.Take(content.get<std::string>());
    if (content.is_array())
        for (const Json& part : content)
            if (TextOf(part, "type") == "text") written.Take(TextOf(part, "text"));
    for (std::string& data : PicturesIn(content)) written.attachments.push_back({Attachment::Kind::Picture, "Picture", "", std::move(data), "image/png"});
    return written;
}

} // namespace

std::string RelayedText(const std::string& text) {
    const size_t at = text.find("<agent-message from=\""), from = at == std::string::npos ? at : text.find("\">\n", at), end = text.rfind("\n</agent-message>");
    return from == std::string::npos || end == std::string::npos || end < from + 3 ? text : text.substr(from + 3, end - from - 3);
}

void Timeline::TakePerson(const Json& message, const Json& whole) {
    const std::string id = TextOf(message, "uuid");
    const auto isShown = [&](const ChatEntry& entry) { return (entry.kind == Kind::Person || entry.kind == Kind::Relayed) && entry.id == id; };
    if ((!id.empty() && std::ranges::any_of(m_entries, isShown)) || FlagOf(message, "isMeta") || FlagOf(message, "isCompactSummary")) return;
    // Claude Code writes the messages that waited as one, so what came from another window can be in one with what the person wrote.
    Json content = Json::array();
    for (const Json& part : whole.is_string() ? Json::array({{{"type", "text"}, {"text", whole}}}) : whole) {
        const std::string text = TextOf(part, "text");
        if (!text.starts_with(kFromWindow)) {
            content.push_back(part);
            continue;
        }
        ChatEntry& entry = Add(Kind::Relayed, text);
        entry.id = id, entry.from = SenderOf(text);
    }
    Written written = ReadWritten(content);
    std::string& text = written.text;
    if (text.empty() && written.attachments.empty()) return;
    if (text.starts_with(kInterrupted)) return void(Add(Kind::Notice, "Interrupted"));
    if (const std::string said = Between(text, "local-command-stdout") + Between(text, "local-command-stderr"); !said.empty()) return void(Add(Kind::Local, WithoutColors(said)));
    if (text.contains("<local-command-stdout>")) return;
    if (const std::string command = Between(text, "command-name"); !command.empty()) {
        const std::string rest = Between(text, "command-args");
        text = rest.empty() ? command : command + " " + rest;
    }
    ChatEntry& entry = Add(Kind::Person, std::move(text));
    entry.id = id;
    entry.attachments = std::move(written.attachments);
}

void Timeline::TakeUser(const Json& message, bool isInner, News& news) {
    const Json& content = PartOf(PartOf(message, "message"), "content");
    bool isAnswer = false;
    if (content.is_array())
        for (const Json& part : content)
            if (TextOf(part, "type") == "tool_result") TakeResult(part, message, news), isAnswer = true;
    if (isAnswer) return;
    if (!isInner) return TakePerson(message, content);
    if (ChatEntry* agent = FindTool(TextOf(message, "parent_tool_use_id"))) AddOrder(agent->tool, ReadWritten(content).text);
}

void Timeline::TakeAgent(const Json& message, const std::string& subtype, bool isOver) {
    const std::string task = TextOf(message, "task_id"), type = TextOf(message, "task_type"), told = TextOf(message, "description");
    if (isOver) return void(std::erase_if(m_agents, [&](const RunningAgent& agent) { return agent.task == task; }));
    auto agent = std::ranges::find(m_agents, task, &RunningAgent::task);
    if (subtype == "task_started" && agent == m_agents.end()) {
        std::string& begun = m_begun[task];
        if (begun.empty()) begun = TextOf(message, "tool_use_id");
        ChatEntry* entry = FindTool(begun);
        const bool isAgent = type.empty() ? entry && IsAgentTool(entry->tool.name) : type == "local_agent" || type == "local_workflow" || type == "in_process_teammate" || type == "remote_agent";
        if (!isAgent || FlagOf(message, "skip_transcript")) return;
        const Json input = entry ? entry->tool.input : Json::object();
        RunningAgent& made = m_agents.emplace_back();
        made.task = task, made.tool = begun, made.started = Now();
        made.name = TextOf(input, "name").empty() ? told : TextOf(input, "name");
        made.kind = TextOf(message, "subagent_type").empty() ? TextOf(input, "subagent_type") : TextOf(message, "subagent_type");
        if (made.name.empty()) made.name = made.kind.empty() ? "Agent" : made.kind;
        if (entry) AddOrder(entry->tool, TextOf(input, "prompt")), ++entry->revision;
        agent = m_agents.end() - 1;
    }
    if (agent == m_agents.end()) return;
    agent->isBackground |= FlagOf(message, "is_backgrounded") || FlagOf(PartOf(message, "patch"), "is_backgrounded");
    if (subtype != "task_progress") return;
    const std::string summary = TextOf(message, "summary");
    if (const std::string doing = !summary.empty() ? summary : told != agent->name && !told.empty() ? told : TextOf(message, "last_tool_name"); !doing.empty()) agent->doing = doing;
}

void Timeline::TakeTask(const Json& message, const std::string& subtype) {
    const std::string status = TextOf(PartOf(message, "patch"), "status");
    const bool isOver = subtype == "task_notification" || status == "completed" || status == "failed" || status == "killed";
    TakeAgent(message, subtype, isOver);
    ChatEntry* entry = FindTool(TextOf(message, "tool_use_id"));
    const std::string task = TextOf(message, "task_id");
    for (ChatEntry& each : m_entries)
        if (!entry && each.kind == Kind::Tool && !task.empty() && each.tool.task == task) entry = &each;
    if (!entry) return;
    entry->tool.task = isOver ? "" : task;
    if (const std::string said = TextOf(message, isOver ? "summary" : "description"); !said.empty()) entry->tool.progress = said;
    ++entry->revision;
}

void Timeline::TakeSystem(const Json& message, bool isPast) {
    const std::string subtype = TextOf(message, "subtype");
    if (subtype == "compact_boundary") {
        const double before = std::max(NumberOf(PartOf(message, "compact_metadata"), "pre_tokens"), NumberOf(PartOf(message, "compactMetadata"), "preTokens"));
        Add(Kind::Notice, before > 0 ? std::format("The conversation was compacted. It had {:.0f}k tokens", before / 1000) : "The conversation was compacted");
    } else if (subtype == "local_command" && isPast) {
        if (const std::string said = Between(TextOf(message, "content"), "local-command-stdout"); !said.empty()) Add(Kind::Local, WithoutColors(said));
    } else if (subtype == "background_tasks_changed" && !isPast) {
        const auto isListed = [&](const RunningAgent& agent) { return std::ranges::any_of(PartOf(message, "tasks"), [&](const Json& each) { return TextOf(each, "task_id") == agent.task; }); };
        std::erase_if(m_agents, [&](const RunningAgent& agent) { return agent.isBackground && !isListed(agent); });
    } else if (subtype.starts_with("task_") && !isPast) {
        TakeTask(message, subtype);
    }
}

Timeline::News Timeline::Take(const Json& message, bool isPast) {
    News news;
    const std::string type = TextOf(message, "type");
    const bool isInner = !TextOf(message, "parent_tool_use_id").empty();
    if (type == "stream_event") {
        if (!isInner) TakePiece(PartOf(message, "event"));
        return news;
    }
    const size_t before = m_entries.size();
    if (type == "assistant") TakeAssistant(message, PlaceOf(message), news);
    else if (type == "user") TakeUser(message, isInner, news);
    else if (type == "system") TakeSystem(message, isPast);
    if (const int64_t time = isPast ? TimeOf(TextOf(message, "timestamp")) : 0)
        for (size_t i = before; i < m_entries.size(); ++i) m_entries[i].time = m_entries[i].tool.started = time;
    if ((type == "assistant" || type == "user") && !isInner)
        if (std::string id = TextOf(message, "uuid"); !id.empty()) m_last = std::move(id);
    return news;
}

void Timeline::EndTurn() {
    m_live.clear();
    std::erase_if(m_entries, [](const ChatEntry& entry) { return entry.isLive && entry.kind != Kind::Tool && entry.text.empty(); });
    std::erase_if(m_agents, [&](const RunningAgent& agent) { // the answer waited for the others, so they ended with it
        const ChatEntry* entry = FindTool(agent.tool);
        return !agent.isBackground && !(entry && entry->tool.state == State::Done);
    });
    Finish(m_entries, m_agents);
}

std::vector<std::string> Timeline::EndProcess() {
    std::vector<std::string> names;
    for (const RunningAgent& agent : std::exchange(m_agents, {})) names.push_back(agent.name);
    ForgetTasks(m_entries);
    EndTurn();
    return names;
}

void Timeline::CutFrom(size_t index) {
    if (index >= m_entries.size()) return;
    m_last = m_entries[index].before;
    m_entries.erase(m_entries.begin() + static_cast<std::ptrdiff_t>(index), m_entries.end());
    m_live.clear(), m_todos.clear();
}

void Timeline::Clear() {
    m_entries.clear(), m_todos.clear(), m_live.clear(), m_agents.clear(), m_begun.clear();
    m_last.clear();
}

} // namespace uz::editor
