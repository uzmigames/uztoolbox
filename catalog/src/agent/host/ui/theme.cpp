#include "ui/theme.h"
#include "ui/blocks.h"
#include <filesystem>
#include <span>
#include <string>
#include <windows.h>

namespace uz::editor {
namespace {

Fonts g_fonts;
/// Moves the icons down to the middle of the line.
constexpr float kIconDrop = 2.5f;
/// ImGui sizes a text by the height of its line, which is 1.33 times the letter in Segoe UI and 1 time in others. The
/// faces are loaded so that this line holds a text of metric::kText in all of them.
constexpr float kLineOfLetter = metric::kLine / metric::kText;

/// The Lucide font, which is in the program (UzCatalog.rc). Empty in a program without it.
std::span<const unsigned char> IconFont() {
    const HRSRC found = FindResourceW(nullptr, L"LUCIDE", RT_RCDATA);
    const HGLOBAL loaded = found ? LoadResource(nullptr, found) : nullptr;
    const void* data = loaded ? LockResource(loaded) : nullptr;
    return data ? std::span(static_cast<const unsigned char*>(data), SizeofResource(nullptr, found)) : std::span<const unsigned char>();
}

/// Loads a font of Windows and merges the icons into it. Returns nullptr when the file does not exist. `height` is what
/// the face takes above and below the line of the letters, for a letter of 1.
ImFont* LoadFace(const char* file, float height) {
    wchar_t windows[MAX_PATH] = {};
    GetWindowsDirectoryW(windows, MAX_PATH);
    const std::filesystem::path path = std::filesystem::path(windows) / "Fonts" / file;
    if (!std::filesystem::exists(path)) return nullptr;
    ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    ImFontConfig letters;
    letters.ExtraSizeScale = height / kLineOfLetter;
    ImFont* font = atlas->AddFontFromFileTTF(reinterpret_cast<const char*>(path.u8string().c_str()), metric::kLine, &letters);
    if (const auto lucide = IconFont(); font && !lucide.empty()) {
        ImFontConfig icons;
        icons.MergeMode = true;
        icons.FontDataOwnedByAtlas = false;
        icons.ExtraSizeScale = metric::kIcon / metric::kLine;
        icons.GlyphOffset = {0, kIconDrop};
        icons.GlyphMinAdvanceX = metric::kIcon;
        atlas->AddFontFromMemoryTTF(const_cast<unsigned char*>(lucide.data()), static_cast<int>(lucide.size()), metric::kLine, &icons);
    }
    return font;
}

void SetColors(ImVec4* colors) {
    const auto set = [&](ImGuiCol slot, ImU32 value) { colors[slot] = ImGui::ColorConvertU32ToFloat4(value); };
    set(ImGuiCol_Text, color::kText);
    set(ImGuiCol_TextDisabled, color::kFaint);
    set(ImGuiCol_WindowBg, color::kPanel);
    set(ImGuiCol_ChildBg, IM_COL32_BLACK_TRANS);
    set(ImGuiCol_PopupBg, IM_COL32(32, 33, 34, 255));
    set(ImGuiCol_Border, color::kLine);
    set(ImGuiCol_FrameBg, color::kField);
    set(ImGuiCol_FrameBgHovered, IM_COL32(28, 28, 28, 255));
    set(ImGuiCol_FrameBgActive, IM_COL32(18, 18, 18, 255));
    for (const ImGuiCol slot : {ImGuiCol_TitleBg, ImGuiCol_TitleBgActive, ImGuiCol_TitleBgCollapsed}) set(slot, color::kPanel);
    set(ImGuiCol_MenuBarBg, color::kTitle);
    set(ImGuiCol_ScrollbarBg, IM_COL32_BLACK_TRANS);
    set(ImGuiCol_ScrollbarGrab, IM_COL32(74, 74, 74, 255));
    set(ImGuiCol_ScrollbarGrabHovered, IM_COL32(98, 98, 98, 255));
    set(ImGuiCol_ScrollbarGrabActive, IM_COL32(118, 118, 118, 255));
    set(ImGuiCol_CheckMark, color::kAccent);
    set(ImGuiCol_CheckboxSelectedBg, IM_COL32(74, 74, 74, 255));
    set(ImGuiCol_SliderGrab, IM_COL32(200, 200, 200, 255));
    set(ImGuiCol_SliderGrabActive, color::kAccent);
    set(ImGuiCol_Button, color::kSurface);
    set(ImGuiCol_ButtonHovered, color::kSelection);
    set(ImGuiCol_ButtonActive, IM_COL32(70, 70, 70, 255));
    set(ImGuiCol_Header, color::kSelection);
    set(ImGuiCol_HeaderHovered, color::kHover);
    set(ImGuiCol_HeaderActive, color::kSelection);
    set(ImGuiCol_Separator, color::kLine);
    set(ImGuiCol_SeparatorHovered, IM_COL32(110, 110, 110, 255));
    set(ImGuiCol_SeparatorActive, color::kAccent);
    set(ImGuiCol_ResizeGrip, IM_COL32_BLACK_TRANS);
    set(ImGuiCol_ResizeGripHovered, color::kSelection);
    set(ImGuiCol_ResizeGripActive, color::kFaint);
    set(ImGuiCol_Tab, IM_COL32_BLACK_TRANS);
    set(ImGuiCol_TabDimmed, IM_COL32_BLACK_TRANS);
    set(ImGuiCol_TabHovered, color::kHover);
    set(ImGuiCol_TabSelected, color::kPanel);
    set(ImGuiCol_TabDimmedSelected, color::kPanel);
    set(ImGuiCol_TabSelectedOverline, IM_COL32_BLACK_TRANS);
    set(ImGuiCol_TabDimmedSelectedOverline, IM_COL32_BLACK_TRANS);
    set(ImGuiCol_ModalWindowDimBg, IM_COL32(0, 0, 0, 130));
    set(ImGuiCol_PlotHistogram, IM_COL32(190, 190, 190, 255));
    set(ImGuiCol_TableHeaderBg, color::kSurface);
    set(ImGuiCol_TableRowBgAlt, IM_COL32(255, 255, 255, 5));
    set(ImGuiCol_TextSelectedBg, IM_COL32(137, 185, 239, 90));
    set(ImGuiCol_DragDropTarget, color::kAccent);
    set(ImGuiCol_NavCursor, color::kBlue);
    set(ImGuiCol_UnsavedMarker, color::kText);
}

} // namespace

const Fonts& GetFonts() { return g_fonts; }

namespace {

/// The first time the panel is open. A catalogue that never opens it does not pay for them.
void LoadFonts() {
    if (g_fonts.body) return;
    constexpr float kSegoe = 1.33f, kOne = 1; // ascent and descent in the file of each face
    ImFont* before = ImGui::GetIO().Fonts->Fonts[0];
    const auto load = [&](const char* file, float height) {
        ImFont* font = LoadFace(file, height);
        return font ? font : g_fonts.body ? g_fonts.body : before;
    };
    g_fonts.body = load("segoeui.ttf", kSegoe);
    g_fonts.bold = load("seguisb.ttf", kSegoe);
    g_fonts.mono = load("consola.ttf", kOne);
}

ImGuiStyle StyleFor(float scale) {
    ImGuiStyle style;
    SetColors(style.Colors);
    style.FontSizeBase = metric::kLine;
    style.WindowPadding = {metric::kMargin, metric::kMargin};
    style.FramePadding = {6, (metric::kField - metric::kLine) / 2};
    style.ItemSpacing = {metric::kGap, metric::kCorner};
    style.ItemInnerSpacing = {6, 4};
    style.CellPadding = {metric::kMargin, 2};
    style.IndentSpacing = metric::kIndent;
    style.ScrollbarSize = metric::kScrollbar;
    style.GrabMinSize = 10;
    style.WindowRounding = metric::kLargeCorner;
    style.ChildRounding = 0;
    style.FrameRounding = metric::kSmallCorner;
    style.PopupRounding = metric::kLargeCorner;
    style.ScrollbarRounding = metric::kScrollbar / 2;
    style.GrabRounding = metric::kSmallCorner;
    style.TabRounding = metric::kCorner;
    style.WindowBorderSize = 1;
    style.FrameBorderSize = 0;
    style.PopupBorderSize = 1;
    style.TabBarBorderSize = 0;
    style.TabBarOverlineSize = 0;
    style.WindowMenuButtonPosition = ImGuiDir_None;
    style.SeparatorTextBorderSize = 1;
    style.ScaleAllSizes(scale);
    style.FontScaleDpi = scale;
    return style;
}

} // namespace

ThemeScope::ThemeScope(float scale) : m_before(ImGui::GetStyle()) {
    LoadFonts();
    static float made = 0;
    static ImGuiStyle style;
    if (made != scale) style = StyleFor(scale), made = scale;
    ImGui::GetStyle() = style;
    ImGui::PushFont(g_fonts.body, metric::kLine);
}

ThemeScope::~ThemeScope() {
    ImGui::GetStyle() = m_before;
    ImGui::PopFont();
}

float Px(float length) { return length * ImGui::GetStyle().FontScaleDpi; }
float TextPx(float size) { return Px(size) * ImGui::GetStyle().FontScaleMain * kLineOfLetter; }
void PushText(ImFont* face, float size) { ImGui::PushFont(face, size * kLineOfLetter); }

} // namespace uz::editor
