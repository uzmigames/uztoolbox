#include "agent/accounts_page.h"
#include "agent/assistant.h"
#include "agent/look.h"
#include "app/app.h"
#include "platform/files.h"
#include "platform/host.h"
#include "ui/icons.h"
#include "ui/item_names.h"
#include "ui/widgets.h"
#include <algorithm>
#include <format>
#include <imgui_internal.h>
#include <imgui_stdlib.h>
#include <optional>
#include <utility>

namespace uz::editor {
namespace {

constexpr float kBarHeight = 4;
constexpr double kNearlyFull = 0.8;
constexpr const char* kTerms = "https://www.anthropic.com/legal/consumer-terms";
constexpr const char* kLimits = "https://code.claude.com/docs/en/legal-and-compliance";
constexpr const char* kManyAccounts = "https://code.claude.com/docs/en/authentication#log-in-with-multiple-accounts";

void Wrapped(const std::string& text, ImU32 tint, float size = metric::kSmallText) {
    PushText(nullptr, size);
    ImGui::PushTextWrapPos(0);
    Tinted(text.c_str(), tint);
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
}

} // namespace

std::string AccountStateText(const Account& account) {
    if (account.isLoggingIn) return "Finish the login in the window that opened";
    switch (account.state) {
    case Account::State::Unknown: return account.isAskingStatus ? "Asking Claude Code..." : "Not asked yet";
    case Account::State::Out: return "Not logged in";
    case Account::State::Failed: return account.detail;
    case Account::State::In: break;
    }
    return account.detail.empty() ? "Logged in" : account.detail;
}

void DrawLimit(const AccountLimit& limit, float width) {
    const bool isOver = limit.returns && limit.returns <= Now();
    const double used = isOver ? 0 : std::clamp(limit.used, 0.0, 1.0);
    const std::string name = LimitName(limit.kind), right = std::format("{:.0f}%", used * 100) + (limit.returns && !isOver ? ", starts again " + ClockText(limit.returns) : "");
    PushText(nullptr, metric::kTinyText);
    const ImVec2 from = ImGui::GetCursorScreenPos();
    const float line = ImGui::GetTextLineHeight(), bar = from.y + line + Px(3);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddText(from, look::kMuted, name.c_str());
    draw->AddText({from.x + width - ImGui::CalcTextSize(right.c_str()).x, from.y}, look::kFaint, right.c_str());
    draw->AddRectFilled({from.x, bar}, {from.x + width, bar + Px(kBarHeight)}, look::kLine, Px(2));
    const ImU32 tint = used >= 1 ? color::kRed : used >= kNearlyFull ? color::kGold : color::kBlue;
    if (used > 0) draw->AddRectFilled({from.x, bar}, {from.x + std::max(Px(kBarHeight), width * static_cast<float>(used)), bar + Px(kBarHeight)}, tint, Px(2));
    ImGui::PopFont();
    ImGui::Dummy({width, line + Px(3 + kBarHeight + 3)});
}

bool DrawAutomatic(Assistant& assistant, const char* label) {
    Accounts& accounts = assistant.shared.accounts;
    bool hasChanged = Checkbox("##automatic", &accounts.isAutomatic);
    NameItem(label);
    ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::AlignTextToFramePadding();
    Wrapped(label, look::kText);
    if (ImGui::IsItemClicked()) accounts.isAutomatic = !accounts.isAutomatic, hasChanged = true;
    Wrapped("Only accounts that are yours. The text of the conversation goes along, also to an account of another organization. Anthropic does not confirm that a program may change between subscriptions.", look::kFaint, metric::kTinyText);
    PushText(nullptr, metric::kTinyText);
    ImGui::TextLinkOpenURL("What Anthropic says about limits", kLimits);
    ImGui::PopFont();
    ImGui::EndGroup();
    assistant.shared.hasChanged |= hasChanged;
    return hasChanged;
}

void AccountsPage::Open(Assistant& assistant) {
    m_problem.clear(), m_isRenaming = m_isLeaving = false;
    Accounts& accounts = assistant.shared.accounts;
    for (const auto& account : accounts.All()) accounts.AskStatus(*account), accounts.AskUsage(*account);
}

void AccountsPage::DrawName(Assistant& assistant, Account& account) {
    if (m_isRenaming && m_renamed == account.Id()) {
        const FieldRow field;
        ImGui::SetNextItemWidth(-Px(1));
        if (std::exchange(m_wantsName, false)) ImGui::SetKeyboardFocusHere();
        const bool ends = ImGui::InputText("##name", &m_name, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
        if (ImGui::IsKeyPressed(ImGuiKey_Escape)) return void(m_isRenaming = false);
        if (!ends && !ImGui::IsItemDeactivated()) return;
        if (!m_name.empty()) account.name = m_name, assistant.shared.hasChanged = true;
        m_isRenaming = false;
        return;
    }
    const bool isUsed = &account == &assistant.shared.accounts.InUse();
    PushText(GetFonts().bold, metric::kText);
    Tinted(account.name.c_str(), account.isOn || isUsed ? look::kText : look::kFaint);
    ImGui::PopFont();
    if (!isUsed) return;
    ImGui::SameLine(0, Px(metric::kMargin));
    PushText(nullptr, metric::kTinyText);
    const ImVec2 size = ImGui::CalcTextSize("In use"), from = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddRectFilled({from.x, from.y}, {from.x + size.x + Px(10), from.y + size.y + Px(3)}, IM_COL32(217, 119, 87, 60), Px(metric::kSmallCorner));
    ImGui::GetWindowDrawList()->AddText({from.x + Px(5), from.y + Px(1)}, IM_COL32(240, 160, 130, 255), "In use");
    ImGui::PopFont();
    ImGui::Dummy({size.x + Px(10), size.y});
}

void AccountsPage::DrawButtons(App& app, Assistant& assistant, Account& account, size_t index) {
    Accounts& accounts = assistant.shared.accounts;
    const bool isUsed = &account == &accounts.InUse();
    if (m_isLeaving && m_leaving == account.Id()) {
        Wrapped("Log out of " + account.name + "? Its conversations stay on this computer.", color::kGold);
        if (TextButton(icon::kLogOut, "Log out")) accounts.Login(account, false), m_isLeaving = false;
        ImGui::SameLine();
        if (TextButton(icon::kX, "Cancel")) m_isLeaving = false;
        return;
    }
    if (account.isLoggingIn) return;
    if (account.state != Account::State::In) {
        if (TextButton(icon::kLogIn, "Log in", account.state == Account::State::Out)) accounts.Login(account, true);
        Tooltip("Opens the login of Claude Code itself, in a window of its own. The catalogue never sees the password or the key");
        ImGui::SameLine();
    }
    if (!isUsed && account.state != Account::State::Out) {
        if (TextButton(icon::kCheck, "Use this one", account.state == Account::State::In)) assistant.UseAccount(app, account, false);
        ImGui::SameLine();
    }
    if (IconButton("more", icon::kEllipsis, ("More about " + account.name).c_str())) ImGui::OpenPopup("##more");
    if (!BeginMenuPopup("##more")) return;
    if (MenuEntry("Rename", icon::kPencil)) m_isRenaming = m_wantsName = true, m_renamed = account.Id(), m_name = account.name;
    if (MenuEntry("Look again", icon::kRefreshCw)) accounts.AskStatus(account), accounts.AskUsage(account);
    if (MenuEntry(account.isOn ? "Do not go on with it when a limit ends" : "Go on with it when a limit ends", account.isOn ? icon::kEyeOff : icon::kEye)) account.isOn = !account.isOn, assistant.shared.hasChanged = true;
    if (MenuEntry("Move up", icon::kArrowUp, nullptr, false, index > 0)) accounts.Move(index, index - 1), assistant.shared.hasChanged = true;
    if (MenuEntry("Move down", icon::kArrowDown, nullptr, false, index + 1 < accounts.All().size())) accounts.Move(index, index + 1), assistant.shared.hasChanged = true;
    ImGui::Separator();
    if (account.state == Account::State::In && MenuEntry("Log out...", icon::kLogOut)) m_isLeaving = true, m_leaving = account.Id();
    if (account.state != Account::State::In && MenuEntry("Log in again...", icon::kLogIn)) accounts.Login(account, true);
    if (MenuEntry("Open its folder", icon::kFolderOpen)) app.host.OpenFolder(accounts.FolderOf(account));
    const bool canForget = accounts.All().size() > 1 && !isUsed;
    if (MenuEntry("Take it out of this list", icon::kX, nullptr, false, canForget)) accounts.Forget(account), assistant.shared.hasChanged = true;
    Tooltip("The login and the folder stay as they are");
    ImGui::EndPopup();
}

void AccountsPage::DrawOne(App& app, Assistant& assistant, size_t index) {
    Account& account = *assistant.shared.accounts.All()[index];
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Px(metric::kWideMargin), Px(10)));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, Px(metric::kCorner));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, look::kBox);
    ImGui::BeginChild("##account", {0, 0}, ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    DrawName(assistant, account);
    const bool isOut = account.state == Account::State::Out || account.state == Account::State::Failed;
    Wrapped(AccountStateText(account), account.isLoggingIn ? color::kBlue : isOut ? color::kGold : look::kMuted);
    if (account.isLoggingIn) app.host.Wake();
    if (account.state == Account::State::In) {
        ImGui::Dummy({0, Px(2)});
        for (const AccountLimit& limit : account.limits) DrawLimit(limit, ImGui::GetContentRegionAvail().x);
        if (account.isAskingUsage) Wrapped("Asking for the limits...", look::kFaint, metric::kTinyText);
        else if (account.limits.empty()) Wrapped("Claude Code did not tell the limits of this account", look::kFaint, metric::kTinyText);
        else if (account.limitsRead) Wrapped(Now() - account.limitsRead < 60 ? "Read now" : "Read " + AgoText(account.limitsRead) + " ago", look::kFaint, metric::kTinyText);
    }
    ImGui::Dummy({0, Px(2)});
    DrawButtons(app, assistant, account, index); // the last, since it can take the account out of the list
    ImGui::EndChild();
}

