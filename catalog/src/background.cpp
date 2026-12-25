#include "background.hpp"

#include "fall.hpp"

#include <algorithm>
#include <chrono>
#include <cwctype>

namespace catalog {

Worker::Worker(HANDLE wake, const char* name) : wake_(wake), name_(name), thread_([this] { loop(); }) {}

Worker::~Worker() {
    {
        const std::lock_guard hold(lock_);
        stop_ = true;
        jobs_.clear();
    }
    ready_.notify_one();
    thread_.join();
}

void Worker::post(std::function<Apply()> job) {
    ++pending_;
    {
        const std::lock_guard hold(lock_);
        jobs_.push_back(std::move(job));
    }
    ready_.notify_one();
}

void Worker::loop() {
    fall::here(name_);
    for (;;) {
        std::function<Apply()> job;
        {
            std::unique_lock hold(lock_);
            ready_.wait(hold, [this] { return stop_ || !jobs_.empty(); });
            if (stop_) return;
            job = std::move(jobs_.front());
            jobs_.pop_front();
        }
        Apply done = job();
        {
            const std::lock_guard hold(lock_);
            finished_.push_back(std::move(done));
        }
        SetEvent(wake_);
    }
}

bool Worker::run_finished(double milliseconds) {
    const auto start = std::chrono::steady_clock::now();
    for (bool any = false;; any = true) {
        Apply apply;
        {
            const std::lock_guard hold(lock_);
            if (finished_.empty()) return any;
            if (any && std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() >= milliseconds) {
                SetEvent(wake_);
                return true;
            }
            apply = std::move(finished_.front());
            finished_.pop_front();
        }
        --pending_;
        if (apply) apply();
    }
}

Child::~Child() {
    if (process_) CloseHandle(process_);
    if (job_) CloseHandle(job_);   // ends whatever still runs in it
}

bool Child::start(const std::wstring& command, const std::filesystem::path& folder, const std::filesystem::path& log) {
    if (running()) return false;
    if (!job_) {
        job_ = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
        limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limit, sizeof limit);
    }
    SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
    const HANDLE out = CreateFileW(log.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherit, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    const HANDLE nothing = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW startup{sizeof startup};
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = nothing;
    startup.hStdOutput = startup.hStdError = out;
    PROCESS_INFORMATION made{};
    std::wstring line = command;
    const BOOL ok = CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS | CREATE_SUSPENDED,
                                   nullptr, folder.c_str(), &startup, &made);
    if (out != INVALID_HANDLE_VALUE) CloseHandle(out);
    if (nothing != INVALID_HANDLE_VALUE) CloseHandle(nothing);
    if (!ok) return false;
    AssignProcessToJobObject(job_, made.hProcess);
    ResumeThread(made.hThread);
    CloseHandle(made.hThread);
    process_ = made.hProcess;
    const auto said = std::filesystem::path(command).u8string();
    fall::note("helper %lu starts: %s", made.dwProcessId, reinterpret_cast<const char*>(said.c_str()));
    return true;
}

std::optional<DWORD> Child::finished() {
    if (!process_ || WaitForSingleObject(process_, 0) != WAIT_OBJECT_0) return {};
    DWORD code = 1;
    GetExitCodeProcess(process_, &code);
    fall::note("helper %lu has ended with %lu", GetProcessId(process_), code);
    CloseHandle(process_);
    process_ = nullptr;
    return code;
}

FolderWatch::FolderWatch(const std::filesystem::path& folder) {
    event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    folder_ = CreateFileW(folder.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                          FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
    listen();
}

FolderWatch::~FolderWatch() {
    if (listening_) {
        DWORD bytes = 0;
        CancelIoEx(folder_, &wait_);
        GetOverlappedResult(folder_, &wait_, &bytes, TRUE);   // the buffer stays valid until the request has ended
    }
    if (folder_ != INVALID_HANDLE_VALUE) CloseHandle(folder_);
    CloseHandle(event_);
}

void FolderWatch::listen() {
    if (folder_ == INVALID_HANDLE_VALUE) return;
    ResetEvent(event_);
    wait_ = {};
    wait_.hEvent = event_;
    listening_ = ReadDirectoryChangesW(folder_, buffer_, sizeof buffer_, TRUE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE,
                                       nullptr, &wait_, nullptr) != 0;
}

bool FolderWatch::matters(const std::wstring& file) {
    std::wstring path = file;
    std::transform(path.begin(), path.end(), path.begin(), [](wchar_t c) { return c == L'/' ? L'\\' : static_cast<wchar_t>(std::towlower(c)); });
    const std::wstring name = path.substr(path.find_last_of(L'\\') + 1);
    const auto ends = [&](const wchar_t* tail) { return name.ends_with(tail); };
    if (ends(L".blend") || ends(L".glb") || (name.starts_with(L"sm_") && ends(L".npz"))) return true;
    if ((ends(L".png") || ends(L".jpg")) && (path.find(L"\\concept\\") != path.npos || path.find(L"\\review\\") != path.npos || path.find(L"\\screenshots\\") != path.npos)) return true;   // what a step shows
    if (ends(L".png"))
        return name == L"preview.png" || ends(L"_basecolor.png") || ends(L"_normal.png") || ends(L"_orm.png") || ends(L"_ao.png") ||
               ends(L"_emissive.png") || ends(L"_opacity.png");
    return name == L"production.json" || name == L"occurrences.jsonl" || name == L"final-manifest.json" || name == L"biomes.json" || name == L"catalog.json" || name == L"dungeon.json" || name == L"report.json" || name == L"bake-report.json" ||
           name == L"high.npz" || name == L"packed.npz" || name == L"bake.json" || name == L"sketch.npz" ||   // what proves the steps of a piece of a map; the pre-high of a creature
           name == L"look-high.jpg" || (ends(L".jpg") && path.find(L"\\looks\\") != path.npos) ||                             // and what they look like
           (path.find(L"\\progress\\") != path.npos && (name == L"now.json" || name == L"progress.json"));   // a paint that goes on
}

bool FolderWatch::changed() {
    DWORD bytes = 0;
    if (!listening_ || !GetOverlappedResult(folder_, &wait_, &bytes, FALSE)) {
        if (listening_ && GetLastError() == ERROR_IO_INCOMPLETE) return false;
        listening_ = false;   // the folder is gone: stop listening instead of spinning
        ResetEvent(event_);
        return false;
    }
    bool found = bytes == 0;   // more changes than the buffer holds
    for (DWORD at = 0; !found && at < bytes;) {
        const auto* info = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(buffer_ + at);
        found = matters(std::wstring(info->FileName, info->FileNameLength / sizeof(wchar_t)));
        if (!info->NextEntryOffset) break;
        at += info->NextEntryOffset;
    }
    listen();
    return found;
}

}  // namespace catalog
