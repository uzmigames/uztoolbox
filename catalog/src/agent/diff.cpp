#include "agent/diff.h"
#include "agent/claude_link.h"
#include <algorithm>
#include <cstdint>

namespace uz::editor {
namespace {

/// Above it, the table that compares each line with each other would take too much. Such a change is shown whole.
constexpr size_t kLargestTable = 4'000'000;

} // namespace

std::vector<std::string> LinesOf(std::string_view text) {
    std::vector<std::string> lines;
    while (!text.empty()) {
        const size_t end = text.find('\n');
        std::string line(text.substr(0, end));
        if (line.ends_with('\r')) line.pop_back();
        lines.push_back(std::move(line));
        text = end == std::string_view::npos ? std::string_view() : text.substr(end + 1);
    }
    return lines;
}

std::vector<DiffLine> DiffOf(std::string_view beforeText, std::string_view afterText, int firstLine) {
    using Kind = DiffLine::Kind;
    const std::vector<std::string> before = LinesOf(beforeText), after = LinesOf(afterText);
    size_t start = 0, endBefore = before.size(), endAfter = after.size();
    while (start < endBefore && start < endAfter && before[start] == after[start]) ++start;
    while (endBefore > start && endAfter > start && before[endBefore - 1] == after[endAfter - 1]) --endBefore, --endAfter;

    std::vector<DiffLine> lines;
    const auto add = [&](Kind kind, size_t b, size_t a) {
        lines.push_back({kind, kind == Kind::Added ? 0 : firstLine + static_cast<int>(b), kind == Kind::Removed ? 0 : firstLine + static_cast<int>(a), kind == Kind::Added ? after[a] : before[b]});
    };
    for (size_t i = 0; i < start; ++i) add(Kind::Same, i, i);
    const size_t rows = endBefore - start, columns = endAfter - start;
    size_t b = 0, a = 0;
    if (rows * columns <= kLargestTable) {
        // How many lines the two rests have in common, from each pair of lines on.
        std::vector<uint32_t> common((rows + 1) * (columns + 1));
        const auto at = [&](size_t row, size_t column) -> uint32_t& { return common[row * (columns + 1) + column]; };
        for (size_t row = rows; row-- > 0;)
            for (size_t column = columns; column-- > 0;)
                at(row, column) = before[start + row] == after[start + column] ? at(row + 1, column + 1) + 1 : std::max(at(row + 1, column), at(row, column + 1));
        while (b < rows && a < columns) {
            if (before[start + b] == after[start + a]) add(Kind::Same, start + b, start + a), ++b, ++a;
            else if (at(b + 1, a) >= at(b, a + 1)) add(Kind::Removed, start + b, start + a), ++b;
            else add(Kind::Added, start + b, start + a), ++a;
        }
    }
    for (; b < rows; ++b) add(Kind::Removed, start + b, start + a);
    for (; a < columns; ++a) add(Kind::Added, start + b, start + a);
    for (size_t i = 0; endBefore + i < before.size(); ++i) add(Kind::Same, endBefore + i, endAfter + i);
    return lines;
}

std::vector<DiffLine> DiffFromPatch(const Json& patch) {
    using Kind = DiffLine::Kind;
    std::vector<DiffLine> lines;
    if (!patch.is_array()) return lines;
    for (const Json& part : patch) {
        if (!lines.empty()) lines.push_back({Kind::Gap, 0, 0, ""});
        int before = static_cast<int>(NumberOf(part, "oldStart", 1)), after = static_cast<int>(NumberOf(part, "newStart", 1));
        for (const Json& each : PartOf(part, "lines")) {
            const std::string line = each.is_string() ? each.get<std::string>() : "";
            const char sign = line.empty() ? ' ' : line.front();
            if (sign == '\\') continue; // "No newline at end of file"
            const Kind kind = sign == '+' ? Kind::Added : sign == '-' ? Kind::Removed : Kind::Same;
            lines.push_back({kind, kind == Kind::Added ? 0 : before++, kind == Kind::Removed ? 0 : after++, line.empty() ? "" : line.substr(1)});
            if (lines.back().text.ends_with('\r')) lines.back().text.pop_back();
        }
    }
    return lines;
}

int CountOf(const std::vector<DiffLine>& lines, DiffLine::Kind kind) { return static_cast<int>(std::ranges::count(lines, kind, &DiffLine::kind)); }

} // namespace uz::editor
