#include "agent/draw_entries.h"
#include "agent/accounts.h"
#include "agent/agent_words.h"
#include "agent/claude_link.h"
#include "agent/draw_markdown.h"
#include "agent/look.h"
#include "agent/tool_look.h"
#include "app/app.h"
#include "settings/settings.h"
#include "ui/icons.h"
#include "ui/item_names.h"
#include "ui/widgets.h"
#include <algorithm>
#include <cmath>
#include <format>
#include <imgui_internal.h>

namespace uz::editor {
namespace {

using Kind = ChatEntry::Kind;
using State = ToolUse::State;

// Places of the extension: the dots in a column of 30 at the left, each step with 8 above and below.
constexpr float kGutter = 30;
constexpr float kDotCenter = 12.5f;
constexpr float kDotRadius = 3.5f;
constexpr float kStepPadding = 8;
constexpr float kBoxPadding = 8;
constexpr float kBeforeMeasured = 48;
constexpr size_t kMeasuredPerFrame = 12;
/// Lines that a card shows before the person opens it.
constexpr size_t kShownChange = 14;
constexpr size_t kShownOutput = 6;
constexpr size_t kShownCommand = 3;
constexpr size_t kShownPerson = 8;
constexpr size_t kShownSteps = 3;
constexpr float kThumbnail = 420;
constexpr float kChipPicture = 48;
constexpr float kChipClose = 18;
constexpr float kLongestChip = 200;
constexpr size_t kLongestHeadline = 140;

bool IsStep(const ChatEntry& entry) { return entry.kind != Kind::Person; }
bool IsShell(const ToolUse& tool) { return tool.name == "Bash" || tool.name == "PowerShell"; }
bool IsOwnPython(const ToolUse& tool) { return IsOwnTool(tool.name) && tool.name.ends_with("__python"); }
/// If an agent did something besides getting its order.
bool HasSteps(const ToolUse& tool) { return std::ranges::any_of(tool.steps, [](const ChatEntry& step) { return step.kind != Kind::Person; }); }
bool OnlyLooks(const ToolUse& tool) { return tool.name == "Read" || tool.name == "Grep" || tool.name == "Glob"; }

ImU32 DotTint(const ChatEntry& entry) {
    if (entry.kind == Kind::Problem) return look::kFailed;
    if (entry.kind != Kind::Tool) return look::kMuted;
    return entry.tool.state == State::Done ? look::kDone : entry.tool.state == State::Failed ? look::kFailed : look::kMuted;
}

/// Blocks of an answer, read again only when the text changes.
const std::vector<MarkBlock>& BlocksOf(ChatEntry& entry, const std::string& text) {
    if (entry.drawn.blocks.empty() && !text.empty()) entry.drawn.blocks = ReadMarkdown(text);
    return entry.drawn.blocks;
}

std::string Joined(const std::vector<std::string>& lines) {
    std::string text;
    for (const std::string& line : lines) text += line + "\n";
    return text;
}

/// What a tool was asked to run, for the part IN of its card.
std::string AskedText(const App& app, const ToolUse& tool, const Json& input) {
    for (const char* name : {"command", "code"})
        if (std::string text = TextOf(input, name); !text.empty()) return text;
    if (IsOwnTool(tool.name)) return Joined(DescribeUse(app, tool.name, input).lines);
    if (std::string prompt = TextOf(input, "prompt"); !prompt.empty()) return prompt;
    return input.empty() ? "" : input.dump(2, ' ', false, Json::error_handler_t::replace);
}

ImTextureID TextureOf(const LiveTexture& picture) { return picture.View(); }

} // namespace

void EntryView::Link(std::string link) {
    if (!link.empty()) m_action = {EntryAction::Kind::OpenLink, std::move(link), 0};
}

void EntryView::Prepare(ChatEntry& entry) const {
    ChatEntry::Drawn& drawn = entry.drawn;
    if (drawn.revision == entry.revision) return;
    drawn.revision = entry.revision;
    drawn.blocks.clear();
    if (entry.kind != Kind::Tool) return;
    drawn.input = InputOf(entry.tool);
    drawn.look = LookOf(m_app, entry.tool, drawn.input);
    drawn.diff = ChangeOf(m_app, entry.tool, drawn.input);
    drawn.output = entry.tool.output.empty() ? std::vector<std::string>() : LinesOf(entry.tool.output);
    const std::string asked = AskedText(m_app, entry.tool, drawn.input);
    drawn.code = asked.empty() ? std::vector<std::string>() : LinesOf(asked);
}

// ─── Cards ──────────────────────────────────────────────────────────────────

void EntryView::DrawMore(ChatEntry& entry, size_t hidden) {
    const bool isAll = entry.fold == ChatEntry::Fold::Open;
    if (!hidden && !isAll) return;
    ImGui::PushStyleColor(ImGuiCol_Text, look::kMuted);
    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32_BLACK_TRANS);
    PushText(nullptr, metric::kSmallText);
    const std::string label = isAll ? Labeled(icon::kChevronUp, "Show less") : Labeled(icon::kChevronDown, std::format("{} more line{}", hidden, hidden == 1 ? "" : "s"));
    if (ImGui::Button((label + "###more").c_str())) entry.fold = isAll ? ChatEntry::Fold::Own : ChatEntry::Fold::Open;
    ImGui::PopFont();
    ImGui::PopStyleColor(2);
}

