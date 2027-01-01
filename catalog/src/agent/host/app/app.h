#pragma once
#include "platform/host.h"
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace uz::editor {

enum class LogLevel { Info, Warning, Error };

/// What the code of the assistant sees of the program around it. In UzEditor this is the editor, here it is the catalogue,
/// which fills the functions (agent/panel.cpp) and knows nothing of the assistant otherwise.
class App {
public:
    struct Project {
        std::filesystem::path folder;
    };
    struct Line {
        LogLevel level = LogLevel::Info;
        std::string time, source, text;
    };
    /// A picture of the catalogue, 4 bytes for each pixel.
    struct Seen {
        std::vector<unsigned char> rgba;
        int width = 0, height = 0;
        std::string name;
    };

    std::optional<Project> info;
    Host host;
    std::vector<Line> log;
    struct {
        bool agent = false;
    } panels;

    /// What the person looks at, in brackets, for the first line of each message.
    std::function<std::string()> seen;
    /// The same in two or three words, for the button that shows it.
    std::function<std::string()> seenShort;
    /// Asks for a picture of the view, or for a strip of the clip around the moment. It arrives in `pictures` some frames later.
    std::function<void(bool strip)> askPicture;
    /// If the view plays a clip, so that a strip of it means something.
    std::function<bool()> hasClip;
    std::vector<Seen> pictures;

    void Log(LogLevel level, std::string source, std::string text);
    /// Shows a line at the foot of the panel for some seconds.
    void Notify(LogLevel level, const std::string& source, const std::string& text);
    /// Empty when nothing was said in the last seconds.
    const std::string& Notice() const;
    void OpenText(const std::string& path, int line);

private:
    std::string m_notice;
    double m_until = 0;
};

} // namespace uz::editor
