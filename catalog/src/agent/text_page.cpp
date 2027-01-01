#include "agent/text_page.h"
#include <algorithm>
#include <filesystem>
#include <imgui.h>
#include <imgui_internal.h>
#include <utility>
#include <windows.h>

namespace uz::editor {
namespace {

constexpr float kLineOfText = 1.5f;
/// Around code in a sentence.
constexpr float kPlatePadding = 4;
constexpr ImU32 kPlate = IM_COL32(48, 49, 51, 255);
constexpr ImU32 kSelected = IM_COL32(137, 185, 239, 90);
/// How far the page moves in a frame while the mouse selects beyond its edge.
constexpr float kPull = 14;

/// Letters without a space between them, all of one piece, with the spaces after them.
struct Fragment {
    const TextPiece* piece = nullptr;
    const char* begin = nullptr;
    /// Of the letters, and of the spaces after them.
    const char* end = nullptr;
    const char* spaceEnd = nullptr;
    /// Of its first letter in the whole text.
    size_t letter = 0;
    float width = 0;
    float space = 0;
    /// The line may break before it.
    bool canBreak = false;
    /// The author broke the line before it.
    bool isNewLine = false;
    float padLeft = 0;
    float padRight = 0;
    float Width() const { return padLeft + width + padRight; }
};

ImFont* FaceOf(const TextPiece& piece) { return piece.face ? piece.face : GetFonts().body; }
float WidthOf(const TextPiece& piece, const char* begin, const char* end) { return begin == end ? 0 : FaceOf(piece)->CalcTextSizeA(TextPx(piece.size), FLT_MAX, 0, begin, end).x; }
bool IsBlank(char letter) { return letter == ' ' || letter == '\t'; }
const char* NextLetter(const char* at, const char* end) {
    do ++at;
    while (at < end && (static_cast<unsigned char>(*at) & 0xC0) == 0x80);
    return at;
}

std::vector<Fragment> FragmentsOf(std::span<const TextPiece> pieces, bool wraps) {
    std::vector<Fragment> fragments;
    size_t letter = 0;
    bool canBreak = false, isNewLine = false;
    for (const TextPiece& piece : pieces) {
        const char* at = piece.text.data();
        const char* const end = at + piece.text.size();
        const size_t first = fragments.size();
        while (at < end) {
            if (*at == '\n') {
                if (isNewLine) fragments.push_back({&piece, at, at, at, letter, 0, 0, false, true, 0, 0}); // an empty line
                isNewLine = true, canBreak = false;
                ++at, ++letter;
                continue;
            }
            Fragment fragment{&piece, at, at, at, letter, 0, 0, canBreak, isNewLine, 0, 0};
            while (fragment.end < end && *fragment.end != '\n' && !(wraps && IsBlank(*fragment.end))) ++fragment.end;
            fragment.spaceEnd = fragment.end;
            while (fragment.spaceEnd < end && IsBlank(*fragment.spaceEnd)) ++fragment.spaceEnd;
            fragment.width = WidthOf(piece, fragment.begin, fragment.end);
            fragment.space = WidthOf(piece, fragment.end, fragment.spaceEnd);
            canBreak = fragment.spaceEnd > fragment.end, isNewLine = false;
            letter += static_cast<size_t>(fragment.spaceEnd - at);
            at = fragment.spaceEnd;
            fragments.push_back(fragment);
        }
        if (piece.hasPlate && fragments.size() > first) fragments[first].padLeft = fragments.back().padRight = Px(kPlatePadding);
    }
    return fragments;
}

/// Cuts what is wider than a whole line, such as a long path, where the line ends.
void CutLongOnes(std::vector<Fragment>& fragments, float width) {
    for (size_t i = 0; i < fragments.size(); ++i) {
        Fragment& long_ = fragments[i];
        if (long_.Width() <= width) continue;
        const char* cut = NextLetter(long_.begin, long_.end);
        for (const char* next = cut; next < long_.end; cut = next) {
            next = NextLetter(cut, long_.end);
            if (long_.padLeft + WidthOf(*long_.piece, long_.begin, next) > width) break;
        }
        if (cut >= long_.end) continue;
        Fragment rest = long_;
        rest.begin = cut, rest.letter += static_cast<size_t>(cut - long_.begin), rest.canBreak = true, rest.isNewLine = false, rest.padLeft = 0;
        rest.width = WidthOf(*rest.piece, rest.begin, rest.end);
        long_.end = long_.spaceEnd = cut, long_.space = 0, long_.padRight = 0;
        long_.width = WidthOf(*long_.piece, long_.begin, long_.end);
        fragments.insert(fragments.begin() + static_cast<std::ptrdiff_t>(i) + 1, rest);
    }
}

/// Where the lines end: the number of the first fragment of each line, and the end.
std::vector<size_t> LinesFrom(const std::vector<Fragment>& fragments, float width) {
    std::vector<size_t> starts = {0};
    float x = 0;
    for (size_t i = 0; i < fragments.size();) {
        // Fragments of two styles without a space between them are one word.
        size_t end = i + 1;
        float word = fragments[i].Width(), space = fragments[i].space;
        while (end < fragments.size() && !fragments[end].canBreak && !fragments[end].isNewLine) word += space + fragments[end].Width(), space = fragments[end].space, ++end;
        const bool isFull = width > 0 && fragments[i].canBreak && x + word > width + 0.5f;
        if (i && (fragments[i].isNewLine || isFull)) starts.push_back(i), x = 0;
        x += word + space;
        i = end;
    }
    starts.push_back(fragments.size());
    return starts;
}

} // namespace

float ReadingLine(float size) { return ImFloor(Px(size * kLineOfText) * ImGui::GetStyle().FontScaleMain); }

const SlantedFaces& GetSlantedFaces() {
    static const SlantedFaces faces = [] {
        wchar_t windows[MAX_PATH] = {};
        GetWindowsDirectoryW(windows, MAX_PATH);
        const auto load = [&](const char* file, ImFont* fallback) {
            const std::filesystem::path path = std::filesystem::path(windows) / "Fonts" / file;
            std::error_code problem;
            if (!std::filesystem::exists(path, problem)) return fallback;
            ImFontConfig config;
            config.ExtraSizeScale = 1.33f * metric::kText / metric::kLine; // as theme.cpp does for Segoe UI
            ImFont* face = ImGui::GetIO().Fonts->AddFontFromFileTTF(reinterpret_cast<const char*>(path.u8string().c_str()), metric::kLine, &config);
            return face ? face : fallback;
        };
        return SlantedFaces{load("segoeuii.ttf", GetFonts().body), load("seguisbi.ttf", GetFonts().bold)};
    }();
    return faces;
}

// ─── A frame ────────────────────────────────────────────────────────────────

void TextPage::Begin() {
    m_runs.clear();
    m_next = 0;
    m_isOverText = m_isOverLink = false;
    m_isCopying = std::exchange(m_mustCopy, false);
    if (m_isCopying) m_copied.clear(), m_lastCopied = 0;
}

void TextPage::StartPart(uint32_t part) { m_next = (uint64_t{part} + 1) << 24; }

void TextPage::SelectAll() { m_from = {}, m_to = {UINT64_MAX, 0}; }

void TextPage::End() {
    if (m_isCopying && std::exchange(m_isQuote, false)) m_quote = m_copied;
    else if (m_isCopying && !m_copied.empty()) ImGui::SetClipboardText(m_copied.c_str());
    m_isCopying = false;
    FollowMouse();
}

TextPage::Place TextPage::PlaceAt(ImVec2 point) const {
    const Run* nearest = nullptr;
    float best = FLT_MAX;
    for (const Run& run : m_runs) {
        const float below = std::max(run.from.y - point.y, point.y - run.to.y), beside = std::max(run.from.x - point.x, point.x - run.to.x);
        const float distance = std::max(below, 0.0f) * 100 + std::max(beside, 0.0f); // the line counts before the column
        if (distance < best) best = distance, nearest = &run;
    }
    if (!nearest) return {};
    const char* const begin = nearest->text.data();
    const char* const end = begin + nearest->text.size();
    float x = nearest->from.x;
    for (const char* at = begin; at < end;) {
        const char* next = NextLetter(at, end);
        const float width = nearest->face->CalcTextSizeA(nearest->size, FLT_MAX, 0, at, next).x;
        if (point.x < x + width * 0.5f) return {nearest->start.text, nearest->start.letter + static_cast<size_t>(at - begin)};
        x += width, at = next;
    }
    return {nearest->start.text, nearest->start.letter + nearest->text.size()};
}

void TextPage::SelectWord(Place place) {
    const auto isPart = [](char letter) { return std::isalnum(static_cast<unsigned char>(letter)) || letter == '_' || static_cast<unsigned char>(letter) >= 0x80; };
    for (const Run& run : m_runs) {
        if (run.start.text != place.text || place.letter < run.start.letter || place.letter > run.start.letter + run.text.size()) continue;
        size_t from = place.letter - run.start.letter, to = from;
        while (from > 0 && isPart(run.text[from - 1])) --from;
        while (to < run.text.size() && isPart(run.text[to])) ++to;
        if (from == to) continue;
        m_from = {place.text, run.start.letter + from}, m_to = {place.text, run.start.letter + to};
        return;
    }
}

void TextPage::FollowMouse() {
    const bool isHere = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    if (isHere && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsAnyItemHovered()) {
        const Place place = PlaceAt(mouse);
        if (ImGui::GetIO().KeyShift && HasSelection()) m_to = place;
        else m_from = m_to = place;
        m_isSelecting = !m_runs.empty();
        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) SelectWord(place), m_isSelecting = false;
    }
    if (m_isSelecting && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) m_isSelecting = false;
    if (m_isSelecting && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 2)) {
        m_to = PlaceAt(mouse);
        const float top = ImGui::GetWindowPos().y, bottom = top + ImGui::GetWindowHeight();
        if (mouse.y < top) ImGui::SetScrollY(ImGui::GetScrollY() - Px(kPull));
        if (mouse.y > bottom) ImGui::SetScrollY(ImGui::GetScrollY() + Px(kPull));
    }
    if (m_isSelecting || (isHere && m_isOverText && !ImGui::IsAnyItemHovered())) ImGui::SetMouseCursor(m_isOverLink && !m_isSelecting ? ImGuiMouseCursor_Hand : ImGuiMouseCursor_TextInput);
    if (HasSelection() && !ImGui::GetIO().WantTextInput && ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_C)) Copy();
}

