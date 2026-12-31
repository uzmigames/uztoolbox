#pragma once
#include <filesystem>
#include <string>

namespace uz::editor {

/// One message to Claude Code without a window, with every piece of the answer and its time written on the output. 0 when an answer came.
int SayToAgent(const std::filesystem::path& folder, const std::string& text, const std::string& program, const std::string& mode);

} // namespace uz::editor
