#pragma once
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace uz::editor {

/// All of a file, empty when it cannot be read.
std::string ReadFile(const std::filesystem::path& file);
/// Writes the file whole or not at all: a crash in the middle leaves the old one. Makes its folder when it is missing.
/// Returns what went wrong, empty when nothing did.
std::string WriteWhole(const std::filesystem::path& file, const std::string& text);
/// One of several files that belong together.
struct FileToWrite {
    std::filesystem::path file;
    /// For the person.
    std::string name;
    std::string bytes;
    /// Called when all of them are written.
    std::function<void()> done;
};
/// Writes all of them or none: when one cannot be written, those before it get back what they had. Returns what went
/// wrong with the name of the file, empty when nothing did.
std::string WriteTogether(const std::vector<FileToWrite>& files);
/// Path as text in UTF-8, with /.
std::string PathText(const std::filesystem::path& path);
std::filesystem::path PathFrom(const std::string& text);

} // namespace uz::editor
