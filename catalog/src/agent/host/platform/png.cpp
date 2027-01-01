#include "platform/png.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <stb_image_resize2.h>
#include <stb_image_write.h>
#include <vector>

namespace uz::editor {
namespace {

constexpr int kChannels = 3;

std::string Base64(const std::vector<unsigned char>& bytes) {
    constexpr const char* kLetters = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string text;
    text.reserve((bytes.size() + 2) / 3 * 4);
    for (size_t i = 0; i < bytes.size(); i += 3) {
        const auto at = [&](size_t index) { return index < bytes.size() ? uint32_t{bytes[index]} : 0u; };
        const uint32_t group = at(i) << 16 | at(i + 1) << 8 | at(i + 2);
        text += kLetters[group >> 18];
        text += kLetters[group >> 12 & 63];
        text += i + 1 < bytes.size() ? kLetters[group >> 6 & 63] : '=';
        text += i + 2 < bytes.size() ? kLetters[group & 63] : '=';
    }
    return text;
}

} // namespace

PngText MakePng(const unsigned char* pixels, int width, int height, int rowBytes, int widest) {
    std::vector<unsigned char> picture(static_cast<size_t>(width) * static_cast<size_t>(height) * kChannels);
    unsigned char* to = picture.data();
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x, to += kChannels) std::copy_n(pixels + static_cast<ptrdiff_t>(y) * rowBytes + static_cast<ptrdiff_t>(x) * 4, kChannels, to);
    if (width > widest) {
        const int smallHeight = std::max(1, static_cast<int>(std::lround(static_cast<double>(height) * widest / width)));
        std::vector<unsigned char> small(static_cast<size_t>(widest) * static_cast<size_t>(smallHeight) * kChannels);
        stbir_resize_uint8_srgb(picture.data(), width, height, 0, small.data(), widest, smallHeight, 0, STBIR_RGB);
        picture = std::move(small), width = widest, height = smallHeight;
    }
    std::vector<unsigned char> file;
    const auto add = [](void* context, void* data, int size) {
        const auto* bytes = static_cast<const unsigned char*>(data);
        static_cast<std::vector<unsigned char>*>(context)->insert(static_cast<std::vector<unsigned char>*>(context)->end(), bytes, bytes + size);
    };
    stbi_write_png_to_func(add, &file, width, height, kChannels, picture.data(), width * kChannels);
    return {Base64(file), width, height};
}

} // namespace uz::editor
