#include "agent/markdown.h"
#include "agent/diff.h"
#include <algorithm>
#include <cctype>
#include <optional>

namespace uz::editor {
namespace {

constexpr size_t kTab = 4;

bool IsSpace(char letter) { return letter == ' ' || letter == '\t'; }
bool IsBlank(std::string_view line) { return std::ranges::all_of(line, IsSpace); }
bool IsWord(char letter) { return std::isalnum(static_cast<unsigned char>(letter)) || static_cast<unsigned char>(letter) >= 0x80; }

/// Columns before the first letter.
size_t IndentOf(std::string_view line) {
    size_t columns = 0;
    for (const char letter : line) {
        if (letter == ' ') ++columns;
        else if (letter == '\t') columns += kTab - columns % kTab;
        else break;
    }
    return columns;
}

std::string_view Trimmed(std::string_view text) {
    while (!text.empty() && IsSpace(text.front())) text.remove_prefix(1);
    while (!text.empty() && (IsSpace(text.back()) || text.back() == '\r')) text.remove_suffix(1);
    return text;
}

/// Takes away at most this many columns.
std::string_view WithoutIndent(std::string_view line, size_t columns) {
    while (columns > 0 && !line.empty() && IsSpace(line.front())) {
        columns -= std::min(columns, line.front() == '\t' ? kTab : 1);
        line.remove_prefix(1);
    }
    return line;
}

// ─── Inside a line ──────────────────────────────────────────────────────────

/// Reads the marks inside a text: `code`, **bold**, *italic*, ~~struck~~, links and addresses.
class SpanReader {
public:
    explicit SpanReader(std::string_view text) : m_text(text) {}

    MarkText Read() {
        while (m_at < m_text.size()) Step();
        Close();
        return std::move(m_spans);
    }

private:
    void Close() {
        if (!m_style.text.empty()) m_spans.push_back(m_style);
        m_style.text.clear();
    }

    char Before() const { return m_at ? m_text[m_at - 1] : ' '; }

    void Step() {
        const std::string_view rest = m_text.substr(m_at);
        const char letter = rest.front();
        if (letter == '\\' && rest.size() > 1 && std::ispunct(static_cast<unsigned char>(rest[1]))) {
            m_style.text += rest[1];
            m_at += 2;
        } else if (!(letter == '`' && TakeCode(rest)) && !((letter == '*' || letter == '_' || letter == '~') && TakeMark(rest)) && !(letter == '[' && TakeLink(rest)) && !(letter == '!' && rest.starts_with("![") && TakePicture(rest)) &&
                   !((letter == 'h' || letter == '<') && TakeAddress(rest))) {
            m_style.text += letter;
            ++m_at;
        }
    }

    bool TakeCode(std::string_view rest) {
        const size_t ticks = std::min(rest.find_first_not_of('`'), rest.size());
        const std::string fence(ticks, '`');
        size_t end = rest.find(fence, ticks);
        while (end != std::string_view::npos && end + ticks < rest.size() && rest[end + ticks] == '`') end = rest.find(fence, rest.find_first_not_of('`', end));
        if (end == std::string_view::npos) return false;
        std::string_view code = rest.substr(ticks, end - ticks);
        if (code.size() > 2 && code.front() == ' ' && code.back() == ' ') code = code.substr(1, code.size() - 2);
        Close();
        MarkSpan span = m_style;
        span.text = code, span.isCode = true;
        std::ranges::replace(span.text, '\n', ' ');
        m_spans.push_back(std::move(span));
        m_at += end + ticks;
        return true;
    }

