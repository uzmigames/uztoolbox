#include "agent/assistant.h"
#include "agent/composer.h"
#include "agent/look.h"
#include "settings/settings.h"
#include "ui/icons.h"
#include "ui/item_names.h"
#include "ui/widgets.h"
#include <algorithm>
#include <cctype>
#include <imgui_internal.h>

/// The menus over the box of the message, with the places and sizes of the extension of Claude Code.
namespace uz::editor {
namespace {

constexpr float kMostTall = 340;
constexpr float kModeWidth = 302;
constexpr float kModeRow = 41;
constexpr float kInset = 4;    ///< from the edge of the menu to the color of a row
constexpr float kRowText = 8;  ///< from there to its text
constexpr float kTrackWidth = 76;
constexpr float kTrackHeight = 18;
constexpr float kEffortRow = 34;

std::string Capital(std::string text) {
    if (!text.empty()) text[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(text[0])));
    return text;
}

/// The menu has no padding of its own, so that its rows are placed as those of the extension.
bool BeginPlainMenu(const char* id) {
    ImGui::PushStyleColor(ImGuiCol_PopupBg, look::kMenu);
    ImGui::PushStyleColor(ImGuiCol_Border, look::kLine);
    const bool isOpen = BeginMenuPopup(id);
    ImGui::PopStyleColor(2);
    if (!isOpen) return false;
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    const ImVec2 from = ImGui::GetWindowPos(), size = ImGui::GetWindowSize();
    ImGui::PushClipRect(from, {from.x + size.x, from.y + size.y}, false); // ImGui keeps half of the padding free
    return true;
}

void EndPlainMenu() {
    ImGui::PopClipRect();
    ImGui::PopStyleVar();
    ImGui::EndPopup();
}

/// A row with two lines. `left` and `width` are the places where its color begins and how wide it is.
bool TwoLines(const char* image, const std::string& title, const std::string& detail, bool isChosen, float left, float width, float height, float titleSize, float detailSize) {
    ImGui::SetCursorPosX(left);
    ImGui::PushID(title.c_str());
    const ImVec2 from = ImGui::GetCursorScreenPos(), to{from.x + width, from.y + Px(height - 2)};
    const bool isPressed = ImGui::InvisibleButton("##row", {width, Px(height)});
    NameItem(title);
    const bool isOver = ImGui::IsItemHovered();
    ImGui::PopID();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    if (isChosen || isOver) draw->AddRectFilled(from, to, isChosen ? look::kSelection : look::kHover, Px(metric::kSmallCorner));
    float text = from.x + Px(kRowText);
    const float middle = (from.y + to.y) / 2;
    if (*image) {
        draw->AddText(nullptr, TextPx(look::kMenuIcon), {text, middle - TextPx(look::kMenuIcon) / 2}, isChosen ? look::kBright : look::kText, image);
        text += Px(30);
    }
    const float titleTall = TextPx(titleSize), detailTall = TextPx(detailSize), top = ImFloor(middle - (titleTall + detailTall) / 2), end = to.x - Px(32);
    draw->AddText(GetFonts().body, titleTall, {text, top}, isChosen ? look::kBright : look::kText, title.c_str());
    PushText(nullptr, detailSize);
    ImGui::PushStyleColor(ImGuiCol_Text, isChosen || *image ? look::kMuted : look::kFaint);
    ImGui::RenderTextEllipsis(draw, {text, ImFloor(top + titleTall)}, {end, to.y}, end, detail.c_str(), nullptr, nullptr);
    ImGui::PopStyleColor();
    ImGui::PopFont();
    if (isChosen) draw->AddText({to.x - Px(24), middle - ImGui::GetFontSize() / 2}, look::kBright, icon::kCheck);
    return isPressed;
}

/// The switch with a stop for each level. Returns the level that was chosen, or -1.
int EffortTrack(int now, int count, ImVec2 from) {
    const float width = Px(kTrackWidth), height = Px(kTrackHeight), half = height / 2, step = count > 1 ? (width - height) / static_cast<float>(count - 1) : 0;
    ImGui::SetCursorScreenPos(from);
    ImGui::InvisibleButton("##effort", {width, height});
    NameItem("Click or drag to set effort level");
    int chosen = -1;
    if (ImGui::IsItemActive() && step > 0) chosen = std::clamp(static_cast<int>((ImGui::GetMousePos().x - from.x - half) / step + 0.5f), 0, count - 1);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float center = from.y + half, thumb = from.x + half + step * static_cast<float>(std::max(now, 0));
    draw->AddRectFilled(from, {from.x + width, from.y + height}, look::kLine, half);
    draw->AddRectFilled(from, {thumb + half, from.y + height}, now < 0 ? color::kLine : look::kSend, half);
    for (int i = 0; i < count; ++i) draw->AddCircleFilled({from.x + half + step * static_cast<float>(i), center}, Px(2), IM_COL32(140, 140, 140, 102));
    draw->AddCircleFilled({thumb, center}, Px(7), look::kText);
    return chosen;
}

const ModelChoice* ModelOf(const Assistant& assistant, const std::string& value) {
    const std::vector<ModelChoice>& models = assistant.shared.models;
    const auto found = std::ranges::find(models, value.empty() ? "default" : value, &ModelChoice::value);
    return found == models.end() ? nullptr : &*found;
}

} // namespace

