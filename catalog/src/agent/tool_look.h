#pragma once
#include "agent/timeline.h"
#include <string>
#include <vector>

namespace uz::editor {

class App;

/// What the tool got. While it is still being written it is as much as arrived, closed where it ends.
Json InputOf(const ToolUse& tool);
ToolLook LookOf(const App& app, const ToolUse& tool, const Json& input);
/// The change of a file that a tool makes, empty for a tool that changes none.
std::vector<DiffLine> ChangeOf(const App& app, const ToolUse& tool, const Json& input);
bool ChangesFile(const std::string& tool);
/// The file of a tool, empty when it has none.
std::string FileOf(const Json& input);
/// A path from the project when it is inside of it, and whole when it is not.
std::string ShortPath(const App& app, const std::string& path);
/// Opens a link of the conversation: an address in the browser, a file in the editor.
void OpenLink(App& app, const std::string& link);

} // namespace uz::editor
