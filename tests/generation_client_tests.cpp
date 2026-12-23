// phase19 generation lifecycle: the provider-neutral generation client against tests/generation_mock_server.
// Usage: generation_client_tests <path to generation_mock_server.exe>

#include "uzasset/generation_client.hpp"
#include "uzasset/assembly.hpp" // sha256_file

#include <httplib.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace uzasset::generation;
using namespace std::chrono_literals;

namespace {

int failures = 0;
int checks = 0;
fs::path mock_exe;
fs::path root;

void check(bool condition, const std::string& what) {
    ++checks;
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << what << "\n";
    }
}

template <typename F>
std::string error_code(F&& action, Json* details = nullptr) {
    try {
        action();
    } catch (const GenerationError& error) {
        if (details) *details = error.details;
        return error.code;
    }
    return "";
}

fs::path fresh_dir(const std::string& name) {
    const fs::path dir = root / name;
    fs::create_directories(dir);
    return dir;
}

std::vector<std::string> listing(const fs::path& dir) {
    std::vector<std::string> names;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) names.push_back(entry.path().filename().string());
    std::sort(names.begin(), names.end());
    return names;
}

void write_bytes(const fs::path& path, const std::string& bytes) { std::ofstream(path, std::ios::binary) << bytes; }

// A mock child in a kill-on-close job object; `dir/mock` holds its port file, `dir/work` is the output parent.
struct Mock {
    HANDLE job = nullptr;
    HANDLE process = nullptr;
    int port = 0;
    fs::path work;
    std::vector<fs::path> inputs;
    Mock(const std::string& name, const std::string& mode) {
        const fs::path dir = fresh_dir(name);
        fs::create_directories(dir / "mock");
        fs::create_directories(dir / "inputs");
        work = dir / "work";
        fs::create_directories(work);
        inputs = {dir / "inputs" / "front.png", dir / "inputs" / "side.png"};
        write_bytes(inputs[0], std::string("front view bytes \x01\x02\x03", 21));
        write_bytes(inputs[1], "side view bytes, a different length");
        const fs::path port_file = dir / "mock" / "port.txt";
        std::wstring command = L"\"" + mock_exe.wstring() + L"\" --token secret --mode " + std::wstring(mode.begin(), mode.end()) +
                               L" --port-file \"" + port_file.wstring() + L"\"";
        job = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION info{};
        if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info))
            return;
        AssignProcessToJobObject(job, info.hProcess);
        ResumeThread(info.hThread);
        CloseHandle(info.hThread);
        process = info.hProcess;
        for (int i = 0; i < 200 && port == 0; ++i) {
            std::ifstream in(port_file);
            if (!(in >> port)) port = 0;
            if (port == 0) std::this_thread::sleep_for(25ms);
        }
    }
    ~Mock() {
        if (job) CloseHandle(job);
        if (process) CloseHandle(process);
    }
    Endpoint endpoint() const { return {"mock", "127.0.0.1", port, "secret", "/v1"}; }
    Json stats() const {
        httplib::Client client("127.0.0.1", port);
        auto result = client.Get("/mock/stats");
        return result && result->status == 200 ? Json::parse(result->body) : Json();
    }
    SubmitRequest request(const std::string& key, Json params = {{"target_polycount", 300000}, {"texture", false}}) const {
        return {inputs, std::move(params), key};
    }
};

DownloadRequest download_request(const SubmitReceipt& receipt, const JobStatus& status, const fs::path& out) {
    DownloadRequest request;
    request.receipt = receipt;
    request.status = status;
    request.output_dir = out;
    request.submitted_utc = "2026-10-20T19:50:00Z";
    request.completed_utc = "2026-10-20T19:51:00Z";
    return request;
}

// Nothing published, no staging file, nothing created beside the chosen folder.
void check_nothing_left(const Mock& mock, const std::string& what) {
    check(listing(mock.work).empty(), what + ": nothing left in the output parent (no folder, no staging file)");
}

