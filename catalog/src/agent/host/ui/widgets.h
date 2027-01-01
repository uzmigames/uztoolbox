#pragma once
#include "ui/theme.h"
#include <array>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace uz::editor {

/// Corner of the pictures in a grid.
inline constexpr float kTileRounding = metric::kCorner;
/// True when `text` contains `query`, ignoring case. An empty query matches everything.
bool Matches(std::string_view text, std::string_view query);

/// Checkbox with an edge, so that an empty one is seen over a block.
bool Checkbox(const char* label, bool* value);

/// While it lives, the buttons and fields are 26 high, as VS Code has those that are not inside a row. It ends in the window where it began:
/// give it a block of its own before `EndPopup` or `EndMenu`. One that lives longer is told as an error of the drawing (`Host::DrawingErrors`).
struct FieldRow {
    FieldRow();
    ~FieldRow();
    FieldRow(const FieldRow&) = delete;
    FieldRow& operator=(const FieldRow&) = delete;

private:
    const void* m_window; ///< Where it began. ImGui itself misses the mistake in a menu, whose own padding hides it.
};

/// Square button with only an icon, in the middle of what is already on the line. The tooltip is its name, so it is required.
/// With a width it takes a text too.
bool IconButton(const char* id, const char* icon, const char* tooltip, bool active = false, bool enabled = true, float width = 0);
/// Button with icon and text.
bool TextButton(const char* icon, const char* text, bool primary = false, float width = 0);
/// Button with text, and an arrow at its side that opens the popup "id". Returns true when the button itself is pressed.
bool SplitButton(const char* id, const char* image, const std::string& text, const char* tooltip, const char* menuTooltip);
/// What it takes with the padding of now, to put it against the right side.
float SplitButtonWidth(const char* image, const std::string& text);
bool SearchField(const char* id, const char* hint, std::string& text, float width);
/// Begins a panel that docks. `open` is the flag behind its close button, nullptr for a panel that stays.
bool BeginPanel(const char* title, bool* open);
/// Size of the title of a panel, around what draws the bar that holds it.
void PushPanelTitle();
void PopPanelTitle();
/// Where the values begin, from the left of a row. The names take their part of the row, or what FitLabels asked for.
float LabelColumn();
/// The panel makes room for names as wide as this, as far as three numbers still fit beside them.
void FitLabels(float widest);
/// Name of a value on the left, under the title of its section when the panel has sections; the next control fills the rest of the line.
void FieldLabel(const char* name);
/// Same, for a value that is only read.
void ReadOnlyField(const char* name, const char* value);
void Tinted(const char* text, ImU32 tint);
/// Field with a list of choices, with the same arrow as the rest. Ends with ImGui::EndCombo when it returns true.
bool BeginSelect(const char* id, const char* shown, ImGuiComboFlags flags = 0);
/// Button that opens a list of options over it.
bool Dropdown(const char* id, const char* icon, int& choice, const std::vector<std::string>& options, const char* tooltip, bool showsText = true);
/// A color in linear light, as the files have it, chosen as people see it. A bright one can go above 1.
bool ColorField(const char* id, std::array<float, 3>& color, bool isBright);
/// The same color as it appears on the screen.
ImU32 ColorOnScreen(const std::array<float, 3>& color);
/// Dark plate behind controls drawn over a picture.
void Plate(ImVec2 from, ImVec2 size);
/// Row of tabs inside a panel. Changes and returns the chosen one.
int TabRow(const char* id, int current, std::initializer_list<const char*> names);
/// Joins icon and text for buttons, tabs and entries of lists.
std::string Labeled(const char* icon, std::string_view text);
/// Text between quotes for JSON.
std::string Quoted(std::string_view text);

/// Header of a section that opens and closes, one row high. The arrow is in a column of its own.
bool Section(const char* title);
/// Row of a tree: arrow, icon and text in fixed columns. The flags are those of ImGui, and an open row ends with
/// ImGui::TreePop. `text` can be empty for a row that draws its own.
bool TreeRow(const char* id, const char* icon, const char* text, ImU32 tint, ImGuiTreeNodeFlags flags = 0);
/// Entry of a menu, with its height and the column of its icon.
/// Begin a menu with the padding of VS Code, whatever the window that opens it has. They end with ImGui::EndPopup.
bool BeginMenuPopup(const char* id);
bool BeginContextMenu(const char* id = nullptr);
/// Same, for a menu in a bar. Ends with ImGui::EndMenu.
bool BeginMenuOf(const char* name);
bool MenuEntry(const char* label, const char* icon = nullptr, const char* keys = nullptr, bool selected = false, bool enabled = true);
void Muted(const char* text);
/// A muted line inside of a section, in line with the names of its fields.
void SectionNote(const char* text);
/// Tooltip for the last item, shown after the usual delay.
void Tooltip(const char* text);
/// A question in the middle of the window, over everything else. Leaves one style variable to pop, also when it is not open.
bool BeginDialog(const char* title);
/// Message in the middle of an empty list, saying what to do next.
void EmptyState(const char* icon, const char* title, const char* detail);
/// Text cut with an ellipsis at `width`, drawn at the cursor.
void ClippedText(const char* text, float width, ImU32 color);
/// Moves the cursor so that the next `width` pixels end at the right edge of the line.
void AlignRight(float width);

/// Part of a picture that fills an area without distortion.
struct Crop {
    ImVec2 uv0;
    ImVec2 uv1;
};
Crop FillCrop(float pictureWidth, float pictureHeight, ImVec2 area);

} // namespace uz::editor
