#include "agent/draw_markdown.h"
#include "agent/look.h"
#include "ui/icons.h"
#include "ui/widgets.h"
#include <algorithm>
#include <format>
#include <imgui_internal.h>

namespace uz::editor {
namespace {

constexpr float kBetweenBlocks = 8;
constexpr float kBetweenItems = 4;
constexpr float kListIndent = 20;
constexpr float kQuoteIndent = 12;
constexpr float kCellPadding = 8;
constexpr float kLeastColumn = 48;
constexpr float kHeadings[] = {18, 16, 14, 13, 13, 13};
constexpr ImU32 kAdded = IM_COL32(70, 149, 74, 51);
constexpr ImU32 kRemoved = IM_COL32(200, 72, 66, 51);

ImU32 TintOf(TokenKind kind) {
    switch (kind) {
    case TokenKind::Keyword: return color::kBlue;
    case TokenKind::Constant: return IM_COL32(200, 160, 220, 255);
    case TokenKind::Function: return IM_COL32(214, 210, 160, 255);
    case TokenKind::Number: return color::kCyan;
    case TokenKind::String: return color::kGold;
    case TokenKind::Comment: return IM_COL32(118, 128, 118, 255);
    case TokenKind::Directive: return color::kRed;
    case TokenKind::Text: break;
    }
    return look::kText;
}

ImFont* FaceOf(const MarkSpan& span, bool isBold) {
    if (span.isCode) return GetFonts().mono;
    if (span.isItalic) return span.isBold || isBold ? GetSlantedFaces().bold : GetSlantedFaces().normal;
    return span.isBold || isBold ? GetFonts().bold : GetFonts().body;
}

std::vector<TextPiece> PiecesOf(const MarkText& text, float size, ImU32 tint, bool isBold) {
    std::vector<TextPiece> pieces;
    for (const MarkSpan& span : text) pieces.push_back({span.text, span.link.empty() ? span.isCode ? look::kMuted : tint : look::kLink, FaceOf(span, isBold), span.isCode ? size - 1 : size, span.isCode, span.isStruck, span.link});
    return pieces;
}

float WidthOf(const std::vector<TextPiece>& pieces) {
    float width = 0;
    for (const TextPiece& piece : pieces) width += piece.face->CalcTextSizeA(TextPx(piece.size), FLT_MAX, 0, piece.text.data(), piece.text.data() + piece.text.size()).x + (piece.hasPlate ? Px(8) : 0);
    return width;
}

/// The pieces of a line of code by its colours.
std::vector<TextPiece> CodePieces(const std::string& line, const std::vector<Token>* tokens, ImU32 plain) {
    const TextPiece base{line, plain, GetFonts().mono};
    if (!tokens || tokens->empty()) return {base};
    std::vector<TextPiece> pieces;
    size_t at = 0;
    const auto add = [&](size_t from, size_t to, ImU32 tint) {
        if (to <= from) return;
        TextPiece& piece = pieces.emplace_back(base);
        piece.text = std::string_view(line).substr(from, to - from), piece.tint = tint;
    };
    for (const Token& token : *tokens) {
        const size_t from = std::min(static_cast<size_t>(token.start), line.size()), to = std::min(from + static_cast<size_t>(token.length), line.size());
        if (from < at) continue;
        add(at, from, plain);
        add(from, to, token.kind == TokenKind::Text ? plain : TintOf(token.kind));
        at = to;
    }
    add(at, line.size(), plain);
    return pieces;
}

float WidestOf(const std::vector<std::string>& lines, size_t count) {
    float widest = 0;
    for (size_t i = 0; i < count; ++i) widest = std::max(widest, GetFonts().mono->CalcTextSizeA(TextPx(metric::kText), FLT_MAX, 0, lines[i].data(), lines[i].data() + lines[i].size()).x);
    return widest;
}

/// Box with lines of the same height, that scrolls only sideways, so that the wheel moves the page. `draw` gets each line
/// that is in sight, or all of them when they are copied.
template <typename Line>
void ScrollBox(TextPage& page, const char* id, size_t count, float textWidth, float width, const CodeBox& box, Line draw) {
    const float row = ReadingLine(), pad = Px(box.padding.x), above = Px(box.padding.y);
    const bool scrolls = textWidth + 2 * pad > width;
    const float height = static_cast<float>(count) * row + 2 * above + (scrolls ? ImGui::GetStyle().ScrollbarSize : 0);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, box.back);
    ImGui::PushStyleColor(ImGuiCol_Border, look::kLine);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, Px(metric::kSmallCorner));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::SetNextWindowContentSize({std::max(textWidth + 2 * pad, 1.0f), 0});
    const bool isSeen = ImGui::BeginChild(id, {width, height}, box.hasEdge ? ImGuiChildFlags_Borders : 0, scrolls ? ImGuiWindowFlags_HorizontalScrollbar : ImGuiWindowFlags_NoScrollbar);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
    if (isSeen || page.IsCopying()) {
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const ImRect clip = ImGui::GetCurrentWindow()->ClipRect;
        for (size_t i = 0; i < count; ++i) {
            const float top = origin.y + above + static_cast<float>(i) * row;
            if (!page.IsCopying() && (top > clip.Max.y || top + row < clip.Min.y)) {
                page.Draw({}); // it keeps its number, by which the selection knows it
                continue;
            }
            ImGui::SetCursorScreenPos({origin.x + pad, top});
            draw(i, row);
        }
    }
    ImGui::EndChild();
}

