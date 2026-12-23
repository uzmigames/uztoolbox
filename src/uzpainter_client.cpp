#include "uzasset/uzpainter_client.hpp"

#include "uzasset/assembly.hpp" // sha256_hex
#include "uzasset/gltf_write.hpp" // inspect_png: chunk walk, limits, row decode

#include <httplib.h>
#include <windows.h>
#include <bcrypt.h>
#include <spng.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <condition_variable>
#include <map>
#include <deque>
#include <fstream>
#include <mutex>
#include <set>
#include <thread>

namespace uzasset::uzpainter {

const std::vector<std::string>& supported_protocol_versions() {
    static const std::vector<std::string> versions{"2025-11-25", "2025-06-18"};
    return versions;
}

const char* to_string(Availability availability) {
    switch (availability) {
    case Availability::available: return "available";
    case Availability::pending_evidence: return "pending-evidence";
    case Availability::release_gap: return "release-gap";
    case Availability::unavailable: return "unavailable";
    }
    return "unavailable";
}

namespace {

using Clock = std::chrono::steady_clock;

std::string narrow(const std::wstring& wide) {
    if (wide.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), size, nullptr, nullptr);
    return out;
}

std::wstring quote_argument(const std::wstring& argument) {
    if (!argument.empty() && argument.find_first_of(L" \t\"") == std::wstring::npos) return argument;
    std::wstring out = L"\"";
    size_t backslashes = 0;
    for (wchar_t c : argument) {
        if (c == L'\\') { ++backslashes; continue; }
        if (c == L'"') out.append(backslashes * 2 + 1, L'\\');
        else out.append(backslashes, L'\\');
        backslashes = 0;
        out.push_back(c);
    }
    out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}

// Owns one Win32 handle.
struct Handle {
    HANDLE value = nullptr;
    Handle() = default;
    explicit Handle(HANDLE h) : value(h == INVALID_HANDLE_VALUE ? nullptr : h) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& other) noexcept : value(std::exchange(other.value, nullptr)) {}
    Handle& operator=(Handle&& other) noexcept {
        if (this != &other) { reset(); value = std::exchange(other.value, nullptr); }
        return *this;
    }
    ~Handle() { reset(); }
    void reset() {
        if (value != nullptr) CloseHandle(value);
        value = nullptr;
    }
    explicit operator bool() const { return value != nullptr; }
};

std::chrono::milliseconds remaining(Clock::time_point deadline) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
}

// Owned stdio child: newline-delimited JSON-RPC on its pipes, killed with its Job Object on close.
class StdioTransport final : public Transport {
public:
    explicit StdioTransport(const StdioOptions& options) : limits_(options.limits) {
        SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
        HANDLE raw_in_read = nullptr, raw_in_write = nullptr, raw_out_read = nullptr, raw_out_write = nullptr;
        if (!CreatePipe(&raw_in_read, &raw_in_write, &inherit, 0)) throw TransportError("cannot create stdin pipe");
        Handle child_in_read(raw_in_read);
        stdin_write_ = Handle(raw_in_write);
        if (!CreatePipe(&raw_out_read, &raw_out_write, &inherit, 0)) throw TransportError("cannot create stdout pipe");
        stdout_read_ = Handle(raw_out_read);
        Handle child_out_write(raw_out_write);
        SetHandleInformation(stdin_write_.value, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(stdout_read_.value, HANDLE_FLAG_INHERIT, 0);
        Handle null_err(CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr));
        if (!null_err) throw TransportError("cannot open NUL for stderr");

        job_ = Handle(CreateJobObjectW(nullptr, nullptr));
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION job_limits{};
        job_limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!job_ || !SetInformationJobObject(job_.value, JobObjectExtendedLimitInformation, &job_limits, sizeof(job_limits)))
            throw TransportError("cannot create kill-on-close job object");

        // Only the three pipe/NUL handles are inherited, never other inheritable handles of this process.
        std::array<HANDLE, 3> inherited{child_in_read.value, child_out_write.value, null_err.value};
        SIZE_T attribute_size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &attribute_size);
        std::vector<unsigned char> attribute_storage(attribute_size);
        auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attribute_storage.data());
        if (!InitializeProcThreadAttributeList(attributes, 1, 0, &attribute_size))
            throw TransportError("cannot initialise the attribute list");
        struct AttributeGuard {
            LPPROC_THREAD_ATTRIBUTE_LIST list;
            ~AttributeGuard() { DeleteProcThreadAttributeList(list); }
        } attribute_guard{attributes};
        if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited.data(), sizeof(inherited), nullptr, nullptr))
            throw TransportError("cannot restrict inherited handles");

        std::wstring command = quote_argument(options.executable.wstring()) + L" --mcp";
        for (const auto& argument : options.arguments) command += L" " + quote_argument(argument);
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdInput = child_in_read.value;
        startup.StartupInfo.hStdOutput = child_out_write.value;
        startup.StartupInfo.hStdError = null_err.value;
        startup.lpAttributeList = attributes;
        PROCESS_INFORMATION info{};
        if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE,
                            CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                            &startup.StartupInfo, &info))
            throw TransportError("cannot start " + narrow(options.executable.wstring()));
        Handle process(info.hProcess);
        Handle thread(info.hThread);
        const bool assigned = options.assign_to_job ? options.assign_to_job(job_.value, process.value)
                                                    : AssignProcessToJobObject(job_.value, process.value) != FALSE;
        if (!assigned) {
            // The child never ran: terminate and reap only that process, never anything else.
            TerminateProcess(process.value, 1);
            WaitForSingleObject(process.value, INFINITE);
            throw TransportError("cannot assign UzPainter to its job object");
        }
        if (ResumeThread(thread.value) == static_cast<DWORD>(-1)) {
            TerminateJobObject(job_.value, 1);
            WaitForSingleObject(process.value, INFINITE);
            throw TransportError("cannot resume UzPainter");
        }
        process_ = std::move(process);
        // Child ends of the pipes close here (RAII) so EOF is observed when the child exits.
        child_in_read.reset();
        child_out_write.reset();
        reader_ = std::thread([this] { read_loop(); });
    }

    ~StdioTransport() override { close(); }

    Json request(const Json& message, std::chrono::milliseconds timeout) override {
        const auto deadline = Clock::now() + timeout;
        write(message, deadline);
        const auto id = message.at("id");
        std::unique_lock lock(mutex_);
        std::size_t skipped = 0;
        for (;;) {
            if (!failure_.empty()) throw TransportError(failure_);
            while (!lines_.empty()) {
                if (Clock::now() >= deadline) throw TransportTimeout("deadline passed while draining unrelated messages");
                const std::string line = std::move(lines_.front());
                lines_.pop_front();
                Json reply = Json::parse(line, nullptr, false);
                if (!reply.is_discarded() && reply.is_object() && reply.contains("id") && !reply.contains("method") && reply["id"] == id)
                    return reply;
                if (++skipped > limits_.max_skipped_frames)
                    throw TransportError("more than " + std::to_string(limits_.max_skipped_frames) + " unrelated frames before the reply");
            }
            if (eof_) throw TransportError("UzPainter closed its stdout");
            if (Clock::now() >= deadline) throw TransportTimeout("no reply within the deadline");
            cv_.wait_until(lock, deadline);
        }
    }

    void notify(const Json& message, std::chrono::milliseconds timeout) override { write(message, Clock::now() + timeout); }
    bool is_http() const override { return false; }

    void close() override {
        stdin_write_.reset();
        if (process_ && WaitForSingleObject(process_.value, static_cast<DWORD>(limits_.close_timeout.count())) != WAIT_OBJECT_0)
            TerminateJobObject(job_.value, 1);
        job_.reset(); // kill-on-close
        if (process_) WaitForSingleObject(process_.value, static_cast<DWORD>(limits_.close_timeout.count()));
        if (reader_.joinable()) {
            CancelSynchronousIo(reader_.native_handle());
            reader_.join();
        }
        stdout_read_.reset();
        process_.reset();
    }

private:
    // WriteFile on an anonymous pipe blocks while the child does not read; it runs on a helper thread that
    // is cancelled at the deadline, after which the stream is broken (a partial frame may have been sent).
    void write(const Json& message, Clock::time_point deadline) {
        if (broken_) throw TransportError("stdio stream broken by an earlier write timeout");
        const std::string line = message.dump() + "\n";
        if (line.size() > limits_.max_frame_bytes) throw TransportError("request frame exceeds the frame limit");
        if (!stdin_write_) throw TransportError("UzPainter stdin is closed");
        const auto write_deadline = std::min(deadline, Clock::now() + limits_.write_timeout);
        std::mutex done_mutex;
        std::condition_variable done_cv;
        std::atomic<bool> done{false};
        std::atomic<bool> ok{false};
        std::thread writer([&] {
            DWORD written = 0;
            const BOOL result = WriteFile(stdin_write_.value, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
            std::lock_guard guard(done_mutex);
            ok.store(result && written == line.size());
            done.store(true);
            done_cv.notify_all();
        });
        bool timed_out = false;
        {
            std::unique_lock wait(done_mutex);
            if (!done_cv.wait_until(wait, write_deadline, [&] { return done.load(); })) timed_out = true;
        }
        if (timed_out) {
            while (!done.load()) {
                CancelSynchronousIo(writer.native_handle());
                std::unique_lock wait(done_mutex);
                done_cv.wait_for(wait, std::chrono::milliseconds(20), [&] { return done.load(); });
            }
        }
        writer.join();
        if (timed_out) {
            broken_ = true;
            throw TransportTimeout("write to UzPainter stdin did not finish within the deadline");
        }
        if (!ok.load()) throw TransportError("cannot write to UzPainter stdin");
    }

    void read_loop() {
        std::string pending;
        std::array<char, 65536> buffer{};
        for (;;) {
            DWORD read = 0;
            if (!ReadFile(stdout_read_.value, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr) || read == 0) break;
            pending.append(buffer.data(), read);
            std::lock_guard lock(mutex_);
            size_t newline = 0;
            while ((newline = pending.find('\n')) != std::string::npos) {
                lines_.push_back(pending.substr(0, newline));
                pending.erase(0, newline + 1);
            }
            if (pending.size() > limits_.max_frame_bytes) failure_ = "UzPainter frame exceeds the frame limit (unterminated or oversized)";
            else if (lines_.size() > limits_.max_skipped_frames) failure_ = "UzPainter queued more unread frames than the limit";
            cv_.notify_all();
            if (!failure_.empty()) break;
        }
        std::lock_guard lock(mutex_);
        eof_ = true;
        cv_.notify_all();
    }

    TransportLimits limits_;
    Handle stdin_write_;
    Handle stdout_read_;
    Handle process_;
    Handle job_;
    std::thread reader_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::string> lines_;
    std::string failure_;
    bool eof_ = false;
    bool broken_ = false;
};

