#include "agent/say.h"
#include "agent/claude_link.h"
#include "platform/files.h"
#include <chrono>
#include <cstdio>
#include <thread>

namespace uz::editor {

int SayToAgent(const std::filesystem::path& folder, const std::string& text, const std::string& program, const std::string& mode) {
    using Clock = std::chrono::steady_clock;
    constexpr double kLongest = 180; // seconds
    ClaudeLink link;
    ClaudeStart start;
    start.program = program.empty() ? ClaudeLink::Find() : PathFrom(program);
    if (start.program.empty()) return std::fprintf(stderr, "Claude Code was not found on this computer\n"), 1;
    start.folder = folder;
    start.session = NewUuid();
    start.mode = mode;
    start.canBypass = mode == "bypassPermissions";
    const auto from = Clock::now();
    const auto seconds = [&] { return std::chrono::duration<double>(Clock::now() - from).count(); };
    if (const std::string problem = link.Start(start); !problem.empty()) return std::fprintf(stderr, "%s\n", problem.c_str()), 1;
    link.Ask({{"subtype", "initialize"}}, [&](const Json&, const std::string& problem) { std::printf("%7.2f ready %s\n", seconds(), problem.c_str()); });
    link.Send({{"type", "user"}, {"message", {{"role", "user"}, {"content", Json::array({{{"type", "text"}, {"text", text}}})}}}});
    while (seconds() < kLongest) {
        const bool isRunning = link.IsRunning();
        for (const Json& message : link.Read()) {
            const std::string type = TextOf(message, "type");
            if (type == "stream_event") {
                if (const std::string piece = TextOf(PartOf(PartOf(message, "event"), "delta"), "text"); !piece.empty()) std::printf("%7.2f piece  %s\n", seconds(), piece.c_str());
            } else if (type == "control_request") {
                std::printf("%7.2f asks   %s\n", seconds(), OneLine(PartOf(message, "request")).c_str());
            } else if (type == "system") {
                std::printf("%7.2f system %s %s %s %s\n", seconds(), TextOf(message, "subtype").c_str(), TextOf(message, "model").c_str(), TextOf(message, "permissionMode").c_str(), TextOf(message, "cwd").c_str());
            } else if (type == "result") {
                std::printf("%7.2f result %s\n", seconds(), TextOf(message, "result").c_str());
                std::fflush(stdout);
                return FlagOf(message, "is_error") ? 1 : 0;
            }
        }
        std::fflush(stdout);
        if (!isRunning) return std::fprintf(stderr, "Claude Code ended with %lu: %s\n", link.ExitCode(), link.LastWords().c_str()), 1;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return std::fprintf(stderr, "no answer within the time\n"), 1;
}

} // namespace uz::editor
