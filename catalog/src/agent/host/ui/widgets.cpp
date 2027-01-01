#include "ui/widgets.h"
#include "ui/icons.h"
#include "ui/item_names.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <imgui_internal.h>
#include <imgui_stdlib.h>

namespace uz::editor {
namespace {

/// Part of a row that the name of a value takes, when no name needs more.
constexpr float kLabelShare = 0.42f;
/// What a place, a rotation or a scale needs to be read.
constexpr float kThreeNumbers = 156;
/// Where the lines of a tooltip break.
constexpr float kTooltipWidth = 340;

/// Kept by each window, whatever the row that asks for it.
ImGuiID WidestLabel() { return ImHashStr("widest label", 0, ImGui::GetCurrentWindow()->ID); }

float ToScreen(float linear) { return linear <= 0.0031308f ? linear * 12.92f : 1.055f * std::pow(linear, 1 / 2.4f) - 0.055f; }
float ToLinear(float seen) { return seen <= 0.04045f ? seen / 12.92f : std::pow((seen + 0.055f) / 1.055f, 2.4f); }

} // namespace

bool Matches(std::string_view text, std::string_view query) {
    const auto equal = [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); };
    return query.empty() || !std::ranges::search(text, query, equal).empty();
}

void Tooltip(const char* text) {
    NameItem(text);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled) && ImGui::BeginTooltip()) {
        ImGui::PushTextWrapPos(Px(kTooltipWidth));
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

FieldRow::FieldRow() : m_window(ImGui::GetCurrentWindow()) { ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(Px(8), (Px(metric::kField) - ImGui::GetFontSize()) * 0.5f)); }
FieldRow::~FieldRow() {
    IM_ASSERT_USER_ERROR(ImGui::GetCurrentWindow() == m_window, "A FieldRow lives longer than its window");
    ImGui::PopStyleVar();
}

bool IconButton(const char* id, const char* icon, const char* tooltip, bool active, bool enabled, float width) {
    ImGui::PushID(id);
    ImGui::BeginDisabled(!enabled);
    ImGui::PushStyleColor(ImGuiCol_Button, active ? color::kSelection : IM_COL32_BLACK_TRANS);
    ImGui::PushStyleColor(ImGuiCol_Text, active ? color::kAccent : color::kMuted);
    const float side = Px(metric::kAction);
    ImGuiWindowTempData& place = ImGui::GetCurrentWindow()->DC;
    if (place.IsSameLine && place.CursorPos.y == place.CursorPosPrevLine.y) ImGui::SetCursorPosY(ImGui::GetCursorPosY() + std::max(0.0f, ImFloor((place.CurrLineSize.y - side) * 0.5f)));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, Px(metric::kCorner));
    // ImGui would make the line higher to put the icon on the base of the text, and the next button would be lower than this one.
    const float base = std::exchange(place.CurrLineTextBaseOffset, 0.0f);
    const bool pressed = ImGui::Button(icon, {std::max(side, width), side});
    place.PrevLineTextBaseOffset = std::max(place.PrevLineTextBaseOffset, base);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
    ImGui::EndDisabled();
    Tooltip(tooltip);
    ImGui::PopID();
    return pressed;
}

bool Checkbox(const char* label, bool* value) {
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1);
    ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(74, 75, 77, 255));
    // ImGui makes the box as high as the text with its padding, and it has to be 18 in the middle of a row.
    const float row = ImGui::GetFrameHeight(), padding = (Px(metric::kCheckbox) - ImGui::GetFontSize()) * 0.5f, top = ImGui::GetCursorPosY();
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(padding, padding));
    ImGui::SetCursorPosY(top + (row - Px(metric::kCheckbox)) * 0.5f);
    const bool changed = ImGui::Checkbox(label, value);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    return changed;
}

bool TextButton(const char* icon, const char* text, bool primary, float width) {
    if (primary) {
        ImGui::PushStyleColor(ImGuiCol_Button, color::kAccent);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32_WHITE);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(205, 205, 205, 255));
        ImGui::PushStyleColor(ImGuiCol_Text, color::kBackground);
    }
    const std::string label = Labeled(icon, text);
    const FieldRow field;
    const bool pressed = ImGui::Button(label.c_str(), {width, 0});
    if (primary) ImGui::PopStyleColor(4);
    return pressed;
}

namespace {
constexpr float kArrowPadding = 3;
}

float SplitButtonWidth(const char* image, const std::string& text) {
    return ImGui::CalcTextSize(Labeled(image, text).c_str()).x + ImGui::CalcTextSize(icon::kChevronDown).x + 2 * (ImGui::GetStyle().FramePadding.x + Px(kArrowPadding));
}

