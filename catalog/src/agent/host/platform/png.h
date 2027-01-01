#pragma once
#include <string>

namespace uz::editor {

/// A picture ready to be sent as text.
struct PngText {
    /// The file in base64.
    std::string data;
    int width = 0;
    int height = 0;
};

/// Makes a PNG of rows of RGBA, without their transparency. A picture wider than this gets smaller.
PngText MakePng(const unsigned char* pixels, int width, int height, int rowBytes, int widest);

} // namespace uz::editor
