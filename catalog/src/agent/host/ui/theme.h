#pragma once
#include <imgui.h>

namespace uz::editor {

/// Neutral greys, colour only where it means something. The blocks are lighter than what is behind them.
namespace color {
inline constexpr ImU32 kTitle = IM_COL32(18, 19, 20, 255);
inline constexpr ImU32 kBackground = IM_COL32(18, 19, 20, 255);
inline constexpr ImU32 kPanel = IM_COL32(25, 26, 27, 255);
/// Behind the document tabs.
inline constexpr ImU32 kStrip = IM_COL32(32, 33, 34, 255);
/// Edge of a block.
inline constexpr ImU32 kEdge = IM_COL32(40, 41, 42, 255);
inline constexpr ImU32 kSurface = IM_COL32(37, 38, 39, 255);
inline constexpr ImU32 kField = IM_COL32(18, 19, 20, 255);
inline constexpr ImU32 kLine = IM_COL32(50, 51, 52, 255);
inline constexpr ImU32 kSelection = IM_COL32(52, 53, 55, 255);
inline constexpr ImU32 kHover = IM_COL32(43, 44, 46, 255);
inline constexpr ImU32 kText = IM_COL32(229, 229, 229, 255);
inline constexpr ImU32 kMuted = IM_COL32(160, 160, 160, 255);
inline constexpr ImU32 kFaint = IM_COL32(128, 128, 128, 255);
inline constexpr ImU32 kAccent = IM_COL32(238, 238, 238, 255);
inline constexpr ImU32 kCyan = IM_COL32(122, 203, 211, 255);
inline constexpr ImU32 kBlue = IM_COL32(137, 185, 239, 255);
inline constexpr ImU32 kGold = IM_COL32(228, 187, 117, 255);
inline constexpr ImU32 kRed = IM_COL32(231, 148, 142, 255);
inline constexpr ImU32 kGreen = IM_COL32(134, 200, 142, 255);
} // namespace color

/// Sizes and places of VS Code 1.151, read from its own style sheets, in pixels at 100 percent. Every panel uses these
/// and no other number for a text, an icon, a row or a margin.
namespace metric {
inline constexpr float kText = 13;      ///< body, lists, menus, buttons, fields
inline constexpr float kSmallText = 12; ///< titles of sections, tabs of the panel, title bar, status bar
inline constexpr float kTinyText = 11;  ///< notes and details of a row
inline constexpr float kBadgeText = 10;
inline constexpr float kHeading = 18; ///< of a page, such as a plugin
inline constexpr float kTitleText = 26; ///< of a whole screen, such as the first one and the settings
inline constexpr float kCodeText = 14;
inline constexpr float kLine = 18; ///< a line of text of 13, 1.4 times its size
inline constexpr float kIcon = 16; ///< beside a text of 13
inline constexpr float kRow = 22;     ///< a row of a list or tree, the header of a section, a field in a row
inline constexpr float kField = 26;   ///< a button or field that stands alone
inline constexpr float kPanelTitle = 32;
inline constexpr float kTabs = 36;    ///< the documents, a tab of 28 with 4 above and below
inline constexpr float kPath = 22;    ///< the row of the path under them
inline constexpr float kMenuRow = 24;
inline constexpr float kTitleBar = 35;
inline constexpr float kStatusBar = 28; ///< a row of 22 with 2 above it and 4 below
inline constexpr float kAction = 22;  ///< a button with only an icon: the icon and 3 at each side
inline constexpr float kCheckbox = 18;
inline constexpr float kIndent = 8;   ///< of each level of a tree
inline constexpr float kTwistie = 22; ///< column of the arrow of a tree, with the space after it
inline constexpr float kSectionText = 20; ///< where the title of a section starts, after its arrow
inline constexpr float kScrollbar = 10;
inline constexpr float kGap = 4;     ///< between two controls
inline constexpr float kMargin = 8;  ///< from the edge of a panel
inline constexpr float kWideMargin = 12;
inline constexpr float kDialogMargin = 16;
inline constexpr float kSmallCorner = 4; ///< buttons, fields, rows
inline constexpr float kCorner = 6;
inline constexpr float kLargeCorner = 8; ///< blocks, menus, dialogs
} // namespace metric

struct Fonts {
    ImFont* body = nullptr;
    ImFont* bold = nullptr;
    ImFont* mono = nullptr;
};
const Fonts& GetFonts();

/// Draws with the letters, colours and sizes of the assistant as long as it lives, and gives the style of the catalogue back.
class ThemeScope {
public:
    explicit ThemeScope(float scale);
    ~ThemeScope();
    ThemeScope(const ThemeScope&) = delete;
    ThemeScope& operator=(const ThemeScope&) = delete;

private:
    ImGuiStyle m_before;
};

/// Size in pixels for a length given at 100 percent scale.
float Px(float length);
/// Size to give to ImDrawList::AddText for a text of `size` pixels, which also follows the setting of the text size.
/// ImGui counts the whole line and a style sheet only the letter, so the two numbers are not the same.
float TextPx(float size);
/// Text of `size` pixels, one of `metric`, until ImGui::PopFont. The face of now when it is nullptr.
void PushText(ImFont* face, float size);

} // namespace uz::editor
