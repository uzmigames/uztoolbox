#pragma once
#include <string_view>

/// UzEditor gives its checks the names of what is on the screen. The catalogue has no such check, so nothing is kept.
namespace uz::editor {
inline void NameRow(std::string_view) {}
inline void NameItem(std::string_view) {}
} // namespace uz::editor
