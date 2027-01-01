#include "agent/pictures.h"
#include "platform/files.h"
#include "platform/png.h"
#include <algorithm>
#include <array>
#include <imgui.h>
#include <stb_image.h>

namespace uz::editor {
namespace {

/// The longest side that the documentation of the API recommends, and above which it makes the picture smaller itself.
constexpr int kWidest = 1568;
constexpr int kForgetAfter = 600;

/// Tells pictures apart by a few pieces of them, because this is asked in every frame.
size_t KeyOf(const std::string& base64) {
    constexpr size_t kPiece = 4096;
    size_t key = base64.size();
    for (const size_t from : {size_t{0}, base64.size() / 3, base64.size() / 3 * 2}) key = key * 31 + std::hash<std::string_view>()(std::string_view(base64).substr(from, kPiece));
    return key;
}

std::vector<unsigned char> FromBase64(const std::string& text) {
    static const std::array<int, 256> values = [] {
        std::array<int, 256> table;
        table.fill(-1);
        const std::string_view letters = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (size_t i = 0; i < letters.size(); ++i) table[static_cast<unsigned char>(letters[i])] = static_cast<int>(i);
        return table;
    }();
    std::vector<unsigned char> bytes;
    bytes.reserve(text.size() / 4 * 3);
    unsigned int group = 0;
    int bits = 0;
    for (const char letter : text) {
        const int value = values[static_cast<unsigned char>(letter)];
        if (value < 0) continue;
        group = group << 6 | static_cast<unsigned int>(value), bits += 6;
        if (bits >= 8) bits -= 8, bytes.push_back(static_cast<unsigned char>(group >> bits & 0xFF));
    }
    return bytes;
}

struct FreePixels {
    void operator()(unsigned char* pixels) const { stbi_image_free(pixels); }
};
using Pixels = std::unique_ptr<unsigned char, FreePixels>;

Pixels ReadPixels(const std::vector<unsigned char>& file, int& width, int& height) {
    int channels = 0;
    return Pixels(file.empty() ? nullptr : stbi_load_from_memory(file.data(), static_cast<int>(file.size()), &width, &height, &channels, 4));
}

} // namespace

bool CanSeeFile(const std::filesystem::path& file) {
    std::string extension = PathText(file.extension());
    std::ranges::transform(extension, extension.begin(), [](unsigned char letter) { return static_cast<char>(std::tolower(letter)); });
    return extension == ".png" || extension == ".jpg" || extension == ".jpeg" || extension == ".gif" || extension == ".bmp" || extension == ".tga";
}

std::optional<Attachment> PictureFromBytes(const std::vector<unsigned char>& file, std::string name) {
    int width = 0, height = 0;
    const Pixels pixels = ReadPixels(file, width, height);
    if (!pixels) return {};
    return PictureFromPixels(pixels.get(), width, height, std::move(name));
}

Attachment PictureFromPixels(const unsigned char* pixels, int width, int height, std::string name) {
    const int widest = height > width ? std::max(1, kWidest * width / height) : kWidest;
    return Attachment{Attachment::Kind::Picture, std::move(name), "", MakePng(pixels, width, height, width * 4, widest).data, "image/png"};
}

std::optional<Attachment> PictureFromFile(const std::filesystem::path& file) {
    const std::string text = ReadFile(file);
    return PictureFromBytes({text.begin(), text.end()}, PathText(file.filename()));
}

const LiveTexture* PictureShelf::Get(const Host& host, const std::string& base64) {
    Kept& kept = m_kept[KeyOf(base64)];
    kept.seen = ImGui::GetFrameCount();
    if (!kept.texture || kept.texture->IsLost()) {
        kept.texture = std::make_unique<LiveTexture>();
        int width = 0, height = 0;
        if (const Pixels pixels = ReadPixels(FromBase64(base64), width, height)) kept.texture->Update(host, pixels.get(), static_cast<uint32_t>(width), static_cast<uint32_t>(height));
    }
    return kept.texture->View() ? kept.texture.get() : nullptr;
}

void PictureShelf::Update() {
    std::erase_if(m_kept, [](const auto& each) { return ImGui::GetFrameCount() - each.second.seen > kForgetAfter; });
}

} // namespace uz::editor
