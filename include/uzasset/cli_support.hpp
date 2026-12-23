#pragma once
// Helpers shared by the command-line frontends (main.cpp and ops_cli.cpp).
#include <filesystem>
#include <string>
#include <string_view>

namespace uzasset::cli {

// UTF-8 of a Windows argument; throws std::runtime_error on invalid Unicode.
std::string utf8(std::wstring_view text);

// Writes bytes to a staging file and moves it to output; never overwrites an existing file.
void publish_report(const std::filesystem::path& output, const std::string& bytes);

} // namespace uzasset::cli