// normal: full lifecycle, provenance, single-folder output, idempotent resubmit, conflict, never overwrite.
void test_normal_lifecycle() {
    Mock mock("normal", "normal");
    check(mock.port > 0, "mock started");
    Client client(mock.endpoint());
    const SubmitReceipt receipt = client.submit(mock.request("key-normal"));
    check(receipt.job_id == "job-1" && receipt.state == JobState::pending, "submit returns the job id, pending");
    check(receipt.inputs.size() == 2 && receipt.inputs[0].sha256 == uzasset::assembly::sha256_file(mock.inputs[0]) &&
              receipt.inputs[1].sha256 == uzasset::assembly::sha256_file(mock.inputs[1]) && receipt.inputs[0].size == 21,
          "the receipt records the SHA-256 and size of every input");
    const JobStatus status = client.wait(receipt.job_id, 10s, 20ms);
    check(status.state == JobState::succeeded && status.result.size > 0 && status.result.path == "/v1/results/job-1.glb", "wait reaches succeeded");

    const fs::path out = mock.work / "generated";
    const DownloadResult result = client.download(download_request(receipt, status, out), 10s);
    check(result.attempts == 1 && result.sha256 == status.result.sha256 && result.size == status.result.size, "download verified in one attempt");
    check(uzasset::assembly::sha256_file(result.glb) == status.result.sha256, "published bytes hash to the declared SHA-256");
    check(listing(out) == std::vector<std::string>{"model.glb", "model.provenance.json"}, "only the GLB and its provenance are in the folder");
    check(listing(mock.work) == std::vector<std::string>{"generated"}, "nothing written outside the chosen folder");
    std::ifstream in(result.provenance);
    const Json provenance = Json::parse(in);
    check(provenance["provider"] == "mock" && provenance["job_id"] == "job-1" && provenance["idempotency_key"] == "key-normal",
          "provenance names provider, job and key");
    check(provenance["inputs"].size() == 2 && provenance["inputs"][1]["sha256"] == receipt.inputs[1].sha256 &&
              provenance["inputs"][0]["name"] == "front.png",
          "provenance records the input hashes");
    check(provenance["params"]["target_polycount"] == 300000, "provenance records the params");
    check(provenance["result"]["sha256"] == result.sha256 && provenance["result"]["size"] == result.size, "provenance records the result hash");
    check(provenance["timestamps"]["submitted_utc"] == "2026-10-20T19:50:00Z" && provenance["timestamps"]["completed_utc"] == "2026-10-20T19:51:00Z",
          "provenance keeps the caller's timestamps");

    const SubmitReceipt again = client.submit(mock.request("key-normal"));
    check(again.job_id == "job-1", "a resubmit with the same key returns the same job");
    check(mock.stats()["jobs_created"] == 1, "the resubmit created no second job");
    Json details;
    check(error_code([&] { client.submit(mock.request("key-normal", {{"target_polycount", 1}})); }, &details) == "provider_error" &&
              details["provider_code"] == "idempotency_conflict" && details["http_status"] == 409,
          "the same key with different params is a typed conflict");

    const std::string before = uzasset::assembly::sha256_file(result.glb);
    check(error_code([&] { client.download(download_request(receipt, status, out), 10s); }) == "target_exists", "an existing folder is never reused");
    check(uzasset::assembly::sha256_file(result.glb) == before && listing(out).size() == 2, "the published result is not overwritten");
}

// slow: a stalled status reply is bounded by the poll deadline and the request timeout.
void test_slow() {
    Mock mock("slow", "slow");
    Client client(mock.endpoint());
    const SubmitReceipt receipt = client.submit(mock.request("key-slow"));
    const auto start = std::chrono::steady_clock::now();
    check(error_code([&] { client.wait(receipt.job_id, 400ms, 20ms); }) == "poll_timeout", "a stalled reply ends in poll_timeout");
    check(std::chrono::steady_clock::now() - start < 900ms, "the poll deadline holds during a stalled reply");
    Limits limits;
    limits.request_timeout = 300ms;
    Client strict(mock.endpoint(), limits);
    check(error_code([&] { strict.status(receipt.job_id, 5s); }) == "timeout", "one status request is bounded by the request timeout");
    check(error_code([&] { client.wait(receipt.job_id, 0ms, 20ms); }) == "invalid_arguments", "a non-positive deadline is refused");
}

