#include "agent/mentions.h"
#include "app/app.h"
#include "platform/files.h"
#include "ui/icons.h"
#include <algorithm>
#include <cctype>
#include <format>
#include <imgui.h>
#include <set>
#include <windows.h>

namespace uz::editor {
namespace {

namespace fs = std::filesystem;

constexpr double kReadEvery = 30;
constexpr size_t kMostWalked = 20000;
constexpr size_t kLinesOfLog = 60;

std::string Lower(std::string_view text) {
    std::string lower(text);
    for (char& letter : lower) letter = static_cast<char>(std::tolower(static_cast<unsigned char>(letter)));
    return lower;
}

/// How well a path answers a search, the lower the better, and -1 when it does not. `query` is in small letters.
int Distance(const std::string& path, std::string_view query) {
    if (query.empty()) return static_cast<int>(std::ranges::count(path, '/'));
    const std::string lower = Lower(path);
    const size_t name = lower.rfind('/') == std::string::npos ? 0 : lower.rfind('/') + 1;
    const int length = static_cast<int>(path.size());
    if (const size_t at = lower.find(query, name); at != std::string::npos) return (at == name ? 0 : 200) + length;
    if (lower.contains(query)) return 600 + length;
    // The letters in order, as in "swcpp" for "scene/scene_view.cpp".
    size_t at = 0;
    for (const char letter : query) {
        at = lower.find(letter, at);
        if (at == std::string::npos) return -1;
        ++at;
    }
    return 2000 + length;
}

std::vector<std::string> Walk(const fs::path& folder) {
    std::vector<std::string> files;
    std::error_code problem;
    for (auto entry = fs::recursive_directory_iterator(folder, fs::directory_options::skip_permission_denied, problem); entry != fs::recursive_directory_iterator() && files.size() < kMostWalked; entry.increment(problem)) {
        if (problem) break;
        const std::string name = PathText(entry->path().filename());
        if (entry->is_directory(problem) && (name.starts_with('.') || name == "build" || name == "node_modules")) entry.disable_recursion_pending();
        else if (entry->is_regular_file(problem)) files.push_back(PathText(entry->path().lexically_relative(folder)));
    }
    return files;
}

Attachment TextAttachment(std::string name, std::string text) { return {Attachment::Kind::Text, std::move(name), std::move(text), "", ""}; }

std::string LogText(const App& app) {
    std::string text;
    for (size_t i = app.log.size() - std::min(app.log.size(), kLinesOfLog); i < app.log.size(); ++i) text += std::format("{} {}: {}\n", app.log[i].time, app.log[i].source, app.log[i].text);
    return text;
}

} // namespace

void MentionFiles::Read() {
    m_nextRead = ImGui::GetTime() + kReadEvery;
    m_arriving.clear();
    wchar_t git[MAX_PATH] = {};
    m_isReading = SearchPathW(nullptr, L"git.exe", nullptr, MAX_PATH, git, nullptr) && m_git.Start(git, {"-c", "core.quotepath=off", "ls-files", "-co", "--exclude-standard"}, m_folder);
    if (!m_isReading) m_walk.Start([folder = m_folder] { return Walk(folder); });
}

void MentionFiles::Update(const fs::path& folder) {
    if (folder != m_folder) {
        m_folder = folder, m_files.clear(), m_nextRead = 0;
        m_git.Kill(), m_walk.Drop();
        m_isReading = false;
    }
    if (std::optional<std::vector<std::string>> walked = m_walk.Take()) m_files = std::move(*walked);
    if (m_isReading) {
        const bool isAlive = m_git.IsRunning(); // asked before reading, so that the last lines are not lost
        for (std::vector<std::string> lines = m_git.ReadLines(); !lines.empty(); lines = m_git.ReadLines()) std::ranges::move(lines, std::back_inserter(m_arriving));
        if (isAlive) return;
        m_isReading = false;
        if (m_git.ExitCode() == 0 && !m_arriving.empty()) m_files = std::exchange(m_arriving, {});
        else m_walk.Start([folder = m_folder] { return Walk(folder); });
    }
    if (!IsReading() && ImGui::GetTime() >= m_nextRead) Read();
}

std::vector<Mention> FindMentions(App& app, const MentionFiles& files, std::string_view query, size_t most) {
    const std::string wanted = Lower(query);
    std::vector<std::pair<int, Mention>> found;
    const auto add = [&](int distance, Mention mention) {
        if (distance >= 0) found.emplace_back(distance, std::move(mention));
    };
    const auto written = [](const std::string& path) { return path.contains(' ') ? "@\"" + path + "\" " : "@" + path + " "; };
    std::set<std::string> folders;
    for (const std::string& file : files.All()) {
        const size_t cut = file.rfind('/');
        const std::string folder = cut == std::string::npos ? "" : file.substr(0, cut);
        if (const int distance = Distance(file, wanted); distance >= 0) add(distance, {icon::kFileText, file.substr(cut == std::string::npos ? 0 : cut + 1), folder, written(file), {}});
        if (!folder.empty() && folders.insert(folder).second)
            if (const int distance = Distance(folder, wanted); distance >= 0) add(distance + 1, {icon::kFolder, folder.substr(folder.rfind('/') == std::string::npos ? 0 : folder.rfind('/') + 1), folder + "/", written(folder + "/"), {}});
    }
    if (const int distance = Distance("output log", wanted); distance >= 0) add(wanted.empty() ? 1000 : distance, {icon::kScrollText, "Output log", "the last messages of the catalogue", "", TextAttachment("Output log", LogText(app))});
    const size_t shown = std::min(most, found.size());
    std::ranges::partial_sort(found, found.begin() + static_cast<std::ptrdiff_t>(shown), std::less(), [](const auto& each) { return each.first; });
    std::vector<Mention> best;
    for (size_t i = 0; i < shown; ++i) best.push_back(std::move(found[i].second));
    return best;
}

} // namespace uz::editor