// Streamable HTTP on loopback: bearer token, Mcp-Session-Id from initialize, JSON or SSE replies, bounded body.
class HttpTransport final : public Transport {
    static constexpr std::size_t kMaxCloseReplyBytes = 64u << 10;
public:
    explicit HttpTransport(const HttpOptions& options) : options_(options), client_("127.0.0.1", options.port) {
        if (options.port <= 0) throw TransportError("HTTP port is required");
    }
    ~HttpTransport() override { close(); }

    Json request(const Json& message, std::chrono::milliseconds timeout) override {
        const auto deadline = Clock::now() + timeout;
        httplib::Headers response_headers;
        const std::string body = post(message, deadline, &response_headers);
        if (message.value("method", "") == "initialize") {
            for (const auto& [name, value] : response_headers)
                if (_stricmp(name.c_str(), "Mcp-Session-Id") == 0) session_ = value;
        }
        return find_reply(body, message.at("id"));
    }

    void notify(const Json& message, std::chrono::milliseconds timeout) override { post(message, Clock::now() + timeout, nullptr); }
    bool is_http() const override { return true; }
    void close() override {
        if (session_.empty()) return;
        apply_timeouts(Clock::now() + options_.limits.close_timeout);
        httplib::Request request;
        request.method = "DELETE";
        request.path = options_.path;
        request.headers = headers();
        std::size_t received = 0;
        request.content_receiver = [&](const char*, size_t length, uint64_t, uint64_t) {
            received += length;
            return received <= kMaxCloseReplyBytes; // the reply is ignored; never buffered beyond the cap
        };
        std::atomic<bool> stopped{false};
        send_bounded(request, Clock::now() + options_.limits.close_timeout, stopped);
        session_.clear();
    }
    void set_protocol(std::string protocol) { protocol_ = std::move(protocol); }

private:
    void apply_timeouts(Clock::time_point deadline) {
        const auto left = std::max<long long>(1, remaining(deadline).count());
        const auto connect = std::min<long long>(left, options_.limits.connect_timeout.count());
        const auto write = std::min<long long>(left, options_.limits.write_timeout.count());
        client_.set_connection_timeout(connect / 1000, static_cast<time_t>((connect % 1000) * 1000));
        client_.set_write_timeout(write / 1000, static_cast<time_t>((write % 1000) * 1000));
        client_.set_read_timeout(left / 1000, static_cast<time_t>((left % 1000) * 1000));
        client_.set_max_timeout(static_cast<time_t>(left)); // absolute bound: status line, headers and body
    }

    // httplib timeouts are per socket operation; a watchdog stops the client at the absolute deadline so a server
    // that dribbles its status line or headers cannot hold a request past it.
    httplib::Result send_bounded(const httplib::Request& request, Clock::time_point deadline, std::atomic<bool>& stopped) {
        std::mutex watch_mutex;
        std::condition_variable watch_cv;
        bool finished = false;
        std::thread watchdog([&] {
            std::unique_lock lock(watch_mutex);
            if (!watch_cv.wait_until(lock, deadline, [&] { return finished; })) {
                stopped.store(true); // the watchdog and the receiver share only atomics; joined below
                client_.stop();
            }
        });
        auto result = client_.send(request);
        {
            std::lock_guard lock(watch_mutex);
            finished = true;
        }
        watch_cv.notify_all();
        watchdog.join();
        return result;
    }

    std::string post(const Json& message, Clock::time_point deadline, httplib::Headers* response_headers) {
        const std::string payload = message.dump();
        if (payload.size() > options_.limits.max_frame_bytes) throw TransportError("request frame exceeds the frame limit");
        if (remaining(deadline).count() <= 0) throw TransportTimeout("deadline passed before the HTTP request");
        apply_timeouts(deadline);
        httplib::Request request;
        request.method = "POST";
        request.path = options_.path;
        request.headers = headers();
        request.set_header("Content-Type", "application/json");
        request.body = payload;
        std::string body;
        std::atomic<bool> overflow{false}, late{false};
        request.content_receiver = [&](const char* data, size_t length, uint64_t, uint64_t) {
            if (Clock::now() >= deadline) { late = true; return false; }
            if (body.size() + length > options_.limits.max_frame_bytes) { overflow = true; return false; }
            body.append(data, length);
            return true;
        };
        auto result = send_bounded(request, deadline, late);
        if (overflow.load()) throw TransportError("HTTP reply exceeds the frame limit");
        if (late.load() || (!result && remaining(deadline).count() <= 0)) throw TransportTimeout("HTTP reply not complete within the deadline");
        if (!result) throw TransportError("HTTP connection to UzPainter failed");
        if (result->status == 401 || result->status == 403) throw ClientError("unauthorized", "HTTP " + std::to_string(result->status));
        if (!message.contains("id")) {
            if (result->status != 202 && result->status != 200) throw TransportError("notification refused: HTTP " + std::to_string(result->status));
            return {};
        }
        if (result->status != 200) throw TransportError("HTTP status " + std::to_string(result->status));
        if (response_headers) *response_headers = result->headers;
        return body;
    }

    httplib::Headers headers() const {
        httplib::Headers out{{"Accept", "application/json, text/event-stream"}, {"Authorization", "Bearer " + options_.token}};
        if (!session_.empty()) {
            out.emplace("Mcp-Session-Id", session_);
            if (!protocol_.empty()) out.emplace("Mcp-Protocol-Version", protocol_);
        }
        return out;
    }

    static Json find_reply(const std::string& body, const Json& id) {
        Json whole = Json::parse(body, nullptr, false);
        if (!whole.is_discarded()) {
            if (whole.is_object() && whole.contains("id") && whole["id"] == id) return whole;
            throw ClientError("malformed_reply", "HTTP JSON reply is not the request's frame", {{"expected_id", id}});
        }
        size_t start = 0;
        while (start < body.size()) {
            size_t end = body.find('\n', start);
            if (end == std::string::npos) end = body.size();
            std::string line = body.substr(start, end - start);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.rfind("data:", 0) == 0) {
                Json frame = Json::parse(line.substr(5), nullptr, false);
                if (!frame.is_discarded() && frame.is_object() && frame.contains("id") && !frame.contains("method") && frame["id"] == id)
                    return frame;
            }
            start = end + 1;
        }
        throw ClientError("malformed_reply", "HTTP reply without the request's JSON-RPC frame", {{"expected_id", id}});
    }

    HttpOptions options_;
    httplib::Client client_;
    std::string session_;
    std::string protocol_;
};

std::string random_key() {
    std::array<unsigned char, 16> bytes{};
    if (BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        throw std::runtime_error("BCryptGenRandom failed");
    static const char* hex = "0123456789abcdef";
    std::string out = "uzasset-";
    for (unsigned char b : bytes) { out.push_back(hex[b >> 4]); out.push_back(hex[b & 15]); }
    return out;
}

Availability parse_status(const std::string& status) {
    if (status == "available") return Availability::available;
    if (status == "pending-evidence") return Availability::pending_evidence;
    if (status == "release-gap" || status == "capability gap" || status == "needs Python") return Availability::release_gap;
    return Availability::unavailable;
}

// Tools `call()` may send without mutation admission (11-mcp-server.md §2 reads and job queries).
const std::set<std::string>& read_only_tools() {
    static const std::set<std::string> tools{"status", "capabilities", "job_status", "job_result", "job_list", "lease_status",
                                             "set_list", "layer_list", "resource_list", "resource_search", "assets_search",
                                             "project_inspect", "project_recipe", "bake_inspect", "export_presets_list",
                                             "mesh_certificate", "anchor_list", "snapshot_layer_tree", "diff_snapshots"};
    return tools;
}

// Live status shape (UzPainter 2026-10-20 handshake): {"project": {"project_uuid", "path", "untitled"}, "revision"},
// with null values when nothing is open.
std::string open_project_uuid(const Json& status) {
    const Json project = status.value("project", Json());
    if (!project.is_object()) return {};
    const Json uuid = project.value("project_uuid", Json());
    return uuid.is_string() ? uuid.get<std::string>() : std::string();
}

long long status_revision(const Json& status) {
    const Json revision = status.value("revision", Json());
    return revision.is_number_integer() ? revision.get<long long>() : 0;
}

const std::set<std::string> kRecordStates{"pending", "accepted", "committed", "failed", "refused", "unknown", "mismatched"};

// Whether the tool's observed public inputSchema declares `field`. Only a declared field counts: an unlisted
// tool, an absent or empty schema is no proof of idempotency support. UzPainter's project_save_as, export and
// project_close have no document commit point and refuse idempotency_key and expected_revision
// (additionalProperties false); such operations are sent without them and never resent.
bool schema_accepts(const Json& tools, const std::string& tool, const char* field) {
    for (const auto& entry : tools) {
        if (!entry.is_object() || entry.value("name", "") != tool) continue;
        const Json schema = entry.value("inputSchema", Json::object());
        const Json properties = schema.is_object() ? schema.value("properties", Json()) : Json();
        return properties.is_object() && properties.contains(field);
    }
    return false;
}

bool is_async_reply(const Json& content) {
    const Json result = content.value("result", Json::object());
    const std::string status = result.is_object() ? result.value("status", "") : "";
    return status == "running" || status == "accepted" || status == "queued";
}

// ---- transfer helpers -------------------------------------------------------------------------------------------

constexpr std::uintmax_t kMaxTransferBytes = 256ull << 20;

const std::set<std::string>& mesh_map_usages() {
    static const std::set<std::string> usages{"AO", "BentNormals", "Curvature", "Height", "ID", "Normal", "Opacity",
                                              "Position", "Thickness", "WorldSpaceNormal"};
    return usages;
}

std::string path_utf8(const std::filesystem::path& path) {
    const auto text = path.u8string();
    return {reinterpret_cast<const char*>(text.data()), text.size()};
}

// Reads the whole file once (at most kMaxTransferBytes) and hashes exactly those bytes.
std::string read_once(const std::filesystem::path& path, const std::string& what) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec || !std::filesystem::is_regular_file(path, ec))
        throw TransferInputError(what + " is missing or not a regular file", {{"path", path_utf8(path)}});
    if (size == 0 || size > kMaxTransferBytes)
        throw TransferInputError(what + " is empty or above the transfer byte cap", {{"path", path_utf8(path)}, {"bytes", size}});
    std::ifstream in(path, std::ios::binary);
    std::string bytes(static_cast<size_t>(size), '\0');
    in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!in || in.gcount() != static_cast<std::streamsize>(bytes.size()) || in.peek() != std::char_traits<char>::eof())
        throw TransferInputError(what + " changed while being read", {{"path", path_utf8(path)}});
    return bytes;
}