void AccountsPage::DrawOffers(App&, Assistant& assistant) {
    Accounts& accounts = assistant.shared.accounts;
    const std::vector<std::filesystem::path> offers = accounts.Offers();
    if (offers.empty()) return;
    ImGui::SeparatorText("Found on this computer");
    std::optional<std::filesystem::path> added;
    for (const std::filesystem::path& folder : offers) {
        const std::string name = PathText(folder.filename());
        ImGui::PushID(name.c_str());
        ImGui::AlignTextToFramePadding();
        ClippedText(Labeled(icon::kUser, name).c_str(), ImGui::GetContentRegionAvail().x - Px(80), look::kText);
        ImGui::SameLine();
        AlignRight(Px(64));
        if (TextButton(icon::kPlus, "Add", false, Px(64))) added = folder;
        ImGui::PopID();
    }
    if (offers.size() > 1 && TextButton(icon::kPlus, "Add all of them"))
        for (const std::filesystem::path& folder : offers) accounts.Add(folder, ""), accounts.AskStatus(*accounts.All().back()), accounts.AskUsage(*accounts.All().back());
    else if (added) accounts.Add(*added, ""), accounts.AskStatus(*accounts.All().back()), accounts.AskUsage(*accounts.All().back());
    else return;
    assistant.shared.hasChanged = true;
}