    /// Opens or closes a style. A mark that nothing closes stays a letter.
    bool TakeMark(std::string_view rest) {
        const char letter = rest.front();
        const size_t count = std::min(rest.find_first_not_of(letter), rest.size());
        const size_t length = letter == '~' ? 2 : std::min<size_t>(count, count >= 3 ? 3 : 2);
        if (count < length || (letter == '~' && count != 2)) return false;
        const char after = count < rest.size() ? rest[count] : ' ';
        const bool canOpen = !std::isspace(static_cast<unsigned char>(after)) && (letter != '_' || !IsWord(Before()));
        const bool canClose = !std::isspace(static_cast<unsigned char>(Before())) && (letter != '_' || !IsWord(after));
        const bool isBold = length >= 2 && letter != '~', isItalic = length % 2 == 1 && letter != '~', isStruck = letter == '~';
        const bool closes = canClose && (!isBold || m_style.isBold) && (!isItalic || m_style.isItalic) && (!isStruck || m_style.isStruck);
        if (!closes && (!canOpen || rest.find(std::string(length, letter), count) == std::string_view::npos)) return false;
        Close();
        if (isBold) m_style.isBold = !closes;
        if (isItalic) m_style.isItalic = !closes;
        if (isStruck) m_style.isStruck = !closes;
        m_at += length;
        return true;
    }

    /// Finds the parts of "[text](address)" from its first bracket.
    static bool FindLink(std::string_view rest, size_t& middle, size_t& end) {
        int depth = 0;
        for (middle = 0; middle < rest.size(); ++middle) {
            if (rest[middle] == '[') ++depth;
            if (rest[middle] == ']' && --depth == 0) break;
        }
        if (middle + 1 >= rest.size() || rest[middle + 1] != '(') return false;
        depth = 0;
        for (end = middle + 1; end < rest.size() && rest[end] != '\n'; ++end) {
            if (rest[end] == '(') ++depth;
            if (rest[end] == ')' && --depth == 0) return true;
        }
        return false;
    }

    bool TakeLink(std::string_view rest) {
        size_t middle = 0, end = 0;
        if (!FindLink(rest, middle, end)) return false;
        std::string_view address = Trimmed(rest.substr(middle + 2, end - middle - 2));
        if (const size_t title = address.find(" \""); title != std::string_view::npos) address = address.substr(0, title);
        if (address.size() > 1 && address.front() == '<' && address.back() == '>') address = address.substr(1, address.size() - 2);
        Close();
        for (MarkSpan& span : SpanReader(rest.substr(1, middle - 1)).Read()) {
            span.isBold |= m_style.isBold, span.isItalic |= m_style.isItalic, span.isStruck |= m_style.isStruck;
            span.link = address;
            m_spans.push_back(std::move(span));
        }
        m_at += end + 1;
        return true;
    }

    bool TakePicture(std::string_view rest) {
        size_t middle = 0, end = 0;
        if (!FindLink(rest.substr(1), middle, end)) return false;
        ++m_at; // a picture is shown as the link to it
        return TakeLink(rest.substr(1));
    }

    bool TakeAddress(std::string_view rest) {
        const bool isBetween = rest.front() == '<';
        const std::string_view address = isBetween ? rest.substr(1) : rest;
        if ((!address.starts_with("https://") && !address.starts_with("http://")) || (!isBetween && IsWord(Before()))) return false;
        size_t end = std::min(address.find_first_of(isBetween ? ">\n" : " \t\n<>\"`|"), address.size());
        if (isBetween && (end == address.size() || address[end] != '>')) return false;
        while (!isBetween && end > 0 && std::string_view(".,;:!?*_)'").contains(address[end - 1])) {
            if (address[end - 1] == ')' && address.substr(0, end).contains('(')) break;
            --end;
        }
        Close();
        MarkSpan span = m_style;
        span.text = span.link = address.substr(0, end);
        m_spans.push_back(std::move(span));
        m_at += end + (isBetween ? 2 : 0);
        return true;
    }

