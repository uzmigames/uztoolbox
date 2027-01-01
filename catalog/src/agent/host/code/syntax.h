#pragma once
#include <string>
#include <string_view>
#include <vector>

namespace uz::editor {

enum class TokenKind { Text, Keyword, Constant, Function, Number, String, Comment, Directive };

struct Token {
    int start = 0;
    int length = 0;
    TokenKind kind = TokenKind::Text;
};

struct Language {
    const char* name;
    std::vector<std::string_view> extensions;
    std::vector<std::string_view> keywords;
    std::vector<std::string_view> constants;
    /// Names of the engine that completion offers.
    std::vector<std::string_view> library;
    const char* lineComment;
    const char* blockStart;
    const char* blockEnd;
    char directive;
};

/// Language of a file by its extension. Unknown files are plain text.
const Language& LanguageOf(std::string_view file);
std::vector<std::vector<Token>> Tokenize(const Language& language, const std::vector<std::string>& lines);

/// A function or a type, for the outline.
struct Symbol {
    std::string name;
    int line = 0;
    int depth = 0;
};
std::vector<Symbol> FindSymbols(const Language& language, const std::vector<std::string>& lines);

} // namespace uz::editor
