#include "agent/account_change.h"
#include "agent/assistant.h"
#include "app/app.h"
#include "platform/host.h"
#include <algorithm>
#include <imgui.h>

namespace uz::editor {
namespace {

/// An account that does not say in this time how much room it has comes after those that did.
constexpr double kLooksFor = 30;

} // namespace

void AccountChange::Update(App& app, Assistant& assistant) {
    Accounts& accounts = assistant.shared.accounts;
    // One that leaves already goes on with the account in use when its answer ends, without a choice here.
    const bool isWaiting = std::ranges::any_of(assistant.Tabs(), [](const auto& tab) { return tab->IsBlocked() && tab->CanContinue() && !tab->WillLeave(); });
    if (!accounts.isAutomatic || !isWaiting) {
        m_lookUntil = 0;
        m_answered = accounts.isAutomatic ? accounts.Refusals() : 0; // turned on over a refusal, it still deals with that one
        return;
    }
    if (m_answered == accounts.Refusals()) return; // no account had room, so the person decides
    app.host.Wake();
    const double now = ImGui::GetTime();
    const auto isAsked = [&](const auto& account) { return account->isOn && account.get() != &accounts.InUse(); };
    if (!IsLooking()) {
        m_lookUntil = now + kLooksFor;
        for (const auto& account : accounts.All())
            if (isAsked(account)) accounts.AskStatus(*account), accounts.AskUsage(*account);
    }
    if (now < m_lookUntil && std::ranges::any_of(accounts.All(), [&](const auto& account) { return isAsked(account) && account->IsBusy(); })) return;
    m_lookUntil = 0;
    m_answered = accounts.Refusals();
    const std::string full = accounts.InUse().name + " reached its limit";
    if (const Account* next = accounts.Roomiest()) return assistant.UseAccount(app, *next, false, full + ", so this goes on with " + next->name);
    app.Log(LogLevel::Warning, "Agent", full + ", and no other account of the list has room");
}

} // namespace uz::editor
