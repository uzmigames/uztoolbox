#pragma once
#include "agent/look.h"
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace uz::editor {

/// A stretch of text in one style.
struct TextPiece {
    std::string_view text = {};
    ImU32 tint = look::kText;
    /// The face of the text around it when it is nullptr.
    ImFont* face = nullptr;
    float size = metric::kText;
    /// Over a plate, as code is inside a sentence.
    bool hasPlate = false;
    bool isStruck = false;
    /// Address or file. The text is a link then.
    std::string_view link = {};
};

/// The text of a conversation on the screen, in any styles, that the mouse selects across paragraphs and cards.
///
/// What is out of sight is not drawn, so to copy a long selection everything is drawn once more in the next frame, and
/// each text gives the part of it that is selected.
class TextPage {
public:
    /// Around everything that is drawn in a frame, in the window that scrolls.
    void Begin();
    void End();
    /// The texts that follow belong to this part of the page. The selection finds them again by it.
    void StartPart(uint32_t part);
    /// Everything has to be drawn in this frame, also what is out of sight.
    bool IsCopying() const { return m_isCopying; }

    /// Draws text at the cursor, wrapped at `width`, or in one line without it. Returns the link that was pressed.
    std::string Draw(std::span<const TextPiece> pieces, float width = 0, float lineHeight = 0);
    std::string Draw(std::initializer_list<TextPiece> pieces, float width = 0, float lineHeight = 0) { return Draw(std::span(pieces.begin(), pieces.size()), width, lineHeight); }
    /// What stands between the text of now and the one before when both are copied, usually a new line.
    void Join(const char* text) { m_join = text; }

    /// The marked text goes to the clipboard, a moment later.
    void Copy() { m_mustCopy = HasSelection(); }
    /// The marked text goes to TakeQuote instead, for the person to write about it.
    void Quote() { m_mustCopy = m_isQuote = HasSelection(); }
    std::string TakeQuote() { return std::exchange(m_quote, {}); }
    void SelectAll();
    void Clear() { m_from = m_to = {}; }
    bool HasSelection() const { return m_from != m_to; }
    /// The text that the last copy took, for the checks.
    const std::string& Copied() const { return m_copied; }

private:
    /// A place in the text: the part and the number of the text inside of it, and the letter.
    struct Place {
        uint64_t text = 0;
        size_t letter = 0;
        auto operator<=>(const Place&) const = default;
    };
    /// Letters in one line and one style, as they were drawn.
    struct Run {
        Place start;
        std::string text;
        ImVec2 from;
        ImVec2 to;
        ImFont* face = nullptr;
        float size = 0;
    };
    Place PlaceAt(ImVec2 point) const;
    void FollowMouse();
    void SelectWord(Place place);

    std::vector<Run> m_runs;
    Place m_from;
    Place m_to;
    uint64_t m_next = 0;
    bool m_isSelecting = false;
    bool m_isOverText = false;
    bool m_isOverLink = false;
    bool m_mustCopy = false;
    bool m_isCopying = false;
    bool m_isQuote = false;
    std::string m_copied;
    std::string m_quote;
    uint64_t m_lastCopied = 0;
    const char* m_join = "\n";
};

/// Height of a line of text that is read, 1.5 times its size as in the extension.
float ReadingLine(float size = metric::kText);
/// Slanted faces, loaded when the first text needs them.
struct SlantedFaces {
    ImFont* normal = nullptr;
    ImFont* bold = nullptr;
};
const SlantedFaces& GetSlantedFaces();

} // namespace uz::editor
