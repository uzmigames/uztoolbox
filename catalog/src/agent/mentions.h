#pragma once
#include "agent/timeline.h"
#include "platform/later.h"
#include "platform/process.h"
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace uz::editor {

class App;

/// Something that "@" can put in a message.
struct Mention {
    const char* icon = "";
    std::string name;
    std::string detail;
    /// What is written in the message. Empty for one that goes as an attachment.
    std::string text;
    Attachment attachment;
};

/// The files of a folder, as git knows them, for the search of "@". Read outside of the window, and again after a while.
class MentionFiles {
public:
    void Update(const std::filesystem::path& folder);
    const std::vector<std::string>& All() const { return m_files; }
    bool IsReading() const { return m_isReading || m_walk.IsWorking(); }

private:
    void Read();

    std::filesystem::path m_folder;
    ChildProcess m_git;
    bool m_isReading = false;
    std::vector<std::string> m_arriving;
    std::vector<std::string> m_files;
    /// For a folder without git.
    Later<std::vector<std::string>> m_walk;
    double m_nextRead = 0;
};

/// The best ones for what was written after "@": files and folders, entities of the scene, the log, the open document.
std::vector<Mention> FindMentions(App& app, const MentionFiles& files, std::string_view query, size_t most);

} // namespace uz::editor
