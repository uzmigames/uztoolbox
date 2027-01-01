#include "agent/claude_link.h"
#include "platform/files.h"
#include <algorithm>
#include <cwctype>
#include <format>
#include <random>
#include <windows.h>

namespace uz::editor {
namespace {

namespace fs = std::filesystem;

constexpr const char* kRole =
    "You run inside UzCatalog, the program that shows the models, equipment, clips and maps of this project, and the person reads you in a panel beside the model while looking at it. "
    "They ask above all for changes of animation clips and models and judge them in that same view, so say in one or two short sentences what changed and where to look. "
    "A message can start with a line between brackets that says what is open in the catalogue: entry, piece, variant, clip, second of the clip, speed, camera, and the bone or piece that is chosen. What the person calls this clip or here is that. "
    "Pictures in a message are of that view; a strip shows the frames around the moment where the clip stands. "
    "The tools of the server uzcatalog do in that same window what the person could do there: open, play a clip, turn the camera, dress, paint the map of the cloth, take a picture or a strip. "
    "Use them to look at what you changed before you say that it is done, and leave the view where the change is seen.";

/// Variables that belong to the Claude Code that started the editor, or that would choose another account.
constexpr std::wstring_view kOthers[] = {L"CLAUDE", L"ANTHROPIC"};

bool StartsWith(std::wstring_view text, std::wstring_view start) {
    return text.size() >= start.size() && std::ranges::equal(text.substr(0, start.size()), start, [](wchar_t a, wchar_t b) { return std::towupper(a) == b; });
}

/// Without a folder, Claude Code also looks for its general file beside its folder and not inside, so that one is left out.
std::wstring VariablesOf(const fs::path& account) {
    std::wstring all;
    wchar_t* const own = GetEnvironmentStringsW();
    for (const wchar_t* each = own; *each; each += std::wcslen(each) + 1)
        if (std::ranges::none_of(kOthers, [&](std::wstring_view start) { return StartsWith(each, start); })) all.append(each).push_back(L'\0');
    FreeEnvironmentStringsW(own);
    if (!account.empty()) all.append(L"CLAUDE_CONFIG_DIR=" + fs::path(account).make_preferred().wstring()).push_back(L'\0');
    all.append(L"CLAUDE_CODE_ENABLE_SDK_FILE_CHECKPOINTING=true").push_back(L'\0');
    return all;
}

/// The program and its arguments. The one of a check is a script.
bool PrepareScript(fs::path& program, std::vector<std::string>& arguments) {
    if (program.extension() != ".py") return !program.empty();
    arguments.insert(arguments.begin(), {"-X", "utf8", PathText(program)});
    program = FindPython();
    return !program.empty();
}

/// Without the mark of the long paths, which Claude Code puts there by itself.
std::string PlainPath(const fs::path& path) {
    const std::string text = PathText(path);
    return text.starts_with("//?/") ? text.substr(4) : text;
}

void Add(std::vector<std::string>& arguments, const char* name, const std::string& value) {
    if (!value.empty()) arguments.insert(arguments.end(), {name, value});
}

std::vector<std::string> ArgumentsOf(const ClaudeStart& start, const fs::path& python) {
    std::vector<std::string> arguments = {"-p", "--input-format", "stream-json", "--output-format", "stream-json", "--verbose", "--include-partial-messages", "--forward-subagent-text",
                                          "--replay-user-messages", "--permission-prompt-tool", "stdio"};
    if (start.asksOnly) { // only who is there: no hook, server or skill of anybody runs for it
        arguments.insert(arguments.end(), {"--no-session-persistence", "--strict-mcp-config", "--setting-sources", "project"});
        return arguments;
    }
    if (!start.server.empty()) {
        const Json servers = {{"mcpServers", {{"uzcatalog", {{"command", PathText(python)}, {"args", Json::array({PathText(start.server), "--inside"})}, {"env", {{"UZCATALOG", std::to_string(OwnId())}}}}}}}};
        Add(arguments, "--mcp-config", servers.dump());
    }
    arguments.insert(arguments.end(), {"--append-system-prompt", kRole});
    Add(arguments, "--model", start.model);
    Add(arguments, "--effort", start.effort);
    Add(arguments, "--permission-mode", start.mode);
    if (start.canBypass) arguments.emplace_back("--allow-dangerously-skip-permissions");
    if (start.suggests) arguments.emplace_back("--prompt-suggestions");
    for (const fs::path& folder : start.moreFolders) Add(arguments, "--add-dir", PathText(folder));
    if (start.goesOn) Add(arguments, "--resume", start.session);
    else Add(arguments, "--session-id", start.session);
    if (!start.from.empty()) Add(arguments, "--resume", PlainPath(start.from)), arguments.emplace_back("--fork-session");
    Add(arguments, "--resume-session-at", start.until);
    return arguments;
}

} // namespace

const Json& PartOf(const Json& json, const char* name) {
    static const Json nothing;
    if (!json.is_object()) return nothing;
    const auto found = json.find(name);
    return found == json.end() ? nothing : *found;
}

std::string TextOf(const Json& json, const char* name) {
    const Json& part = PartOf(json, name);
    return part.is_string() ? part.get<std::string>() : "";
}

bool FlagOf(const Json& json, const char* name) {
    const Json& part = PartOf(json, name);
    return part.is_boolean() && part.get<bool>();
}

double NumberOf(const Json& json, const char* name, double standard) {
    const Json& part = PartOf(json, name);
    return part.is_number() ? part.get<double>() : standard;
}

std::string OneLine(const Json& json) { return json.dump(-1, ' ', false, Json::error_handler_t::replace); }

uint64_t VersionOf(const fs::path& program) {
    DWORD ignored = 0;
    std::vector<std::byte> block(GetFileVersionInfoSizeW(program.c_str(), &ignored));
    VS_FIXEDFILEINFO* info = nullptr;
    UINT size = 0;
    if (block.empty() || !GetFileVersionInfoW(program.c_str(), 0, static_cast<DWORD>(block.size()), block.data()) || !VerQueryValueW(block.data(), L"\\", reinterpret_cast<void**>(&info), &size) || !info) return 0;
    return static_cast<uint64_t>(info->dwFileVersionMS) << 32 | info->dwFileVersionLS;
}

fs::path ClaudeLink::Newest(const std::vector<fs::path>& programs) {
    fs::path newest;
    uint64_t version = 0;
    std::error_code problem;
    for (const fs::path& program : programs) {
        if (!fs::is_regular_file(program, problem)) continue;
        if (const uint64_t own = VersionOf(program); newest.empty() || own > version) newest = program, version = own;
    }
    return newest;
}

std::vector<fs::path> ClaudeLink::Installed(const fs::path& home) {
    // Where its installer puts it, also when the editor was opened by a program that does not know the new PATH.
    std::vector<fs::path> programs = {home / ".local/bin/claude.exe"};
    // Its extension brings one of its own, which can be newer: the two are updated apart from each other.
    for (const char* place : {".vscode", ".vscode-insiders", ".cursor", ".windsurf"}) {
        std::error_code problem;
        for (const fs::directory_entry& each : fs::directory_iterator(home / place / "extensions", problem))
            if (each.path().filename().wstring().starts_with(L"anthropic.claude-code-")) programs.push_back(each.path() / "resources/native-binary/claude.exe");
    }
    return programs;
}

fs::path ClaudeLink::Find() {
    std::vector<fs::path> programs;
    wchar_t path[MAX_PATH] = {}, home[MAX_PATH] = {};
    if (SearchPathW(nullptr, L"claude.exe", nullptr, MAX_PATH, path, nullptr)) programs.emplace_back(path);
    if (GetEnvironmentVariableW(L"USERPROFILE", home, MAX_PATH)) std::ranges::move(Installed(home), std::back_inserter(programs));
    return Newest(programs);
}

std::string ClaudeLink::Start(const ClaudeStart& start) {
    const fs::path python = start.server.empty() ? fs::path() : FindPython();
    if (python.empty() && !start.server.empty()) return "Python was not found on this computer, and the tools of the catalogue need it";
    m_replies.clear(), m_waiting.clear(), m_lastWords.clear();
    m_isReady = false;
    fs::path program = start.program;
    std::vector<std::string> arguments = ArgumentsOf(start, python);
    if (!PrepareScript(program, arguments) || !m_process.Start(program, arguments, start.folder, VariablesOf(start.account))) return "Claude Code could not be started";
    return "";
}

void ClaudeLink::End() {
    m_process.Kill();
    m_replies.clear(), m_waiting.clear();
    m_isReady = false;
}

void ClaudeLink::Send(const Json& message) {
    if (m_isReady) m_process.SendLine(OneLine(message));
    else m_waiting.push_back(OneLine(message));
}

void ClaudeLink::Ask(Json request, Reply reply) {
    const std::string id = std::format("catalog-{}", ++m_requests);
    const bool isFirst = TextOf(request, "subtype") == "initialize";
    const std::string line = OneLine({{"type", "control_request"}, {"request_id", id}, {"request", std::move(request)}});
    m_replies[id] = std::move(reply);
    if (m_isReady || isFirst) m_process.SendLine(line);
    else m_waiting.push_back(line);
}

void ClaudeLink::Answer(const std::string& request, const Json& answer) {
    Send({{"type", "control_response"}, {"response", {{"subtype", "success"}, {"request_id", request}, {"response", answer}}}});
}

void ClaudeLink::TakeAnswer(const Json& response) {
    const auto found = m_replies.find(TextOf(response, "request_id"));
    if (found == m_replies.end()) return;
    const Reply reply = std::move(found->second);
    m_replies.erase(found);
    if (!m_isReady) {
        m_isReady = true;
        for (const std::string& line : std::exchange(m_waiting, {})) m_process.SendLine(line);
    }
    if (reply) reply(PartOf(response, "response"), TextOf(response, "subtype") == "success" ? "" : TextOf(response, "error"));
}

std::vector<Json> ClaudeLink::Read() {
    std::vector<Json> messages;
    for (const std::string& line : m_process.ReadLines()) {
        Json message = Json::parse(line, nullptr, false);
        if (!message.is_object()) {
            if (!line.empty()) m_lastWords = line;
        } else if (TextOf(message, "type") == "control_response") {
            TakeAnswer(PartOf(message, "response"));
        } else {
            messages.push_back(std::move(message));
        }
    }
    return messages;
}

bool OpenLogin(ChildProcess& process, const fs::path& program, const fs::path& account, bool isLogin) {
    fs::path file = program;
    std::vector<std::string> arguments = {"auth", isLogin ? "login" : "logout"};
    const bool isScript = file.extension() == ".py"; // a check has nobody to read a window
    if (!PrepareScript(file, arguments)) return false;
    return isScript ? process.Start(file, arguments, {}, VariablesOf(account)) : process.StartInTerminal(file, arguments, VariablesOf(account));
}

bool AskStatus(ChildProcess& process, const fs::path& program, const fs::path& account) {
    fs::path file = program;
    std::vector<std::string> arguments = {"auth", "status"};
    return PrepareScript(file, arguments) && process.Start(file, arguments, {}, VariablesOf(account));
}

std::string NewUuid() {
    static std::mt19937_64 random{std::random_device{}()};
    const uint64_t high = (random() & 0xffffffffffff0fffULL) | 0x4000, low = (random() & 0x3fffffffffffffffULL) | 0x8000000000000000ULL;
    return std::format("{:08x}-{:04x}-{:04x}-{:04x}-{:012x}", high >> 32, (high >> 16) & 0xffff, high & 0xffff, low >> 48, low & 0xffffffffffffULL);
}

} // namespace uz::editor