float DrawTable(TextPage& page, const MarkBlock& block, float width, std::string& pressed) {
    const size_t columns = block.rows.empty() ? 0 : block.rows.front().size();
    if (!columns) return 0;
    const float pad = Px(kCellPadding), left = ImGui::GetCursorPosX();
    std::vector<float> widths(columns, 0);
    for (const std::vector<MarkText>& row : block.rows)
        for (size_t i = 0; i < std::min(columns, row.size()); ++i) widths[i] = std::max(widths[i], WidthOf(PiecesOf(row[i], metric::kText, look::kText, &row == &block.rows.front())) + 1);
    float wanted = 0;
    for (const float each : widths) wanted += each + 2 * pad;
    if (wanted > width) { // the wide ones give way first
        const float room = std::max(width - 2 * pad * static_cast<float>(columns), Px(kLeastColumn) * static_cast<float>(columns));
        float most = room;
        for (int step = 0; step < 24; ++step) {
            float total = 0;
            for (const float each : widths) total += std::min(each, most);
            if (total <= room) break;
            most *= room / total * 0.98f;
        }
        for (float& each : widths) each = std::min(each, std::max(most, Px(kLeastColumn)));
    }
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    float all = 0;
    for (const float each : widths) all += each + 2 * pad;
    float y = ImGui::GetCursorPosY();
    for (size_t r = 0; r < block.rows.size(); ++r) {
        const float screenTop = ImGui::GetCursorScreenPos().y;
        float x = left, bottom = y;
        const bool isHead = r == 0;
        for (size_t i = 0; i < std::min(columns, block.rows[r].size()); ++i) {
            const std::vector<TextPiece> pieces = PiecesOf(block.rows[r][i], metric::kText, look::kText, isHead);
            const float text = std::min(WidthOf(pieces), widths[i]), spare = widths[i] - text;
            const MarkBlock::Side side = i < block.sides.size() ? block.sides[i] : MarkBlock::Side::Left;
            ImGui::SetCursorPos({x + pad + (side == MarkBlock::Side::Right ? spare : side == MarkBlock::Side::Middle ? spare / 2 : 0), y + Px(4)});
            if (i) page.Join("\t");
            if (std::string link = page.Draw(pieces, widths[i] + 1); !link.empty()) pressed = std::move(link);
            bottom = std::max(bottom, ImGui::GetCursorPosY() + Px(4));
            x += widths[i] + 2 * pad;
        }
        ImGui::SetCursorPos({left, bottom});
        const float screenBottom = ImGui::GetCursorScreenPos().y;
        if (r) draw->AddRectFilled({origin.x, screenTop}, {origin.x + all, screenTop + 1}, isHead ? look::kFaint : look::kLine);
        y = bottom;
        ImGui::Dummy({0, 0});
        ImGui::SetCursorPos({left, y});
        if (r + 1 == block.rows.size()) draw->AddRect(origin, {origin.x + all, screenBottom}, look::kLine, Px(metric::kSmallCorner));
    }
    return y;
}

} // namespace