void AccountsPage::DrawNew(App&, Assistant& assistant) {
    ImGui::SeparatorText("Another account");
    const FieldRow field;
    ImGui::SetNextItemWidth(-Px(132));
    const bool enters = ImGui::InputTextWithHint("##new", "A name for it, such as work", &m_new, ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    ImGui::BeginDisabled(m_new.empty());
    if (TextButton(icon::kLogIn, "Add and log in", false, Px(124)) || enters) {
        Accounts& accounts = assistant.shared.accounts;
        m_problem = accounts.AddNew(m_new);
        if (m_problem.empty()) accounts.Login(*accounts.All().back(), true), m_new.clear(), assistant.shared.hasChanged = true;
    }
    ImGui::EndDisabled();
    if (!m_problem.empty()) Wrapped(m_problem, color::kRed);
}

void AccountsPage::Draw(App& app, Assistant& assistant) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Px(metric::kWideMargin), Px(metric::kMargin)));
    ImGui::BeginChild("##accounts", {0, 0}, ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(Px(6), Px(6)));
    Wrapped("All the conversations use one account. When you choose another, they go on with it and keep what was said.", look::kMuted);
    DrawAutomatic(assistant, "Go on with another account when this one reaches its limit");
    ImGui::Dummy({0, Px(2)});
    for (size_t i = 0; i < assistant.shared.accounts.All().size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        DrawOne(app, assistant, i);
        ImGui::PopID();
    }
    DrawOffers(app, assistant);
    DrawNew(app, assistant);
    ImGui::Dummy({0, Px(metric::kMargin)});
    Wrapped("Use only accounts that are yours. Anthropic does not allow an account to be shared with another person, and the limits of a member of a team are of that member.", look::kFaint, metric::kTinyText);
    PushText(nullptr, metric::kTinyText);
    ImGui::TextLinkOpenURL("Terms of Anthropic", kTerms);
    ImGui::SameLine();
    ImGui::TextLinkOpenURL("Several accounts in Claude Code", kManyAccounts);
    ImGui::PopFont();
    ImGui::PopStyleVar();
    ImGui::EndChild();
}

} // namespace uz::editor