    std::string_view m_text;
    size_t m_at = 0;
    MarkSpan m_style;
    MarkText m_spans;
};

// ─── Lines ──────────────────────────────────────────────────────────────────

struct Marker {
    std::string text;
    /// Column where what belongs to the item begins.
    size_t content = 0;
    std::string_view rest;
};

std::optional<Marker> MarkerOf(std::string_view line) {
    const size_t indent = IndentOf(line);
    const std::string_view text = Trimmed(line);
    size_t length = 0;
    if (!text.empty() && std::string_view("-*+").contains(text.front())) length = 1;
    else {
        while (length < text.size() && length < 9 && std::isdigit(static_cast<unsigned char>(text[length]))) ++length;
        if (!length || length == text.size() || (text[length] != '.' && text[length] != ')')) return {};
        ++length;
    }
    if (length < text.size() && !IsSpace(text[length])) return {};
    const std::string_view rest = Trimmed(text.substr(length));
    return Marker{length == 1 ? "\xe2\x80\xa2" : std::string(text.substr(0, length - 1)) + ".", indent + length + 1, rest};
}

bool IsRule(std::string_view line) {
    const std::string_view text = Trimmed(line);
    return text.size() >= 3 && std::string_view("-*_").contains(text.front()) && std::ranges::all_of(text, [&](char letter) { return letter == text.front() || letter == ' '; }) && std::ranges::count(text, text.front()) >= 3;
}

int HeadingOf(std::string_view line) {
    const std::string_view text = Trimmed(line);
    const size_t level = std::min(text.find_first_not_of('#'), text.size());
    return level >= 1 && level <= 6 && (level == text.size() || IsSpace(text[level])) ? static_cast<int>(level) : 0;
}

/// Length of the fence that begins here, 0 when none does.
size_t FenceOf(std::string_view line) {
    const std::string_view text = Trimmed(line);
    if (!text.starts_with("```") && !text.starts_with("~~~")) return 0;
    const size_t length = std::min(text.find_first_not_of(text.front()), text.size());
    return text.front() == '`' && text.substr(length).contains('`') ? 0 : length;
}

std::vector<std::string_view> CellsOf(std::string_view line) {
    line = Trimmed(line);
    if (line.starts_with('|')) line.remove_prefix(1);
    if (line.ends_with('|') && !line.ends_with("\\|")) line.remove_suffix(1);
    std::vector<std::string_view> cells;
    size_t start = 0;
    bool isCode = false;
    for (size_t i = 0; i <= line.size(); ++i) {
        if (i < line.size() && line[i] == '`') isCode = !isCode;
        if (i < line.size() && (line[i] != '|' || isCode || (i && line[i - 1] == '\\'))) continue;
        cells.push_back(Trimmed(line.substr(start, i - start)));
        start = i + 1;
    }
    return cells;
}

/// The line under the head of a table, such as "|---|:-:|".
bool IsTableLine(std::string_view line) {
    const std::string_view text = Trimmed(line);
    return text.contains('-') && text.contains('|') && std::ranges::all_of(text, [](char letter) { return std::string_view("|-: \t").contains(letter); });
}

// ─── Blocks ─────────────────────────────────────────────────────────────────

class BlockReader {
public:
    explicit BlockReader(std::string_view text) {
        while (!text.empty()) {
            const size_t end = text.find('\n');
            std::string_view line = text.substr(0, end);
            if (line.ends_with('\r')) line.remove_suffix(1);
            m_lines.push_back(line);
            text = end == std::string_view::npos ? std::string_view() : text.substr(end + 1);
        }
    }

    std::vector<MarkBlock> Read() {
        while (m_at < m_lines.size()) Step();
        EndText();
        return std::move(m_blocks);
    }

private:
    /// The line without the marks of its quotes.
    std::string_view Line(size_t index, int& quotes) const {
        std::string_view line = m_lines[index];
        for (quotes = 0; IndentOf(line) < kTab;) {
            const std::string_view text = Trimmed(line);
            if (!text.starts_with('>')) break;
            line = text.substr(1);
            if (line.starts_with(' ')) line.remove_prefix(1);
            ++quotes;
        }
        return line;
    }

    MarkBlock& Add(MarkBlock::Kind kind) {
        EndText();
        MarkBlock& block = m_blocks.emplace_back();
        block.kind = kind;
        block.depth = static_cast<int>(m_items.size());
        block.quotes = m_quotes;
        block.marker = std::exchange(m_marker, {});
        block.ticked = std::exchange(m_ticked, -1);
        return block;
    }

    void EndText() {
        if (m_text.empty()) return;
        const std::string text = std::exchange(m_text, {});
        Add(m_marker.empty() ? MarkBlock::Kind::Paragraph : MarkBlock::Kind::Item).text = SpanReader(text).Read();
    }

