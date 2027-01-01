#include "agent/tool_look.h"
#include "agent/agent_words.h"
#include "agent/claude_link.h"
#include "app/app.h"
#include "platform/files.h"
#include "platform/host.h"
#include <algorithm>
#include <format>

namespace uz::editor {
namespace {

namespace fs = std::filesystem;

constexpr size_t kLongestWhat = 160;

std::string FirstLine(const std::string& text) {
    std::string line = text.substr(0, text.find('\n'));
    if (line.size() > kLongestWhat) line = line.substr(0, kLongestWhat) + "...";
    return line;
}

/// JSON that ends in the middle, with its texts, lists and objects closed.
std::string Closed(std::string text) {
    std::string open;
    bool isText = false, isEscaped = false;
    for (const char letter : text) {
        if (isEscaped) isEscaped = false;
        else if (letter == '\\') isEscaped = isText;
        else if (letter == '"') isText = !isText;
        else if (!isText && (letter == '{' || letter == '[')) open += letter == '{' ? '}' : ']';
        else if (!isText && (letter == '}' || letter == ']') && !open.empty()) open.pop_back();
    }
    if (isEscaped) text.pop_back();
    if (isText) text += '"';
    text.append(open.rbegin(), open.rend());
    return text;
}

/// "server" and "tool" of "mcp__server__tool".
std::pair<std::string, std::string> ServerTool(const std::string& name) {
    const std::string rest = name.substr(5);
    const size_t cut = rest.find("__");
    return cut == std::string::npos ? std::pair{rest, std::string()} : std::pair{rest.substr(0, cut), rest.substr(cut + 2)};
}

std::string LinesText(const Json& input) {
    const int from = static_cast<int>(NumberOf(input, "offset")), count = static_cast<int>(NumberOf(input, "limit"));
    if (!from && !count) return "";
    return count ? std::format(" (lines {}-{})", std::max(from, 1), std::max(from, 1) + count - 1) : std::format(" (from line {})", from);
}

fs::path Whole(const App& app, const std::string& path) { return (app.info ? app.info->folder : fs::path()) / PathFrom(path); }

} // namespace

bool ChangesFile(const std::string& tool) { return tool == "Edit" || tool == "Write" || tool == "MultiEdit" || tool == "NotebookEdit"; }

std::string FileOf(const Json& input) {
    for (const char* name : {"file_path", "notebook_path", "path"})
        if (std::string path = TextOf(input, name); !path.empty()) return path;
    return "";
}

std::string ShortPath(const App& app, const std::string& path) {
    if (path.empty() || !app.info) return path;
    std::error_code problem;
    const std::string relative = PathText(fs::weakly_canonical(Whole(app, path), problem).lexically_relative(fs::weakly_canonical(app.info->folder, problem)));
    return relative.empty() || relative.starts_with("..") ? PathText(PathFrom(path)) : relative;
}

Json InputOf(const ToolUse& tool) {
    if (tool.arriving.empty()) return tool.input;
    Json input = Json::parse(Closed(tool.arriving), nullptr, false);
    // It stopped after a name or a comma, which nothing closes. What came before still counts.
    for (size_t end = tool.arriving.rfind(','); input.is_discarded() && end != std::string::npos && end > 0; end = tool.arriving.rfind(',', end - 1)) input = Json::parse(Closed(tool.arriving.substr(0, end)), nullptr, false);
    return input.is_object() ? input : Json::object();
}

ToolLook LookOf(const App& app, const ToolUse& tool, const Json& input) {
    ToolLook look{tool.name, "", "", "", true};
    const std::string path = FileOf(input);
    if (tool.name == "Read" || ChangesFile(tool.name)) {
        const std::string shown = ShortPath(app, path);
        const size_t cut = shown.rfind('/');
        look.what = shown.substr(cut == std::string::npos ? 0 : cut + 1) + (tool.name == "Read" ? LinesText(input) : "");
        look.note = cut == std::string::npos ? "" : shown.substr(0, cut);
        const int line = static_cast<int>(NumberOf(input, "offset"));
        look.link = path.empty() ? "" : line > 0 ? std::format("{}:{}", path, line) : path;
        if (tool.name == "MultiEdit") look.name = "Edit";
        if (tool.name == "NotebookEdit") look.name = "Edit notebook";
        look.isClosed = tool.name == "Read";
    } else if (tool.name == "Bash" || tool.name == "PowerShell") {
        look.what = FirstLine(TextOf(input, "description").empty() ? TextOf(input, "command") : TextOf(input, "description"));
        look.isClosed = false;
    } else if (tool.name == "Grep" || tool.name == "Glob") {
        look.what = "\"" + FirstLine(TextOf(input, "pattern")) + "\"";
        look.note = path.empty() ? TextOf(input, "glob") : "in " + ShortPath(app, path);
    } else if (tool.name == "Task" || tool.name == "Agent") {
        look.name = "Agent", look.what = TextOf(input, "description"), look.note = TextOf(input, "subagent_type");
        look.isClosed = false;
    } else if (tool.name == "WebFetch") {
        look.name = "Web fetch", look.what = look.link = TextOf(input, "url");
    } else if (tool.name == "WebSearch") {
        look.name = "Web search", look.what = "\"" + TextOf(input, "query") + "\"";
    } else if (tool.name == "TodoWrite") {
        look.name = "Update Todos", look.isClosed = false;
    } else if (tool.name == "TaskCreate") {
        look.name = "Create task", look.what = TextOf(input, "subject");
    } else if (tool.name == "TaskUpdate") {
        look.name = "Update task", look.what = "#" + TextOf(input, "taskId"), look.note = TextOf(input, "status");
    } else if (tool.name == "Skill") {
        look.what = TextOf(input, "skill").empty() ? TextOf(input, "command") : TextOf(input, "skill");
    } else if (tool.name == "AskUserQuestion") {
        look.name = "Question", look.isClosed = false;
    } else if (tool.name == "ExitPlanMode") {
        look.name = "Plan", look.isClosed = false;
    } else if (IsOwnTool(tool.name)) {
        look.name = "Catalogue", look.what = DescribeUse(app, tool.name, input).title;
        look.note = ServerTool(tool.name).second;
        look.isClosed = !tool.name.ends_with("__edit") && !tool.name.ends_with("__python");
    } else if (tool.name.starts_with("mcp__")) {
        const auto [server, own] = ServerTool(tool.name);
        look.name = server, look.what = own;
    } else {
        for (const auto& [field, value] : input.items())
            if (value.is_string() && look.what.empty()) look.what = FirstLine(value.get<std::string>());
    }
    return look;
}

std::vector<DiffLine> ChangeOf(const App& app, const ToolUse& tool, const Json& input) {
    if (!ChangesFile(tool.name)) return {};
    if (const Json& patch = PartOf(tool.details, "structuredPatch"); patch.is_array() && !patch.empty()) return DiffFromPatch(patch);
    if (tool.name == "NotebookEdit") return DiffOf("", TextOf(input, "new_source"));
    const Json& edits = PartOf(input, "edits");
    if (tool.name == "MultiEdit") {
        std::vector<DiffLine> lines;
        for (const Json& edit : edits) {
            if (!lines.empty()) lines.push_back({DiffLine::Kind::Gap, 0, 0, ""});
            std::ranges::move(DiffOf(TextOf(edit, "old_string"), TextOf(edit, "new_string")), std::back_inserter(lines));
        }
        return lines;
    }
    if (tool.name == "Write") {
        const bool isAsked = tool.state == ToolUse::State::Asking;
        return DiffOf(isAsked ? ReadFile(Whole(app, FileOf(input))) : TextOf(tool.details, "originalFile"), TextOf(input, "content"));
    }
    // Before it is done, the file still has the old text, which tells the number of the line.
    const std::string before = TextOf(input, "old_string");
    int first = 1;
    if (tool.state == ToolUse::State::Asking) {
        const std::string file = ReadFile(Whole(app, FileOf(input)));
        if (const size_t at = file.find(before); at != std::string::npos) first = 1 + static_cast<int>(std::ranges::count(file.begin(), file.begin() + static_cast<std::ptrdiff_t>(at), '\n'));
    }
    return DiffOf(before, TextOf(input, "new_string"), first);
}

void OpenLink(App& app, const std::string& link) {
    if (link.empty()) return;
    if (link.starts_with("http://") || link.starts_with("https://")) {
        if (!app.host.IsHidden()) ImGui::GetPlatformIO().Platform_OpenInShellFn(ImGui::GetCurrentContext(), link.c_str());
        return;
    }
    // "src/a.cpp:12", "src/a.cpp:12-20" or "src/a.cpp#L12"
    std::string path = link.starts_with("file:///") ? link.substr(8) : link;
    int line = 0;
    if (const size_t mark = path.find("#L"); mark != std::string::npos) line = std::atoi(path.c_str() + mark + 2), path.resize(mark);
    if (const size_t mark = path.rfind(':'); mark != std::string::npos && mark > 1 && mark + 1 < path.size() && std::isdigit(static_cast<unsigned char>(path[mark + 1]))) line = std::atoi(path.c_str() + mark + 1), path.resize(mark);
    std::error_code problem;
    fs::path file = Whole(app, path);
    if (!fs::exists(file, problem)) return app.Notify(LogLevel::Warning, "Agent", path + " was not found");
    if (fs::is_directory(file, problem)) return app.host.OpenFolder(file);
    app.OpenText(ShortPath(app, PathText(file)), line);
}

} // namespace uz::editor