bool SplitButton(const char* id, const char* image, const std::string& text, const char* tooltip, const char* menuTooltip) {
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32_BLACK_TRANS);
    const bool pressed = ImGui::Button((Labeled(image, text) + "###" + id).c_str());
    Tooltip(tooltip);
    ImGui::SameLine();
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(Px(kArrowPadding), ImGui::GetStyle().FramePadding.y));
    if (ImGui::Button((std::string(icon::kChevronDown) + "###menu" + id).c_str())) ImGui::OpenPopup(id);
    ImGui::PopStyleVar();
    Tooltip(menuTooltip);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    return pressed;
}

bool SearchField(const char* id, const char* hint, std::string& text, float width) {
    ImGui::PushID(id);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImGuiStyle& style = ImGui::GetStyle();
    ImGui::SetNextItemWidth(width);
    const FieldRow field;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(Px(6 + metric::kTwistie), style.FramePadding.y));
    const bool changed = ImGui::InputTextWithHint("##search", hint, &text, ImGuiInputTextFlags_EscapeClearsAll);
    ImGui::PopStyleVar();
    ImGui::GetWindowDrawList()->AddText({origin.x + Px(6), origin.y + style.FramePadding.y}, color::kFaint, icon::kSearch);
    ImGui::PopID();
    return changed;
}

bool BeginPanel(const char* title, bool* open) {
    // Without the flag, the last panel drawn takes the focus and its tab comes to the front when the document changes.
    PushPanelTitle();
    const bool isVisible = ImGui::Begin(title, open, ImGuiWindowFlags_NoFocusOnAppearing);
    NameRow("");
    PopPanelTitle();
    return isVisible;
}

void PushPanelTitle() {
    PushText(GetFonts().bold, metric::kSmallText);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(Px(metric::kCorner), (Px(metric::kPanelTitle) - ImGui::GetFontSize()) * 0.5f));
}

void PopPanelTitle() {
    ImGui::PopStyleVar();
    ImGui::PopFont();
}

namespace {

/// The arrow of a tree or section, in the 16 pixels from `x`.
void DrawTwistie(float x, float top, float height, bool isOpen, ImU32 tint) {
    ImGui::GetWindowDrawList()->AddText({x, top + (height - ImGui::GetFontSize()) * 0.5f}, tint, isOpen ? icon::kChevronDown : icon::kChevronRight);
}

} // namespace

bool Section(const char* title) {
    ImGui::GetStateStorage()->SetBool(ImGui::GetCurrentWindow()->ID, true); // for the names of the values under it
    const ImVec2 from = ImGui::GetCursorScreenPos();
    const float height = Px(metric::kRow);
    const bool isFirst = ImGui::GetCursorPosY() <= ImGui::GetCursorStartPos().y;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(Px(2), (height - ImGui::GetFontSize()) * 0.5f));
    ImGui::PushStyleColor(ImGuiCol_Header, IM_COL32_BLACK_TRANS);
    ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32_BLACK_TRANS);
    const bool open = ImGui::CollapsingHeader(title, ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap);
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    if (!isFirst) draw->AddRectFilled(from, {from.x + ImGui::GetItemRectMax().x - ImGui::GetItemRectMin().x - Px(metric::kMargin), from.y + 1}, color::kLine);
    DrawTwistie(from.x, from.y, height, open, color::kText);
    PushText(GetFonts().bold, metric::kSmallText);
    draw->AddText({from.x + Px(metric::kSectionText), from.y + (height - ImGui::GetFontSize()) * 0.5f}, color::kText, title, ImGui::FindRenderedTextEnd(title));
    ImGui::PopFont();
    return open;
}

bool TreeRow(const char* id, const char* icon, const char* text, ImU32 tint, ImGuiTreeNodeFlags flags) {
    const ImVec2 from = ImGui::GetCursorScreenPos();
    const float height = Px(metric::kRow);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(Px(2), (height - ImGui::GetFontSize()) * 0.5f));
    ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32_BLACK_TRANS);
    const bool open = ImGui::TreeNodeEx(id, flags | ImGuiTreeNodeFlags_FramePadding, "%s", "");
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    NameItem(text);
    if (!(flags & ImGuiTreeNodeFlags_Leaf)) DrawTwistie(from.x, from.y, height, open, color::kMuted);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float y = from.y + (height - ImGui::GetFontSize()) * 0.5f;
    float x = from.x + Px(metric::kTwistie);
    if (*icon) draw->AddText({x, y}, tint, icon), x += Px(metric::kTwistie);
    draw->AddText({x, y}, tint, text);
    return open;
}

