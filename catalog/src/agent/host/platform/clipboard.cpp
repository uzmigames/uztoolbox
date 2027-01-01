#include "platform/clipboard.h"
#include <cstring>

#include <windows.h>
#include <shellapi.h>

namespace uz::editor {
namespace {

/// The clipboard while this lives. Another program can have it, and then nothing is there.
struct OpenedClipboard {
    OpenedClipboard() : isOpen(OpenClipboard(nullptr)) {}
    ~OpenedClipboard() {
        if (isOpen) CloseClipboard();
    }
    OpenedClipboard(const OpenedClipboard&) = delete;
    OpenedClipboard& operator=(const OpenedClipboard&) = delete;
    bool isOpen;
};

std::vector<unsigned char> BytesOf(UINT format) {
    const HANDLE data = GetClipboardData(format);
    const void* bytes = data ? GlobalLock(data) : nullptr;
    if (!bytes) return {};
    std::vector<unsigned char> copy(GlobalSize(data));
    std::memcpy(copy.data(), bytes, copy.size());
    GlobalUnlock(data);
    return copy;
}

} // namespace

std::vector<std::filesystem::path> ClipboardFiles() {
    std::vector<std::filesystem::path> files;
    if (!IsClipboardFormatAvailable(CF_HDROP)) return files;
    const OpenedClipboard clipboard;
    const auto drop = clipboard.isOpen ? static_cast<HDROP>(GetClipboardData(CF_HDROP)) : nullptr;
    if (!drop) return files;
    for (UINT i = 0, count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0); i < count; ++i) {
        std::wstring path(DragQueryFileW(drop, i, nullptr, 0), L'\0');
        DragQueryFileW(drop, i, path.data(), static_cast<UINT>(path.size()) + 1);
        files.emplace_back(std::move(path));
    }
    return files;
}

std::vector<unsigned char> ClipboardPicture() {
    static const UINT png = RegisterClipboardFormatW(L"PNG");
    if (!IsClipboardFormatAvailable(png) && !IsClipboardFormatAvailable(CF_DIB)) return {};
    const OpenedClipboard clipboard;
    if (!clipboard.isOpen) return {};
    if (std::vector<unsigned char> file = BytesOf(png); !file.empty()) return file;
    std::vector<unsigned char> picture = BytesOf(CF_DIB); // a BMP file without the first 14 bytes
    if (picture.size() < sizeof(BITMAPINFOHEADER)) return {};
    BITMAPINFOHEADER header;
    std::memcpy(&header, picture.data(), sizeof header);
    const DWORD colors = header.biClrUsed ? header.biClrUsed : header.biBitCount <= 8 ? 1u << header.biBitCount : 0;
    const DWORD masks = header.biCompression == BI_BITFIELDS && header.biSize == sizeof(BITMAPINFOHEADER) ? 12 : 0;
    BITMAPFILEHEADER start{};
    start.bfType = 0x4D42;
    start.bfSize = static_cast<DWORD>(sizeof start + picture.size());
    start.bfOffBits = static_cast<DWORD>(sizeof start + header.biSize + masks + colors * sizeof(RGBQUAD));
    const auto* bytes = reinterpret_cast<const unsigned char*>(&start);
    picture.insert(picture.begin(), bytes, bytes + sizeof start);
    return picture;
}

} // namespace uz::editor