// A PNG inspected (signature, every CRC, full decode within the fixed limits) and hashed before any send.
TransferredFile inspect_transfer_png(const std::string& key, const std::filesystem::path& path, const std::string& what) {
    const std::string bytes = read_once(path, what);
    uzasset::PngInfo info;
    try {
        info = uzasset::inspect_png(bytes);
    } catch (const std::exception& error) {
        throw TransferInputError(what + " is not a valid PNG: " + error.what(), {{"path", path_utf8(path)}});
    }
    TransferredFile file;
    file.key = key;
    file.path = path_utf8(path);
    file.sha256 = uzasset::assembly::sha256_hex(bytes);
    file.width = info.width;
    file.height = info.height;
    file.bit_depth = info.bit_depth;
    return file;
}

std::string lowercase(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// The innermost object of `value` holding a string equal to `needle` (case-insensitive: hashes may be upper-case).
// Returns null when none. Depth is bounded by the frame limit of the reply itself.
Json entry_with_string(const Json& value, const std::string& needle) {
    if (value.is_object()) {
        for (const auto& [key, child] : value.items()) {
            if (child.is_string() && lowercase(child.get<std::string>()) == needle) return value;
        }
        for (const auto& [key, child] : value.items()) {
            Json found = entry_with_string(child, needle);
            if (!found.is_null()) return found;
        }
    } else if (value.is_array()) {
        for (const auto& child : value) {
            Json found = entry_with_string(child, needle);
            if (!found.is_null()) return found;
        }
    }
    return Json();
}

// Whether `value` (a string, or any string inside an object/array) carries `hash` as a whole value or as a part
// (resource URLs carry it as `?version=<sha256>`).
bool carries_hash(const Json& value, const std::string& hash) {
    if (value.is_string()) return lowercase(value.get<std::string>()).find(hash) != std::string::npos;
    if (value.is_object()) {
        for (const auto& [key, child] : value.items())
            if (carries_hash(child, hash)) return true;
    } else if (value.is_array()) {
        for (const auto& child : value)
            if (carries_hash(child, hash)) return true;
    }
    return false;
}

// Every string value of a `name` field anywhere in the reply.
void collect_names(const Json& value, std::set<std::string>& names) {
    if (value.is_object()) {
        for (const auto& [key, child] : value.items()) {
            if (key == "name" && child.is_string()) names.insert(child.get<std::string>());
            collect_names(child, names);
        }
    } else if (value.is_array()) {
        for (const auto& child : value) collect_names(child, names);
    }
}

long long reply_revision(const Json& content) {
    for (const char* field : {"committed_revision", "revision"}) {
        const Json value = content.value(field, Json());
        if (value.is_number_integer()) return value.get<long long>();
    }
    const Json receipt = content.value("receipt", Json());
    if (receipt.is_object() && receipt.value("committed_revision", Json()).is_number_integer())
        return receipt["committed_revision"].get<long long>();
    return -1;
}

// The structuredContent `result` object of a reply (UzPainter wraps tool results as {result, receipt, revision...}).
Json reply_result(const Json& content) {
    const Json result = content.value("result", Json());
    return result.is_object() ? result : content;
}

// The project resource entry (resource_list) whose `sha256` field equals `hash` exactly, or null.
Json resource_entry(const Json& resources, const std::string& hash) {
    const Json list = reply_result(resources).value("resources", Json::array());
    if (!list.is_array()) return Json();
    for (const auto& entry : list)
        if (entry.is_object() && entry.value("sha256", Json()).is_string() && lowercase(entry["sha256"].get<std::string>()) == hash)
            return entry;
    return Json();
}

// The texture set named `name` in a set_list reply (by `name`, else `original_name`), or null.
Json texture_set_entry(const Json& sets_reply, const std::string& name) {
    const Json sets = reply_result(sets_reply).value("texture_sets", Json::array());
    if (!sets.is_array()) return Json();
    for (const auto& set : sets)
        if (set.is_object() && (set.value("name", "") == name || set.value("original_name", "") == name)) return set;
    return Json();
}

// sRGB electro-optical transfer: the working value UzPainter stores for a uniform sRGB colour on a colour-managed channel.
double srgb_to_linear(double c) { return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); }

} // namespace

void verify_recipe_state(const Json& stack, const RecipeSyncOptions& options, RecipeSyncReport& report);

std::vector<std::string> recipe_image_names(const Json& stack) {
    auto bad = [](const std::string& why, Json details = Json::object()) { return TransferInputError("recipe: " + why, std::move(details)); };
    if (!stack.is_object()) throw bad("stack JSON is not an object");
    if (!stack.contains("title") || !stack["title"].is_string() || stack["title"].get<std::string>().empty()) throw bad("title must be a nonempty string");
    if (!stack.contains("groups") || !stack["groups"].is_array() || stack["groups"].empty()) throw bad("groups must be a nonempty array");
    if (!stack.contains("layers") || !stack["layers"].is_array()) throw bad("layers must be an array");
    std::vector<std::string> images;
    std::set<std::string> seen, keys;
    auto image = [&](const Json& value, const std::string& what) {
        if (value.is_null()) return;
        if (!value.is_string() || value.get<std::string>().empty()) throw bad(what + " must be null or a nonempty image name");
        const std::string name = value.get<std::string>();
        if (name.find_first_of("/\\:") != std::string::npos || name == "." || name == "..") throw bad(what + " '" + name + "' is not a plain file stem");
        if (seen.insert(name).second) images.push_back(name);
    };
    for (const auto& group : stack["groups"]) {
        if (!group.is_object() || !group.contains("key") || !group["key"].is_string() || !group.contains("name") || !group["name"].is_string())
            throw bad("every group needs a string key and name");
        if (!keys.insert(group["key"].get<std::string>()).second) throw bad("duplicate group key " + group["key"].get<std::string>());
        image(group.value("mask", Json()), "group " + group["name"].get<std::string>() + " mask");
    }
    for (const auto& layer : stack["layers"]) {
        if (!layer.is_object() || !layer.contains("id") || !layer["id"].is_string() || !layer.contains("group") || !layer["group"].is_string() ||
            !layer.contains("name") || !layer["name"].is_string())
            throw bad("every layer needs string id, group and name");
        if (!keys.count(layer["group"].get<std::string>())) throw bad("layer " + layer["id"].get<std::string>() + " names an unknown group");
        const bool has_base = layer.contains("base") && layer["base"].is_array() && layer["base"].size() == 3;
        const bool has_tex = layer.contains("base_tex") && layer["base_tex"].is_string();
        if (has_base == has_tex) throw bad("layer " + layer["id"].get<std::string>() + " needs exactly one of base [r, g, b] and base_tex");
        image(layer.value("mask", Json()), "layer " + layer["id"].get<std::string>() + " mask");
        if (has_tex) image(layer["base_tex"], "layer " + layer["id"].get<std::string>() + " base_tex");
    }
    return images;
}

std::vector<std::string> recipe_node_names(const Json& stack) {
    recipe_image_names(stack);
    std::vector<std::string> names{stack["title"].get<std::string>()};
    for (const auto& group : stack["groups"]) names.push_back(group["name"].get<std::string>());
    for (const auto& layer : stack["layers"]) names.push_back(layer["name"].get<std::string>());
    return names;
}

std::unique_ptr<Transport> spawn_stdio(const StdioOptions& options) { return std::make_unique<StdioTransport>(options); }
std::unique_ptr<Transport> connect_http(const HttpOptions& options) { return std::make_unique<HttpTransport>(options); }

Json MutationRecord::to_json() const {
    return {{"tool", tool}, {"arguments", arguments}, {"idempotency_key", idempotency_key}, {"expected_revision", expected_revision},
            {"project_uuid", project_uuid}, {"state", state}, {"outcome", outcome}};
}

MutationRecord MutationRecord::from_json(const Json& value) {
    auto bad = [&](const std::string& why) { return ClientError("journal_invalid", why); };
    if (!value.is_object()) throw bad("record is not an object");
    for (const char* key : {"tool", "idempotency_key", "project_uuid", "state"})
        if (!value.contains(key) || !value[key].is_string() || value[key].get_ref<const std::string&>().size() > 256)
            throw bad(std::string("record field '") + key + "' missing, not a string or too long");
    if (!value.contains("arguments") || !value["arguments"].is_object()) throw bad("record arguments are not an object");
    if (!value.contains("expected_revision") || !value["expected_revision"].is_number_integer() || value["expected_revision"].get<long long>() < 0)
        throw bad("record expected_revision is not a non-negative integer");
    MutationRecord record;
    record.tool = value["tool"].get<std::string>();
    record.arguments = value["arguments"];
    record.idempotency_key = value["idempotency_key"].get<std::string>();
    record.expected_revision = value["expected_revision"].get<long long>();
    record.project_uuid = value["project_uuid"].get<std::string>();
    record.state = value["state"].get<std::string>();
    record.outcome = value.value("outcome", Json());
    if (record.tool.empty() || record.idempotency_key.empty()) throw bad("record tool or key is empty");
    if (!kRecordStates.count(record.state)) throw bad("record state '" + record.state + "' is unknown");
    if (record.project_uuid.empty() && record.tool != "project_create" && record.tool != "project_open") throw bad("record without project_uuid");
    return record;
}