namespace {

/// From the edge of a menu to its text. The highlight of a row goes kGap from the edge.
constexpr float kMenuPadding = metric::kWideMargin;

struct MenuPadding {
    MenuPadding() {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Px(kMenuPadding), Px(metric::kCorner)));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(Px(metric::kMargin), ImGui::GetStyle().ItemSpacing.y)); // between an icon and its text
    }
    ~MenuPadding() { ImGui::PopStyleVar(2); }
};

} // namespace

bool BeginMenuPopup(const char* id) {
    const MenuPadding padding;
    return ImGui::BeginPopup(id);
}

bool BeginContextMenu(const char* id) {
    const MenuPadding padding;
    return ImGui::BeginPopupContextItem(id);
}

bool BeginMenuOf(const char* name) {
    const MenuPadding padding;
    return ImGui::BeginMenu(name);
}

bool MenuEntry(const char* label, const char* icon, const char* keys, bool selected, bool enabled) {
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(2 * Px(kMenuPadding - metric::kGap), Px(metric::kMenuRow) - ImGui::GetFontSize()));
    const bool pressed = ImGui::MenuItemEx(label, icon, keys, selected, enabled);
    ImGui::PopStyleVar();
    return pressed;
}

void Tinted(const char* text, ImU32 tint) {
    ImGui::PushStyleColor(ImGuiCol_Text, tint);
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
}

void Muted(const char* text) { Tinted(text, color::kMuted); }

void SectionNote(const char* text) {
    ImGui::Indent(Px(metric::kSectionText));
    ImGui::PushTextWrapPos(0);
    Muted(text);
    ImGui::PopTextWrapPos();
    ImGui::Unindent(Px(metric::kSectionText));
}

float LabelColumn() {
    const float width = ImGui::GetContentRegionAvail().x, widest = ImGui::GetStateStorage()->GetFloat(WidestLabel());
    return ImFloor(std::max(width * kLabelShare, std::min(widest + Px(metric::kSectionText + metric::kGap), width - Px(kThreeNumbers))));
}

void FitLabels(float widest) { ImGui::GetStateStorage()->SetFloat(WidestLabel(), widest); }

void FieldLabel(const char* name) {
    NameRow(name);
    const float left = ImGui::GetCursorPosX(), column = LabelColumn();
    const float indent = ImGui::GetStateStorage()->GetBool(ImGui::GetCurrentWindow()->ID) ? Px(metric::kSectionText) : 0;
    ImGui::SetCursorPosX(left + indent);
    ImGui::AlignTextToFramePadding();
    ClippedText(name, column - indent - Px(metric::kGap), color::kMuted);
    ImGui::SameLine(left + column);
    ImGui::SetNextItemWidth(-1);
}

void ReadOnlyField(const char* name, const char* value) {
    FieldLabel(name);
    ImGui::AlignTextToFramePadding();
    ClippedText(value, ImGui::GetContentRegionAvail().x, color::kText);
}

bool BeginSelect(const char* id, const char* shown, ImGuiComboFlags flags) {
    const ImVec2 from = ImGui::GetCursorScreenPos();
    const float width = ImGui::CalcItemWidth(), arrow = Px(metric::kTwistie);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, Px(metric::kGap)));
    const bool isOpen = ImGui::BeginCombo(id, "", flags | ImGuiComboFlags_NoArrowButton);
    ImGui::PopStyleVar();
    if (!isOpen) NameItem(id); // ImGui tells no name of a combo
    // The list is a window of its own, and the field is in the one below it.
    ImGuiWindow* window = isOpen ? ImGui::GetCurrentWindow()->ParentWindow : ImGui::GetCurrentWindow();
    if (window->SkipItems) return isOpen;
    const float height = ImGui::GetFrameHeight(), y = from.y + (height - ImGui::GetFontSize()) * 0.5f;
    const float left = from.x + ImGui::GetStyle().FramePadding.x, right = from.x + width - arrow;
    ImGui::RenderTextEllipsis(window->DrawList, {left, y}, {right, y + ImGui::GetFontSize()}, right, shown, nullptr, nullptr);
    window->DrawList->AddText({right + Px(3), y}, ImGui::GetColorU32(color::kMuted), icon::kChevronDown);
    return isOpen;
}

bool Dropdown(const char* id, const char* icon, int& choice, const std::vector<std::string>& options, const char* tooltip, bool showsText) {
    ImGui::PushID(id);
    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32_BLACK_TRANS);
    const std::string& current = options[static_cast<size_t>(choice)];
    const std::string label = (!*icon ? current : showsText ? Labeled(icon, current) : icon) + std::string("  ") + icon::kChevronDown;
    if (ImGui::Button(label.c_str())) ImGui::OpenPopup("##options");
    ImGui::PopStyleColor();
    Tooltip(tooltip);
    const int before = choice;
    if (BeginMenuPopup("##options")) {
        int index = 0;
        for (const std::string& option : options) {
            if (ImGui::MenuItem(option.c_str(), nullptr, index == choice)) choice = index;
            ++index;
        }
        ImGui::EndPopup();
    }
    ImGui::PopID();
    return choice != before;
}

