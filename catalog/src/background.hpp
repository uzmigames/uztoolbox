// Everything that must not hold up the drawing thread: loading, hidden helper programs, watching the project's files.
#pragma once
#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace catalog {

// One thread. A job runs there and returns what is left to do on the drawing thread (run_finished()).
class Worker {
public:
    using Apply = std::function<void()>;
    explicit Worker(HANDLE wake, const char* name = "worker");   // name: in the log of a fall
    ~Worker();
    void post(std::function<Apply()> job);
    bool run_finished(double milliseconds = 1e9);   // true when something was applied; what does not fit into that time waits for the next call, which it brings about
    bool busy() const { return pending_ > 0; }

private:
    void loop();
    HANDLE wake_;
    const char* name_;
    std::mutex lock_;
    std::condition_variable ready_;
    std::deque<std::function<Apply()>> jobs_;
    std::deque<Apply> finished_;
    std::atomic<int> pending_{0};
    bool stop_ = false;
    std::thread thread_;
};

// A console program without a window, at below-normal priority (its own children inherit it), ended with this one.
class Child {
public:
    ~Child();
    bool start(const std::wstring& command, const std::filesystem::path& folder, const std::filesystem::path& log);
    bool running() const { return process_ != nullptr; }
    HANDLE handle() const { return process_; }
    std::optional<DWORD> finished();   // the exit code, once

private:
    HANDLE process_ = nullptr, job_ = nullptr;
};

// Tells when a file the list depends on changed below a folder; a change of anything else costs nothing more.
class FolderWatch {
public:
    explicit FolderWatch(const std::filesystem::path& folder);
    ~FolderWatch();
    HANDLE handle() const { return event_; }
    bool changed();   // call when handle() is signalled
    static bool matters(const std::wstring& file);

private:
    void listen();
    HANDLE folder_ = INVALID_HANDLE_VALUE, event_ = nullptr;
    OVERLAPPED wait_{};
    alignas(DWORD) std::uint8_t buffer_[32768];
    bool listening_ = false;
};

}  // namespace catalog