// interrupt: the first body closes mid-way; the download resumes with Range and verifies.
void test_interrupted_download() {
    Mock mock("interrupt", "interrupt");
    Client client(mock.endpoint());
    const SubmitReceipt receipt = client.submit(mock.request("key-interrupt"));
    const JobStatus status = client.wait(receipt.job_id, 10s, 20ms);
    const DownloadResult result = client.download(download_request(receipt, status, mock.work / "resumed"), 10s);
    check(result.attempts == 2, "the interrupted download took exactly one resumption");
    const Json stats = mock.stats();
    check(stats["result_requests"] == 2 && stats["range_requests"] == 1, "the resumption used one Range request");
    check(uzasset::assembly::sha256_file(result.glb) == status.result.sha256, "resumed bytes hash to the declared SHA-256");
    check(listing(mock.work / "resumed") == std::vector<std::string>{"model.glb", "model.provenance.json"}, "no staging file after the resume");

    Mock once("interrupt-no-retry", "interrupt");
    Limits limits;
    limits.download_retries = 0;
    Client no_retry(once.endpoint(), limits);
    const SubmitReceipt r2 = no_retry.submit(once.request("key-interrupt-2"));
    const JobStatus s2 = no_retry.wait(r2.job_id, 10s, 20ms);
    check(error_code([&] { no_retry.download(download_request(r2, s2, once.work / "out"), 10s); }) == "download_incomplete",
          "an interruption without retries left is download_incomplete");
    check_nothing_left(once, "download_incomplete");

    // The provider ignores the Range on the resumption and sends the whole file with 200: the staging restarts at 0.
    Mock full("interrupt-200", "interrupt-200");
    Client full_client(full.endpoint());
    const SubmitReceipt r3 = full_client.submit(full.request("key-interrupt-200"));
    const JobStatus s3 = full_client.wait(r3.job_id, 10s, 20ms);
    const DownloadResult restarted = full_client.download(download_request(r3, s3, full.work / "restarted"), 10s);
    check(restarted.attempts == 2 && full.stats()["range_requests"] == 1, "the resumption asked for a Range and got a full 200");
    check(uzasset::assembly::sha256_file(restarted.glb) == s3.result.sha256, "a full 200 after a partial body restarts and verifies");
    check(listing(full.work / "restarted") == std::vector<std::string>{"model.glb", "model.provenance.json"}, "no stale staging after the restart");

    // A 206 whose Content-Range does not continue at the received offset is refused and nothing is published.
    Mock bad("interrupt-bad-range", "interrupt-bad-range");
    Client bad_client(bad.endpoint());
    const SubmitReceipt r4 = bad_client.submit(bad.request("key-bad-range"));
    const JobStatus s4 = bad_client.wait(r4.job_id, 10s, 20ms);
    check(error_code([&] { bad_client.download(download_request(r4, s4, bad.work / "out"), 10s); }) == "malformed_reply",
          "a 206 that restarts at 0 instead of the received offset is malformed_reply");
    check_nothing_left(bad, "malformed_reply");
}

void expect_download_failure(const std::string& mode, const std::string& expected, Limits limits = {});

// After a valid interrupted prefix, a 206 with the right remaining bytes but a malformed Content-Range is refused.
void test_malformed_content_range() {
    for (const char* mode : {"interrupt-cr-backwards", "interrupt-cr-beyond", "interrupt-cr-junk"}) {
        Mock mock(mode, mode);
        Client client(mock.endpoint());
        const SubmitReceipt receipt = client.submit(mock.request(std::string("key-") + mode));
        const JobStatus status = client.wait(receipt.job_id, 10s, 20ms);
        check(error_code([&] { client.download(download_request(receipt, status, mock.work / "out"), 10s); }) == "malformed_reply" &&
                  mock.stats()["range_requests"] == 1,
              std::string(mode) + ": the resumption's Content-Range is malformed_reply");
        check_nothing_left(mock, mode);
    }
    expect_download_failure("interrupt-cr-overlong", "size_mismatch");
}

void expect_download_failure(const std::string& mode, const std::string& expected, Limits limits) {
    Mock mock(mode, mode);
    Client client(mock.endpoint(), limits);
    const SubmitReceipt receipt = client.submit(mock.request("key-" + mode));
    const JobStatus status = client.wait(receipt.job_id, 10s, 20ms);
    check(status.state == JobState::succeeded, mode + ": job succeeded");
    check(error_code([&] { client.download(download_request(receipt, status, mock.work / "out"), 10s); }) == expected, mode + ": download is " + expected);
    check_nothing_left(mock, mode);
}