bool ColorField(const char* id, std::array<float, 3>& color, bool isBright) {
    float seen[3];
    for (size_t i = 0; i < 3; ++i) seen[i] = ToScreen(color[i]);
    if (!ImGui::ColorEdit3(id, seen, isBright ? ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float : 0)) return false;
    for (size_t i = 0; i < 3; ++i) color[i] = std::round(ToLinear(std::max(seen[i], 0.0f)) * 10000) / 10000;
    return true;
}

ImU32 ColorOnScreen(const std::array<float, 3>& color) { return ImGui::ColorConvertFloat4ToU32({ToScreen(color[0]), ToScreen(color[1]), ToScreen(color[2]), 1}); }

void Plate(ImVec2 from, ImVec2 size) {
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(from, {from.x + size.x, from.y + size.y}, IM_COL32(28, 28, 28, 235), Px(4));
    draw->AddRect(from, {from.x + size.x, from.y + size.y}, color::kLine, Px(4));
}

int TabRow(const char* id, int current, std::initializer_list<const char*> names) {
    ImGui::PushID(id);
    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32_BLACK_TRANS);
    int index = 0;
    for (const char* name : names) {
        if (index) ImGui::SameLine(0, Px(4));
        ImGui::PushStyleColor(ImGuiCol_Text, index == current ? color::kText : color::kMuted);
        if (ImGui::Button(name)) current = index;
        ImGui::PopStyleColor();
        const ImVec2 from = ImGui::GetItemRectMin(), to = ImGui::GetItemRectMax();
        if (index == current) ImGui::GetWindowDrawList()->AddRectFilled({from.x + Px(6), to.y - Px(2)}, {to.x - Px(6), to.y}, color::kAccent);
        ++index;
    }
    ImGui::PopStyleColor();
    ImGui::PopID();
    return current;
}

std::string Labeled(const char* icon, std::string_view text) { return std::string(icon) + "  " + std::string(text); }

std::string Quoted(std::string_view text) {
    std::string result = "\"";
    for (const char letter : text) {
        if (letter == '"' || letter == '\\') result += '\\';
        if (letter == '\n') result += "\\n";
        else if (static_cast<unsigned char>(letter) >= ' ') result += letter;
    }
    return result + "\"";
}

void EmptyState(const char* icon, const char* title, const char* detail) {
    const ImVec2 area = ImGui::GetContentRegionAvail();
    const float top = ImGui::GetCursorPosY() + std::max(0.0f, (area.y - Px(80)) * 0.4f);
    const auto line = [&](const char* text, float y, ImU32 tint) {
        const float width = std::min(ImGui::CalcTextSize(text).x, area.x);
        ImGui::SetCursorPos({ImGui::GetStyle().WindowPadding.x + (area.x - width) * 0.5f, top + y});
        ClippedText(text, area.x, tint);
    };
    line(icon, 0, color::kFaint);
    line(title, Px(24), color::kText);
    line(detail, Px(44), color::kMuted);
}

void ClippedText(const char* text, float width, ImU32 tint) {
    const float baseline = ImGui::GetCurrentWindow()->DC.CurrLineTextBaseOffset; // set by AlignTextToFramePadding
    ImVec2 from = ImGui::GetCursorScreenPos();
    from.y += baseline;
    const ImVec2 size = ImGui::CalcTextSize(text);
    ImGui::PushStyleColor(ImGuiCol_Text, tint);
    ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(), from, {from.x + width, from.y + size.y}, from.x + width, text, nullptr, &size);
    ImGui::PopStyleColor();
    ImGui::Dummy({std::min(width, size.x), size.y + baseline});
    if (size.x > width) Tooltip(text);
}

void AlignRight(float width) {
    ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - width));
}

Crop FillCrop(float pictureWidth, float pictureHeight, ImVec2 area) {
    const float wanted = area.x / std::max(area.y, 1.0f);
    const float actual = pictureWidth / pictureHeight;
    const float u = actual > wanted ? wanted / actual : 1.0f;
    const float v = actual > wanted ? 1.0f : actual / wanted;
    return {{(1 - u) * 0.5f, (1 - v) * 0.5f}, {(1 + u) * 0.5f, (1 + v) * 0.5f}};
}

bool BeginDialog(const char* title) {
    if (!ImGui::IsPopupOpen(title)) ImGui::OpenPopup(title);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, {0.5f, 0.5f});
    ImGui::SetNextWindowSize({Px(560), 0});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Px(metric::kDialogMargin), Px(metric::kDialogMargin)));
    return ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
}

} // namespace uz::editor
