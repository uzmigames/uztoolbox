#include "uzasset/generation_client.hpp"
#include "uzasset/assembly.hpp" // sha256_hex

#include <httplib.h>
#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <condition_variable>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <thread>
#include <vector>

namespace uzasset::generation {

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

std::chrono::milliseconds remaining(Clock::time_point deadline) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
}

std::string utf8(const fs::path& path) {
    const auto text = path.u8string();
    return std::string(text.begin(), text.end());
}

constexpr std::size_t kVerifyChunk = 64u << 10;

// Incremental SHA-256 (Windows CNG), so verification can check the deadline and cancel between chunks.
class StreamHash {
public:
    StreamHash() {
        // A throwing constructor never runs the destructor, so a failed step releases what the earlier one opened.
        if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&algorithm_, BCRYPT_SHA256_ALGORITHM, nullptr, 0)))
            throw GenerationError("io_error", "cannot start SHA-256");
        if (!BCRYPT_SUCCESS(BCryptCreateHash(algorithm_, &hash_, nullptr, 0, nullptr, 0, 0))) {
            BCryptCloseAlgorithmProvider(algorithm_, 0);
            throw GenerationError("io_error", "cannot start SHA-256");
        }
    }
    ~StreamHash() {
        if (hash_) BCryptDestroyHash(hash_);
        if (algorithm_) BCryptCloseAlgorithmProvider(algorithm_, 0);
    }
    StreamHash(const StreamHash&) = delete;
    StreamHash& operator=(const StreamHash&) = delete;
    void update(const char* data, std::size_t length) {
        if (!BCRYPT_SUCCESS(BCryptHashData(hash_, reinterpret_cast<PUCHAR>(const_cast<char*>(data)), static_cast<ULONG>(length), 0)))
            throw GenerationError("io_error", "SHA-256 update failed");
    }
    std::string hex() {
        unsigned char digest[32];
        if (!BCRYPT_SUCCESS(BCryptFinishHash(hash_, digest, sizeof(digest), 0))) throw GenerationError("io_error", "SHA-256 finish failed");
        static constexpr char digits[] = "0123456789abcdef";
        std::string out;
        for (unsigned char byte : digest) out += {digits[byte >> 4], digits[byte & 15]};
        return out;
    }

private:
    BCRYPT_ALG_HANDLE algorithm_ = nullptr;
    BCRYPT_HASH_HANDLE hash_ = nullptr;
};

// GLB 2.0 container checks on the first 20 bytes and the total byte count.
void verify_glb_header(const std::string& head, std::uint64_t size) {
    const auto u32 = [&](std::size_t offset) {
        return static_cast<std::uint32_t>(static_cast<unsigned char>(head[offset])) |
               static_cast<std::uint32_t>(static_cast<unsigned char>(head[offset + 1])) << 8 |
               static_cast<std::uint32_t>(static_cast<unsigned char>(head[offset + 2])) << 16 |
               static_cast<std::uint32_t>(static_cast<unsigned char>(head[offset + 3])) << 24;
    };
    if (size < 20 || head.size() < 20) throw GenerationError("not_glb", "shorter than a GLB header and chunk header");
    if (u32(0) != 0x46546C67u) throw GenerationError("not_glb", "magic is not glTF");
    if (u32(4) != 2u) throw GenerationError("not_glb", "GLB version is not 2", {{"version", u32(4)}});
    if (u32(8) != size) throw GenerationError("not_glb", "header length differs from the byte count", {{"header", u32(8)}, {"bytes", size}});
    const std::uint64_t chunk = u32(12);
    if (u32(16) != 0x4E4F534Au) throw GenerationError("not_glb", "first chunk is not JSON");
    if (chunk == 0 || chunk % 4 != 0 || 20 + chunk > size) throw GenerationError("not_glb", "JSON chunk length is invalid");
}

std::string base64(const std::string& bytes) {
    static constexpr char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    std::size_t i = 0;
    for (; i + 2 < bytes.size(); i += 3) {
        const unsigned v = (static_cast<unsigned char>(bytes[i]) << 16) | (static_cast<unsigned char>(bytes[i + 1]) << 8) |
                           static_cast<unsigned char>(bytes[i + 2]);
        out += {table[(v >> 18) & 63], table[(v >> 12) & 63], table[(v >> 6) & 63], table[v & 63]};
    }
    if (i + 1 == bytes.size()) {
        const unsigned v = static_cast<unsigned char>(bytes[i]) << 16;
        out += {table[(v >> 18) & 63], table[(v >> 12) & 63], '=', '='};
    } else if (i + 2 == bytes.size()) {
        const unsigned v = (static_cast<unsigned char>(bytes[i]) << 16) | (static_cast<unsigned char>(bytes[i + 1]) << 8);
        out += {table[(v >> 18) & 63], table[(v >> 12) & 63], table[(v >> 6) & 63], '='};
    }
    return out;
}

