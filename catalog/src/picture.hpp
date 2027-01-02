// PNG and JPEG through the Windows Imaging Component: nothing to vendor, and several pictures decode in parallel.
#pragma once
#include <cstdint>
#include <filesystem>
#include <vector>

namespace catalog {

struct Picture {
    int width = 0, height = 0;
    std::vector<std::uint8_t> rgba;   // top row first, tightly packed
};

enum class Cut { Square, Whole };   // the centre square, or all of the picture

// 8-bit RGBA of any PNG or JPEG; 16-bit greys are scaled, never clipped. side > 0: reduced to that size, the longer edge of
// a whole picture (never enlarged). Throws std::runtime_error with a plain message.
Picture read_picture(const std::filesystem::path& file, int side = 0, Cut cut = Cut::Square);
Picture read_picture(const std::uint8_t* bytes, std::size_t size);
Picture read_height(const std::uint8_t* bytes, std::size_t size, int channel = 0);   // one channel (0 red, 3 alpha) at 16 bits, twice beside itself: four bytes a pixel, for a texture of two channels
void write_png(const std::filesystem::path& file, const Picture& picture, bool alpha = false);   // alpha: the fourth channel is written too, as it is

}  // namespace catalog