// ─── Text ───────────────────────────────────────────────────────────────────

std::string TextPage::Draw(std::span<const TextPiece> pieces, float width, float lineHeight) {
    const uint64_t number = m_next++;
    const char* const join = std::exchange(m_join, "\n");
    std::vector<Fragment> fragments = FragmentsOf(pieces, width > 0);
    if (width > 0) CutLongOnes(fragments, width);
    const std::vector<size_t> lines = LinesFrom(fragments, width);
    if (lineHeight <= 0) lineHeight = ReadingLine(pieces.empty() ? metric::kText : pieces.front().size);
    const auto [first, last] = std::minmax(m_from, m_to);
    const ImVec2 origin = ImGui::GetCursorScreenPos(), mouse = ImGui::GetIO().MousePos;
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImRect clip = ImGui::GetCurrentWindow()->ClipRect;
    std::string pressed, taken;
    float widest = 0;

    for (size_t line = 0; line + 1 < lines.size(); ++line) {
        const float top = origin.y + static_cast<float>(line) * lineHeight;
        const bool isSeen = top < clip.Max.y && top + lineHeight > clip.Min.y;
        float x = origin.x;
        for (size_t i = lines[line]; i < lines[line + 1];) {
            // Neighbours of one piece are drawn at once.
            size_t end = i + 1;
            while (end < lines[line + 1] && fragments[end].piece == fragments[i].piece) ++end;
            const Fragment &from = fragments[i], &to = fragments[end - 1];
            const TextPiece& piece = *from.piece;
            const bool endsLine = end == lines[line + 1];
            const char* const stop = endsLine && width > 0 ? to.end : to.spaceEnd;
            const float inner = WidthOf(piece, from.begin, stop), left = x + from.padLeft;
            const ImVec2 a{left, top}, b{left + inner, top + lineHeight};
            const Place start{number, from.letter};
            const size_t length = static_cast<size_t>(to.spaceEnd - from.begin);
            // The part of it that is selected, by letters.
            const size_t markFrom = first > start ? (first.text == number ? std::min(first.letter - start.letter, length) : length) : 0;
            const size_t markTo = last.text > number ? length : last.text == number && last.letter > start.letter ? std::min(last.letter - start.letter, length) : 0;
            const bool isMarked = HasSelection() && markTo > markFrom;
            const Place lineEnd{number, from.letter - (from.letter ? 1 : 0)};
            if (m_isCopying && from.isNewLine && from.letter && i == lines[line] && first <= lineEnd && last > lineEnd) taken += "\n";
            if (isMarked && m_isCopying) taken.append(from.begin + markFrom, from.begin + markTo);
            if (isSeen) {
                ImFont* face = FaceOf(piece);
                const float size = TextPx(piece.size), y = top + ImFloor((lineHeight - size) * 0.5f);
                if (piece.hasPlate) draw->AddRectFilled({a.x - from.padLeft, y - Px(1)}, {b.x + to.padRight, y + size + Px(1)}, kPlate, Px(3));
                if (isMarked) {
                    const char* const markEnd = std::min(from.begin + markTo, stop);
                    const float markLeft = left + WidthOf(piece, from.begin, std::min(from.begin + markFrom, stop));
                    draw->AddRectFilled({markLeft, top}, {std::max(left + WidthOf(piece, from.begin, markEnd), markLeft + Px(2)), b.y}, kSelected);
                }
                const bool isOver = mouse.x >= a.x && mouse.x < b.x && mouse.y >= a.y && mouse.y < b.y && ImGui::IsWindowHovered();
                const bool isLink = !piece.link.empty();
                draw->AddText(face, size, {left, y}, piece.tint, from.begin, stop);
                if (piece.isStruck) draw->AddRectFilled({left, y + size * 0.55f}, {b.x, y + size * 0.55f + Px(1)}, piece.tint);
                if (isLink && isOver) draw->AddRectFilled({left, y + size - Px(2)}, {b.x, y + size - Px(1)}, piece.tint);
                m_isOverText |= isOver, m_isOverLink |= isOver && isLink;
                if (isLink && isOver && ImGui::IsMouseReleased(ImGuiMouseButton_Left) && !HasSelection() && !ImGui::IsAnyItemHovered()) pressed = piece.link;
                m_runs.push_back({start, std::string(from.begin, stop), a, b, face, size});
            }
            x = left + inner + to.padRight;
            i = end;
        }
        widest = std::max(widest, x - origin.x);
    }
    if (!taken.empty()) {
        if (m_lastCopied) m_copied += m_lastCopied >> 24 == number >> 24 ? join : "\n\n";
        m_copied += taken;
        m_lastCopied = number;
    }
    const float height = static_cast<float>(std::max<size_t>(lines.size() - 1, 1)) * lineHeight;
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0));
    ImGui::Dummy({widest, height});
    ImGui::PopStyleVar();
    return pressed;
}

} // namespace uz::editor
