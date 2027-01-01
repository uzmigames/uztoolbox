#pragma once
#include "code/syntax.h"
#include <string>
#include <string_view>
#include <vector>

namespace uz::editor {

/// A stretch of text that is all in the same style.
struct MarkSpan {
    std::string text;
    bool isBold = false;
    bool isItalic = false;
    bool isCode = false;
    bool isStruck = false;
    /// Address or file, empty for plain text.
    std::string link;
};
/// Text of one place. A "\n" inside a span is a line that the author broke.
using MarkText = std::vector<MarkSpan>;

/// A part of an answer that stands by itself, in the order of the text.
struct MarkBlock {
    enum class Kind { Paragraph, Heading, Item, Code, Table, Rule };
    enum class Side { Left, Middle, Right };
    Kind kind = Kind::Paragraph;
    /// Of a heading, from 1.
    int level = 0;
    /// How many lists and how many quotes it is inside of.
    int depth = 0;
    int quotes = 0;
    /// "1." or a bullet, for the first block of an item. Empty for the ones that follow in the same item.
    std::string marker;
    /// An item with a box to tick: -1 is one without it.
    int ticked = -1;
    MarkText text;
    /// Of a code block: the word after the fence, the lines and their colours.
    std::string language;
    std::vector<std::string> lines;
    std::vector<std::vector<Token>> tokens;
    /// Of a table. The first row is its head.
    std::vector<std::vector<MarkText>> rows;
    std::vector<Side> sides;
};

/// Reads Markdown as Claude writes it: GitHub's kind, without raw HTML. A text that is still being written is read as far
/// as it goes, so an open fence is a code block already.
std::vector<MarkBlock> ReadMarkdown(std::string_view text);
/// The language of a fence, such as "cpp", as the code editor knows it.
const Language& LanguageNamed(std::string_view name);

} // namespace uz::editor