void EntryView::DrawPictures(const std::vector<std::string>& pictures, float width) {
    for (size_t i = 0; i < pictures.size(); ++i) {
        const LiveTexture* picture = m_pictures.Get(m_app.host, pictures[i]);
        if (!picture) continue;
        const float wide = static_cast<float>(picture->Width()), high = static_cast<float>(picture->Height());
        const float shown = std::min({width, Px(kThumbnail), wide}), height = shown * high / wide;
        ImGui::PushID(static_cast<int>(i));
        const ImVec2 from = ImGui::GetCursorScreenPos(), to{from.x + shown, from.y + height};
        if (ImGui::InvisibleButton("##picture", {shown, height})) ImGui::OpenPopup("##whole");
        if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ImGui::GetWindowDrawList()->AddImageRounded(TextureOf(*picture), from, to, {0, 0}, {1, 1}, IM_COL32_WHITE, Px(metric::kSmallCorner));
        ImGui::GetWindowDrawList()->AddRect(from, to, look::kLine, Px(metric::kSmallCorner));
        const ImGuiViewport* screen = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(screen->GetCenter(), ImGuiCond_Always, {0.5f, 0.5f});
        if (ImGui::BeginPopup("##whole")) {
            const float fit = std::min({1.0f, screen->WorkSize.x * 0.9f / wide, screen->WorkSize.y * 0.9f / high});
            ImGui::Image(TextureOf(*picture), {wide * fit, high * fit});
            if (ImGui::IsItemClicked()) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
}

void EntryView::DrawInOut(ChatEntry& entry, float width, bool isAll) {
    const ChatEntry::Drawn& drawn = entry.drawn;
    const bool isPython = IsOwnPython(entry.tool), hasColors = isPython || IsShell(entry.tool);
    const float label = Px(36), left = ImGui::GetCursorPosX();
    const ImVec2 from = ImGui::GetCursorScreenPos();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    size_t hidden = 0;
    const auto part = [&](const char* id, const char* title, const std::vector<std::string>& lines, size_t shown, const std::vector<std::vector<Token>>* tokens, bool isOutput) {
        const ImVec2 corner = ImGui::GetCursorScreenPos();
        draw->AddText(GetFonts().mono, TextPx(metric::kTinyText), {corner.x + Px(kBoxPadding), corner.y + Px(kBoxPadding + 2)}, isOutput && entry.tool.state == State::Failed ? look::kFailed : look::kHint, title);
        ImGui::PushID(id);
        ImGui::SetCursorPos({left + label, ImGui::GetCursorPosY() + Px(kBoxPadding)});
        DrawCode(m_page, "##code", {.lines = &lines, .tokens = tokens, .shown = shown, .hasEdge = false, .back = isOutput ? look::kCode : IM_COL32_BLACK_TRANS, .padding = {2, 0}}, width - label - Px(kBoxPadding));
        const ImVec2 end = ImGui::GetItemRectMax();
        CopyCorner("##copy", corner, end, ImGui::IsMouseHoveringRect(corner, end) ? Joined(lines) : "");
        ImGui::PopID();
        ImGui::SetCursorPos({left, ImGui::GetCursorPosY() + Px(kBoxPadding)});
        ImGui::Dummy({0, 0});
        if (shown && lines.size() > shown) hidden += lines.size() - shown;
    };
    if (!drawn.code.empty()) {
        const std::vector<std::vector<Token>> tokens = hasColors ? Tokenize(LanguageNamed(isPython ? "python" : "bash"), drawn.code) : std::vector<std::vector<Token>>();
        part("in", "IN", drawn.code, isAll ? 0 : isPython ? kShownChange : kShownCommand, hasColors ? &tokens : nullptr, false);
    }
    if (!drawn.output.empty()) {
        const float y = ImGui::GetCursorScreenPos().y;
        part("out", "OUT", drawn.output, isAll ? 0 : kShownOutput, nullptr, true);
        if (!drawn.code.empty()) draw->AddRectFilled({from.x, y}, {from.x + width, y + 1}, look::kLine);
    }
    draw->AddRect(from, {from.x + width, ImGui::GetCursorScreenPos().y}, look::kLine, Px(5));
    ImGui::SetCursorPosX(left);
    DrawMore(entry, hidden);
}

void EntryView::DrawSteps(ChatEntry& entry, float width) {
    std::vector<ChatEntry>& steps = entry.tool.steps;
    const bool isAll = entry.fold == ChatEntry::Fold::Open;
    std::vector<size_t> shown; // what it was told is only in its own conversation
    for (size_t i = 0; i < steps.size(); ++i)
        if (steps[i].kind != Kind::Person) shown.push_back(i);
    const size_t first = isAll || shown.size() <= kShownSteps ? 0 : shown.size() - kShownSteps;
    const float left = ImGui::GetCursorPosX(), indent = Px(16);
    for (size_t place = first; place < shown.size(); ++place) {
        const size_t i = shown[place];
        ImGui::PushID(static_cast<int>(i));
        ImGui::SetCursorPosX(left);
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        ImGui::SetCursorPosX(left + indent);
        Prepare(steps[i]);
        if (steps[i].kind == Kind::Tool) DrawTool(steps[i], width - indent);
        else if (steps[i].kind == Kind::Thinking) DrawThinking(steps[i], width - indent);
        else Link(DrawMarkdown(m_page, BlocksOf(steps[i], steps[i].text), width - indent));
        ImGui::GetWindowDrawList()->AddCircleFilled({origin.x + Px(5), origin.y + ReadingLine() / 2}, Px(2.5f), DotTint(steps[i]));
        ImGui::Dummy({0, Px(metric::kGap)});
        ImGui::PopID();
    }
    ImGui::SetCursorPosX(left);
    DrawMore(entry, first);
}

void EntryView::DrawAnswers(const ChatEntry& entry, float width) {
    const float left = ImGui::GetCursorPosX();
    const Json& answers = PartOf(entry.tool.details, "answers");
    for (const Json& question : PartOf(entry.drawn.input, "questions")) {
        const std::string asked = TextOf(question, "question"), answer = TextOf(answers, asked.c_str());
        ImGui::SetCursorPosX(left);
        m_page.Draw({{.text = asked, .tint = look::kMuted}}, width);
        ImGui::SetCursorPosX(left);
        if (!answer.empty()) m_page.Draw({{.text = answer}}, width);
        ImGui::Dummy({0, Px(metric::kGap)});
    }
}

void EntryView::DrawToolBody(ChatEntry& entry, float width) {
    const ChatEntry::Drawn& drawn = entry.drawn;
    const ToolUse& tool = entry.tool;
    const bool isAll = entry.fold == ChatEntry::Fold::Open;
    const float left = ImGui::GetCursorPosX();
    ImGui::Dummy({0, Px(metric::kGap)});
    ImGui::SetCursorPosX(left);
    if (!drawn.diff.empty()) {
        DrawDiff(m_page, "##diff", drawn.diff, LanguageOf(FileOf(drawn.input)), isAll ? 0 : kShownChange, width);
        ImGui::SetCursorPosX(left);
        DrawMore(entry, drawn.diff.size() > kShownChange && !isAll ? drawn.diff.size() - kShownChange : 0);
        ImGui::SetCursorPosX(left);
        if (tool.state == State::Failed) m_page.Draw({{.text = tool.output, .tint = color::kRed}}, width);
    } else if (tool.name == "TodoWrite") {
        for (const Json& each : PartOf(drawn.input, "todos")) {
            const std::string status = TextOf(each, "status"), text = TextOf(each, "content");
            const bool isDone = status == "completed", isNow = status == "in_progress";
            ImGui::SetCursorPosX(left);
            const float box = Px(14), line = Px(23);
            const ImVec2 from = ImGui::GetCursorScreenPos(), corner{from.x + Px(2), from.y + ImFloor((line - box) / 2)};
            ImDrawList* draw = ImGui::GetWindowDrawList();
            draw->AddRectFilled(corner, {corner.x + box, corner.y + box}, look::kBox, Px(2));
            draw->AddRect(corner, {corner.x + box, corner.y + box}, look::kLine, Px(2));
            if (isDone) draw->AddText(GetFonts().body, TextPx(metric::kTinyText), {corner.x + (box - TextPx(metric::kTinyText)) / 2, corner.y + (box - TextPx(metric::kTinyText)) / 2}, look::kMuted, icon::kCheck);
            for (int dot = -1; isNow && dot <= 1; ++dot) draw->AddCircleFilled({corner.x + box / 2 + Px(3) * static_cast<float>(dot), corner.y + box / 2}, Px(1), look::kText);
            ImGui::SetCursorPosX(left + Px(25));
            m_page.Draw({{.text = text, .tint = isDone ? look::kFaint : look::kText, .isStruck = isDone}}, width - Px(25), line);
        }
    } else if (tool.name == "AskUserQuestion") {
        DrawAnswers(entry, width);
    } else if (tool.name == "ExitPlanMode") {
        Link(DrawMarkdown(m_page, BlocksOf(entry, TextOf(drawn.input, "plan")), width));
    } else if (tool.name == "Task" || tool.name == "Agent") {
        const bool hasSteps = HasSteps(tool);
        if (hasSteps) DrawSteps(entry, width);
        ImGui::SetCursorPosX(left);
        if (isAll || (!hasSteps && !drawn.output.empty())) DrawInOut(entry, width, isAll);
    } else if (OnlyLooks(tool)) {
        if (!drawn.output.empty()) DrawCode(m_page, "##output", {.lines = &drawn.output}, width);
    } else {
        DrawInOut(entry, width, isAll);
    }
    ImGui::SetCursorPosX(left);
    DrawPictures(tool.pictures, width);
}

void EntryView::DrawToolTitle(ChatEntry& entry, float width, bool hasBody, bool isOpen) {
    const ToolLook& look = entry.drawn.look;
    const std::vector<DiffLine>& diff = entry.drawn.diff;
    const bool isRefused = entry.tool.state == State::Refused;
    const ImVec2 from = ImGui::GetCursorScreenPos();
    const std::string added = std::format("  +{}", CountOf(diff, DiffLine::Kind::Added)), removed = std::format("  -{}", CountOf(diff, DiffLine::Kind::Removed));
    std::vector<TextPiece> pieces = {{.text = look.name, .tint = isRefused ? look::kMuted : look::kText, .face = GetFonts().bold}};
    const bool isFile = !look.link.empty();
    if (!look.what.empty()) pieces.push_back({.text = "  "}), pieces.push_back({.text = look.what, .tint = isRefused ? look::kFaint : isFile ? look::kLink : look::kMuted, .face = isFile ? GetFonts().mono : nullptr, .size = isFile ? metric::kSmallText : metric::kText, .link = look.link});
    if (!look.note.empty() && !isFile) pieces.push_back({.text = "  "}), pieces.push_back({.text = look.note, .tint = look::kFaint, .size = metric::kSmallText});
    if (CountOf(diff, DiffLine::Kind::Added)) pieces.push_back({.text = added, .tint = color::kGreen, .size = metric::kSmallText});
    if (CountOf(diff, DiffLine::Kind::Removed)) pieces.push_back({.text = removed, .tint = color::kRed, .size = metric::kSmallText});
    if (isRefused) pieces.push_back({.text = "  not done", .tint = look::kFaint, .size = metric::kSmallText});
    const float arrow = hasBody ? Px(metric::kTwistie) : 0;
    Link(m_page.Draw(pieces, width - arrow));
    if (!hasBody) return;
    const ImVec2 back = ImGui::GetCursorPos(), corner{from.x + width - arrow, ImGui::GetCursorScreenPos().y};
    const auto turn = [&] { entry.fold = isOpen ? ChatEntry::Fold::Closed : look.isClosed ? ChatEntry::Fold::Open : ChatEntry::Fold::Own; };
    ImGui::SetCursorScreenPos({corner.x, from.y});
    if (ImGui::InvisibleButton("##fold", {arrow, ReadingLine()})) turn();
    NameItem("Fold " + look.name);
    // Only under the mouse, as nothing in the extension says that a step opens.
    if (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(from, {corner.x + arrow, corner.y})) ImGui::GetWindowDrawList()->AddText({corner.x + Px(3), from.y + Px(1)}, ImGui::IsItemHovered() ? look::kText : look::kFaint, isOpen ? icon::kChevronDown : icon::kChevronRight);
    // The whole row opens it, apart from the name of a file, which opens the file.
    const bool isOver = ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(from, corner) && !ImGui::IsAnyItemHovered();
    if (isOver && look.link.empty() && ImGui::IsMouseReleased(ImGuiMouseButton_Left) && !m_page.HasSelection()) turn();
    ImGui::SetCursorPos(back);
    ImGui::Dummy({0, 0});
}

void EntryView::DrawTool(ChatEntry& entry, float width) {
    const ChatEntry::Drawn& drawn = entry.drawn;
    const ToolUse& tool = entry.tool;
    const float left = ImGui::GetCursorPosX();
    const bool hasBody = !drawn.diff.empty() || HasSteps(tool) || !drawn.output.empty() || !tool.pictures.empty() || (!drawn.code.empty() && !OnlyLooks(tool));
    const bool isInQuestion = tool.state == State::Asking && tool.name != "ExitPlanMode" && !IsShell(tool); // the box below shows the same, with the answers
    const bool opensItself = !isInQuestion && (!drawn.look.isClosed || tool.state == State::Failed || !tool.pictures.empty());
    const bool isOpen = hasBody && (entry.fold == ChatEntry::Fold::Own ? opensItself : entry.fold == ChatEntry::Fold::Open);
    DrawToolTitle(entry, width, hasBody, isOpen);
    if (!tool.progress.empty() && (tool.state == State::Working || !tool.task.empty())) {
        ImGui::SetCursorPosX(left);
        m_page.Draw({{.text = tool.progress, .tint = look::kMuted, .size = metric::kSmallText}}, width);
    }
    if (!tool.task.empty()) {
        ImGui::SetCursorPosX(left);
        if (TextButton(icon::kSquare, "Stop this task")) m_action = {EntryAction::Kind::StopTask, tool.task, 0};
    }
    if (!isOpen) return;
    ImGui::SetCursorPosX(left);
    ImGui::BeginGroup();
    DrawToolBody(entry, width);
    ImGui::EndGroup();
}

void EntryView::DrawThinking(ChatEntry& entry, float width) {
    const bool isOpen = entry.fold == ChatEntry::Fold::Open, canOpen = !entry.text.empty();
    const std::string title = entry.isLive || entry.seconds < 1 ? "Thinking" : std::format("Thought for {:.0f}s", entry.seconds);
    const std::string arrow = canOpen ? std::string("  ") + (isOpen ? icon::kChevronDown : icon::kChevronRight) : "";
    const float left = ImGui::GetCursorPosX();
    const ImVec2 from = ImGui::GetCursorScreenPos();
    m_page.Draw({{.text = title, .tint = look::kMuted}, {.text = arrow, .tint = look::kMuted}}, width);
    const float titleWidth = std::max(ImGui::GetItemRectSize().x, Px(metric::kField)), below = ImGui::GetCursorPosY();
    if (!canOpen) return;
    ImGui::SetCursorScreenPos(from);
    if (ImGui::InvisibleButton("##thought", {titleWidth, ReadingLine()})) entry.fold = isOpen ? ChatEntry::Fold::Own : ChatEntry::Fold::Open;
    NameItem("Thought");
    if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImGui::SetCursorPos({left, below});
    if (isOpen) m_page.Draw({{.text = entry.text, .tint = look::kMuted}}, width);
}

// ─── What the person wrote ──────────────────────────────────────────────────

int DrawAttachments(App& app, PictureShelf& pictures, const std::vector<Attachment>& attachments, float width, bool canRemove) {
    int removed = -1;
    const float left = ImGui::GetCursorPosX(), gap = Px(metric::kGap), right = ImGui::GetCursorScreenPos().x + width, close = Px(kChipClose), textFrom = Px(24);
    float x = ImGui::GetCursorScreenPos().x;
    ImDrawList* draw = ImGui::GetWindowDrawList();
    for (size_t i = 0; i < attachments.size(); ++i) {
        const Attachment& attachment = attachments[i];
        const bool isFile = attachment.kind == Attachment::Kind::File;
        const LiveTexture* picture = attachment.kind == Attachment::Kind::Picture ? pictures.Get(app.host, attachment.data) : nullptr;
        const char* image = isFile ? icon::kFileText : attachment.kind == Attachment::Kind::Text ? icon::kScan : icon::kImage;
        const float height = Px(picture ? kChipPicture : metric::kRow), text = std::min(ImGui::CalcTextSize(attachment.name.c_str()).x, Px(kLongestChip));
        const float chip = picture ? height * static_cast<float>(picture->Width()) / static_cast<float>(picture->Height()) : textFrom + text + Px(6) + (canRemove ? close : 0);
        if (i && x + chip <= right) ImGui::SameLine(0, gap);
        else ImGui::SetCursorPosX(left);
        const ImVec2 from = ImGui::GetCursorScreenPos(), to{from.x + chip, from.y + height}, mouse = ImGui::GetMousePos();
        ImGui::PushID(static_cast<int>(i));
        ImGui::InvisibleButton("##chip", {chip, height});
        const bool isOver = ImGui::IsItemHovered();
        const bool isOverClose = isOver && canRemove && mouse.x > to.x - close && (!picture || mouse.y < from.y + close);
        if (ImGui::IsItemClicked() && isOverClose) removed = static_cast<int>(i);
        else if (ImGui::IsItemClicked() && isFile) OpenLink(app, attachment.text);
        if (!isOverClose) Tooltip(isFile ? attachment.text.c_str() : attachment.name.c_str());
        if (picture) {
            draw->AddImageRounded(TextureOf(*picture), from, to, {0, 0}, {1, 1}, IM_COL32_WHITE, Px(metric::kSmallCorner));
            if (canRemove && isOver) draw->AddRectFilled({to.x - close, from.y}, {to.x, from.y + close}, IM_COL32(0, 0, 0, 170), Px(3)), draw->AddText({to.x - close + Px(1), from.y}, IM_COL32_WHITE, icon::kX);
        } else {
            const float y = from.y + ImFloor((height - ImGui::GetFontSize()) / 2), end = from.x + textFrom + text;
            draw->AddRect(from, to, look::kLine, Px(metric::kSmallCorner));
            draw->AddText({from.x + Px(metric::kGap), y}, look::kMuted, image);
            ImGui::RenderTextEllipsis(draw, {from.x + textFrom, y}, {end + 1, to.y}, end + 1, attachment.name.c_str(), nullptr, nullptr);
            if (canRemove) draw->AddText({to.x - close, y}, isOverClose ? look::kText : look::kFaint, icon::kX);
        }
        ImGui::PopID();
        x = to.x + gap;
    }
    return removed;
}

void EntryView::DrawPersonTools(const ChatEntry& entry, ImVec2 from, ImVec2 to, size_t index) {
    using Do = EntryAction::Kind;
    const bool isOver = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && ImGui::IsMouseHoveringRect(from, to);
    if (isOver || ImGui::IsPopupOpen("##back")) {
        const ImVec2 corner{to.x - Px((canGoBack ? 2 : 1) * metric::kAction + 6), from.y + Px(metric::kGap)};
        ImGui::SetCursorScreenPos(corner);
        ImGui::GetWindowDrawList()->AddRectFilled(corner, {to.x - Px(metric::kGap), corner.y + Px(metric::kAction)}, look::kBox);
        if (IconButton("copy", icon::kCopy, "Copy this message")) ImGui::SetClipboardText(entry.text.c_str());
        if (canGoBack) ImGui::SameLine(0, Px(2));
        if (canGoBack && IconButton("back", icon::kUndo2, "Go back to this message")) ImGui::OpenPopup("##back");
    }
    if (!BeginMenuPopup("##back")) return;
    if (MenuEntry("Fork the conversation from here", icon::kGitBranch)) m_action = {Do::Fork, "", index};
    if (MenuEntry("Rewind the conversation to here", icon::kUndo2)) m_action = {Do::Rewind, "", index};
    if (MenuEntry("Rewind the files to here", icon::kFiles)) m_action = {Do::RewindFiles, "", index};
    if (MenuEntry("Rewind the conversation and the files", icon::kHistory)) m_action = {Do::RewindBoth, "", index};
    ImGui::EndPopup();
}

void EntryView::DrawPerson(ChatEntry& entry, float width, size_t index) {
    const float pad = Px(7), padTop = Px(5), left = ImGui::GetCursorPosX();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImVec2 from = ImGui::GetCursorScreenPos();
    draw->ChannelsSplit(2); // the box is behind, and its height is known only at the end
    draw->ChannelsSetCurrent(1);
    ImGui::SetCursorPos({left + pad, ImGui::GetCursorPosY() + padTop});
    ImGui::BeginGroup();
    if (!entry.attachments.empty()) {
        DrawAttachments(m_app, m_pictures, entry.attachments, width - 2 * pad, false);
        ImGui::Dummy({0, Px(metric::kGap)});
    }
    const std::vector<std::string> lines = LinesOf(entry.text);
    const bool isLong = lines.size() > kShownPerson, isShort = isLong && entry.fold != ChatEntry::Fold::Open;
    const std::string shown = isShort ? Joined({lines.begin(), lines.begin() + kShownPerson}) : entry.text;
    if (!shown.empty()) m_page.Draw({{.text = std::string_view(shown).substr(0, shown.size() - (isShort ? 1 : 0))}}, width - 2 * pad);
    if (isLong) DrawMore(entry, isShort ? lines.size() - kShownPerson : 0);
    ImGui::EndGroup();
    const ImVec2 to{from.x + width, ImGui::GetItemRectMax().y + padTop};
    draw->ChannelsSetCurrent(0);
    draw->AddRectFilled(from, to, look::kBox, Px(metric::kCorner));
    draw->AddRect(from, to, look::kLine, Px(metric::kCorner));
    draw->ChannelsMerge();
    DrawPersonTools(entry, from, to, index);
    ImGui::SetCursorScreenPos({from.x, to.y});
}

// ─── What another window sent ───────────────────────────────────────────────

void EntryView::DrawRelayed(ChatEntry& entry, float width) {
    const bool isOpen = entry.fold == ChatEntry::Fold::Open;
    const float left = ImGui::GetCursorPosX();
    const ImVec2 from = ImGui::GetCursorScreenPos();
    std::string said = RelayedText(entry.text);
    said.resize(std::min(said.find('\n'), said.size()));
    if (said.size() > kLongestHeadline) {
        said.resize(kLongestHeadline);
        while (!said.empty() && (static_cast<unsigned char>(said.back()) & 0xc0) == 0x80) said.pop_back(); // not in the middle of a letter
        if (!said.empty()) said.back() = ' ';
        said += "...";
    }
    const std::string arrow = std::string("  ") + (isOpen ? icon::kChevronDown : icon::kChevronRight);
    m_page.Draw({{.text = "From " + entry.from, .face = GetFonts().bold}, {.text = "  " + said, .tint = look::kMuted}, {.text = arrow, .tint = look::kFaint}}, width);
    const ImVec2 size = ImGui::GetItemRectSize();
    const float below = ImGui::GetCursorPosY();
    ImGui::SetCursorScreenPos(from);
    if (ImGui::InvisibleButton("##relayed", {std::max(size.x, Px(metric::kField)), std::max(size.y, ReadingLine())})) entry.fold = isOpen ? ChatEntry::Fold::Own : ChatEntry::Fold::Open;
    NameItem("From " + entry.from);
    Tooltip(isOpen ? "Hide the message" : "Claude in the window of that project sent this. Click to see all that Claude got");
    if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImGui::SetCursorPos({left, below});
    if (isOpen) m_page.Draw({{.text = entry.text, .tint = look::kMuted, .size = metric::kSmallText}}, width);
}

// ─── All of them ────────────────────────────────────────────────────────────

void EntryView::DrawDot(const ChatEntry& entry, float top) const {
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float x = ImGui::GetCursorScreenPos().x + Px(kDotCenter), y = top + Px(kStepPadding) + ReadingLine() / 2;
    const bool isAlive = entry.isLive || (entry.kind == Kind::Tool && (entry.tool.state == State::Writing || entry.tool.state == State::Working));
    const float pulse = isAlive ? 0.5f + 0.5f * static_cast<float>(std::cos(ImGui::GetTime() * 2 * IM_PI)) : 1;
    draw->AddCircleFilled({x, y}, Px(kDotRadius), ImGui::GetColorU32(DotTint(entry), pulse));
}

void EntryView::DrawOne(ChatEntry& entry, float width, size_t index, bool isEnd) {
    const float left = ImGui::GetCursorPosX(), inner = width - Px(kGutter);
    Prepare(entry);
    ImGui::Dummy({0, Px(kStepPadding)});
    ImGui::SetCursorPosX(left + (IsStep(entry) ? Px(kGutter) : 0));
    ImGui::BeginGroup();
    switch (entry.kind) {
    case Kind::Person: DrawPerson(entry, width, index); break;
    case Kind::Text:
    case Kind::Local: Link(DrawMarkdown(m_page, BlocksOf(entry, entry.text), inner)); break;
    case Kind::Thinking: DrawThinking(entry, inner); break;
    case Kind::Relayed: DrawRelayed(entry, inner); break;
    case Kind::Tool: DrawTool(entry, inner); break;
    case Kind::Notice: m_page.Draw({{.text = entry.text, .tint = look::kMuted, .size = metric::kSmallText}}, inner, ReadingLine()); break;
    case Kind::Problem: m_page.Draw({{.text = entry.text, .tint = color::kRed}}, inner); break;
    }
    if (entry.time && isEnd && GetSettings().On("agent.timestamps") && (entry.kind == Kind::Person || entry.kind == Kind::Text)) {
        PushText(nullptr, metric::kTinyText);
        Tinted(ClockText(entry.time).c_str(), look::kFaint);
        ImGui::PopFont();
    }
    ImGui::Dummy({0, 0});
    ImGui::EndGroup();
    ImGui::Dummy({0, Px(kStepPadding)});
}

bool EntryView::IsHidden(const ChatEntry& entry) {
    if (!GetSettings().On("agent.focus-view")) return false;
    return entry.kind == Kind::Thinking || (entry.kind == Kind::Tool && (entry.tool.state == State::Done || entry.tool.state == State::Failed));
}

float EntryView::HeightOf(const ChatEntry& entry) { return IsHidden(entry) ? 0 : entry.drawn.height > 0 ? entry.drawn.height : Px(kBeforeMeasured); }

float EntryView::TopOf(const std::vector<ChatEntry>& entries, size_t index) {
    float top = 0;
    for (size_t i = 0; i < std::min(index, entries.size()); ++i) top += HeightOf(entries[i]);
    return top;
}

EntryAction EntryView::Draw(std::vector<ChatEntry>& entries, float width, bool isWorking) {
    m_action = {};
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0));
    const ImVec2 origin = ImGui::GetCursorPos(), screen = ImGui::GetCursorScreenPos();
    const ImRect clip = ImGui::GetCurrentWindow()->ClipRect;
    const ImGuiID ids = ImGui::GetID("##entries");
    // A few that were never seen are measured in each frame, from the end up, so that the scroll bar becomes right.
    std::vector<bool> measures(entries.size(), false);
    size_t budget = kMeasuredPerFrame;
    for (size_t i = entries.size(); i-- > 0 && budget > 0;)
        if (entries[i].drawn.measured != entries[i].revision || entries[i].drawn.width != width) measures[i] = true, --budget;

    float y = 0, moved = 0;
    for (size_t i = 0; i < entries.size(); ++i) {
        ChatEntry& entry = entries[i];
        if (IsHidden(entry)) continue;
        const float top = screen.y + y, known = HeightOf(entry);
        const bool isSeen = top + known >= clip.Min.y && top <= clip.Max.y;
        if (isSeen || measures[i] || m_page.IsCopying()) {
            m_page.StartPart(static_cast<uint32_t>(i));
            ImGui::SetCursorPos({origin.x, origin.y + y});
            ImGui::PushOverrideID(ImHashData(&i, sizeof i, ids));
            DrawOne(entry, width, i, entry.kind == Kind::Person || (i + 1 == entries.size() ? !isWorking : entries[i + 1].kind == Kind::Person));
            ImGui::PopID();
            const float height = ImGui::GetCursorPosY() - origin.y - y;
            if (top + known < clip.Min.y) moved += height - known; // what grows above must not push what is being read
            entry.drawn.height = height, entry.drawn.width = width, entry.drawn.measured = entry.revision;
            if (IsStep(entry)) ImGui::SetCursorScreenPos({screen.x, top}), DrawDot(entry, top);
            y += height;
        } else {
            y += known;
        }
    }
    ImGui::SetCursorPos({origin.x, origin.y + y});
    ImGui::Dummy({0, 0});
    ImGui::PopStyleVar();
    if (moved != 0) ImGui::SetScrollY(ImGui::GetScrollY() + moved);
    return m_action;
}

} // namespace uz::editor
