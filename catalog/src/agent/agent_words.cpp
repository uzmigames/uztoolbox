#include "agent/agent_words.h"
#include "app/app.h"
#include "platform/files.h"
#include <algorithm>
#include <format>
#include <ranges>

namespace uz::editor {
namespace {

/// How Claude Code names the tools of the server of the catalogue.
constexpr std::string_view kOwn = "mcp__uzcatalog__";

std::string_view OwnName(const std::string& tool) { return tool.starts_with(kOwn) ? std::string_view(tool).substr(kOwn.size()) : std::string_view(); }

std::string Text(const Json& json, const char* name) {
    const auto found = json.find(name);
    return found != json.end() && found->is_string() ? found->get<std::string>() : "";
}

bool Flag(const Json& json, const char* name) {
    const auto found = json.find(name);
    return found != json.end() && found->is_boolean() && found->get<bool>();
}

std::string Short(const Json& value) { return value.is_string() ? value.get<std::string>() : value.dump(-1, ' ', false, Json::error_handler_t::replace); }

void AddLines(std::vector<std::string>& lines, const std::string& sign, std::string_view text) {
    for (const auto part : std::views::split(text, '\n')) {
        std::string line(part.begin(), part.end());
        if (line.ends_with('\r')) line.pop_back();
        lines.push_back(sign + line);
    }
}

/// A file inside the project by its path from there, another one whole.
std::string PathInProject(const App& app, const std::string& text, bool& isInside) {
    std::error_code problem;
    const std::filesystem::path file = std::filesystem::weakly_canonical(app.info->folder / PathFrom(text), problem);
    const std::string relative = PathText(file.lexically_relative(std::filesystem::weakly_canonical(app.info->folder, problem)));
    isInside = !relative.empty() && !relative.starts_with("..");
    return isInside ? relative : text;
}

/// A command by its own name, and what goes with it.
AgentUse DescribeOwn(std::string_view own, const Json& input) {
    AgentUse use;
    const std::string command = Text(input, "name");
    use.title = own == "command" && !command.empty() ? command : std::string(own);
    const auto given = own == "command" ? input.find("arguments") : input.end();
    const Json& fields = given != input.end() && given->is_object() ? *given : input;
    for (const auto& [field, value] : fields.items())
        if (&fields != &input || field != "name") AddLines(use.lines, "  ", field + ": " + Short(value));
    return use;
}

} // namespace

bool IsOwnTool(std::string_view tool) { return tool.starts_with(kOwn); }

AgentUse DescribeUse(const App& app, const std::string& tool, const Json& given) {
    const Json input = given.is_object() ? given : Json::object();
    if (const std::string_view own = OwnName(tool); !own.empty()) return DescribeOwn(own, input);
    AgentUse use;
    const std::string path = !Text(input, "file_path").empty() ? Text(input, "file_path") : Text(input, "path");
    bool isInside = true;
    const std::string file = path.empty() ? "" : PathInProject(app, path, isInside);
    if (!isInside) use.warning = "This file is outside of the project";
    if (tool == "Read") use.title = "Read " + file;
    else if (tool == "Glob" || tool == "Grep") use.title = "Searched " + Text(input, "pattern");
    else if (tool == "Write") use.title = "Write the file " + file, AddLines(use.lines, "+ ", Text(input, "content"));
    else if (tool == "Edit") {
        use.title = "Change the file " + file;
        AddLines(use.lines, "- ", Text(input, "old_string"));
        AddLines(use.lines, "+ ", Text(input, "new_string"));
        if (Flag(input, "replace_all")) use.lines.push_back("  In every place where it is");
    } else {
        use.title = tool;
        for (const auto& [field, value] : input.items()) AddLines(use.lines, "  ", field + ": " + Short(value));
    }
    return use;
}

AgentEffect EffectOf(const std::string& tool, const Json&) {
    const std::string_view own = OwnName(tool);
    if (own.empty()) return AgentEffect::Reaches; // Claude Code reads the files of the project without asking
    constexpr std::string_view kLooks[] = {"commands", "status", "picture", "strip"};
    return std::ranges::contains(kLooks, own) ? AgentEffect::Looks : AgentEffect::Changes;
}

} // namespace uz::editor
