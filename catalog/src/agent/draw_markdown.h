#pragma once
#include "agent/look.h"
#include "agent/diff.h"
#include "agent/markdown.h"
#include "agent/text_page.h"
#include <string>
#include <vector>

namespace uz::editor {

/// Draws an answer, wrapped at `width`. Returns the link that was pressed, empty almost always.
std::string DrawMarkdown(TextPage& page, const std::vector<MarkBlock>& blocks, float width);

/// Lines of code or of a terminal in a box that scrolls sideways.
struct CodeBox {
    const std::vector<std::string>* lines = nullptr;
    /// Colours of the lines. Null leaves them in one colour.
    const std::vector<std::vector<Token>>* tokens = nullptr;
    /// Number of the first line, 0 for none.
    int number = 0;
    /// Only so many, 0 for all.
    size_t shown = 0;
    bool hasEdge = true;
    ImU32 back = look::kCode;
    /// Around the text, at the sides and over and under it.
    ImVec2 padding = {8, 8};
};
void DrawCode(TextPage& page, const char* id, const CodeBox& box, float width);
/// The lines of a change, with their numbers, over green and red.
void DrawDiff(TextPage& page, const char* id, const std::vector<DiffLine>& lines, const Language& language, size_t shown, float width);
/// Button in the corner of a box that is seen while the mouse is over it, and copies its text.
void CopyCorner(const char* id, ImVec2 from, ImVec2 to, const std::string& text);

} // namespace uz::editor
