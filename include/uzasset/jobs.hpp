#pragma once

#include <nlohmann/json.hpp>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace uzasset {

struct ServiceError : std::runtime_error {
    int status;
    std::string code;
    ServiceError(int http_status, std::string error_code, std::string message)
        : std::runtime_error(std::move(message)), status(http_status), code(std::move(error_code)) {}
};

struct JobConfig {
    std::filesystem::path root;
    std::filesystem::path store;
    std::filesystem::path executable;
    std::size_t max_jobs{128};
    std::size_t worker_count{2};
    std::uint64_t memory_limit_bytes{512ull << 20};
};

// Read-only browsing of a job store written by JobService (no writer, no recovery, no eviction). One stored job:
// `receipt` passed the service's own receipt validation; `problem` names why it did not (receipt left null).
// After verify_stored_job on a succeeded job, report_ok/outputs_ok are the service's startup checks (report.json
// hashes to report_sha256; <job>/outputs holds exactly the receipt's outputs with their sizes and hashes) and
// report_text holds the exact report bytes that were hashed, kept only when they matched.
struct StoredJob {
    std::string id;
    nlohmann::json receipt;
    std::string problem;
    bool verified{};          // the checks ran to completion
    std::string limit;        // nonempty: not verified because the job exceeds the verification limits
    bool report_ok{};
    bool outputs_ok{};
    std::string report_text;
};
constexpr std::size_t kMaxBrowsedJobs = 4096;      // a larger store is refused, never listed partially
constexpr std::size_t kMaxVerifiedOutputs = 1024;  // more outputs: "not verified: limit"
// Receipts only, no hashing; sorted by created_at_ms, then id.
std::vector<StoredJob> browse_job_store(const std::filesystem::path& store);
// Rereads one receipt and verifies its report and outputs when report plus listed output bytes stay within
// max_bytes. Throws std::runtime_error("Verification cancelled") once *cancel becomes true.
StoredJob verify_stored_job(const std::filesystem::path& store, const std::string& id, std::uint64_t max_bytes,
                            const std::atomic<bool>* cancel);

class JobService {
public:
    explicit JobService(JobConfig config);
    ~JobService();
    JobService(const JobService&) = delete;
    JobService& operator=(const JobService&) = delete;

    nlohmann::json submit(const nlohmann::json& request);
    nlohmann::json list();
    nlohmann::json get(const std::string& id);
    nlohmann::json cancel(const std::string& id);
    nlohmann::json report(const std::string& id);
    nlohmann::json contracts() const;  // request/receipt/report compatibility, publication and retention contract
    void shutdown();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace uzasset
