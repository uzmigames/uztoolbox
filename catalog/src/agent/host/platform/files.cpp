#include "platform/files.h"
#include <fstream>
#include <iterator>
#include <string>
#include <windows.h>

namespace uz::editor {
namespace {

constexpr int kTries = 10;
constexpr unsigned long kBetweenTries = 10;

/// Writes the bytes beside the file. Returns what went wrong, empty when nothing did.
std::string WriteBeside(const std::filesystem::path& file, const std::string& text, std::filesystem::path& unfinished) {
    std::error_code problem;
    std::filesystem::create_directories(file.parent_path(), problem);
    unfinished = file;
    unfinished += "." + std::to_string(GetCurrentProcessId()) + ".new"; // another editor may be writing the same file
    std::ofstream stream(unfinished, std::ios::binary);
    stream << text;
    stream.close();
    return stream ? "" : "the file cannot be written";
}

/// Puts what was written beside the file in its place.
std::string TakePlace(const std::filesystem::path& unfinished, const std::filesystem::path& file) {
    std::error_code problem;
    for (int i = 0; i < kTries; ++i) {
        std::filesystem::rename(unfinished, file, problem);
        if (!problem) return "";
        Sleep(kBetweenTries); // somebody is reading it, such as another editor or an antivirus
    }
    return problem.message();
}

void Remove(const std::filesystem::path& file) {
    std::error_code ignored;
    std::filesystem::remove(file, ignored);
}

} // namespace

std::string ReadFile(const std::filesystem::path& file) {
    std::ifstream stream(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), {}};
}

std::string WriteWhole(const std::filesystem::path& file, const std::string& text) {
    std::filesystem::path unfinished;
    std::string problem = WriteBeside(file, text, unfinished);
    if (problem.empty()) problem = TakePlace(unfinished, file);
    if (!problem.empty()) Remove(unfinished);
    return problem;
}

std::string WriteTogether(const std::vector<FileToWrite>& files) {
    struct Step {
        std::filesystem::path unfinished;
        std::string before;
        bool wasThere = false;
    };
    std::vector<Step> steps(files.size());
    std::string problem;
    size_t written = 0;
    for (size_t i = 0; i < files.size() && problem.empty(); ++i) {
        std::error_code missing;
        steps[i].wasThere = std::filesystem::exists(files[i].file, missing);
        steps[i].before = ReadFile(files[i].file);
        problem = WriteBeside(files[i].file, files[i].bytes, steps[i].unfinished);
        if (!problem.empty()) problem = files[i].name + " was not saved: " + problem;
    }
    for (; written < files.size() && problem.empty(); ++written)
        if (problem = TakePlace(steps[written].unfinished, files[written].file); !problem.empty()) {
            problem = files[written].name + " was not saved: " + problem;
            break;
        }
    if (problem.empty()) {
        for (const FileToWrite& file : files)
            if (file.done) file.done();
        return "";
    }
    for (size_t i = 0; i < written; ++i) {
        if (!steps[i].wasThere) Remove(files[i].file);
        else if (!WriteWhole(files[i].file, steps[i].before).empty()) problem += ". " + files[i].name + " could not be put back and has the new version";
    }
    for (const Step& step : steps)
        if (!step.unfinished.empty()) Remove(step.unfinished);
    return problem;
}

std::string PathText(const std::filesystem::path& path) {
    const std::u8string text = path.generic_u8string();
    return {text.begin(), text.end()};
}

std::filesystem::path PathFrom(const std::string& text) { return std::u8string(text.begin(), text.end()); }

} // namespace uz::editor