// hash-mismatch, truncated (declared size and hash fit the cut bytes; the GLB length does not), oversize-result.
void test_verification_failures() {
    expect_download_failure("hash-mismatch", "hash_mismatch");
    expect_download_failure("truncated", "not_glb");
    Limits limits;
    limits.max_download_bytes = 1u << 20;
    expect_download_failure("oversize-result", "oversize", limits);
}

// Forced local failures through the test hook UZASSET_TEST_FAULT (src/generation_client.cpp): a provenance write that
// fails after the GLB was staged (the GLB is never published on its own) removes the staging folder, and a staging write
// failure ends the download at once without a retry. Both are io_error and leave nothing behind.
void test_local_failures() {
    Mock mock("local-failures", "normal");
    Client client(mock.endpoint());
    const SubmitReceipt receipt = client.submit(mock.request("key-local"));
    const JobStatus status = client.wait(receipt.job_id, 10s, 20ms);
    const fs::path out = mock.work / "out";
    const auto with_fault = [&](const wchar_t* fault, const std::string& what) {
        SetEnvironmentVariableW(L"UZASSET_TEST_FAULT", fault);
        const std::string code = error_code([&] { client.download(download_request(receipt, status, out), 10s); });
        SetEnvironmentVariableW(L"UZASSET_TEST_FAULT", nullptr);
        check(code == "io_error", what + ": download is io_error (got '" + code + "')");
        check(!fs::exists(out / "model.glb") && !fs::exists(out), what + ": neither the GLB nor the target folder exists");
        check_nothing_left(mock, what);
    };
    with_fault(L"generation_provenance_publish", "provenance publish failure");
    const int requests = mock.stats()["result_requests"].get<int>();
    with_fault(L"generation_staging_write", "staging write failure");
    check(mock.stats()["result_requests"] == requests + 1, "a staging write failure is not retried as an interrupted body");
    const DownloadResult result = client.download(download_request(receipt, status, out), 10s);
    check(result.attempts == 1 && listing(out) == std::vector<std::string>{"model.glb", "model.provenance.json"},
          "without the fault the same download publishes");
}

// slow-result: the caller's cancel flag stops a download stalled mid-body at the provider's next bytes (one 500 ms gap;
// a stalled read does not wake on a local shutdown, see DownloadRequest::cancel) and leaves nothing behind.
void test_cancelled_download() {
    Mock mock("slow-result", "slow-result");
    Client client(mock.endpoint());
    const SubmitReceipt receipt = client.submit(mock.request("key-slow-result"));
    const JobStatus status = client.wait(receipt.job_id, 10s, 20ms);
    std::atomic<bool> cancel{true};
    DownloadRequest request = download_request(receipt, status, mock.work / "out");
    request.cancel = &cancel;
    check(error_code([&] { client.download(request, 30s); }) == "cancelled" && mock.stats()["result_requests"] == 0,
          "a download cancelled before it starts requests nothing");
    check_nothing_left(mock, "cancelled before the start");

    cancel = false;
    const auto staged_bytes = [&] { // the staging file lives in the hidden sibling staging folder
        std::error_code ec;
        for (const auto& entry : fs::recursive_directory_iterator(mock.work, ec))
            if (entry.path().filename() == ".model.glb.partial") return fs::file_size(entry.path(), ec);
        return std::uintmax_t{0};
    };
    std::string code;
    Json details;
    std::chrono::steady_clock::time_point returned;
    std::thread worker([&] {
        code = error_code([&] { client.download(request, 30s); }, &details);
        returned = std::chrono::steady_clock::now();
    });
    bool staged = false;
    for (int i = 0; i < 500 && !staged; ++i) {
        staged = staged_bytes() > 0;
        if (!staged) std::this_thread::sleep_for(10ms);
    }
    std::this_thread::sleep_for(100ms); // inside the provider's 500 ms gap: the flag is seen when the next bytes arrive
    const auto cancelled_at = std::chrono::steady_clock::now();
    cancel = true;
    worker.join();
    check(staged, "the slow download staged its first bytes");
    check(code == "cancelled" && details["received"].get<std::uint64_t>() > 0, "a cancel during the download is cancelled (got '" + code + "')");
    const auto latency = std::chrono::duration_cast<std::chrono::milliseconds>(returned - cancelled_at);
    check(latency < 700ms, "the cancel stops a stalled download within one provider gap (500 ms) + 200 ms (took " + std::to_string(latency.count()) + " ms)");
    check_nothing_left(mock, "cancelled mid-download");
}