MutationJournal::MutationJournal(std::filesystem::path path) : path_(std::move(path)) {
    const std::wstring lock_path = path_.wstring() + L".lock";
    HANDLE lock = CreateFileW(lock_path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (lock == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        if (error == ERROR_SHARING_VIOLATION || error == ERROR_ACCESS_DENIED)
            throw ClientError("journal_locked", "another writer owns " + path_.string());
        throw ClientError("journal_invalid", "cannot create the journal lock for " + path_.string());
    }
    lock_ = lock;
    try {
        std::error_code ec;
        const auto exists = std::filesystem::exists(path_, ec);
        if (ec) throw ClientError("journal_invalid", "cannot stat " + path_.string());
        if (!exists) return;
        if (!std::filesystem::is_regular_file(path_, ec)) throw ClientError("journal_invalid", "journal is not a regular file");
        if (std::filesystem::file_size(path_, ec) > max_bytes || ec) throw ClientError("journal_invalid", "journal too large or unreadable");
        std::ifstream in(path_, std::ios::binary);
        if (!in) throw ClientError("journal_invalid", "existing journal cannot be read: " + path_.string());
        const Json document = Json::parse(in, nullptr, false);
        if (document.is_discarded() || !document.is_object() || document.value("format", "") != "uzasset-uzpainter-journal/1" ||
            !document.contains("records") || !document["records"].is_array())
            throw ClientError("journal_invalid", "journal does not match uzasset-uzpainter-journal/1");
        if (document["records"].size() > max_records) throw ClientError("journal_invalid", "journal has too many records");
        std::set<std::string> keys;
        for (const auto& value : document["records"]) {
            MutationRecord record = MutationRecord::from_json(value);
            if (!keys.insert(record.idempotency_key).second) throw ClientError("journal_invalid", "duplicate key " + record.idempotency_key);
            records_.push_back(std::move(record));
        }
    } catch (...) {
        CloseHandle(static_cast<HANDLE>(lock_));
        lock_ = nullptr;
        throw;
    }
}

MutationJournal::~MutationJournal() {
    if (lock_ != nullptr) CloseHandle(static_cast<HANDLE>(lock_));
}

MutationRecord& MutationJournal::add(MutationRecord record) {
    if (records_.size() >= max_records) throw ClientError("journal_invalid", "journal record limit reached");
    MutationRecord::from_json(record.to_json()); // the prospective record must be one a reload accepts
    if (find(record.idempotency_key) != nullptr) throw ClientError("journal_invalid", "duplicate key " + record.idempotency_key);
    records_.push_back(std::move(record));
    try {
        save();
    } catch (...) {
        records_.pop_back(); // atomic refusal: the file and the in-memory journal keep the earlier records
        throw;
    }
    return records_.back();
}

MutationRecord* MutationJournal::find(const std::string& key) {
    for (auto& record : records_)
        if (record.idempotency_key == key) return &record;
    return nullptr;
}

void MutationJournal::save() const {
    Json document{{"format", "uzasset-uzpainter-journal/1"}, {"records", Json::array()}};
    for (const auto& record : records_) document["records"].push_back(record.to_json());
    const std::string text = document.dump(1);
    if (text.size() > max_bytes) throw ClientError("journal_full", "the journal would exceed its reopenable size");
    const auto temp = std::filesystem::path(path_.wstring() + L".tmp");
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out << text;
        out.flush();
        if (!out) throw std::runtime_error("cannot write mutation journal " + temp.string());
    }
    if (!MoveFileExW(temp.c_str(), path_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        throw std::runtime_error("cannot replace mutation journal " + path_.string());
}

ExportCheck verify_png_export(const std::filesystem::path& path, const std::string& expected_sha256, int required_bit_depth,
                              std::uintmax_t max_file_bytes) {
    ExportCheck check;
    check.path = path;
    auto fail = [&](const std::string& why, Json details = Json::object()) {
        details["path"] = path.string();
        return ClientError("export_verification", why, details);
    };
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) throw fail("missing export");
    if (size > max_file_bytes) throw fail("export exceeds the byte cap", {{"bytes", size}, {"cap", max_file_bytes}});
    std::ifstream in(path, std::ios::binary);
    if (!in) throw fail("missing export");
    // One immutable copy of the bytes, read up to the cap: the hash and the full PNG walk/decode see the same data.
    std::string bytes(static_cast<size_t>(size), '\0');
    in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (in.gcount() != static_cast<std::streamsize>(bytes.size()) || in.peek() != std::char_traits<char>::eof())
        throw fail("export changed while being read");
    check.sha256 = uzasset::assembly::sha256_hex(bytes);
    if (!expected_sha256.empty() && check.sha256 != expected_sha256)
        throw fail("SHA-256 differs from the receipt", {{"expected", expected_sha256}, {"actual", check.sha256}});
    uzasset::PngInfo info;
    try {
        info = uzasset::inspect_png(bytes); // signature, every CRC, IEND last with nothing after, limits before allocation
    } catch (const std::exception& error) {
        throw fail(error.what());
    }
    check.width = static_cast<int>(info.width);
    check.height = static_cast<int>(info.height);
    check.bit_depth = info.bit_depth;
    if (required_bit_depth > 0 && check.bit_depth != required_bit_depth)
        throw fail("PNG bit depth " + std::to_string(check.bit_depth), {{"required", required_bit_depth}, {"actual", check.bit_depth}});
    return check;
}

Client::Client(Connector connector, std::filesystem::path journal_path)
    : connector_(std::move(connector)), journal_(std::move(journal_path)) {}

Client::~Client() { disconnect(); }

bool Client::is_http() const { return transport_ != nullptr && transport_->is_http(); }

void Client::disconnect() {
    if (transport_) { transport_->close(); transport_.reset(); }
}

Json Client::rpc(const std::string& method, const Json& params, std::optional<std::chrono::milliseconds> timeout) {
    if (!transport_) throw TransportError("not connected");
    const long long id = next_id_++;
    Json message{{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", params}};
    Json reply = transport_->request(message, timeout.value_or(timeout_));
    if (!reply.is_object() || reply.value("jsonrpc", "") != "2.0" || !reply.contains("id") || reply["id"] != id)
        throw ClientError("malformed_reply", "reply is not a JSON-RPC 2.0 frame for request " + std::to_string(id));
    const bool has_result = reply.contains("result"), has_error = reply.contains("error");
    if (has_result == has_error) throw ClientError("malformed_reply", "reply must carry exactly one of result and error");
    if (has_error) {
        const auto& error = reply["error"];
        throw ClientError("jsonrpc_error", error.is_object() ? error.value("message", error.dump()) : error.dump(), error);
    }
    if (!reply["result"].is_object()) throw ClientError("malformed_reply", "result is not an object");
    return reply["result"];
}

Json Client::tool_call(const std::string& tool, const Json& arguments, std::optional<std::chrono::milliseconds> timeout) {
    const Json result = rpc("tools/call", {{"name", tool}, {"arguments", arguments}}, timeout);
    if (!result.contains("structuredContent") || !result["structuredContent"].is_object())
        throw ClientError("malformed_reply", "tool result without structuredContent", result);
    const Json& content = result["structuredContent"];
    if (result.value("isError", false) != content.contains("error"))
        throw ClientError("malformed_reply", "isError does not match the structured error", result);
    if (content.contains("error")) {
        const Json& error = content["error"];
        throw ClientError(error.value("code", "error"), error.value("message", error.dump()), error.value("details", Json::object()));
    }
    return content;
}

const Handshake& Client::connect() {
    disconnect();
    transport_ = connector_();
    handshake_ = Handshake{};
    const auto& versions = supported_protocol_versions();
    Json init = rpc("initialize", {{"protocolVersion", versions.front()},
                                   {"capabilities", Json::object()},
                                   {"clientInfo", {{"name", "UzAsset3D"}, {"version", "1"}}}});
    const std::string offered = init.value("protocolVersion", "");
    if (std::find(versions.begin(), versions.end(), offered) == versions.end()) {
        disconnect();
        throw ClientError("protocol_mismatch", "server offered protocol '" + offered + "'", {{"offered", offered}});
    }
    if (auto* http = dynamic_cast<HttpTransport*>(transport_.get())) http->set_protocol(offered);
    handshake_.protocol_version = offered;
    handshake_.server_info = init.value("serverInfo", Json::object());
    transport_->notify({{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}}, timeout_);
    handshake_.tools = rpc("tools/list", Json::object()).value("tools", Json::array());
    handshake_.status = tool_call("status", Json::object()).value("result", Json::object());
    handshake_.invoked.push_back("status");
    handshake_.capabilities = tool_call("capabilities", Json::object()).value("result", Json::object());
    handshake_.invoked.push_back("capabilities");
    try {
        Json read = rpc("resources/read", {{"uri", "uzpainter://capabilities"}});
        const Json contents = read.value("contents", Json::array());
        if (contents.is_array() && !contents.empty() && contents[0].contains("text") && contents[0]["text"].is_string()) {
            Json document = Json::parse(contents[0]["text"].get<std::string>(), nullptr, false);
            if (!document.is_discarded()) handshake_.capability_resource = document;
        }
    } catch (const ClientError&) {
        handshake_.capability_resource = nullptr; // reported as unreadable, not invented
    }
    if (handshake_.capability_resource.is_object())
        handshake_.profile = handshake_.capability_resource.value("compat_profile", "");
    if (handshake_.profile.empty()) handshake_.profile = handshake_.status.value("profile", "");
    if (lease_held_ && is_http()) {
        lease_held_ = false;
        acquire_lease(lease_owner_);
    }
    return handshake_;
}

Gate Client::gate(const std::string& tool, const Json& arguments) const {
    Gate gate;
    const Json* entry = nullptr;
    for (const auto& candidate : handshake_.tools)
        if (candidate.is_object() && candidate.value("name", "") == tool) { entry = &candidate; break; }
    if (entry == nullptr) {
        gate.reason = "tool '" + tool + "' is not listed by the server";
        return gate;
    }
    const Json meta = entry->value("_meta", Json::object());
    const Json capability = meta.is_object() ? meta.value("uzpainter/capability", Json()) : Json();
    if (!capability.is_object() || !capability.contains("status") || !capability["status"].is_string()) {
        gate.reason = "tool '" + tool + "' has no capability metadata";
        return gate; // unavailable: absent evidence is not availability
    }
    gate.availability = parse_status(capability["status"].get<std::string>());
    gate.reason = "tool '" + tool + "' is " + to_string(gate.availability);
    if (!gate.usable()) return gate;
    for (const auto& value : capability.value("values", Json::array())) {
        if (!value.is_object() || !value.contains("value")) continue;
        const std::string pointer = value.value("argument", "");
        if (pointer.empty() || pointer[0] != '/') continue;
        const Json::json_pointer ptr(pointer);
        if (!arguments.is_object() || !arguments.contains(ptr) || arguments.at(ptr) != value.at("value")) continue;
        const Availability argument_state = parse_status(value.value("status", "unavailable"));
        if (static_cast<int>(argument_state) > static_cast<int>(gate.availability)) {
            gate.availability = argument_state;
            gate.reason = "argument " + pointer + "=" + value.at("value").dump() + " is " + to_string(argument_state);
        }
    }
    return gate;
}

std::string Client::tool_label(const std::string& tool) const {
    const bool invoked = std::find(handshake_.invoked.begin(), handshake_.invoked.end(), tool) != handshake_.invoked.end();
    std::string label;
    bool listed = false, has_meta = false;
    for (const auto& candidate : handshake_.tools) {
        if (!candidate.is_object() || candidate.value("name", "") != tool) continue;
        listed = true;
        const Json meta = candidate.value("_meta", Json::object());
        has_meta = meta.is_object() && meta.value("uzpainter/capability", Json()).is_object();
    }
    if (!listed) label = "not listed";
    else if (has_meta) label = to_string(gate(tool).availability);
    else label = read_only_tools().count(tool) ? "ungated read-only (not capability-listed)" : "not capability-listed";
    return invoked ? label + ", invoked" : label;
}

Json Client::call(const std::string& tool, const Json& arguments) {
    if (!read_only_tools().count(tool))
        throw ClientError("mutation_requires_admission", "'" + tool + "' is not a read-only tool; use mutate()", {{"tool", tool}});
    const Gate verdict = gate(tool, arguments);
    if (verdict.availability == Availability::release_gap)
        throw ClientError("capability_gap", verdict.reason, {{"tool", tool}, {"availability", to_string(verdict.availability)}});
    return tool_call(tool, arguments);
}

Json Client::status() { return tool_call("status", Json::object()).value("result", Json::object()); }

void Client::acquire_lease(const std::string& owner) {
    if (!is_http()) return; // stdio owns an implicit lease
    tool_call("lease_acquire", {{"owner", owner}});
    lease_held_ = true;
    lease_owner_ = owner;
}

void Client::release_lease() {
    if (!is_http() || !lease_held_) return;
    tool_call("lease_release", Json::object());
    lease_held_ = false;
}

void Client::bind_project(const std::string& uuid) { project_uuid_ = uuid; }

void Client::require_bound_project_open() {
    const std::string open_uuid = open_project_uuid(status());
    if (project_uuid_.empty()) {
        if (!open_uuid.empty())
            throw ClientError("project_mismatch", "a project this client did not create or open is open", {{"open", open_uuid}});
        return;
    }
    if (open_uuid != project_uuid_)
        throw ClientError("project_mismatch", "the open project is not the bound project", {{"open", open_uuid}, {"bound", project_uuid_}});
}

// Capability, lease, authored-source and project-identity checks shared by mutate() and retry().
void Client::admit(const std::string& tool, const Json& arguments, bool first_admission) {
    const Gate verdict = gate(tool, arguments);
    if (!verdict.usable())
        throw ClientError("capability_gap", verdict.reason, {{"tool", tool}, {"availability", to_string(verdict.availability)}});
    if (is_http() && !lease_held_) throw ClientError("lease_required", "HTTP mutation needs an explicit project lease", {{"tool", tool}});
    for (const char* key : {"path", "output_dir", "masks_dir", "stack_json"}) {
        if (arguments.contains(key) && arguments[key].is_string()) {
            std::wstring ext = std::filesystem::path(arguments[key].get<std::string>()).extension().wstring();
            std::transform(ext.begin(), ext.end(), ext.begin(), ::towlower);
            if (ext == L".spp") throw ClientError("authored_source", "a Substance .spp source is never written", {{"argument", key}});
        }
    }
    if (first_admission && tool == "project_save_as" && arguments.contains("path") && arguments["path"].is_string() &&
        std::filesystem::exists(std::filesystem::path(arguments["path"].get<std::string>())))
        throw ClientError("authored_source", "project_save_as never overwrites an existing file", {{"path", arguments["path"]}});
    if (tool != "project_create" && tool != "project_open" && project_uuid_.empty())
        throw ClientError("project_required", "a project-scoped mutation needs a created or opened project", {{"tool", tool}});
    if ((tool == "project_create" || tool == "project_open") && !project_uuid_.empty())
        throw ClientError("project_mismatch", "client is already bound to project " + project_uuid_);
    require_bound_project_open(); // project_create: refuses a project someone else has open
}

Json Client::send_record(MutationRecord& record) {
    Json arguments = record.arguments;
    if (schema_accepts(handshake_.tools, record.tool, "idempotency_key")) arguments["idempotency_key"] = record.idempotency_key;
    if (schema_accepts(handshake_.tools, record.tool, "expected_revision")) arguments["expected_revision"] = record.expected_revision;
    ++sends_;
    try {
        Json content = tool_call(record.tool, arguments);
        if (is_async_reply(content)) {
            record.state = "accepted"; // admitted, not committed: the terminal job outcome decides
            record.outcome = content;
            journal_.save();
            return content;
        }
        finish_commit(record, content);
        return content;
    } catch (const ClientError& error) {
        if (record.state == "committed" || record.state == "mismatched") throw;
        if ((error.code == "malformed_reply" || error.code == "jsonrpc_error") &&
            !schema_accepts(handshake_.tools, record.tool, "idempotency_key")) {
            // The server may have committed and no key makes a resend safe: explicitly unknown, never resent.
            record.state = "unknown";
            record.outcome = {{"error", {{"code", "outcome_unknown"}, {"details", {{"cause", error.code}, {"keyed", false}}}}}};
            journal_.save();
            throw ClientError("outcome_unknown", "ambiguous reply to unkeyed " + record.tool + "; never resent: " + error.what(),
                              {{"idempotency_key", record.idempotency_key}, {"cause", error.code}});
        }
        if (error.code == "malformed_reply" || error.code == "jsonrpc_error") {
            // Not an explicit operation refusal: the server may have committed. Keep the record pending so a
            // retry sends the SAME key and pair.
            throw ClientError("outcome_unknown", "ambiguous reply to " + record.tool + ": " + error.what(),
                              {{"idempotency_key", record.idempotency_key}, {"cause", error.code}});
        }
        record.state = error.code == "outcome_unknown" ? "unknown" : "refused";
        record.outcome = {{"error", {{"code", error.code}, {"details", error.details}}}};
        journal_.save();
        throw;
    }
}

void Client::finish_commit(MutationRecord& record, const Json& outcome, std::optional<Clock::time_point> deadline) {
    std::string uuid;
    if (record.tool == "project_create" || record.tool == "project_open") {
        std::optional<std::chrono::milliseconds> left;
        if (deadline) {
            left = remaining(*deadline);
            if (*left < std::chrono::milliseconds(25))
                throw ClientError("outcome_unknown", "deadline spent before the identity check; record stays " + record.state,
                                  {{"idempotency_key", record.idempotency_key}});
        }
        Json public_status;
        try {
            public_status = tool_call("status", Json::object(), left).value("result", Json::object());
        } catch (const TransportError& error) {
            if (!deadline) throw;
            throw ClientError("outcome_unknown", std::string("identity check not answered within the deadline: ") + error.what(),
                              {{"idempotency_key", record.idempotency_key}});
        }
        // The identity is validated before the record becomes a durable success: a receipt that disagrees with
        // public status leaves an explicit `mismatched` record that retry() never reports as success.
        const Json receipt = outcome.value("receipt", Json::object());
        uuid = receipt.is_object() && receipt.value("project_uuid", Json()).is_string() ? receipt["project_uuid"].get<std::string>() : "";
        const std::string open_uuid = open_project_uuid(public_status);
        if (uuid.empty()) uuid = open_uuid;
        if (uuid.empty() || uuid != open_uuid) {
            record.state = "mismatched";
            record.outcome = {{"error", {{"code", "project_mismatch"}, {"details", {{"receipt", uuid}, {"open", open_uuid}}}}}, {"reply", outcome}};
            journal_.save();
            throw ClientError("project_mismatch", record.tool + " receipt does not match the open project", {{"receipt", uuid}, {"open", open_uuid}});
        }
    }
    record.state = "committed";
    record.outcome = outcome;
    if (!uuid.empty()) record.project_uuid = uuid;
    journal_.save();
    if (!uuid.empty()) bind_project(uuid);
    if (record.tool == "project_close") project_uuid_.clear();  // nothing is open: a later project_open/create may bind again
}

Json Client::await_outcome(const std::string& idempotency_key, std::chrono::milliseconds deadline) {
    MutationRecord* record = journal_.find(idempotency_key);
    if (record == nullptr) throw ClientError("unknown_key", "no journaled mutation " + idempotency_key);
    if (record->state == "committed") return record->outcome;
    if (record->state != "accepted") throw ClientError("not_awaitable", "mutation state is " + record->state, record->outcome);
    const Json result = record->outcome.value("result", Json::object());
    const std::string job_id = result.is_object() && result.value("job_id", Json()).is_string() ? result["job_id"].get<std::string>() : "";
    if (job_id.empty()) throw ClientError("malformed_reply", "asynchronous reply without job_id", record->outcome);
    const auto end = Clock::now() + deadline;
    Json terminal;
    try {
        terminal = poll_job(job_id, deadline, std::min(deadline, std::chrono::milliseconds(20)));
    } catch (const ClientError& error) {
        if (error.code != "poll_timeout") throw;
        throw ClientError("outcome_unknown", "job " + job_id + " not terminal within the deadline; record stays accepted",
                          {{"idempotency_key", idempotency_key}, {"job_id", job_id}});
    }
    // job_status is the ledger summary only; the outcome is the reply job_result returns (receipt, export files).
    // The summary's `committed` is null or {committed: true|false|null, source...}: three states, unknown never false.
    record = journal_.find(idempotency_key);
    const std::string state = terminal.value("status", "");
    std::string commit = "unknown";
    for (const char* field : {"committed", "resolution"}) {
        const Json value = terminal.value(field, Json());
        if (commit == "unknown" && value.is_object() && value.contains("committed") && value["committed"].is_boolean())
            commit = value["committed"].get<bool>() ? "yes" : "no";
    }
    // Live shape (UzPainter 2026-11-02): a cancelled or interrupted job's receipt says where the work stopped,
    // `job.stopped` = before_commit | after_commit, while `committed` stays null.
    const Json job_block = terminal.value("job", Json());
    if (commit == "unknown" && job_block.is_object() && job_block.value("stopped", Json()).is_string()) {
        const std::string stopped = job_block["stopped"].get<std::string>();
        if (stopped == "before_commit") commit = "no";
        else if (stopped == "after_commit") commit = "yes";
    }
    auto unresolved = [&](const std::string& why) {
        MutationRecord* open_record = journal_.find(idempotency_key);
        const Json details{{"job_id", job_id}, {"status", state}, {"committed", commit}};
        open_record->state = "unknown";
        open_record->outcome = {{"error", {{"code", "outcome_unknown"}, {"details", details}}}, {"summary", terminal}};
        journal_.save();
        return ClientError("outcome_unknown", "job " + job_id + ": " + why, details);
    };
    if (state == "interrupted") throw unresolved("interrupted (committed: " + commit + "); its outcome is not a success");
    if (state != "succeeded") {
        if (commit != "no") throw unresolved("ended " + state + " with commit state " + commit);
        record->state = "failed";
        record->outcome = {{"summary", terminal}};
        journal_.save();
        throw ClientError("job_failed", "job " + job_id + " ended " + state, terminal);
    }
    // A missing, delayed or malformed job_result leaves the record accepted with its job id: the known job is queried
    // again later (retry/await_outcome), never resent. No request starts after the caller's deadline.
    auto still_accepted = [&](const std::string& why) {
        return ClientError("outcome_unknown", "job " + job_id + " succeeded; " + why + "; record stays accepted",
                           {{"idempotency_key", idempotency_key}, {"job_id", job_id}});
    };
    const auto left = remaining(end);
    if (left < std::chrono::milliseconds(25)) throw still_accepted("deadline spent before job_result");
    Json final_reply;
    try {
        final_reply = tool_call("job_result", {{"job_id", job_id}}, left);
    } catch (const ClientError& error) {
        throw still_accepted("job_result unavailable (" + error.code + ")");
    } catch (const TransportError& error) {
        throw still_accepted(std::string("job_result lost: ") + error.what());
    }
    if (!final_reply.contains("result") || !final_reply["result"].is_object() || is_async_reply(final_reply))
        throw still_accepted("job_result is not a terminal reply");
    finish_commit(*journal_.find(idempotency_key), final_reply, end);
    return final_reply;
}

Json Client::mutate_and_wait(const std::string& tool, const Json& arguments, std::chrono::milliseconds deadline) {
    Json content = mutate(tool, arguments);
    const std::string key = journal_.records().back().idempotency_key;
    if (journal_.records().back().state == "accepted") return await_outcome(key, deadline);
    return content;
}

Json Client::create_project(const Json& arguments, std::chrono::milliseconds deadline) {
    Json content = mutate("project_create", arguments);
    const std::string key = journal_.records().back().idempotency_key;
    if (journal_.records().back().state == "accepted") return await_outcome(key, deadline);
    return content;
}

Json Client::mutate(const std::string& tool, Json arguments, std::optional<long long> expected_revision) {
    if (read_only_tools().count(tool)) throw ClientError("invalid_arguments", "'" + tool + "' is read-only; use call()");
    if (arguments.is_null()) arguments = Json::object();
    if (!arguments.is_object()) throw ClientError("invalid_arguments", "arguments must be an object");
    if (arguments.contains("idempotency_key") || arguments.contains("expected_revision"))
        throw ClientError("invalid_arguments", "the client owns idempotency_key and expected_revision");
    if (expected_revision && *expected_revision < 0) throw ClientError("invalid_arguments", "expected_revision must be >= 0");
    admit(tool, arguments, true);
    MutationRecord record;
    record.tool = tool;
    record.arguments = std::move(arguments);
    record.idempotency_key = random_key();
    record.expected_revision = expected_revision ? *expected_revision : status_revision(status());
    record.project_uuid = project_uuid_;
    MutationRecord& stored = journal_.add(std::move(record)); // persisted before the first send
    const std::string key = stored.idempotency_key;
    try {
        return send_record(stored);
    } catch (const TransportError&) {
        if (tool == "project_create" || tool == "project_open" || !schema_accepts(handshake_.tools, tool, "idempotency_key")) {
            // A tool without a server-side key cannot be resent safely. For project_create/open, the new project's identity is unknown; its key is scoped to it, so a resend could create a
            // second project. Never retried.
            MutationRecord* lost = journal_.find(key);
            lost->state = "unknown";
            lost->outcome = {{"error", {{"code", "outcome_unknown"}, {"details", {{"reason", "transport lost during project_create"}}}}}};
            journal_.save();
            throw ClientError("outcome_unknown", "project_create reply lost; not retried", {{"idempotency_key", key}});
        }
        connect();
        return retry(key);
    }
}

Json Client::retry(const std::string& idempotency_key) {
    MutationRecord* record = journal_.find(idempotency_key);
    if (record == nullptr) throw ClientError("unknown_key", "no journaled mutation " + idempotency_key);
    if (record->state == "committed") return record->outcome;
    if (record->state != "pending" && record->state != "accepted")
        throw ClientError("not_retryable", "mutation state is " + record->state, record->outcome);
    if (record->state == "accepted") {
        // An admitted job is resolved through public job_status/job_result, never resent. A project-scoped job
        // still needs its own project open (and the lease on HTTP); project_create/open bind from the receipt.
        if (record->tool != "project_create" && record->tool != "project_open") {
            if (is_http() && !lease_held_) throw ClientError("lease_required", "HTTP recovery needs the project lease", {{"tool", record->tool}});
            const std::string open_uuid = open_project_uuid(status());
            if (open_uuid != record->project_uuid)
                throw ClientError("project_mismatch", "the record's project is not open", {{"open", open_uuid}, {"record", record->project_uuid}});
            if (!project_uuid_.empty() && project_uuid_ != record->project_uuid)
                throw ClientError("project_mismatch", "the record belongs to another project", {{"bound", project_uuid_}, {"record", record->project_uuid}});
            bind_project(record->project_uuid);
        } else if (!project_uuid_.empty()) {
            throw ClientError("project_mismatch", "client is already bound to project " + project_uuid_);
        }
        return await_outcome(idempotency_key, timeout_);
    }
    if (record->state == "pending" && !schema_accepts(handshake_.tools, record->tool, "idempotency_key"))
        throw ClientError("outcome_unknown", "a pending " + record->tool + " has no declared idempotency key; it is never resent",
                          {{"idempotency_key", idempotency_key}});
    if (record->state == "pending" && (record->tool == "project_create" || record->tool == "project_open"))
        throw ClientError("outcome_unknown", "a pending project_create is never retried: its project identity cannot be re-established",
                          {{"idempotency_key", idempotency_key}});
    // The key is scoped to the record's project: restore the binding only from the record, and only when
    // that project is open; never send it to another project.
    if (project_uuid_.empty()) {
        const std::string open_uuid = open_project_uuid(status());
        if (open_uuid != record->project_uuid)
            throw ClientError("project_mismatch", "the record's project is not open", {{"open", open_uuid}, {"record", record->project_uuid}});
        bind_project(record->project_uuid);
    } else if (project_uuid_ != record->project_uuid) {
        throw ClientError("project_mismatch", "the record belongs to another project", {{"bound", project_uuid_}, {"record", record->project_uuid}});
    }
    admit(record->tool, record->arguments, false); // same-key retry: the target may now exist from this commit
    return send_record(*record); // exactly the persisted pair
}

Json Client::save_as(const std::filesystem::path& target, const Json& extra) {
    std::wstring ext = target.extension().wstring();
    std::transform(ext.begin(), ext.end(), ext.begin(), ::towlower);
    if (ext == L".spp") throw ClientError("authored_source", "never writes .spp sources", {{"path", target.string()}});
    if (std::filesystem::exists(target))
        throw ClientError("authored_source", "save_as never overwrites an existing file", {{"path", target.string()}});
    Json arguments = extra;
    arguments["path"] = target.string();
    return mutate_and_wait("project_save_as", arguments, timeout_);
}

Json Client::poll_job(const std::string& job_id, std::chrono::milliseconds deadline, std::chrono::milliseconds interval) {
    if (deadline.count() <= 0 || deadline > std::chrono::hours(24) || interval.count() <= 0 || interval > deadline)
        throw ClientError("invalid_arguments", "poll deadline must be in (0, 24 h] and interval in (0, deadline]");
    const auto end = Clock::now() + deadline;
    int polls = 0;
    std::string last;
    for (;;) {
        const auto left = remaining(end);
        // Too little time left for a whole request: stop rather than start a write that would be cut mid-frame.
        if (left < std::chrono::milliseconds(25))
            throw ClientError("poll_timeout", "job " + job_id + " still " + last, {{"job_id", job_id}, {"polls", polls}, {"last", last}});
        Json job;
        try {
            job = tool_call("job_status", {{"job_id", job_id}}, left);
        } catch (const TransportTimeout&) {
            throw ClientError("poll_timeout", "job_status did not answer within the deadline", {{"job_id", job_id}, {"polls", polls}});
        }
        ++polls;
        const Json result = job.contains("result") ? job["result"] : job;
        last = result.value("status", "");
        if (last == "succeeded" || last == "failed" || last == "cancelled" || last == "interrupted") return result;
        const auto wait = std::min(interval, remaining(end));
        if (wait.count() > 0) std::this_thread::sleep_for(wait);
    }
}

Json Client::cancel(const std::string& idempotency_key) {
    MutationRecord* record = journal_.find(idempotency_key);
    if (record == nullptr) throw ClientError("unknown_key", "no journaled mutation " + idempotency_key);
    if (record->state != "accepted")
        throw ClientError("not_cancellable", "only an accepted (running) mutation can be cancelled; state is " + record->state, record->outcome);
    const Json result = record->outcome.value("result", Json::object());
    const std::string job_id = result.is_object() && result.value("job_id", Json()).is_string() ? result["job_id"].get<std::string>() : "";
    if (job_id.empty()) throw ClientError("malformed_reply", "accepted record without job_id", record->outcome);
    const Json acknowledgement = tool_call("job_cancel", {{"job_id", job_id}});
    // The record stays accepted: cancellation is an intent, and only the terminal job state (await_outcome/retry) says
    // whether the work stopped before or after its commit point.
    record->outcome["cancel_requested"] = {{"job_id", job_id}, {"acknowledgement", acknowledgement}};
    journal_.save();
    return acknowledgement;
}

TransferReport Client::set_mesh_maps(const std::string& texture_set, const std::vector<MapBinding>& maps,
                                     std::optional<long long> expected_revision) {
    if (texture_set.empty()) throw TransferInputError("texture_set must be named");
    if (maps.empty()) throw TransferInputError("no mesh maps to bind");
    TransferReport report;
    Json arguments{{"texture_set", texture_set}, {"maps", Json::object()}};
    for (const auto& binding : maps) {
        if (!mesh_map_usages().count(binding.usage))
            throw TransferInputError("unknown mesh-map usage '" + binding.usage + "'", {{"usage", binding.usage}});
        if (arguments["maps"].contains(binding.usage)) throw TransferInputError("usage " + binding.usage + " given twice");
        report.files.push_back(inspect_transfer_png(binding.usage, binding.path, "mesh map " + binding.usage));
        arguments["maps"][binding.usage] = {{"path", path_utf8(binding.path)}};
    }
    report.reply = mutate("set_mesh_maps", arguments, expected_revision);
    if (journal_.records().back().state == "accepted")
        report.reply = await_outcome(journal_.records().back().idempotency_key, timeout_);
    report.committed_revision = reply_revision(report.reply);
    // Authoritative readback: the named texture set's mesh map of each usage (set_list), then the resource list.
    report.readback_tool = "set_list";
    report.readback = call("set_list", Json::object());
    report.resources = call("resource_list", {{"used_only", true}});
    const Json set = texture_set_entry(report.readback, texture_set);
    bool verified = true;
    if (set.is_null()) {
        report.mismatches.push_back("set_list does not list texture set '" + texture_set + "'");
        verified = false;
    }
    const Json mesh_maps = set.is_object() ? set.value("mesh_maps", Json()) : Json();
    for (auto& file : report.files) {
        const Json binding = mesh_maps.is_object() ? mesh_maps.value(file.key, Json()) : Json();
        file.entry = binding;
        file.bound = !binding.is_null() && carries_hash(binding, file.sha256);
        if (binding.is_null()) {
            report.mismatches.push_back("texture set '" + texture_set + "' has no mesh map bound for usage " + file.key);
        } else if (!file.bound) {
            std::string elsewhere;
            if (mesh_maps.is_object())
                for (const auto& [usage, value] : mesh_maps.items())
                    if (usage != file.key && carries_hash(value, file.sha256)) elsewhere = usage;
            report.mismatches.push_back("usage " + file.key + " of texture set '" + texture_set + "' is bound to another resource, not " +
                                        file.sha256 + (elsewhere.empty() ? "" : " (that hash is bound under usage " + elsewhere + ")"));
        }
        const Json resource = resource_entry(report.resources, file.sha256);
        file.found = resource.is_object() && resource.value("used", Json()) == true;
        if (!file.found) report.mismatches.push_back(file.key + ": resource_list lists no used resource with SHA-256 " + file.sha256);
        verified = verified && file.bound && file.found;
    }
    report.verified = verified && !report.files.empty();
    return report;
}

TransferReport Client::reload_mesh(const std::filesystem::path& mesh, const Json& settings, std::chrono::milliseconds deadline) {
    TransferReport report;
    TransferredFile file;
    file.key = "mesh";
    file.path = path_utf8(mesh);
    file.sha256 = uzasset::assembly::sha256_hex(read_once(mesh, "mesh"));
    report.files.push_back(file);
    Json arguments{{"path", file.path}, {"wait", false}};
    if (settings.is_object() && !settings.empty()) arguments["settings"] = settings;
    report.reply = mutate_and_wait("mesh_reload", arguments, deadline);
    report.committed_revision = reply_revision(report.reply);
    // Authoritative readback: the certificate's `mesh.sha256` is the hash of the mesh file the project holds.
    report.readback_tool = "mesh_certificate";
    report.readback = call("mesh_certificate", Json::object());
    const Json certified = reply_result(report.readback).value("mesh", Json());
    TransferredFile& entry = report.files.front();
    entry.entry = certified;
    const Json sha = certified.is_object() ? certified.value("sha256", Json()) : Json();
    entry.bound = sha.is_string() && lowercase(sha.get<std::string>()) == entry.sha256;
    entry.found = entry.bound;
    if (!sha.is_string()) report.mismatches.push_back("mesh_certificate carries no mesh.sha256");
    else if (!entry.bound) report.mismatches.push_back("mesh_certificate names another mesh: " + sha.get<std::string>() + ", not " + entry.sha256);
    report.verified = entry.bound;
    return report;
}

RecipeSyncReport Client::sync_recipe(const Json& stack, const std::filesystem::path& masks_dir, const RecipeSyncOptions& options,
                                     std::optional<long long> expected_revision) {
    RecipeSyncReport report;
    const std::vector<std::string> images = recipe_image_names(stack);
    report.expected_names = recipe_node_names(stack);
    std::error_code ec;
    if (!std::filesystem::is_directory(masks_dir, ec)) throw TransferInputError("masks_dir is not a folder", {{"path", path_utf8(masks_dir)}});
    for (const auto& name : images) {
        const std::filesystem::path png = masks_dir / std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(name.data()), name.size()) + u8".png");
        report.masks.push_back(inspect_transfer_png(name, png, "recipe image " + name));
    }
    report.recipe_sha256 = uzasset::assembly::sha256_hex(stack.dump());
    Json arguments{{"stack_json", stack}, {"masks_dir", path_utf8(masks_dir)}};
    if (!options.texture_set.empty()) arguments["texture_set"] = options.texture_set;
    if (!options.stack.empty()) arguments["stack"] = options.stack;
    if (!options.resource_prefix.empty()) arguments["resource_prefix"] = options.resource_prefix;
    if (!options.resource_group.empty()) arguments["resource_group"] = options.resource_group;
    if (!options.keep_visible.empty()) arguments["keep_visible"] = options.keep_visible;
    report.reply = mutate("sync_stack", arguments, expected_revision);
    if (journal_.records().back().state == "accepted")
        report.reply = await_outcome(journal_.records().back().idempotency_key, timeout_);
    report.expected_revision = journal_.records().back().expected_revision;
    report.committed_revision = reply_revision(report.reply);
    Json list_arguments = Json::object();
    if (!options.texture_set.empty()) list_arguments["texture_set"] = options.texture_set;
    if (!options.stack.empty()) list_arguments["stack"] = options.stack;
    report.layers_after = call("layer_list", list_arguments);
    std::set<std::string> names;
    collect_names(report.layers_after, names);
    for (const auto& expected : report.expected_names)
        if (!names.count(expected)) report.missing_names.push_back(expected);
    verify_recipe_state(stack, options, report);
    report.verified = report.missing_names.empty() && report.mismatches.empty();
    return report;
}

// The committed layer tree against the recipe, node by node (see RecipeSyncReport).
void verify_recipe_state(const Json& stack, const RecipeSyncOptions& options, RecipeSyncReport& report) {
    auto mismatch = [&](const std::string& m) { report.mismatches.push_back(m); };
    const Json nodes = reply_result(report.layers_after).value("nodes", Json::array());
    if (!nodes.is_array() || nodes.empty()) {
        mismatch("layer_list reply has no nodes");
        return;
    }
    std::map<long long, Json> by_uid;
    std::map<std::string, int> name_count;
    for (const auto& node : nodes) {
        if (!node.is_object() || !node.value("uid", Json()).is_number_integer()) continue;
        by_uid[node["uid"].get<long long>()] = node;
        ++name_count[node.value("name", "")];
    }
    std::map<std::string, std::string> mask_sha;
    for (const auto& m : report.masks) mask_sha[m.key] = m.sha256;

    // Addresses: the uids the sync reply returned, or (older replies) names, which must then be unambiguous.
    const Json sync = reply_result(report.reply).value("returned", Json::object()).value("sync", Json());
    const bool has_uids = sync.is_object() && sync.value("root_uid", Json()).is_number_integer();
    auto by_name = [&](const std::string& name, const std::string& kind, const std::optional<long long>& parent) -> std::optional<long long> {
        if (name_count[name] != 1) {
            mismatch("node '" + name + "' is " + (name_count[name] == 0 ? "absent" : "ambiguous (" + std::to_string(name_count[name]) + " nodes)") +
                     " and the sync reply gave no uid");
            return std::nullopt;
        }
        for (const auto& [uid, node] : by_uid) {
            if (node.value("name", "") != name) continue;
            if (node.value("kind", "") != kind) mismatch("node '" + name + "' is a " + node.value("kind", "") + ", expected " + kind);
            const Json p = node.value("parent", Json());
            const std::optional<long long> actual = p.is_number_integer() ? std::optional<long long>(p.get<long long>()) : std::nullopt;
            if (parent && actual != parent) mismatch("node '" + name + "' is not under its expected parent");
            return uid;
        }
        return std::nullopt;
    };
    auto node_of = [&](std::optional<long long> uid, const std::string& what) -> const Json* {
        if (!uid) return nullptr;
        const auto it = by_uid.find(*uid);
        if (it == by_uid.end()) {
            mismatch(what + ": uid " + std::to_string(*uid) + " is not in layer_list");
            return nullptr;
        }
        return &it->second;
    };
    auto check_node = [&](const Json& node, const std::string& what, const std::string& kind, const std::string& name,
                          const std::optional<long long>& parent) {
        ++report.nodes_checked;
        if (node.value("kind", "") != kind) mismatch(what + ": kind is '" + node.value("kind", "") + "', expected " + kind);
        if (node.value("name", "") != name) mismatch(what + ": name is '" + node.value("name", "") + "', expected '" + name + "'");
        const Json p = node.value("parent", Json());
        const std::optional<long long> actual = p.is_number_integer() ? std::optional<long long>(p.get<long long>()) : std::nullopt;
        if (actual != parent) mismatch(what + ": parent is " + (actual ? std::to_string(*actual) : "none") + ", expected " + (parent ? std::to_string(*parent) : "none"));
        if (node.value("visible", Json()) != true) mismatch(what + ": not visible");
    };
    auto check_mask = [&](const Json& node, const std::string& what, const std::string& mask_name) {
        const Json mask = node.value("params", Json::object()).value("mask", Json());
        if (!mask.is_object()) {
            mismatch(what + ": no mask, expected bitmap mask " + mask_name);
            return;
        }
        if (mask.value("enabled", Json()) != true) mismatch(what + ": mask disabled");
        const Json effects = mask.value("effects", Json::array());
        if (!effects.is_array() || effects.empty() || !effects[0].is_number_integer()) {
            mismatch(what + ": mask has no effect");
            return;
        }
        const Json* effect = node_of(effects[0].get<long long>(), what + " mask effect");
        if (!effect) return;
        ++report.nodes_checked;
        const Json source = effect->value("params", Json::object()).value("fill", Json::object()).value("source", Json());
        const std::string sha = source.is_object() && source.value("resource", Json()).is_object() ? lowercase(source["resource"].value("sha256", "")) : "";
        if (!source.is_object() || source.value("type", "") != "bitmap")
            mismatch(what + ": mask effect source is not a bitmap");
        else if (sha != mask_sha[mask_name])
            mismatch(what + ": mask bitmap is " + (sha.empty() ? "unhashed" : sha) + ", expected the sent " + mask_name + ".png " + mask_sha[mask_name]);
    };
    auto check_uniform = [&](const Json& node, const std::string& what, const std::string& channel, const std::array<double, 3>& expected, double tolerance) {
        const Json sources = node.value("params", Json::object()).value("fill", Json::object()).value("sources", Json::object());
        const Json source = sources.is_object() ? sources.value(channel, Json()) : Json();
        if (!source.is_object() || source.value("type", "") != "uniform_color" || !source.value("rgb", Json()).is_array() || source["rgb"].size() != 3) {
            mismatch(what + ": " + channel + " is not a uniform colour");
            return;
        }
        for (std::size_t c = 0; c < 3; ++c) {
            const double value = source["rgb"][c].is_number() ? source["rgb"][c].get<double>() : 1e9;
            if (std::abs(value - expected[c]) > tolerance) {
                mismatch(what + ": " + channel + " is " + source["rgb"].dump() + ", expected [" + std::to_string(expected[0]) + ", " +
                         std::to_string(expected[1]) + ", " + std::to_string(expected[2]) + "]");
                return;
            }
        }
    };
    auto active = [&](const Json& node, const std::string& what, const std::string& channel) {
        const Json channels = node.value("params", Json::object()).value("fill", Json::object()).value("active_channels", Json::array());
        bool found = false;
        if (channels.is_array())
            for (const auto& c : channels) found = found || c == channel;
        if (!found) mismatch(what + ": channel " + channel + " is not active");
    };

    // Root group.
    std::optional<long long> root_uid;
    if (has_uids) root_uid = sync["root_uid"].get<long long>();
    else root_uid = by_name(stack["title"].get<std::string>(), "group", std::nullopt);
    if (const Json* root = node_of(root_uid, "root group")) check_node(*root, "root group", "group", stack["title"].get<std::string>(), std::nullopt);

    // Groups by key.
    std::map<std::string, std::optional<long long>> group_uid;
    for (const auto& group : stack["groups"]) {
        const std::string key = group["key"].get<std::string>(), name = group["name"].get<std::string>();
        std::optional<long long> uid;
        if (has_uids) {
            for (const auto& entry : sync.value("groups", Json::array()))
                if (entry.is_object() && entry.value("key", "") == key && entry.value("uid", Json()).is_number_integer()) uid = entry["uid"].get<long long>();
            if (!uid) mismatch("sync reply lists no group with key " + key);
        } else {
            uid = by_name(name, "group", root_uid);
        }
        group_uid[key] = uid;
        const Json* node = node_of(uid, "group " + name);
        if (!node) continue;
        check_node(*node, "group " + name, "group", name, root_uid);
        if (group.value("mask", Json()).is_string()) check_mask(*node, "group " + name, group["mask"].get<std::string>());
        else if (node->value("params", Json::object()).value("mask", Json()).is_object()) mismatch("group " + name + ": has a mask the recipe did not give");
    }

    // Layers in stack order; the n-th (group, name) occurrence takes the n-th sync entry of that group and name.
    std::map<std::string, int> occurrence;
    for (const auto& layer : stack["layers"]) {
        const std::string key = layer["group"].get<std::string>(), name = layer["name"].get<std::string>(), id = layer["id"].get<std::string>();
        const std::string what = "layer " + id + " '" + name + "'";
        const int n = occurrence[key + "/" + name]++;
        std::optional<long long> uid;
        if (has_uids) {
            int seen = 0;
            for (const auto& entry : sync.value("layers", Json::array()))
                if (entry.is_object() && entry.value("group", "") == key && entry.value("name", "") == name && entry.value("uid", Json()).is_number_integer() && seen++ == n)
                    uid = entry["uid"].get<long long>();
            if (!uid) mismatch("sync reply lists no layer '" + name + "' in group " + key + " (occurrence " + std::to_string(n + 1) + ")");
        } else {
            uid = by_name(name, "fill", group_uid[key]);
        }
        const Json* node = node_of(uid, what);
        if (!node) continue;
        check_node(*node, what, "fill", name, group_uid[key]);
        if (layer.contains("base")) {
            std::array<double, 3> base{};
            double peak = 0.0;
            for (std::size_t c = 0; c < 3; ++c) {
                base[c] = layer["base"][c].is_number() ? layer["base"][c].get<double>() : 0.0;
                peak = std::max(peak, base[c]);
            }
            for (double& v : base) {
                if (peak > 1.0) v /= 255.0;  // the script's 0-255 form
                v = srgb_to_linear(std::clamp(v, 0.0, 1.0));
            }
            active(*node, what, "BaseColor");
            check_uniform(*node, what, "BaseColor", base, 2e-3);
        } else {
            const Json sources = node->value("params", Json::object()).value("fill", Json::object()).value("sources", Json::object());
            const Json source = sources.is_object() ? sources.value("BaseColor", Json()) : Json();
            const std::string tex = layer["base_tex"].get<std::string>();
            const std::string sha = source.is_object() && source.value("resource", Json()).is_object() ? lowercase(source["resource"].value("sha256", "")) : "";
            if (!source.is_object() || source.value("type", "") != "bitmap") mismatch(what + ": BaseColor is not the bitmap " + tex);
            else if (sha != mask_sha[tex]) mismatch(what + ": BaseColor bitmap is " + sha + ", expected the sent " + tex + ".png " + mask_sha[tex]);
        }
        const std::pair<const char*, const char*> scalars[] = {{"rough", "SpecularRoughness"}, {"metal", "BaseMetalness"}, {"spec", "SpecularWeight"}, {"height", "Height"}};
        for (const auto& [field, channel] : scalars)
            if (layer.contains(field) && layer[field].is_number()) {
                const double v = layer[field].get<double>();
                active(*node, what, channel);
                check_uniform(*node, what, channel, {v, v, v}, 1e-6);
            }
        if (layer.contains("op") && layer["op"].is_number()) {
            const Json opacity = node->value("params", Json::object()).value("blending", Json::object()).value("BaseColor", Json::object()).value("opacity", Json());
            if (!opacity.is_number() || std::abs(opacity.get<double>() - layer["op"].get<double>()) > 1e-6)
                mismatch(what + ": BaseColor opacity is " + opacity.dump() + ", expected " + std::to_string(layer["op"].get<double>()));
        }
        if (layer.value("mask", Json()).is_string()) check_mask(*node, what, layer["mask"].get<std::string>());
        else if (node->value("params", Json::object()).value("mask", Json()).is_object()) mismatch(what + ": has a mask the recipe did not give");
    }

    // The hide rule: every other root layer is hidden unless a keep_visible prefix names it.
    for (const auto& [uid, node] : by_uid) {
        if (node.value("node", "") != "layer" || !node.value("parent", Json()).is_null() || (root_uid && uid == *root_uid)) continue;
        const std::string name = node.value("name", "");
        bool keep = false;
        for (const auto& prefix : options.keep_visible) keep = keep || name.rfind(prefix, 0) == 0;
        if (node.value("visible", Json()) != Json(keep))
            mismatch("root layer '" + name + "' is " + (keep ? "hidden, expected visible (keep_visible)" : "visible, expected hidden by the sync"));
    }
}

} // namespace uzasset::uzpainter
