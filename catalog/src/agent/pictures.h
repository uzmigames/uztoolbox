#pragma once
#include "agent/timeline.h"
#include "platform/live_texture.h"
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace uz::editor {

class Host;

/// If a file is one that Claude can see, by its name.
bool CanSeeFile(const std::filesystem::path& file);
/// A picture ready to be sent with a message, made smaller when it is larger than what the model looks at.
std::optional<Attachment> PictureFromBytes(const std::vector<unsigned char>& file, std::string name);
/// A picture of four bytes a pixel, top line first.
Attachment PictureFromPixels(const unsigned char* pixels, int width, int height, std::string name);
std::optional<Attachment> PictureFromFile(const std::filesystem::path& file);

/// The pictures of the conversations on the GPU, for as long as they are on the screen.
class PictureShelf {
public:
    /// Null when it is not a picture.
    const LiveTexture* Get(const Host& host, const std::string& base64);
    /// Once per frame. Lets go of what nobody saw for a while.
    void Update();

private:
    struct Kept {
        std::unique_ptr<LiveTexture> texture;
        int seen = 0;
    };
    std::map<size_t, Kept> m_kept;
};

} // namespace uz::editor