fs::path staging_folder(const fs::path& parent) {
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(parent, ec))
        if (entry.is_directory(ec) && entry.path().extension() == ".partial") return entry.path();
    return {};
}

// Waits (at most 2 s) until the staging folder holds the verified pair, during generation_pause_before_commit.
bool wait_pair_staged(const fs::path& work) {
    for (int i = 0; i < 400; ++i) {
        const fs::path staging = staging_folder(work);
        if (!staging.empty() && listing(staging) == std::vector<std::string>{"model.glb", "model.provenance.json"}) return true;
        std::this_thread::sleep_for(5ms);
    }
    return false;
}

// Publication boundary: the pair reaches the chosen folder only by one folder rename. Held just before it (the state a
// crash leaves), the chosen folder does not exist; a folder a competing caller creates then is kept byte-identical and
// the download is target_exists. Held after the transfer until the deadline passed, it is timeout with nothing left.
void test_publication_boundary() {
    Mock mock("publication", "normal");
    Client client(mock.endpoint());
    const SubmitReceipt receipt = client.submit(mock.request("key-publication"));
    const JobStatus status = client.wait(receipt.job_id, 10s, 20ms);
    const fs::path out = mock.work / "out";
    SetEnvironmentVariableW(L"UZASSET_TEST_FAULT", L"generation_pause_before_commit");
    std::string code;
    std::thread worker([&] { code = error_code([&] { client.download(download_request(receipt, status, out), 10s); }); });
    const bool pair_staged = wait_pair_staged(mock.work);
    const bool absent_before_commit = !fs::exists(out);
    fs::create_directories(out);
    write_bytes(out / "competitor.txt", "competing caller bytes");
    worker.join();
    SetEnvironmentVariableW(L"UZASSET_TEST_FAULT", nullptr);
    check(pair_staged, "the verified pair is staged in a hidden sibling folder before publication");
    check(absent_before_commit, "before the one commit the chosen folder does not exist (no lone GLB to crash into)");
    check(code == "target_exists", "a folder created by a competing caller before the commit is target_exists (got '" + code + "')");
    std::ifstream in(out / "competitor.txt", std::ios::binary);
    const std::string competitor((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    check(listing(out) == std::vector<std::string>{"competitor.txt"} && competitor == "competing caller bytes",
          "the competing folder is kept byte-identical");
    check(listing(mock.work) == std::vector<std::string>{"out"}, "the staging folder is removed after the refused commit");

    SetEnvironmentVariableW(L"UZASSET_TEST_FAULT", L"generation_pause_after_transfer");
    Json details;
    code = error_code([&] { client.download(download_request(receipt, status, mock.work / "late"), 250ms); }, &details);
    SetEnvironmentVariableW(L"UZASSET_TEST_FAULT", nullptr);
    check(code == "timeout" && details.value("step", "") == "before verification",
          "a deadline that passes after the bytes arrived is timeout before verification (got '" + code + "' " + details.dump() + ")");
    check(listing(mock.work) == std::vector<std::string>{"out"}, "a deadline passed after the transfer publishes nothing");

    // A cancel while the verified pair waits for the commit publishes nothing.
    SetEnvironmentVariableW(L"UZASSET_TEST_FAULT", L"generation_pause_before_commit");
    std::atomic<bool> cancel{false};
    DownloadRequest cancelled_request = download_request(receipt, status, mock.work / "cancelled");
    cancelled_request.cancel = &cancel;
    std::thread canceller([&] { code = error_code([&] { client.download(cancelled_request, 10s); }); });
    const bool staged_for_cancel = wait_pair_staged(mock.work);
    cancel = true;
    canceller.join();
    SetEnvironmentVariableW(L"UZASSET_TEST_FAULT", nullptr);
    check(staged_for_cancel && code == "cancelled", "a cancel before the commit is cancelled (got '" + code + "')");
    check(listing(mock.work) == std::vector<std::string>{"out"}, "a cancel before the commit publishes nothing and removes the staging");
}

// Verification reads and hashes in chunks: held at a barrier after its first chunk (test hook
// generation_hold_verification), an expired deadline or a cancel ends it there with nothing left.
void test_verification_hold() {
    Mock mock("verify-hold", "normal");
    Client client(mock.endpoint());
    const SubmitReceipt receipt = client.submit(mock.request("key-verify-hold"));
    const JobStatus status = client.wait(receipt.job_id, 10s, 20ms);
    const std::wstring prefix = L"Local\\UzAssetGeneration-" + std::to_wstring(GetCurrentProcessId());
    HANDLE reached = CreateEventW(nullptr, FALSE, FALSE, (prefix + L"-reached").c_str());
    HANDLE release = CreateEventW(nullptr, TRUE, FALSE, (prefix + L"-release").c_str());
    SetEnvironmentVariableW(L"UZASSET_TEST_FAULT", L"generation_hold_verification");
    for (const bool use_cancel : {false, true}) {
        ResetEvent(release);
        std::atomic<bool> cancel{false};
        DownloadRequest request = download_request(receipt, status, mock.work / "out");
        request.cancel = &cancel;
        std::string code;
        Json details;
        std::thread worker([&] { code = error_code([&] { client.download(request, use_cancel ? 30000ms : 1500ms); }, &details); });
        const bool held = WaitForSingleObject(reached, 10000) == WAIT_OBJECT_0;
        // The client's deadline started before it reached the barrier, so it has passed 1600 ms after the barrier
        // was observed, however late the worker thread was scheduled.
        const auto reached_at = std::chrono::steady_clock::now();
        if (use_cancel) cancel = true;
        else std::this_thread::sleep_until(reached_at + 1600ms); // the deadline passes while verification is held
        SetEvent(release);
        worker.join();
        const std::string what = use_cancel ? "cancel" : "deadline";
        check(held, what + ": verification reached the barrier after its first chunk");
        check(code == (use_cancel ? "cancelled" : "timeout") && details.value("received", std::uint64_t{0}) == 64u << 10 &&
                  (use_cancel || details.value("step", "") == "verification"),
              what + " during verification stops after the first chunk (got '" + code + "' " + details.dump() + ")");
        check_nothing_left(mock, what + " during verification");
    }
    SetEnvironmentVariableW(L"UZASSET_TEST_FAULT", nullptr);
    CloseHandle(reached);
    CloseHandle(release);
}

// An output folder whose leaf the ANSI code page cannot represent (CJK, emoji) publishes both files at that exact path.
void test_unicode_output_folder() {
    Mock mock("unicode", "normal");
    Client client(mock.endpoint());
    const SubmitReceipt receipt = client.submit(mock.request("key-unicode"));
    const JobStatus status = client.wait(receipt.job_id, 10s, 20ms);
    const fs::path out = mock.work / fs::path(L"out-\u4E2D-\U0001F600");
    std::string code;
    DownloadResult result;
    code = error_code([&] { result = client.download(download_request(receipt, status, out), 10s); });
    std::vector<fs::path> entries;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(mock.work, ec)) entries.push_back(entry.path());
    check(code.empty() && result.glb == out / "model.glb" && result.provenance == out / "model.provenance.json" && fs::exists(out / "model.glb") &&
              fs::exists(out / "model.provenance.json") && entries == std::vector<fs::path>{out},
          "a non-ASCII output folder publishes both files at the exact requested path (got '" + code + "')");
}

// A 2xx submit receipt with an invalid job id, no status or an unknown status: the job may exist, so it is
// outcome_unknown with the key and input hashes, and the same key recovers exactly one job.
void test_unusable_submit_receipts() {
    for (const std::string mode : {"submit-bad-id", "submit-no-status", "submit-bad-status"}) {
        Mock mock(mode, mode);
        Client client(mock.endpoint());
        Json details;
        check(error_code([&] { client.submit(mock.request("key-" + mode)); }, &details) == "outcome_unknown" &&
                  details["idempotency_key"] == "key-" + mode && details["inputs"].size() == 2 &&
                  details["inputs"][0]["sha256"] == uzasset::assembly::sha256_file(mock.inputs[0]),
              mode + ": an unusable 2xx receipt is outcome_unknown with the key and input hashes");
        const SubmitReceipt again = client.submit(mock.request("key-" + mode));
        check(again.job_id == "job-1" && mock.stats()["jobs_created"] == 1, mode + ": the same key recovers the one committed job");
    }
}

// fail and cancel: terminal states without a result; download refuses before creating anything.
void test_failed_and_cancelled() {
    Mock failed("fail", "fail");
    Client client(failed.endpoint());
    const SubmitReceipt receipt = client.submit(failed.request("key-fail"));
    const JobStatus status = client.wait(receipt.job_id, 10s, 20ms);
    check(status.state == JobState::failed && status.error == "mock generation failed", "a failed job reports its provider message");
    check(error_code([&] { client.download(download_request(receipt, status, failed.work / "out"), 10s); }) == "job_not_succeeded",
          "a failed job cannot be downloaded");
    check_nothing_left(failed, "failed job");

    Mock cancel("cancel", "cancel");
    Client canceller(cancel.endpoint());
    const SubmitReceipt r2 = canceller.submit(cancel.request("key-cancel"));
    check(canceller.status(r2.job_id, 5s).state == JobState::running, "the job runs before the cancel");
    check(canceller.cancel(r2.job_id).state == JobState::cancelled, "cancel returns cancelled");
    const JobStatus s2 = canceller.wait(r2.job_id, 10s, 20ms);
    check(s2.state == JobState::cancelled, "wait sees the cancelled terminal state");
    check(error_code([&] { canceller.download(download_request(r2, s2, cancel.work / "out"), 10s); }) == "job_not_succeeded",
          "a cancelled job cannot be downloaded");
    check_nothing_left(cancel, "cancelled job");
}

// drop-submit: the job is committed but the reply is lost => outcome_unknown; the same key recovers the same job.
void test_dropped_submit_reply() {
    Mock mock("drop-submit", "drop-submit");
    Client client(mock.endpoint());
    Json details;
    check(error_code([&] { client.submit(mock.request("key-drop")); }, &details) == "outcome_unknown", "a lost submit reply is outcome_unknown");
    check(details["idempotency_key"] == "key-drop" && details["inputs"].size() == 2, "outcome_unknown carries the key and the input hashes");
    check(mock.stats()["jobs_created"] == 1, "the provider committed the job");
    const SubmitReceipt again = client.submit(mock.request("key-drop"));
    check(again.job_id == "job-1", "the resubmit with the same key returns the committed job");
    const Json stats = mock.stats();
    check(stats["jobs_created"] == 1 && stats["submits"] == 2, "no second job was created");
}

// oversize-status and bad-status: bounded, typed reply errors.
void test_reply_errors() {
    Mock oversize("oversize-status", "oversize-status");
    Client client(oversize.endpoint());
    const SubmitReceipt receipt = client.submit(oversize.request("key-oversize"));
    check(error_code([&] { client.status(receipt.job_id, 5s); }) == "response_too_large", "a 2 MiB status reply exceeds the 1 MiB cap");

    Mock bad("bad-status", "bad-status");
    Client bad_client(bad.endpoint());
    const SubmitReceipt r2 = bad_client.submit(bad.request("key-bad"));
    check(error_code([&] { bad_client.status(r2.job_id, 5s); }) == "malformed_reply", "an undocumented status value is malformed_reply");
    Json details;
    check(error_code([&] { bad_client.status("job-404", 5s); }, &details) == "provider_error" && details["http_status"] == 404,
          "an HTTP error is a typed provider_error");

    Endpoint wrong_token = bad.endpoint();
    wrong_token.token = "wrong";
    Client unauthorized(wrong_token);
    check(error_code([&] { unauthorized.submit(bad.request("key-401")); }, &details) == "provider_error" && details["http_status"] == 401,
          "a refused submit is a provider_error, not outcome_unknown");
}

// transport and arguments: an unreachable provider never reports outcome_unknown; caller input is validated.
void test_transport_and_arguments() {
    Mock mock("arguments", "normal");
    // A loopback port bound and closed again without listening: nothing accepts there.
    int closed_port = 0;
    {
        SOCKET probe = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        int length = sizeof(address);
        if (probe != INVALID_SOCKET && bind(probe, reinterpret_cast<sockaddr*>(&address), length) == 0 &&
            getsockname(probe, reinterpret_cast<sockaddr*>(&address), &length) == 0)
            closed_port = ntohs(address.sin_port);
        if (probe != INVALID_SOCKET) closesocket(probe);
    }
    check(closed_port > 0, "a closed loopback port was found");
    Limits limits;
    limits.connect_timeout = 2s;
    Client unreachable({"mock", "127.0.0.1", closed_port, "secret", "/v1"}, limits);
    check(error_code([&] { unreachable.submit(mock.request("key-unreachable")); }) == "transport", "an unreachable provider is transport (not sent)");

    Client client(mock.endpoint());
    check(error_code([&] { client.submit(mock.request("")); }) == "invalid_arguments", "an empty idempotency key is refused");
    check(error_code([&] { client.submit({{}, Json::object(), "key"}); }) == "invalid_arguments", "a submit without inputs is refused");
    check(error_code([&] { client.submit({{mock.work / "missing.png"}, Json::object(), "key"}); }) == "invalid_arguments", "a missing input is refused");
    Limits small;
    small.max_input_bytes = 8;
    Client capped(mock.endpoint(), small);
    check(error_code([&] { capped.submit(mock.request("key-big")); }) == "invalid_arguments", "an input over the byte cap is refused");
    check(error_code([&] { client.status("../etc", 5s); }) == "invalid_arguments", "a job id outside [A-Za-z0-9_-] is refused");
    check(mock.stats()["submits"] == 0, "refused calls never reached the provider");
}

void test_verify_glb() {
    const auto u32 = [](std::uint32_t v) {
        return std::string{static_cast<char>(v & 0xff), static_cast<char>((v >> 8) & 0xff), static_cast<char>((v >> 16) & 0xff),
                           static_cast<char>((v >> 24) & 0xff)};
    };
    const std::string json = R"({"asset":{"version":"2.0"}} )"; // 28 bytes: 4-aligned
    const auto make = [&](std::uint32_t magic, std::uint32_t version, int length_delta, std::uint32_t type) {
        return u32(magic) + u32(version) + u32(static_cast<std::uint32_t>(20 + json.size() + length_delta)) +
               u32(static_cast<std::uint32_t>(json.size())) + u32(type) + json;
    };
    check(error_code([&] { verify_glb(make(0x46546C67u, 2, 0, 0x4E4F534Au)); }).empty(), "a minimal GLB passes");
    check(error_code([&] { verify_glb(make(0x46546C66u, 2, 0, 0x4E4F534Au)); }) == "not_glb", "bad magic fails");
    check(error_code([&] { verify_glb(make(0x46546C67u, 1, 0, 0x4E4F534Au)); }) == "not_glb", "version 1 fails");
    check(error_code([&] { verify_glb(make(0x46546C67u, 2, 4, 0x4E4F534Au)); }) == "not_glb", "a header length beyond the bytes fails");
    check(error_code([&] { verify_glb(make(0x46546C67u, 2, 0, 0x004E4942u)); }) == "not_glb", "a first chunk that is not JSON fails");
    check(error_code([&] { verify_glb("glTF"); }) == "not_glb", "a short file fails");
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: generation_client_tests <generation_mock_server.exe>\n";
        return 2;
    }
    mock_exe = fs::absolute(argv[1]);
    root = fs::temp_directory_path() / ("generation-client-tests-" + std::to_string(GetCurrentProcessId()));
    fs::remove_all(root);
    fs::create_directories(root);
    const std::vector<std::pair<const char*, std::function<void()>>> tests{
        {"normal_lifecycle", test_normal_lifecycle},
        {"slow", test_slow},
        {"interrupted_download", test_interrupted_download},
        {"verification_failures", test_verification_failures},
        {"malformed_content_range", test_malformed_content_range},
        {"local_failures", test_local_failures},
        {"publication_boundary", test_publication_boundary},
        {"unusable_submit_receipts", test_unusable_submit_receipts},
        {"verification_hold", test_verification_hold},
        {"unicode_output_folder", test_unicode_output_folder},
        {"cancelled_download", test_cancelled_download},
        {"failed_and_cancelled", test_failed_and_cancelled},
        {"dropped_submit_reply", test_dropped_submit_reply},
        {"reply_errors", test_reply_errors},
        {"transport_and_arguments", test_transport_and_arguments},
        {"verify_glb", test_verify_glb},
    };
    for (const auto& [name, test] : tests) {
        try {
            test();
        } catch (const std::exception& error) {
            ++failures;
            std::cerr << "FAIL: " << name << " threw " << error.what() << "\n";
        }
    }
    std::error_code ignored;
    fs::remove_all(root, ignored);
    std::cout << checks << " checks, " << failures << " failures\n";
    return failures == 0 ? 0 : 1;
}
