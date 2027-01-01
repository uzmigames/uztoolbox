#pragma once
#include <cstdint>
#include <functional>
#include <imgui.h>
#include <memory>

namespace uz::editor {

class Host;

/// A picture on the graphics card, made by the renderer of the catalogue.
class LiveTexture {
public:
    /// `rgba` has 4 bytes for each pixel, without a gap between the rows.
    bool Update(const Host& host, const unsigned char* rgba, uint32_t width, uint32_t height);
    /// For ImGui, in this frame. 0 when there is no picture.
    ImTextureID View() const { return m_view ? m_view() : ImTextureID{}; }
    /// The renderer keeps its pictures when the card changes its state, so it is made only once.
    bool IsLost() const { return false; }
    uint32_t Width() const { return m_width; }
    uint32_t Height() const { return m_height; }

private:
    std::function<ImTextureID()> m_view;
    uint32_t m_width = 0, m_height = 0;
};

} // namespace uz::editor
