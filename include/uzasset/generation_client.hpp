#pragma once

// Provider-neutral image-to-3D generation job client (phase19 generation lifecycle). It speaks one neutral
// plain-HTTP JSON surface (tested against a loopback mock); a real provider adapter (Meshy, Tripo, Hitem3D...) maps its own
// API onto it. Lifecycle: submit (input images + params, every input hashed, caller idempotency key) -> job id;
// poll with a deadline; cancel; download the GLB result into a caller-chosen NEW folder, staged, resumed with HTTP
// Range, verified (declared size, declared SHA-256, GLB container) and published atomically with provenance.
//
// Neutral wire (all bodies JSON, `Authorization: Bearer <token>`):
//   POST {base}/jobs                 Idempotency-Key header; {params, inputs:[{name, sha256, size, data_base64}]}
//                                    -> {job_id, status}
//   GET  {base}/jobs/{id}            -> {job_id, status, error?, result?:{path, size, sha256}}
//   POST {base}/jobs/{id}/cancel     -> {job_id, status}
//   GET  <result.path>               the GLB bytes; honours `Range: bytes=N-`
// Errors are {error:{code, message}} with a non-2xx status.

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

namespace uzasset::generation {

using Json = nlohmann::json;

// Every failure is typed. Codes:
//   invalid_arguments   bad caller input (no inputs, empty key, unreadable or oversize input, bad deadline)
//   transport           the request never reached the provider (connection refused); safe to retry
//   timeout             a request's deadline passed (poll/cancel/download; submit reports outcome_unknown)
//   outcome_unknown     the submit may have been committed but its reply was lost or unreadable; resubmit
//                       only with the SAME idempotency key (details: idempotency_key, inputs)
//   provider_error      the provider answered with a non-2xx status (details: http_status, provider_code)
//   malformed_reply     a 2xx reply that is not valid JSON or not the documented shape (bad status value...)
//   response_too_large  a JSON reply exceeded Limits::max_response_bytes
//   poll_timeout        the job did not reach a terminal state within the poll deadline
//   job_not_succeeded   download asked for a job whose status is not succeeded
//   oversize            the declared or received result exceeds Limits::max_download_bytes
//   size_mismatch       the received bytes exceed or fall short of the declared size
//   hash_mismatch       the downloaded bytes do not hash to the declared SHA-256
//   not_glb             the bytes are not a GLB container (magic, version 2, length, first JSON chunk)
//   download_incomplete the bounded retries ended before the declared size arrived
//   target_exists       the output folder already exists (results are never overwritten)
//   cancelled           the caller's cancel flag stopped the download
//   io_error            a local staging/publish operation failed
struct GenerationError : std::runtime_error {
    GenerationError(std::string code_, std::string message, Json details_ = Json::object())
        : std::runtime_error(code_ + ": " + message), code(std::move(code_)), details(std::move(details_)) {}
    std::string code;
    Json details;
};

struct Limits {
    std::size_t max_response_bytes = 1u << 20;          // one JSON reply
    std::uintmax_t max_input_bytes = 64ull << 20;        // one input image
    std::uintmax_t max_download_bytes = 512ull << 20;    // one result file
    std::chrono::milliseconds connect_timeout{std::chrono::seconds(5)};
    std::chrono::milliseconds request_timeout{std::chrono::seconds(30)}; // one JSON request, also bounded by deadlines
    int download_retries = 3;                            // resumptions after the first attempt
};

struct Endpoint {
    std::string provider;          // recorded in provenance, e.g. "mock"
    std::string host = "127.0.0.1";
    int port = 0;
    std::string token;
    std::string base_path = "/v1";
};

enum class JobState { pending, running, succeeded, failed, cancelled };
const char* to_string(JobState state);
bool is_terminal(JobState state);

struct InputRecord {
    std::string name;              // file name only; the local path never leaves the machine
    std::string sha256;
    std::uintmax_t size = 0;
};

struct SubmitRequest {
    std::vector<std::filesystem::path> inputs; // local image files, in order
    Json params = Json::object();
    std::string idempotency_key;   // caller-owned; persist it before submitting, reuse it after outcome_unknown
};

struct SubmitReceipt {
    std::string job_id;
    JobState state = JobState::pending;
    std::string idempotency_key;
    std::vector<InputRecord> inputs;
    Json params;
};

struct ResultInfo {
    std::string path;              // same-origin path, starts with '/'
    std::uintmax_t size = 0;
    std::string sha256;
};

struct JobStatus {
    std::string job_id;
    JobState state = JobState::pending;
    std::string error;             // provider message for failed jobs
    ResultInfo result;             // set only when succeeded
};

struct DownloadRequest {
    SubmitReceipt receipt;         // inputs, params and key recorded in provenance
    JobStatus status;              // a succeeded status from poll/wait
    std::filesystem::path output_dir; // must not exist; its parent must
    std::string file_name = "model.glb";
    std::string submitted_utc;     // timestamps are the caller's, recorded verbatim
    std::string completed_utc;
    // Optional caller cancellation, read while downloading: setting it stops the download (code cancelled) with
    // nothing left behind, at the next bytes received. A provider that sends nothing holds it until it sends again or
    // the download deadline passes: on Windows a read waiting in WSAPoll does not wake on a local socket shutdown.
    // It must outlive the call. A download already published is not withdrawn.
    const std::atomic<bool>* cancel = nullptr;
};

struct DownloadResult {
    std::filesystem::path glb;
    std::filesystem::path provenance;
    std::string sha256;
    std::uintmax_t size = 0;
    int attempts = 0;              // HTTP GETs made, resumptions included
};

// Checks the GLB 2.0 container: magic "glTF", version 2, header length == byte count, a first chunk of type
// JSON that fits. Throws GenerationError("not_glb").
void verify_glb(const std::string& bytes);

// Hashes one input file (bounded by max_bytes). Throws invalid_arguments when unreadable or too large.
InputRecord hash_input(const std::filesystem::path& path, std::uintmax_t max_bytes);

class Client {
public:
    Client(Endpoint endpoint, Limits limits = {});

    SubmitReceipt submit(const SubmitRequest& request);
    JobStatus status(const std::string& job_id, std::chrono::milliseconds timeout);
    // Polls until a terminal state; each request gets only the remaining deadline. Expiry => poll_timeout.
    JobStatus wait(const std::string& job_id, std::chrono::milliseconds deadline, std::chrono::milliseconds interval);
    JobStatus cancel(const std::string& job_id);
    // Stages in an owned hidden sibling folder `.<output_dir name>.<pid>-<tick>-<n>.partial`, resumes with Range
    // (bounded retries), verifies, writes `<file_name>` and `<stem>.provenance.json` there, then publishes the pair by
    // ONE rename of that folder to output_dir without replacement (a folder created meanwhile is kept: target_exists).
    // The deadline and request.cancel hold until that rename; verification reads and hashes in 64 KiB chunks and checks
    // both after each one (an OS read already blocked is not interrupted; the check follows it). On a thrown failure the staging folder is removed
    // (details.staging_left names it if removal failed). A process crash before the rename leaves only the staging
    // folder, never output_dir; that orphan is not reclaimed by this client.
    DownloadResult download(const DownloadRequest& request, std::chrono::milliseconds deadline);

    const Limits& limits() const { return limits_; }

private:
    Endpoint endpoint_;
    Limits limits_;
};

} // namespace uzasset::generation