void CopyCorner(const char* id, ImVec2 from, ImVec2 to, const std::string& text) {
    if (!ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) || !ImGui::IsMouseHoveringRect(from, to)) return;
    const ImVec2 back = ImGui::GetCursorPos();
    const float size = Px(metric::kAction);
    // Over the box, which is a window of its own, so the button is one too.
    ImGui::SetCursorScreenPos({to.x - size - Px(6), from.y + Px(6)});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, look::kBox);
    ImGui::BeginChild(id, {size, size}, 0, ImGuiWindowFlags_NoScrollbar);
    ImGui::PopStyleColor();
    if (IconButton("copy", icon::kCopy, "Copy")) ImGui::SetClipboardText(text.c_str());
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::SetCursorPos(back);
}

void DrawCode(TextPage& page, const char* id, const CodeBox& box, float width) {
    const std::vector<std::string>& lines = *box.lines;
    const size_t count = box.shown ? std::min(box.shown, lines.size()) : lines.size();
    const float numbers = box.number ? ImGui::CalcTextSize(std::to_string(box.number + static_cast<int>(count)).c_str()).x + Px(16) : 0;
    ScrollBox(page, id, count, WidestOf(lines, count) + numbers, width, box, [&](size_t i, float row) {
        if (box.number) {
            const std::string number = std::to_string(box.number + static_cast<int>(i));
            ImGui::GetWindowDrawList()->AddText(GetFonts().mono, TextPx(metric::kSmallText), {ImGui::GetCursorScreenPos().x, ImGui::GetCursorScreenPos().y + Px(1)}, look::kFaint, number.c_str());
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + numbers);
        }
        page.Draw(CodePieces(lines[i], box.tokens && i < box.tokens->size() ? &(*box.tokens)[i] : nullptr, look::kText), 0, row);
    });
}

void DrawDiff(TextPage& page, const char* id, const std::vector<DiffLine>& lines, const Language& language, size_t shown, float width) {
    const size_t count = shown ? std::min(shown, lines.size()) : lines.size();
    float widest = 0;
    int largest = 0;
    std::vector<std::string> texts;
    for (size_t i = 0; i < count; ++i) texts.push_back(lines[i].text), largest = std::max({largest, lines[i].before, lines[i].after});
    widest = WidestOf(texts, count);
    const std::vector<std::vector<Token>> tokens = Tokenize(language, texts);
    const float digits = GetFonts().mono->CalcTextSizeA(TextPx(metric::kSmallText), FLT_MAX, 0, std::to_string(largest).c_str()).x;
    const float numbers = digits + Px(10), sign = Px(16);
    ScrollBox(page, id, count, widest + numbers + sign, width, CodeBox{.back = IM_COL32_BLACK_TRANS, .padding = {8, 0}}, [&](size_t i, float row) {
        const DiffLine& line = lines[i];
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const float edge = ImGui::GetWindowPos().x, right = edge + ImGui::GetWindowWidth();
        if (line.kind == DiffLine::Kind::Gap) {
            draw->AddRectFilled({edge, at.y + row / 2}, {right, at.y + row / 2 + 1}, look::kLine);
            return void(page.Draw({}));
        }
        const bool isAdded = line.kind == DiffLine::Kind::Added, isRemoved = line.kind == DiffLine::Kind::Removed;
        if (isAdded || isRemoved) draw->AddRectFilled({edge, at.y}, {right, at.y + row}, isAdded ? kAdded : kRemoved);
        const std::string number = std::to_string(isRemoved || !line.after ? line.before : line.after);
        const float numberWidth = GetFonts().mono->CalcTextSizeA(TextPx(metric::kSmallText), FLT_MAX, 0, number.c_str()).x;
        draw->AddText(GetFonts().mono, TextPx(metric::kSmallText), {at.x + digits - numberWidth, at.y + Px(1)}, look::kFaint, number.c_str());
        if (isAdded || isRemoved) draw->AddText(GetFonts().mono, TextPx(metric::kText), {at.x + numbers, at.y + ImFloor((row - TextPx(metric::kText)) / 2)}, isAdded ? color::kGreen : color::kRed, isAdded ? "+" : "-");
        ImGui::SetCursorScreenPos({at.x + numbers + sign, at.y});
        page.Draw(CodePieces(line.text, i < tokens.size() ? &tokens[i] : nullptr, look::kText), 0, row);
    });
}

