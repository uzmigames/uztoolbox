#include "code/syntax.h"
#include <algorithm>
#include <cctype>
#include <regex>

namespace uz::editor {
namespace {

std::vector<Language> BuildLanguages() {
    return {
        {"Lua", {".lua"},
         {"and", "break", "do", "else", "elseif", "end", "for", "function", "goto", "if", "in", "local", "not", "or", "repeat", "return", "then", "until", "while"},
         {"true", "false", "nil", "self"},
         {"uz.log", "uz.quit", "uz.hud.text", "uz.scene.find", "uz.scene.get_entities", "uz.scene.get_name", "uz.scene.get_position", "uz.scene.set_position",
          "uz.scene.get_rotation", "uz.scene.set_rotation", "uz.scene.get_scale", "uz.scene.set_scale", "editor.plugin", "editor.command", "editor.panel",
          "editor.entities", "editor.selection", "editor.set", "editor.select", "editor.add", "editor.rename", "editor.delete", "editor.run", "editor.log",
          "math.sin", "math.cos", "math.pi", "math.floor", "math.max", "math.min", "math.random", "string.format", "table.insert", "table.concat", "ipairs", "pairs",
          "print", "tostring", "tonumber", "setmetatable", "on_start", "on_update", "on_stop"},
         "--", "--[[", "]]", 0},
        {"C++", {".cpp", ".h", ".hpp", ".c", ".cc"},
         {"alignas", "auto", "bool", "break", "case", "catch", "char", "class", "concept", "const", "consteval", "constexpr", "continue", "default", "delete", "do", "double",
          "else", "enum", "explicit", "extern", "float", "for", "friend", "if", "inline", "int", "long", "mutable", "namespace", "new", "noexcept", "operator", "override",
          "private", "protected", "public", "requires", "return", "short", "signed", "sizeof", "static", "static_cast", "reinterpret_cast", "struct", "switch", "template",
          "throw", "try", "typedef", "typename", "union", "unsigned", "using", "virtual", "void", "volatile", "while", "final"},
         {"true", "false", "nullptr", "this"},
         {"UZ_LOG", "UZ_CHECK", "UZ_ENSURE", "UZ_PROFILE_SCOPE", "std::vector", "std::string", "std::unique_ptr", "std::optional", "uint32_t"},
         "//", "/*", "*/", '#'},
        {"HLSL", {".hlsl", ".hlsli"},
         {"break", "cbuffer", "const", "continue", "discard", "do", "else", "for", "groupshared", "if", "in", "inout", "out", "register", "return", "static", "struct", "switch",
          "while", "void", "bool", "int", "int2", "int3", "int4", "uint", "uint2", "uint3", "uint4", "float", "float2", "float3", "float4", "float3x3", "float4x4", "half",
          "row_major", "numthreads", "Texture2D", "Texture3D", "RWTexture2D", "StructuredBuffer", "RWStructuredBuffer", "ByteAddressBuffer", "SamplerState"},
         {"true", "false", "SV_Position", "SV_Target", "SV_DispatchThreadID", "SV_VertexID"},
         {"saturate", "lerp", "normalize", "dot", "cross", "mul", "reflect", "pow", "smoothstep", "length", "clamp", "frac"},
         "//", "/*", "*/", '#'},
        {"Python", {".py"},
         {"and", "as", "assert", "async", "await", "break", "class", "continue", "def", "del", "elif", "else", "except", "finally", "for", "from", "global", "if", "import", "in",
          "is", "lambda", "nonlocal", "not", "or", "pass", "raise", "return", "try", "while", "with", "yield"},
         {"True", "False", "None", "self"},
         {"editor.plugin", "editor.command", "editor.panel", "editor.entities", "editor.selection", "editor.set", "editor.rename", "editor.add", "editor.log", "print", "range",
          "len", "enumerate", "sorted"},
         "#", nullptr, nullptr, '@'},
        {"JSON", {".json", ".uzmat", ".uzscene", ".uzproj"}, {}, {"true", "false", "null"}, {}, nullptr, nullptr, nullptr, 0},
        {"Text", {}, {}, {}, {}, nullptr, nullptr, nullptr, 0},
    };
}

const std::vector<Language>& Languages() {
    static const std::vector<Language> languages = BuildLanguages();
    return languages;
}

bool IsWordStart(char letter) { return std::isalpha(static_cast<unsigned char>(letter)) || letter == '_'; }
bool IsWord(char letter) { return std::isalnum(static_cast<unsigned char>(letter)) || letter == '_'; }
bool StartsAt(std::string_view line, size_t at, const char* text) { return text && line.substr(at).starts_with(text); }

/// Splits one line. `inBlock` carries a comment of several lines from one line to the next.
std::vector<Token> TokenizeLine(const Language& language, std::string_view line, bool& inBlock) {
    std::vector<Token> tokens;
    const auto add = [&](size_t from, size_t to, TokenKind kind) { tokens.push_back({static_cast<int>(from), static_cast<int>(to - from), kind}); };
    size_t at = 0;
    while (at < line.size()) {
        const size_t start = at;
        if (inBlock || StartsAt(line, at, language.blockStart)) {
            const size_t end = line.find(language.blockEnd, inBlock ? at : at + std::string_view(language.blockStart).size());
            inBlock = end == std::string_view::npos;
            at = inBlock ? line.size() : end + std::string_view(language.blockEnd).size();
            add(start, at, TokenKind::Comment);
        } else if (StartsAt(line, at, language.lineComment)) {
            add(at, line.size(), TokenKind::Comment);
            break;
        } else if (language.directive && line[at] == language.directive && line.find_first_not_of(' ') == at) {
            add(at, line.size(), TokenKind::Directive);
            break;
        } else if (line[at] == '"' || line[at] == '\'') {
            for (++at; at < line.size() && line[at] != line[start]; ++at)
                if (line[at] == '\\') ++at;
            at = std::min(at + 1, line.size());
            add(start, at, TokenKind::String);
        } else if (std::isdigit(static_cast<unsigned char>(line[at]))) {
            while (at < line.size() && (IsWord(line[at]) || line[at] == '.')) ++at;
            add(start, at, TokenKind::Number);
        } else if (IsWordStart(line[at])) {
            while (at < line.size() && IsWord(line[at])) ++at;
            const std::string_view word = line.substr(start, at - start);
            const size_t next = line.find_first_not_of(' ', at);
            const TokenKind kind = std::ranges::find(language.keywords, word) != language.keywords.end()    ? TokenKind::Keyword
                                   : std::ranges::find(language.constants, word) != language.constants.end() ? TokenKind::Constant
                                   : next != std::string_view::npos && line[next] == '('                     ? TokenKind::Function
                                                                                                             : TokenKind::Text;
            add(start, at, kind);
        } else {
            while (at < line.size() && !IsWord(line[at]) && line[at] != '"' && line[at] != '\'' && (at == start || (!StartsAt(line, at, language.lineComment) && !StartsAt(line, at, language.blockStart)))) ++at;
            add(start, at, TokenKind::Text);
        }
    }
    return tokens;
}

} // namespace

const Language& LanguageOf(std::string_view file) {
    for (const Language& language : Languages())
        for (const std::string_view extension : language.extensions)
            if (file.ends_with(extension)) return language;
    return Languages().back();
}

std::vector<std::vector<Token>> Tokenize(const Language& language, const std::vector<std::string>& lines) {
    std::vector<std::vector<Token>> result;
    bool inBlock = false;
    for (const std::string& line : lines) result.push_back(TokenizeLine(language, line, inBlock));
    return result;
}

std::vector<Symbol> FindSymbols(const Language& language, const std::vector<std::string>& lines) {
    static const std::regex lua(R"(^(\s*)(?:local\s+)?function\s+([\w.:]+\s*\([^)]*\)))"), python(R"(^(\s*)(?:class|def)\s+(\w+.*):)"),
        cpp(R"(^()(?:(?:class|struct|enum class|enum|namespace)\s+(\w+(?:::\w+)*)[^;]*\{|[\w:<>&*\[\]]+(?:\s+[\w:<>&*\[\]]+)*\s+[&*]?((?:\w+::)*~?\w+\s*\([^;]*)\{\s*$))");
    const std::string_view name = language.name;
    const std::regex* pattern = name == "Lua" ? &lua : name == "Python" ? &python : name == "C++" || name == "HLSL" ? &cpp : nullptr;
    std::vector<Symbol> symbols;
    if (!pattern) return symbols;
    constexpr size_t kLongestLine = 200;
    for (size_t i = 0; i < lines.size(); ++i) {
        std::smatch match;
        if (lines[i].size() > kLongestLine || !std::regex_search(lines[i], match, *pattern)) continue;
        std::string text = match[2].matched ? match[2].str() : match[3].str();
        while (!text.empty() && text.back() == ' ') text.pop_back();
        symbols.push_back({std::move(text), static_cast<int>(i), static_cast<int>(match[1].length()) / 4});
    }
    return symbols;
}

} // namespace uz::editor
