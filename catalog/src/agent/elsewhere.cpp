#include "agent/elsewhere.h"
#include "agent/claude_link.h"
#include "platform/files.h"
#include "platform/json_text.h"
#include <imgui.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace uz::editor {
namespace {

constexpr double kLookEvery = 2;

/// The file of a program that fell stays there.
bool IsAlive(unsigned long id) {
    const HANDLE process = id ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id) : nullptr;
    DWORD code = 0;
    const bool lives = process && GetExitCodeProcess(process, &code) && code == STILL_ACTIVE;
    if (process) CloseHandle(process);
    return lives;
}

} // namespace

bool LiveSessions::Has(const AccountFolders& accounts, const std::string& session) const {
    if (session.empty()) return false;
    if (const double now = ImGui::GetTime(); now >= m_next) {
        m_next = now + kLookEvery;
        m_sessions.clear();
        for (const auto& [id, folder] : accounts) {
            std::error_code problem;
            for (const auto& entry : std::filesystem::directory_iterator(folder / "sessions", problem)) {
                if (entry.path().extension() != ".json") continue;
                const Json read = Json::parse(ReadFile(entry.path()), nullptr, false);
                if (read.is_object() && IsAlive(static_cast<unsigned long>(NumberOf(read, "pid")))) m_sessions.insert(TextOf(read, "sessionId"));
            }
        }
    }
    return m_sessions.contains(session);
}

} // namespace uz::editor
