// Colours and small pieces every column of the interface is made of.
#pragma once
#include <imgui.h>

#include <string>

namespace catalog {

inline constexpr ImU32 kLine = IM_COL32(0x43, 0x44, 0x48, 255), kAccent = IM_COL32(0xd6, 0xc9, 0xa6, 255), kDim = IM_COL32(0x99, 0x9a, 0x9d, 255),
                kText = IM_COL32(0xe5, 0xe4, 0xe0, 255), kRaised = IM_COL32(0x36, 0x37, 0x3a, 255), kSelected = IM_COL32(0x4a, 0x44, 0x34, 255),
                kDone = IM_COL32(0x34, 0x4a, 0x36, 255), kDoneText = IM_COL32(0xa6, 0xd8, 0xa0, 255),
                kBack = IM_COL32(0x25, 0x26, 0x28, 255), kWarn = IM_COL32(0xdb, 0x92, 0x5f, 255), kEmpty = IM_COL32(0x54, 0x55, 0x5a, 255);

inline ImFont* bold() {
    const auto& fonts = ImGui::GetIO().Fonts->Fonts;
    return fonts.Size > 1 ? fonts[1] : nullptr;
}

// A row of joined buttons; returns the one pressed, or -1.
inline int segments(const char* id, const char* const* names, int count, int chosen) {
    int pressed = -1;
    ImGui::PushID(id);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {1, 0});
    for (int i = 0; i < count; ++i) {
        if (i) ImGui::SameLine();
        const bool on = i == chosen;
        ImGui::PushStyleColor(ImGuiCol_Button, on ? kAccent : kRaised);
        if (on) { ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kAccent); ImGui::PushStyleColor(ImGuiCol_ButtonActive, kAccent); }
        ImGui::PushStyleColor(ImGuiCol_Text, on ? IM_COL32(0x26, 0x24, 0x1e, 255) : kDim);
        if (ImGui::Button(names[i])) pressed = i;
        ImGui::PopStyleColor(on ? 4 : 2);
    }
    ImGui::PopStyleVar();
    ImGui::PopID();
    return pressed;
}

inline void column(const char* name, ImVec2 at, ImVec2 size, ImGuiWindowFlags more = 0) {
    ImGui::SetNextWindowPos(at);
    ImGui::SetNextWindowSize(size);
    ImGui::Begin(name, nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus | more);
}

inline std::string clipped(const std::string& text, float width) {   // with an ellipsis when it does not fit
    if (ImGui::CalcTextSize(text.c_str()).x <= width) return text;
    std::string s = text;
    while (!s.empty() && ImGui::CalcTextSize((s + "\xe2\x80\xa6").c_str()).x > width) {
        do s.pop_back(); while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xc0) == 0x80);
        if (!s.empty() && static_cast<unsigned char>(s.back()) >= 0xc0) s.pop_back();
    }
    return s + "\xe2\x80\xa6";
}

}  // namespace catalog
