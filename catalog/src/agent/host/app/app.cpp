#include "app/app.h"
#include "platform/files.h"
#include <chrono>
#include <format>

namespace uz::editor {
namespace {
constexpr size_t kMostLines = 500;
constexpr double kNoticeSeconds = 6;
} // namespace

void App::Log(LogLevel level, std::string source, std::string text) {
    const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::current_zone()->to_local(std::chrono::system_clock::now()));
    if (log.size() >= kMostLines) log.erase(log.begin(), log.begin() + kMostLines / 5);
    log.push_back({level, std::format("{:%H:%M:%S}", now), std::move(source), std::move(text)});
}

void App::Notify(LogLevel level, const std::string& source, const std::string& text) {
    Log(level, source, text);
    m_notice = text;
    m_until = ImGui::GetTime() + kNoticeSeconds;
    host.Wake();
}

const std::string& App::Notice() const {
    static const std::string kNone;
    return ImGui::GetTime() < m_until ? m_notice : kNone;
}

void App::OpenText(const std::string& path, int) {
    if (info) host.OpenFile(info->folder / PathFrom(path));
}

} // namespace uz::editor