std::string Composer::ModelName(const Assistant& assistant) {
    const std::string value = assistant.Active().Model();
    const ModelChoice* model = ModelOf(assistant, value);
    if (!model) return value.empty() ? "Default model" : Capital(value);
    if (model->value != "default") return model->name;
    // "Default" says nothing, so the name of the model behind it is shown.
    for (const ModelChoice& each : assistant.shared.models)
        if (&each != model && !each.resolved.empty() && each.resolved == model->resolved) return each.name;
    const size_t cut = model->detail.find(" \xC2\xB7 ");
    return cut == std::string::npos ? model->name : model->detail.substr(0, cut);
}

std::string Composer::EffortName(const Conversation& tab) { return tab.Effort().empty() ? "Auto" : tab.Effort() == "xhigh" ? "Extra high" : Capital(tab.Effort()); }

void Composer::DrawEffort(Assistant& assistant, const char* image, float textSize) {
    Conversation& tab = assistant.Active();
    const ModelChoice* model = ModelOf(assistant, tab.Model());
    static const std::vector<std::string> kUsual = {"low", "medium", "high", "xhigh", "max"};
    const std::vector<std::string>& efforts = model ? model->efforts : kUsual;
    if (efforts.empty()) return;
    const ImVec2 from = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetWindowWidth(), height = Px(kEffortRow), size = TextPx(textSize), y = from.y + ImFloor((height - size) / 2);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const std::string name = " (" + EffortName(tab) + ")";
    ImGui::SetCursorPosX(0);
    if (ImGui::InvisibleButton("##auto", {width - Px(kTrackWidth + 24), height})) tab.SetEffort("");
    NameItem("Effort");
    Tooltip("How much the model thinks. Click here to leave it to the model");
    float x = ImGui::GetWindowPos().x + Px(kInset + kRowText);
    if (*image) draw->AddText(nullptr, TextPx(look::kMenuIcon), {x, from.y + (height - TextPx(look::kMenuIcon)) / 2}, look::kText, image), x += Px(30);
    draw->AddText(GetFonts().body, size, {x, y}, look::kText, "Effort");
    draw->AddText(GetFonts().body, size, {x + GetFonts().body->CalcTextSizeA(size, FLT_MAX, 0, "Effort").x, y}, look::kMuted, name.c_str());
    const auto level = std::ranges::find(efforts, tab.Effort());
    const int now = level == efforts.end() ? -1 : static_cast<int>(level - efforts.begin());
    const int chosen = EffortTrack(now, static_cast<int>(efforts.size()), {ImGui::GetWindowPos().x + width - Px(kTrackWidth + 12), from.y + (height - Px(kTrackHeight)) / 2});
    if (chosen >= 0 && chosen != now) tab.SetEffort(efforts[static_cast<size_t>(chosen)]);
    ImGui::SetCursorScreenPos({from.x, from.y + height});
    ImGui::Dummy({0, 0});
}

