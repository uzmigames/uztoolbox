#pragma once
#include "platform/json_text.h"
#include <string>
#include <string_view>
#include <vector>

namespace uz::editor {

/// One line of a file before and after a change. The numbers count from 1, and 0 is a line that is not there.
struct DiffLine {
    enum class Kind { Same, Added, Removed, Gap };
    Kind kind = Kind::Same;
    int before = 0;
    int after = 0;
    std::string text;
};

/// The lines of a text, without the ends that Windows writes.
std::vector<std::string> LinesOf(std::string_view text);
/// What changed between two texts whose first line has this number.
std::vector<DiffLine> DiffOf(std::string_view before, std::string_view after, int firstLine = 1);
/// The same from the parts that Claude Code tells after it changed a file.
std::vector<DiffLine> DiffFromPatch(const Json& patch);
int CountOf(const std::vector<DiffLine>& lines, DiffLine::Kind kind);

} // namespace uz::editor