    void Step() {
        int quotes = 0;
        std::string_view line = Line(m_at, quotes);
        if (quotes != m_quotes) EndText(), m_quotes = quotes, m_items.clear();
        if (IsBlank(line)) return EndText(), void(++m_at);
        const size_t indent = IndentOf(line);
        const bool goesOn = !m_text.empty();
        if (!goesOn || HeadingOf(line) || FenceOf(line) || MarkerOf(line))
            while (!m_items.empty() && indent < m_items.back()) EndText(), m_items.pop_back();
        if (const size_t fence = FenceOf(line)) return TakeCode(line, fence);
        if (IsRule(line)) return void(Add(MarkBlock::Kind::Rule)), void(++m_at);
        if (const std::optional<Marker> marker = MarkerOf(line)) return TakeItem(*marker);
        if (const int level = HeadingOf(line)) return TakeHeading(line, level);
        int next = 0;
        if (line.contains('|') && m_at + 1 < m_lines.size() && IsTableLine(Line(m_at + 1, next)) && next == quotes) return TakeTable(line);
        if (!m_text.empty()) m_text += m_breaks ? '\n' : ' ';
        m_breaks = line.ends_with("  ") || line.ends_with('\\');
        std::string_view text = Trimmed(line);
        if (text.ends_with('\\')) text.remove_suffix(1);
        m_text += text;
        ++m_at;
    }

    void TakeItem(const Marker& marker) {
        EndText();
        m_items.push_back(marker.content);
        m_marker = marker.text;
        std::string_view rest = marker.rest;
        if (rest.starts_with("[ ] ") || rest.starts_with("[x] ") || rest.starts_with("[X] ")) m_ticked = rest[1] != ' ', rest.remove_prefix(4);
        m_text = rest;
        m_breaks = false;
        if (m_text.empty()) m_text = " ";
        ++m_at;
    }

    void TakeHeading(std::string_view line, int level) {
        std::string_view text = Trimmed(Trimmed(line).substr(static_cast<size_t>(level)));
        while (text.ends_with('#')) text.remove_suffix(1);
        MarkBlock& block = Add(MarkBlock::Kind::Heading);
        block.level = level;
        block.text = SpanReader(Trimmed(text)).Read();
        ++m_at;
    }

    void TakeCode(std::string_view line, size_t fence) {
        const size_t indent = IndentOf(line);
        const std::string_view open = Trimmed(line);
        MarkBlock& block = Add(MarkBlock::Kind::Code);
        const std::string_view word = Trimmed(open.substr(fence));
        block.language = word.substr(0, word.find_first_of(" \t{"));
        for (++m_at; m_at < m_lines.size(); ++m_at) {
            int quotes = 0;
            const std::string_view each = m_quotes ? Line(m_at, quotes) : m_lines[m_at];
            const std::string_view text = Trimmed(each);
            if (text.size() >= fence && text.find_first_not_of(open.front()) == std::string_view::npos) {
                ++m_at;
                break;
            }
            std::string code(WithoutIndent(each, indent));
            for (size_t tab; (tab = code.find('\t')) != std::string::npos;) code.replace(tab, 1, kTab - tab % kTab, ' ');
            block.lines.push_back(std::move(code));
        }
        block.tokens = Tokenize(LanguageNamed(block.language), block.lines);
    }

    void TakeTable(std::string_view head) {
        MarkBlock& block = Add(MarkBlock::Kind::Table);
        int quotes = 0;
        for (const std::string_view cell : CellsOf(Line(m_at + 1, quotes))) {
            const bool left = cell.starts_with(':'), right = cell.ends_with(':');
            block.sides.push_back(left && right ? MarkBlock::Side::Middle : right ? MarkBlock::Side::Right : MarkBlock::Side::Left);
        }
        const auto add = [&](std::string_view line) {
            std::vector<MarkText>& row = block.rows.emplace_back();
            for (const std::string_view cell : CellsOf(line)) row.push_back(SpanReader(cell).Read());
            row.resize(block.sides.size());
        };
        add(head);
        for (m_at += 2; m_at < m_lines.size(); ++m_at) {
            const std::string_view line = Line(m_at, quotes);
            if (quotes != m_quotes || !line.contains('|')) break;
            add(line);
        }
    }

