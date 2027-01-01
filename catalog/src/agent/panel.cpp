#include "agent/panel.h"
#include "agent/assistant.h"
#include "agent/pictures.h"
#include "app/app.h"
#include "ui/theme.h"
#include <algorithm>
#include <cstdlib>

namespace catalog {

using namespace uz::editor;

struct AgentPanel::Inside {
    uz::editor::App app;
    Assistant assistant;
};

AgentPanel::AgentPanel(AgentHooks hooks) : in_(std::make_unique<Inside>()) {
    App& app = in_->app;
    app.info = App::Project{hooks.root};
    app.host.window = hooks.window;
    app.host.isHidden = hooks.hidden;
    app.host.makePicture = std::move(hooks.picture);
    app.seen = std::move(hooks.seen);
    app.seenShort = std::move(hooks.brief);
    app.hasClip = std::move(hooks.has_clip);
    app.askPicture = std::move(hooks.ask);
    const wchar_t* home = _wgetenv(L"USERPROFILE");
    const bool isTest = !hooks.program.empty(); // what stands for Claude Code must not see the accounts
    const wchar_t* own = isTest ? _wgetenv(L"UZCATALOG_TEST_HOME") : home; // a folder of its own, where a test wants conversations kept
    in_->assistant.Open(app, {.program = hooks.program, .home = own ? own : L"", .isOwnHome = home && !isTest, .store = hooks.store, .server = hooks.server});
    in_->assistant.Trust(hooks.root); // the project of the catalogue itself
}

AgentPanel::~AgentPanel() = default;

bool AgentPanel::open() const { return in_->app.panels.agent; }

void AgentPanel::show(bool open) {
    if (open) in_->assistant.Focus(in_->app);
    else in_->app.panels.agent = false;
    in_->app.host.Wake();
}

void AgentPanel::draw(ImVec2 at, ImVec2 size, float scale) {
    const ThemeScope theme(scale);
    const std::string& notice = in_->app.Notice();
    const float foot = notice.empty() ? 0 : ImGui::GetFrameHeight() + Px(6);
    ImGui::SetNextWindowPos(at);
    ImGui::SetNextWindowSize({size.x, size.y - foot});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    constexpr ImGuiWindowFlags kFixed = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus;
    ImGui::Begin("the assistant", nullptr, kFixed);
    ImGui::PopStyleVar(2);
    in_->assistant.Draw(in_->app);
    ImGui::End();
    if (foot <= 0) return;
    ImGui::SetNextWindowPos({at.x, at.y + size.y - foot});
    ImGui::SetNextWindowSize({size.x, foot});
    ImGui::Begin("what the assistant says", nullptr, kFixed | ImGuiWindowFlags_NoInputs);
    ImGui::TextUnformatted(notice.c_str());
    ImGui::End();
}

bool AgentPanel::update() {
    in_->assistant.Update(in_->app);
    return in_->app.host.TakeWake();
}

bool AgentPanel::busy() const {
    const Assistant& assistant = in_->assistant;
    return assistant.shared.accounts.IsBusy() || assistant.IsLooking() || assistant.IsLookingForAccount() || !in_->app.Notice().empty() ||
           std::ranges::any_of(assistant.Tabs(), [](const auto& tab) { return tab->IsWorking() || tab->IsReading() || tab->IsStopping(); });
}

bool AgentPanel::alive() const { return std::ranges::any_of(in_->assistant.Tabs(), [](const auto& tab) { return tab->HasProcess(); }); }

void AgentPanel::give(const std::vector<std::uint8_t>& rgba, int width, int height, const std::string& name, const std::string& about) {
    std::vector<Attachment>& attachments = in_->assistant.Active().draft.attachments;
    attachments.push_back(PictureFromPixels(rgba.data(), width, height, name));
    if (!about.empty()) attachments.push_back({Attachment::Kind::Text, name + ", what it shows", about, "", ""});
    show(true);
}

void AgentPanel::dropped(const std::vector<std::filesystem::path>& files) {
    in_->assistant.TakeDropped(in_->app, files);
    in_->app.host.Wake();
}

void AgentPanel::type(const std::string& text) { in_->assistant.Propose(in_->app, text); }
void AgentPanel::send() { in_->assistant.Send(in_->app); }
std::string AgentPanel::state() const {
    const Assistant& assistant = in_->assistant;
    std::string why; // what keeps the window awake for it
    const auto add = [&](bool is, const char* what) { if (is) why += why.empty() ? what : std::string(", ") + what; };
    for (const auto& account : assistant.shared.accounts.All())
        add(account->isAskingStatus, "status"), add(account->isAskingUsage, "usage"), add(account->isLoggingIn, "login");
    add(assistant.IsLooking(), "conversations"), add(assistant.IsLookingForAccount(), "account"), add(!in_->app.Notice().empty(), "notice");
    for (const auto& tab : assistant.Tabs()) add(tab->IsWorking(), "working"), add(tab->IsReading(), "reading"), add(tab->IsStopping(), "stopping");
    return assistant.State() + ",\"agentBusy\":\"" + why + "\"";
}

} // namespace catalog
