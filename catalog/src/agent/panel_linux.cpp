#include "agent/panel.h"

// The link with Claude Code is written for Windows; here the column says so.

namespace catalog {

struct AgentPanel::Inside {
    bool open = false;
};

AgentPanel::AgentPanel(AgentHooks) : in_(std::make_unique<Inside>()) {}
AgentPanel::~AgentPanel() = default;
bool AgentPanel::open() const { return in_->open; }
void AgentPanel::show(bool open) { in_->open = open; }

void AgentPanel::draw(ImVec2 at, ImVec2 size, float) {
    ImGui::SetNextWindowPos(at);
    ImGui::SetNextWindowSize(size);
    ImGui::Begin("the assistant", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::TextWrapped("The assistant is only for Windows. F6 closes this.");
    ImGui::End();
}

bool AgentPanel::update() { return false; }
bool AgentPanel::busy() const { return false; }
bool AgentPanel::alive() const { return false; }
void AgentPanel::give(const std::vector<std::uint8_t>&, int, int, const std::string&, const std::string&) {}
void AgentPanel::dropped(const std::vector<std::filesystem::path>&) {}
void AgentPanel::type(const std::string&) {}
void AgentPanel::send() {}
std::string AgentPanel::state() const { return "{}"; }

} // namespace catalog
