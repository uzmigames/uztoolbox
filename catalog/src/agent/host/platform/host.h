#pragma once
#include "platform/later.h"
#include <cstdint>
#include <filesystem>
#include <functional>
#include <imgui.h>
#include <vector>

namespace uz::editor {

/// What the assistant needs of the window of the catalogue. The window itself belongs to run_window in app.cpp.
class Host {
public:
    void* window = nullptr;
    /// A run without a window opens nothing on the screen of the person.
    bool isHidden = false;
    /// Gives a picture to the graphics card, and returns how to draw it.
    std::function<std::function<ImTextureID()>(const unsigned char* rgba, uint32_t width, uint32_t height)> makePicture;

    /// The next frame comes soon, because something is moving.
    void Wake() const { m_wants = true; }
    bool TakeWake() const { return std::exchange(m_wants, false); }
    /// The button of the window blinks when another window is in front.
    void CallPerson() const;
    bool IsHidden() const { return isHidden; }
    void OpenFolder(const std::filesystem::path& folder) const;
    /// In the program that Windows has for it.
    void OpenFile(const std::filesystem::path& file) const;
    void PickFolder(Later<std::filesystem::path>& result) const;
    void PickFiles(Later<std::vector<std::filesystem::path>>& result, const wchar_t* name, const wchar_t* patterns) const;

private:
    mutable bool m_wants = false;
};

} // namespace uz::editor
