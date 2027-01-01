#include "command_pipe.hpp"
#include <algorithm>
#include <chrono>
#include <thread>
#include <utility>
#ifdef _WIN32
#include <windows.h>

#include <sddl.h>
#endif

namespace catalog {

void Command::answer(std::string text) {
    const std::scoped_lock lock(mutex_);
    answer_ = std::move(text);
    arrived_.notify_one();
}

std::optional<std::string> Command::wait(double seconds) {
    std::unique_lock lock(mutex_);
    arrived_.wait_for(lock, std::chrono::duration<double>(seconds), [this] { return answer_.has_value(); });
    return std::exchange(answer_, std::nullopt);
}

struct CommandPipe::Inside {
    std::mutex mutex;
    std::vector<std::shared_ptr<Command>> asked;
    std::function<void()> arrived;   // empty: the window is closing, nobody takes them any more

    bool add(const std::shared_ptr<Command>& command) {
        const std::scoped_lock lock(mutex);
        if (!arrived) return false;
        asked.push_back(command);
        arrived();
        return true;
    }
};

CommandPipe::~CommandPipe() {
    if (!in_) return;
    const std::scoped_lock lock(in_->mutex);
    in_->arrived = nullptr;
}

std::vector<std::shared_ptr<Command>> CommandPipe::take() {
    if (!in_) return {};
    const std::scoped_lock lock(in_->mutex);
    return std::exchange(in_->asked, {});
}

#ifdef _WIN32
namespace {

constexpr DWORD kSize = 1 << 16;
constexpr std::size_t kLongest = 1 << 22;   // a longer line is a mistake
constexpr const char* kLate = R"({"error":"The catalogue did not answer in time"})";

std::wstring only_this_user() {   // empty when Windows does not say who that is: then there is no door
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
    alignas(TOKEN_USER) unsigned char buffer[256];
    DWORD size = 0;
    wchar_t* user = nullptr;
    std::wstring rule;
    if (GetTokenInformation(token, TokenUser, buffer, sizeof buffer, &size) && ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer)->User.Sid, &user))
        rule = std::wstring(L"D:P(A;;GA;;;") + user + L")";
    LocalFree(user);
    CloseHandle(token);
    return rule;
}

HANDLE pipe_of(const std::wstring& name, const std::wstring& rule, bool first) {
    SECURITY_ATTRIBUTES security{sizeof security, nullptr, FALSE};
    if (rule.empty() || !ConvertStringSecurityDescriptorToSecurityDescriptorW(rule.c_str(), SDDL_REVISION_1, &security.lpSecurityDescriptor, nullptr)) return INVALID_HANDLE_VALUE;
    const auto pipe = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0), PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, PIPE_UNLIMITED_INSTANCES, kSize, kSize, 0, &security);
    LocalFree(security.lpSecurityDescriptor);
    return pipe;
}

bool write_all(HANDLE pipe, const std::string& text) {
    for (std::size_t from = 0; from < text.size();) {
        DWORD written = 0;
        if (!WriteFile(pipe, text.data() + from, static_cast<DWORD>(std::min<std::size_t>(text.size() - from, kSize)), &written, nullptr)) return false;
        from += written;
    }
    return true;
}

std::optional<std::string> read_line(HANDLE pipe, std::string& pending) {
    for (std::size_t looked = 0;;) {
        if (const auto end = pending.find('\n', looked); end != std::string::npos) {
            auto line = pending.substr(0, end);
            pending.erase(0, end + 1);
            return line;
        }
        looked = pending.size();
        char block[8192];
        DWORD read = 0;
        if (looked > kLongest || !ReadFile(pipe, block, sizeof block, &read, nullptr) || !read) return std::nullopt;
        pending.append(block, read);
    }
}

}  // namespace

bool CommandPipe::open(std::function<void()> arrived) {
    const auto name = L"\\\\.\\pipe\\UzCatalog-" + std::to_wstring(GetCurrentProcessId()), rule = only_this_user();
    const auto first = pipe_of(name, rule, true);
    if (first == INVALID_HANDLE_VALUE) return false;
    in_ = std::make_shared<Inside>();
    in_->arrived = std::move(arrived);
    std::thread([in = in_, name, rule, first] {
        for (auto pipe = first; pipe != INVALID_HANDLE_VALUE; pipe = pipe_of(name, rule, false)) {
            if (!ConnectNamedPipe(pipe, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) { CloseHandle(pipe); continue; }
            std::thread([in, pipe] {
                std::string pending;
                while (auto line = read_line(pipe, pending)) {
                    const auto command = std::make_shared<Command>(std::move(*line));
                    if (!in->add(command) || !write_all(pipe, command->wait(patience).value_or(kLate) + "\n")) break;
                    FlushFileBuffers(pipe);
                }
                DisconnectNamedPipe(pipe);
                CloseHandle(pipe);
            }).detach();
        }
    }).detach();
    return true;
}
#else
bool CommandPipe::open(std::function<void()>) { return false; }
#endif

}  // namespace catalog
