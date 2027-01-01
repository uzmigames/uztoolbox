#pragma once
#include <cstdint>
#include <filesystem>
#include <functional>
#include <imgui.h>
#include <memory>
#include <string>
#include <vector>

/// The assistant as the catalogue sees it: a column beside the model that talks with the Claude Code of this computer.
/// The one header of the panel that the catalogue includes.

namespace catalog {

struct AgentHooks {
    void* window = nullptr;
    /// Nobody looks at it: nothing flashes and no dialog opens.
    bool hidden = false;
    /// The project that Claude works in.
    std::filesystem::path root;
    /// What stands for Claude Code in a test. Empty is the one of this computer.
    std::filesystem::path program;
    /// The script that gives every conversation the commands of this window. Empty gives none.
    std::filesystem::path server;
    /// Folder of what the panel remembers. Empty remembers nothing.
    std::filesystem::path store;
    /// What is in the view, for Claude, and the same in a few letters for the person.
    std::function<std::string()> seen, brief;
    std::function<bool()> has_clip;
    /// The person wants the view in the message, or a strip of the clip round this moment. It comes by give().
    std::function<void(bool strip)> ask;
    std::function<std::function<ImTextureID()>(const unsigned char* rgba, std::uint32_t width, std::uint32_t height)> picture;
};

class AgentPanel {
public:
    explicit AgentPanel(AgentHooks hooks);
    ~AgentPanel();

    bool open() const;
    void show(bool open);
    /// In a window of its own over the whole of the column.
    void draw(ImVec2 at, ImVec2 size, float scale);

    /// Takes what Claude said since. True: there is something new to draw.
    bool update();
    /// An answer, a list or an account is on its way: update() has to run often.
    bool busy() const;
    /// A conversation has its process, which can speak by itself.
    bool alive() const;

    /// A picture for the message that is being written, and what it is when that is not plain to see.
    void give(const std::vector<std::uint8_t>& rgba, int width, int height, const std::string& name, const std::string& about = {});
    void dropped(const std::vector<std::filesystem::path>& files);
    void type(const std::string& text);
    void send();
    /// A JSON object, for the report of a hidden run.
    std::string state() const;

private:
    struct Inside;
    std::unique_ptr<Inside> in_;
};

} // namespace catalog