void Composer::DrawModelMenu(Assistant& assistant, ImVec2 corner, float width) {
    // Before Claude Code told its list, the names that it always takes.
    static const std::vector<ModelChoice> kAlways = {{"default", "Default (recommended)", "The one that you chose in Claude Code", {}, false, ""}, {"opus", "Opus", "For complex work and everyday tasks", {}, false, ""}, {"sonnet", "Sonnet", "Most efficient for simpler tasks", {}, false, ""}, {"haiku", "Haiku", "Fastest for quick answers", {}, false, ""}};
    const std::vector<ModelChoice>& models = assistant.shared.models.empty() ? kAlways : assistant.shared.models;
    Conversation& tab = assistant.Active();
    const float header = Px(26), row = Px(look::kModelRow), rows = std::min(row * static_cast<float>(models.size()), Px(kMostTall) - header - Px(kEffortRow + 12));
    ImGui::SetNextWindowPos({corner.x, corner.y - Px(6)}, ImGuiCond_Always, {0, 1});
    ImGui::SetNextWindowSize({width, 0});
    if (!BeginPlainMenu("##model")) return;
    const float left = Px(kInset);
    ImGui::GetWindowDrawList()->AddText(GetFonts().body, TextPx(metric::kSmallText), {ImGui::GetWindowPos().x + Px(kInset + kRowText), ImGui::GetWindowPos().y + Px(6)}, look::kFaint, "Select a model");
    ImGui::SetCursorPos({left, header});
    ImGui::BeginChild("##models", {width - 2 * left, rows}, 0, ImGuiWindowFlags_NoBackground);
    const float room = ImGui::GetContentRegionAvail().x;
    for (const ModelChoice& model : models) {
        const bool isChosen = model.value == (tab.Model().empty() ? "default" : tab.Model());
        if (TwoLines("", model.name, model.detail, isChosen, 0, room, look::kModelRow, metric::kText, metric::kTinyText)) {
            tab.SetModel(model.value == "default" ? "" : model.value), m_wantsFocus = true;
            ImGui::CloseCurrentPopup();
        }
        if (isChosen && ImGui::IsWindowAppearing()) ImGui::SetScrollHereY(0.5f);
    }
    ImGui::EndChild();
    DrawEffort(assistant, "", metric::kText);
    EndPlainMenu();
}

const char* Composer::ModeIcon(const std::string& mode) {
    return mode == "acceptEdits" ? icon::kCode : mode == "plan" ? icon::kScrollText : mode == "auto" ? icon::kZap : mode == "bypassPermissions" ? icon::kShieldOff : icon::kHand;
}

void Composer::DrawModeMenu(Assistant& assistant, ImVec2 corner) {
    ImGui::SetNextWindowPos(corner, ImGuiCond_Always, {1, 1});
    ImGui::SetNextWindowSize({Px(kModeWidth), 0});
    if (!BeginPlainMenu("##mode")) return;
    Conversation& tab = assistant.Active();
    const ModelChoice* model = ModelOf(assistant, tab.Model());
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetWindowPos();
    const float width = ImGui::GetWindowWidth(), side = Px(kInset + kRowText);
    constexpr const char* kKeys = "Shift + Tab to switch";
    const float keys = GetFonts().body->CalcTextSizeA(TextPx(metric::kBadgeText), FLT_MAX, 0, kKeys).x;
    draw->AddText(GetFonts().body, TextPx(metric::kTinyText), {origin.x + side, origin.y + Px(10)}, look::kMuted, "Mode");
    draw->AddText(GetFonts().body, TextPx(metric::kBadgeText), {origin.x + width - side - keys, origin.y + Px(11)}, look::kFaint, kKeys);
    ImGui::SetCursorPosY(Px(34));
    for (const AgentMode& mode : AgentModes()) {
        const std::string id = mode.id;
        if (id == "bypassPermissions" && !GetSettings().On("agent.bypass")) continue;
        if (id == "auto" && tab.Mode() != "auto" && (!model || !model->hasAuto)) continue;
        if (!TwoLines(ModeIcon(id), mode.title, mode.detail, id == tab.Mode(), Px(kInset), width - 2 * Px(kInset), kModeRow, metric::kSmallText, metric::kBadgeText)) continue;
        tab.SetMode(mode.id), m_wantsFocus = true;
        ImGui::CloseCurrentPopup();
    }
    const float line = ImGui::GetCursorScreenPos().y + Px(2);
    draw->AddRectFilled({origin.x, line}, {origin.x + width, line + 1}, look::kLine);
    ImGui::Dummy({0, Px(3)});
    DrawEffort(assistant, icon::kDumbbell, metric::kSmallText);
    EndPlainMenu();
}

} // namespace uz::editor