bool is_sha256_hex(const std::string& value) {
    return value.size() == 64 && std::all_of(value.begin(), value.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

std::string read_bounded(const fs::path& path, std::uintmax_t max_bytes, const char* code) {
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    if (ec) throw GenerationError(code, "cannot read " + path.filename().string());
    if (size > max_bytes) throw GenerationError(code, path.filename().string() + " exceeds the byte limit", {{"size", size}, {"limit", max_bytes}});
    std::ifstream in(path, std::ios::binary);
    std::string bytes(static_cast<std::size_t>(size), '\0');
    if (!in || !in.read(bytes.data(), static_cast<std::streamsize>(size)) || in.peek() != std::char_traits<char>::eof())
        throw GenerationError(code, "cannot read " + path.filename().string() + " completely");
    return bytes;
}

void apply_timeouts(httplib::Client& client, const Limits& limits, Clock::time_point deadline) {
    const auto left = std::max<long long>(1, remaining(deadline).count());
    const auto connect = std::min<long long>(left, limits.connect_timeout.count());
    client.set_connection_timeout(connect / 1000, static_cast<time_t>((connect % 1000) * 1000));
    client.set_write_timeout(left / 1000, static_cast<time_t>((left % 1000) * 1000));
    client.set_read_timeout(left / 1000, static_cast<time_t>((left % 1000) * 1000));
    client.set_max_timeout(static_cast<time_t>(left));
}

// httplib timeouts are per socket operation; a watchdog stops the client at the absolute deadline so a server that
// dribbles its reply cannot hold a request past it.
httplib::Result send_bounded(httplib::Client& client, const httplib::Request& request, Clock::time_point deadline,
                             std::atomic<bool>& stopped) {
    std::mutex watch_mutex;
    std::condition_variable watch_cv;
    bool finished = false;
    std::thread watchdog([&] {
        std::unique_lock lock(watch_mutex);
        if (!watch_cv.wait_until(lock, deadline, [&] { return finished; })) {
            stopped.store(true);
            client.stop();
        }
    });
    auto result = client.send(request);
    {
        std::lock_guard lock(watch_mutex);
        finished = true;
    }
    watch_cv.notify_all();
    watchdog.join();
    return result;
}

httplib::Headers auth_headers(const Endpoint& endpoint) {
    return {{"Accept", "application/json"}, {"Authorization", "Bearer " + endpoint.token}};
}

// One bounded JSON request. `submit` turns every failure after the request may have reached the provider into
// outcome_unknown (with `unknown_details`), because the job may have been committed.
Json json_request(const Endpoint& endpoint, const Limits& limits, const std::string& method, const std::string& path, const std::string& body,
                  const httplib::Headers& extra, Clock::time_point deadline, bool submit, const Json& unknown_details = Json::object()) {
    if (remaining(deadline).count() <= 0) throw GenerationError("timeout", "deadline passed before " + method + " " + path);
    httplib::Client client(endpoint.host, endpoint.port);
    apply_timeouts(client, limits, deadline);
    httplib::Request request;
    request.method = method;
    request.path = path;
    request.headers = auth_headers(endpoint);
    for (const auto& header : extra) request.headers.insert(header);
    if (!body.empty() || method == "POST") {
        request.set_header("Content-Type", "application/json");
        request.body = body;
    }
    std::string reply;
    std::atomic<bool> late{false};
    bool overflow = false;
    request.content_receiver = [&](const char* data, size_t length, uint64_t, uint64_t) {
        if (Clock::now() >= deadline) { late = true; return false; }
        if (reply.size() + length > limits.max_response_bytes) { overflow = true; return false; }
        reply.append(data, length);
        return true;
    };
    auto result = send_bounded(client, request, deadline, late);
    const auto unknown = [&](const std::string& reason) {
        Json details = unknown_details;
        details["reason"] = reason;
        return GenerationError("outcome_unknown", "submit may have been committed; resubmit only with the same idempotency key", details);
    };
    if (!result) {
        const auto error = result.error();
        const bool not_sent = error == httplib::Error::Connection || error == httplib::Error::ConnectionTimeout;
        if (submit && !not_sent) throw unknown(overflow ? "response_too_large" : late.load() ? "timeout" : httplib::to_string(error));
        if (overflow) throw GenerationError("response_too_large", method + " " + path + " reply exceeds the response limit",
                                            {{"limit", limits.max_response_bytes}});
        if (late.load() || remaining(deadline).count() <= 0) throw GenerationError("timeout", method + " " + path + " not complete within the deadline");
        throw GenerationError("transport", method + " " + path + ": " + httplib::to_string(error), {{"sent", !not_sent}});
    }
    const Json parsed = Json::parse(reply, nullptr, false);
    if (result->status < 200 || result->status >= 300) {
        Json details{{"http_status", result->status}, {"provider_code", nullptr}};
        std::string message = "HTTP " + std::to_string(result->status);
        if (!parsed.is_discarded() && parsed.is_object() && parsed.contains("error") && parsed["error"].is_object()) {
            const Json& error = parsed["error"];
            if (error.contains("code") && error["code"].is_string()) details["provider_code"] = error["code"];
            if (error.contains("message") && error["message"].is_string()) message += ": " + error["message"].get<std::string>();
        }
        throw GenerationError("provider_error", message, details);
    }
    if (parsed.is_discarded() || !parsed.is_object()) {
        if (submit) throw unknown("malformed_reply");
        throw GenerationError("malformed_reply", method + " " + path + " reply is not a JSON object");
    }
    return parsed;
}

JobState parse_state(const Json& value) {
    if (value.is_string()) {
        const std::string text = value.get<std::string>();
        for (JobState state : {JobState::pending, JobState::running, JobState::succeeded, JobState::failed, JobState::cancelled})
            if (text == to_string(state)) return state;
    }
    throw GenerationError("malformed_reply", "unknown job status " + value.dump());
}

JobStatus parse_status(const Json& reply, const std::string& job_id) {
    if (!reply.contains("job_id") || reply["job_id"] != job_id)
        throw GenerationError("malformed_reply", "status reply is not for job " + job_id);
    JobStatus status;
    status.job_id = job_id;
    status.state = parse_state(reply.value("status", Json()));
    if (reply.contains("error") && reply["error"].is_string()) status.error = reply["error"].get<std::string>();
    if (status.state == JobState::succeeded) {
        const Json result = reply.value("result", Json());
        if (!result.is_object() || !result.contains("path") || !result["path"].is_string() || !result.contains("size") ||
            !result["size"].is_number_unsigned() || !result.contains("sha256") || !result["sha256"].is_string())
            throw GenerationError("malformed_reply", "succeeded job without {path, size, sha256}");
        status.result.path = result["path"].get<std::string>();
        status.result.size = result["size"].get<std::uintmax_t>();
        status.result.sha256 = result["sha256"].get<std::string>();
        const auto& p = status.result.path;
        if (p.empty() || p[0] != '/' || p.rfind("//", 0) == 0 || p.find("://") != std::string::npos || p.find("..") != std::string::npos ||
            p.find_first_of("\r\n ") != std::string::npos)
            throw GenerationError("malformed_reply", "result path is not a same-origin path");
        if (!is_sha256_hex(status.result.sha256)) throw GenerationError("malformed_reply", "result sha256 is not 64 lowercase hex characters");
    }
    return status;
}

std::string job_path(const Endpoint& endpoint, const std::string& job_id) {
    if (job_id.empty() || job_id.size() > 128 ||
        !std::all_of(job_id.begin(), job_id.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_'; }))
        throw GenerationError("invalid_arguments", "job id must be 1-128 characters [A-Za-z0-9_-]");
    return endpoint.base_path + "/jobs/" + job_id;
}

void write_file(const fs::path& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out || !out.write(bytes.data(), static_cast<std::streamsize>(bytes.size())) || !out.flush())
        throw GenerationError("io_error", "cannot write " + utf8(path.filename()));
}

// Test hook, unset in normal use: UZASSET_TEST_FAULT=generation_provenance_publish makes the provenance write fail
// after the GLB was staged, generation_staging_write makes every write to the staging file fail,
// generation_pause_after_transfer holds 500 ms after the bytes arrived, generation_pause_before_commit holds 500 ms
// before the folder is published and generation_hold_verification holds at a barrier after the first verified chunk, so generation_client_tests can prove rollback, deadline and publication order.
bool test_fault(const wchar_t* step) {
    wchar_t value[40]{};
    const DWORD n = GetEnvironmentVariableW(L"UZASSET_TEST_FAULT", value, 40);
    return n > 0 && n < 40 && std::wstring(value, n) == step;
}

void test_pause(const wchar_t* step) {
    if (test_fault(step)) Sleep(500);
}

// Test hook: with UZASSET_TEST_FAULT=<step>, signals the named event Local\UzAssetGeneration-<pid>-reached and waits
// (at most 10 s) for Local\UzAssetGeneration-<pid>-release, both created by the test, so it can act at that point.
void test_barrier(const wchar_t* step) {
    if (!test_fault(step)) return;
    const std::wstring prefix = L"Local\\UzAssetGeneration-" + std::to_wstring(GetCurrentProcessId());
    HANDLE reached = OpenEventW(EVENT_MODIFY_STATE, FALSE, (prefix + L"-reached").c_str());
    HANDLE release = OpenEventW(SYNCHRONIZE, FALSE, (prefix + L"-release").c_str());
    if (reached) SetEvent(reached);
    if (release) WaitForSingleObject(release, 10000);
    if (reached) CloseHandle(reached);
    if (release) CloseHandle(release);
}

// Renames a file or a folder without replacing: fails if `to` exists.
void publish_no_overwrite(const fs::path& from, const fs::path& to) {
    if (!MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH))
        throw GenerationError(GetLastError() == ERROR_ALREADY_EXISTS || GetLastError() == ERROR_FILE_EXISTS ? "target_exists" : "io_error",
                              "cannot publish " + utf8(to.filename()));
}

} // namespace

const char* to_string(JobState state) {
    switch (state) {
    case JobState::pending: return "pending";
    case JobState::running: return "running";
    case JobState::succeeded: return "succeeded";
    case JobState::failed: return "failed";
    case JobState::cancelled: return "cancelled";
    }
    return "unknown";
}

bool is_terminal(JobState state) {
    return state == JobState::succeeded || state == JobState::failed || state == JobState::cancelled;
}

void verify_glb(const std::string& bytes) {
    verify_glb_header(bytes.substr(0, 20), bytes.size());
}

InputRecord hash_input(const fs::path& path, std::uintmax_t max_bytes) {
    const std::string bytes = read_bounded(path, max_bytes, "invalid_arguments");
    return {path.filename().string(), uzasset::assembly::sha256_hex(bytes), bytes.size()};
}

Client::Client(Endpoint endpoint, Limits limits) : endpoint_(std::move(endpoint)), limits_(limits) {
    if (endpoint_.port <= 0 || endpoint_.host.empty()) throw GenerationError("invalid_arguments", "endpoint host and port are required");
    if (limits_.download_retries < 0 || limits_.max_response_bytes == 0) throw GenerationError("invalid_arguments", "invalid limits");
}

SubmitReceipt Client::submit(const SubmitRequest& request) {
    const auto& key = request.idempotency_key;
    if (key.empty() || key.size() > 128 ||
        !std::all_of(key.begin(), key.end(), [](char c) { return c > 0x20 && c < 0x7f; }))
        throw GenerationError("invalid_arguments", "idempotency key must be 1-128 printable ASCII characters");
    if (request.inputs.empty()) throw GenerationError("invalid_arguments", "at least one input image is required");
    if (!request.params.is_object()) throw GenerationError("invalid_arguments", "params must be a JSON object");
    SubmitReceipt receipt;
    receipt.idempotency_key = key;
    receipt.params = request.params;
    Json inputs = Json::array();
    for (const auto& path : request.inputs) {
        const std::string bytes = read_bounded(path, limits_.max_input_bytes, "invalid_arguments");
        InputRecord record{path.filename().string(), uzasset::assembly::sha256_hex(bytes), bytes.size()};
        inputs.push_back({{"name", record.name}, {"sha256", record.sha256}, {"size", record.size}, {"data_base64", base64(bytes)}});
        receipt.inputs.push_back(std::move(record));
    }
    Json recorded = Json::array();
    for (const auto& input : receipt.inputs) recorded.push_back({{"name", input.name}, {"sha256", input.sha256}, {"size", input.size}});
    const Json body{{"params", request.params}, {"inputs", std::move(inputs)}};
    const Json reply = json_request(endpoint_, limits_, "POST", endpoint_.base_path + "/jobs", body.dump(), {{"Idempotency-Key", key}},
                                    Clock::now() + limits_.request_timeout, true, {{"idempotency_key", key}, {"inputs", recorded}});
    if (!reply.contains("job_id") || !reply["job_id"].is_string() || reply["job_id"].get<std::string>().empty())
        throw GenerationError("outcome_unknown", "submit reply has no job id", {{"idempotency_key", key}, {"inputs", recorded}, {"reason", "malformed_reply"}});
    // The job may exist once a 2xx reply arrived: every unusable receipt field is outcome_unknown, never a caller error.
    try {
        receipt.job_id = reply["job_id"].get<std::string>();
        job_path(endpoint_, receipt.job_id); // validates the provider's id before any later use
        receipt.state = parse_state(reply.value("status", Json()));
    } catch (const GenerationError& error) {
        throw GenerationError("outcome_unknown", "submit reply is unusable: " + std::string(error.what()),
                              {{"idempotency_key", key}, {"inputs", recorded}, {"reason", "malformed_reply"}});
    }
    return receipt;
}

JobStatus Client::status(const std::string& job_id, std::chrono::milliseconds timeout) {
    const auto deadline = Clock::now() + std::min(timeout, limits_.request_timeout);
    return parse_status(json_request(endpoint_, limits_, "GET", job_path(endpoint_, job_id), {}, {}, deadline, false), job_id);
}

JobStatus Client::wait(const std::string& job_id, std::chrono::milliseconds deadline, std::chrono::milliseconds interval) {
    if (deadline.count() <= 0 || interval.count() <= 0) throw GenerationError("invalid_arguments", "deadline and interval must be positive");
    const auto end = Clock::now() + deadline;
    while (true) {
        const auto left = remaining(end);
        if (left.count() <= 0) break;
        try {
            const JobStatus current = status(job_id, left);
            if (is_terminal(current.state)) return current;
        } catch (const GenerationError& error) {
            if (error.code != "timeout" || remaining(end).count() > 0) throw;
            break;
        }
        const auto pause = std::min(interval, remaining(end));
        if (pause.count() <= 0) break;
        std::this_thread::sleep_for(pause);
    }
    throw GenerationError("poll_timeout", "job " + job_id + " not terminal within the deadline", {{"deadline_ms", deadline.count()}});
}

JobStatus Client::cancel(const std::string& job_id) {
    return parse_status(json_request(endpoint_, limits_, "POST", job_path(endpoint_, job_id) + "/cancel", {}, {},
                                     Clock::now() + limits_.request_timeout, false),
                        job_id);
}

DownloadResult Client::download(const DownloadRequest& request, std::chrono::milliseconds deadline) {
    const JobStatus& status = request.status;
    if (status.state != JobState::succeeded)
        throw GenerationError("job_not_succeeded", "job " + status.job_id + " is " + to_string(status.state));
    if (status.job_id != request.receipt.job_id) throw GenerationError("invalid_arguments", "status and receipt name different jobs");
    if (deadline.count() <= 0) throw GenerationError("invalid_arguments", "deadline must be positive");
    const fs::path name = fs::path(request.file_name);
    if (request.file_name.empty() || name.has_parent_path() || name.filename() != name || name.extension() != ".glb" ||
        request.file_name.front() == '.')
        throw GenerationError("invalid_arguments", "file name must be a plain *.glb name");
    if (status.result.size > limits_.max_download_bytes)
        throw GenerationError("oversize", "declared result exceeds the download limit", {{"declared", status.result.size}, {"limit", limits_.max_download_bytes}});
    const auto end = Clock::now() + deadline;

    const fs::path dir = request.output_dir;
    std::error_code ec;
    if (dir.empty() || !dir.has_filename() || !fs::is_directory(dir.parent_path(), ec))
        throw GenerationError("invalid_arguments", "output folder's parent must exist");
    if (fs::exists(dir, ec)) throw GenerationError("target_exists", "output folder already exists");
    // The pair is staged in an owned hidden sibling folder and published by ONE folder rename without replacement, so
    // the chosen folder never shows a GLB without its provenance. A competing folder created meanwhile is kept.
    static std::atomic<unsigned> serial{0};
    // Built with wide (native) path text: a leaf the ANSI code page cannot represent must not throw.
    const fs::path staging = dir.parent_path() / (L"." + dir.filename().native() + L"." + std::to_wstring(GetCurrentProcessId()) + L"-" +
                                                  std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(++serial) + L".partial");
    if (!fs::create_directory(staging, ec)) throw GenerationError("io_error", "cannot create the staging folder");
    const fs::path partial = staging / ("." + request.file_name + ".partial");
    const fs::path provenance_name = name.stem().string() + ".provenance.json";
    const bool fault_staging = test_fault(L"generation_staging_write");
    const auto cancelled = [&] { return request.cancel && request.cancel->load(); };
    const auto throw_if_cancelled = [&](std::uintmax_t received) {
        if (cancelled()) throw GenerationError("cancelled", "download cancelled by the caller", {{"received", received}});
    };
    // The deadline and the cancel flag hold until the publication commit, not only during the transfer.
    const auto check_bounds = [&](const char* step, std::uintmax_t received) {
        if (remaining(end).count() <= 0)
            throw GenerationError("timeout", std::string("download not complete within the deadline (") + step + ")",
                                  {{"received", received}, {"step", step}});
        throw_if_cancelled(received);
    };

    try {
        std::uintmax_t offset = 0;
        int attempts = 0;
        const std::uintmax_t declared = status.result.size;
        while (offset < declared || attempts == 0) {
            if (attempts > limits_.download_retries) break;
            check_bounds("transfer", offset);
            ++attempts;
            std::ofstream out(partial, std::ios::binary | (offset > 0 ? std::ios::app : std::ios::trunc));
            if (!out) throw GenerationError("io_error", "cannot open the staging file");
            httplib::Client client(endpoint_.host, endpoint_.port);
            apply_timeouts(client, limits_, end);
            httplib::Request get;
            get.method = "GET";
            get.path = status.result.path;
            get.headers = auth_headers(endpoint_);
            get.headers.erase("Accept");
            get.headers.emplace("Accept", "model/gltf-binary");
            if (offset > 0) get.headers.emplace("Range", "bytes=" + std::to_string(offset) + "-");
            int http_status = 0;
            std::string refusal;
            bool too_long = false;
            bool staging_failed = false;
            std::atomic<bool> late{false};
            get.response_handler = [&](const httplib::Response& response) {
                http_status = response.status;
                if (response.status == 200) {
                    if (offset > 0) { // the provider ignored the Range: restart from zero
                        out.close();
                        out.open(partial, std::ios::binary | std::ios::trunc);
                        offset = 0;
                    }
                    if (!out) staging_failed = true;
                    return !staging_failed;
                }
                if (response.status == 206 && offset > 0) {
                    // We only ask for `bytes=N-`: the whole field must be `bytes N-<declared-1>/<declared>`, nothing
                    // after it. With last == declared - 1 the size check below also bounds the body to that range.
                    unsigned long long first = 0, last = 0, total = 0;
                    int consumed = -1;
                    const std::string range = response.get_header_value("Content-Range");
                    if (sscanf_s(range.c_str(), "bytes %llu-%llu/%llu%n", &first, &last, &total, &consumed) != 3 ||
                        consumed != static_cast<int>(range.size()) || first != offset || first > last || last >= total || total != declared ||
                        last != declared - 1) {
                        refusal = "Content-Range '" + range + "' is not bytes " + std::to_string(offset) + "-" + std::to_string(declared - 1) + "/" +
                                  std::to_string(declared);
                        return false;
                    }
                    return true;
                }
                refusal = "HTTP " + std::to_string(response.status);
                return false;
            };
            get.content_receiver = [&](const char* data, size_t length, uint64_t, uint64_t) {
                if (Clock::now() >= end) { late = true; return false; }
                if (cancelled()) return false; // checked per received chunk (see DownloadRequest::cancel)
                if (offset + length > declared) { too_long = true; return false; }
                if (fault_staging) out.setstate(std::ios::badbit);
                if (!out.write(data, static_cast<std::streamsize>(length))) { staging_failed = true; return false; }
                offset += length;
                return true;
            };
            auto result = send_bounded(client, get, end, late);
            out.close();
            // A local write failure is not an interrupted body: a retry cannot help, so it ends the download.
            if (staging_failed || out.fail()) throw GenerationError("io_error", "cannot write the staging file", {{"received", offset}});
            throw_if_cancelled(offset);
            if (too_long) throw GenerationError("size_mismatch", "received bytes exceed the declared size", {{"declared", declared}});
            if (!refusal.empty())
                throw GenerationError(http_status >= 200 && http_status < 300 ? "malformed_reply" : "provider_error", "result download: " + refusal,
                                      {{"http_status", http_status}});
            if (late.load()) throw GenerationError("timeout", "download not complete within the deadline", {{"received", offset}});
            if (result && result->status != 200 && result->status != 206)
                throw GenerationError("provider_error", "result download: HTTP " + std::to_string(result->status), {{"http_status", result->status}});
            // An interrupted or short body resumes from the staged bytes on the next attempt.
            std::error_code size_ec;
            offset = fs::file_size(partial, size_ec);
            if (size_ec) throw GenerationError("io_error", "cannot stat the staging file");
        }
        if (offset != declared)
            throw GenerationError("download_incomplete", "retries ended before the declared size arrived",
                                  {{"received", offset}, {"declared", declared}, {"attempts", attempts}});
        test_pause(L"generation_pause_after_transfer");
        check_bounds("before verification", offset);
        // Verification reads and hashes in bounded chunks, checking the deadline and the cancel flag after each one. A
        // single OS read that is already blocked is not interrupted; the check follows it.
        std::string head;
        std::uintmax_t verified = 0;
        StreamHash hasher;
        {
            std::ifstream in(partial, std::ios::binary);
            if (!in) throw GenerationError("io_error", "cannot read the staging file");
            std::vector<char> chunk(kVerifyChunk);
            int chunks = 0;
            while (in) {
                in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
                const auto n = static_cast<std::size_t>(in.gcount());
                if (n == 0) break;
                if (verified + n > declared) throw GenerationError("size_mismatch", "staged size differs from the declared size");
                if (head.size() < 20) head.append(chunk.data(), std::min<std::size_t>(n, 20 - head.size()));
                hasher.update(chunk.data(), n);
                verified += n;
                if (++chunks == 1) test_barrier(L"generation_hold_verification");
                check_bounds("verification", verified);
            }
            if (in.bad()) throw GenerationError("io_error", "cannot read the staging file");
        }
        if (verified != declared) throw GenerationError("size_mismatch", "staged size differs from the declared size");
        const std::string sha = hasher.hex();
        if (sha != status.result.sha256)
            throw GenerationError("hash_mismatch", "downloaded bytes do not match the declared SHA-256", {{"declared", status.result.sha256}, {"actual", sha}});
        verify_glb_header(head, verified);
        check_bounds("after verification", verified);

        Json inputs = Json::array();
        for (const auto& input : request.receipt.inputs) inputs.push_back({{"name", input.name}, {"sha256", input.sha256}, {"size", input.size}});
        const Json record{{"schema", "uzasset.generation.provenance/1"},
                          {"provider", endpoint_.provider},
                          {"job_id", status.job_id},
                          {"idempotency_key", request.receipt.idempotency_key},
                          {"inputs", inputs},
                          {"params", request.receipt.params},
                          {"result", {{"file", request.file_name}, {"sha256", sha}, {"size", verified}, {"container", "glb/2"}}},
                          {"download", {{"attempts", attempts}, {"resumed", attempts > 1}}},
                          {"timestamps", {{"submitted_utc", request.submitted_utc}, {"completed_utc", request.completed_utc}}}};
        publish_no_overwrite(partial, staging / request.file_name);
        if (test_fault(L"generation_provenance_publish"))
            throw GenerationError("io_error", "cannot write " + provenance_name.string() + " (injected test fault)");
        write_file(staging / provenance_name, record.dump(2) + "\n");
        test_pause(L"generation_pause_before_commit");
        check_bounds("before publication", offset);
        publish_no_overwrite(staging, dir); // the one publication commit
        return {dir / request.file_name, dir / provenance_name, sha, verified, attempts};
    } catch (GenerationError& error) {
        std::error_code rollback;
        fs::remove_all(staging, rollback);
        if (rollback || fs::exists(staging, rollback)) error.details["staging_left"] = utf8(staging); // never the chosen folder
        throw;
    } catch (...) {
        std::error_code ignored;
        fs::remove_all(staging, ignored);
        throw;
    }
}

} // namespace uzasset::generation