    std::vector<std::string_view> m_lines;
    std::vector<MarkBlock> m_blocks;
    size_t m_at = 0;
    int m_quotes = 0;
    /// Column of what is inside each open item, from the outer one.
    std::vector<size_t> m_items;
    std::string m_marker;
    int m_ticked = -1;
    std::string m_text;
    bool m_breaks = false;
};

} // namespace

std::vector<MarkBlock> ReadMarkdown(std::string_view text) { return BlockReader(text).Read(); }

const Language& LanguageNamed(std::string_view name) {
    // The ones that the code editor does not open, only for what Claude writes in an answer.
    static const std::vector<Language> others = {
        {"JavaScript", {"js", "jsx", "ts", "tsx", "javascript", "typescript"},
         {"async", "await", "break", "case", "catch", "class", "const", "continue", "default", "delete", "do", "else", "export", "extends", "finally", "for", "from", "function", "if", "import", "in", "instanceof", "interface", "let", "new", "of",
          "return", "static", "switch", "throw", "try", "type", "typeof", "var", "void", "while", "yield"},
         {"true", "false", "null", "undefined", "this"}, {}, "//", "/*", "*/", 0},
        {"Shell", {"sh", "bash", "shell", "zsh", "console", "powershell", "ps1", "pwsh"},
         {"case", "do", "done", "elif", "else", "esac", "export", "fi", "for", "foreach", "function", "if", "in", "param", "return", "then", "while"}, {"true", "false"}, {}, "#", nullptr, nullptr, 0},
        {"Zig", {"zig"},
         {"break", "catch", "comptime", "const", "continue", "defer", "else", "enum", "errdefer", "error", "export", "extern", "fn", "for", "if", "inline", "orelse", "pub", "return", "struct", "switch", "test", "try", "union", "unreachable", "usingnamespace", "var", "while"},
         {"true", "false", "null", "undefined"}, {}, "//", nullptr, nullptr, 0},
        {"Rust", {"rust", "rs"},
         {"as", "async", "await", "break", "const", "continue", "crate", "dyn", "else", "enum", "extern", "fn", "for", "if", "impl", "in", "let", "loop", "match", "mod", "move", "mut", "pub", "ref", "return", "static", "struct", "super", "trait", "type", "unsafe", "use", "where", "while"},
         {"true", "false", "self", "Self", "None", "Some"}, {}, "//", "/*", "*/", 0},
        {"C#", {"cs", "csharp", "c#", "java"},
         {"abstract", "async", "await", "break", "case", "catch", "class", "const", "continue", "else", "enum", "finally", "for", "foreach", "if", "in", "interface", "internal", "namespace", "new", "out", "override", "private", "protected", "public", "readonly", "ref", "return", "sealed", "static", "struct", "switch", "throw", "try", "using", "var", "virtual", "void", "while"},
         {"true", "false", "null", "this", "base"}, {}, "//", "/*", "*/", 0},
        {"Values", {"yaml", "yml", "toml", "ini"}, {}, {"true", "false", "null"}, {}, "#", nullptr, nullptr, 0},
    };
    constexpr std::pair<std::string_view, std::string_view> kFiles[] = {{"python", "a.py"}, {"c++", "a.cpp"}, {"cxx", "a.cpp"}, {"glsl", "a.hlsl"}, {"jsonc", "a.json"}};
    std::string plain(name);
    std::ranges::transform(plain, plain.begin(), [](unsigned char letter) { return static_cast<char>(std::tolower(letter)); });
    for (const Language& language : others)
        if (std::ranges::contains(language.extensions, plain)) return language;
    const auto known = std::ranges::find(kFiles, std::string_view(plain), &std::pair<std::string_view, std::string_view>::first);
    return LanguageOf(known == std::end(kFiles) ? "a." + plain : std::string(known->second));
}

} // namespace uz::editor