std::string DrawMarkdown(TextPage& page, const std::vector<MarkBlock>& blocks, float width) {
    std::string pressed;
    const float left = ImGui::GetCursorPosX();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    for (size_t i = 0; i < blocks.size(); ++i) {
        const MarkBlock& block = blocks[i];
        const bool isItem = block.kind == MarkBlock::Kind::Item;
        if (i) ImGui::SetCursorPosY(ImGui::GetCursorPosY() + Px(isItem && blocks[i - 1].kind == MarkBlock::Kind::Item ? kBetweenItems : block.kind == MarkBlock::Kind::Heading ? kBetweenBlocks * 1.5f : kBetweenBlocks));
        ImGui::PushID(static_cast<int>(i));
        const float quote = Px(kQuoteIndent) * static_cast<float>(block.quotes), indent = quote + Px(kListIndent) * static_cast<float>(block.depth), room = std::max(width - indent, Px(kLeastColumn));
        ImGui::SetCursorPosX(left + indent);
        const ImVec2 from = ImGui::GetCursorScreenPos();
        std::string link;
        const auto text = [&](float size, ImU32 tint, bool isBold) { link = page.Draw(PiecesOf(block.text, size, tint, isBold), room, ReadingLine(size)); };
        switch (block.kind) {
        case MarkBlock::Kind::Heading: text(kHeadings[std::clamp(block.level, 1, 6) - 1], look::kText, true); break;
        case MarkBlock::Kind::Item:
        case MarkBlock::Kind::Paragraph: {
            const float line = ReadingLine(), center = from.y + line / 2;
            const bool isBullet = block.marker == "-" || block.marker == "*" || block.marker == "+" || block.marker == "\xE2\x80\xA2";
            if (isItem && block.ticked >= 0) {
                const float half = Px(6), x = from.x - Px(12);
                draw->AddRect({x - half, center - half}, {x + half, center + half}, look::kFaint, Px(2));
                if (block.ticked) draw->AddText(GetFonts().body, TextPx(metric::kTinyText), {x - Px(6), center - TextPx(metric::kTinyText) / 2 - Px(1)}, look::kText, icon::kCheck);
            } else if (isItem && isBullet) {
                if (block.depth > 1) draw->AddCircle({from.x - Px(10), center}, Px(2.5f), look::kMuted);
                else draw->AddCircleFilled({from.x - Px(10), center}, Px(2.5f), look::kMuted);
            } else if (isItem && !block.marker.empty()) {
                const float markerWidth = ImGui::CalcTextSize(block.marker.c_str()).x;
                draw->AddText({from.x - markerWidth - Px(5), from.y + ImFloor((line - ImGui::GetFontSize()) / 2)}, look::kMuted, block.marker.c_str());
            }
            text(metric::kText, block.quotes ? look::kMuted : look::kText, false);
            break;
        }
        case MarkBlock::Kind::Code: {
            DrawCode(page, "##code", {.lines = &block.lines, .tokens = &block.tokens}, room);
            const ImVec2 to = ImGui::GetItemRectMax();
            std::string whole;
            if (ImGui::IsMouseHoveringRect(from, to))
                for (const std::string& line : block.lines) whole += line + "\n";
            CopyCorner("##copy", from, to, whole);
            break;
        }
        case MarkBlock::Kind::Table: DrawTable(page, block, room, link); break;
        case MarkBlock::Kind::Rule:
            draw->AddRectFilled({from.x, from.y + Px(4)}, {from.x + room, from.y + Px(4) + 1}, look::kLine);
            ImGui::Dummy({0, Px(8)});
            break;
        }
        if (!link.empty()) pressed = std::move(link);
        const float bottom = ImGui::GetCursorScreenPos().y;
        for (int q = 0; q < block.quotes; ++q) draw->AddRectFilled({from.x - indent + Px(kQuoteIndent) * static_cast<float>(q), from.y}, {from.x - indent + Px(kQuoteIndent) * static_cast<float>(q) + Px(3), bottom}, look::kLine);
        ImGui::PopID();
    }
    return pressed;
}

} // namespace uz::editor
