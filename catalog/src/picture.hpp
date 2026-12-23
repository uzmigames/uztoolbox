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

// 8-bit RGBA of any PNG or JPEG; 16-bit greys are scaled, never clipped. side > 0: the centre square, reduced to that
// size (list pictures). Throws std::runtime_error with a plain message.
Picture read_picture(const std::filesystem::path& file, int side = 0);
Picture read_picture(const std::uint8_t* bytes, std::size_t size);
void write_png(const std::filesystem::path& file, const Picture& picture);

}  // namespace catalog
