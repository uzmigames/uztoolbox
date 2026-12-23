// Loopback mock of the provider-neutral generation surface (include/uzasset/generation_client.hpp) for the
// phase19 generation client tests. No real provider, no network beyond 127.0.0.1.
//
// Options: --port-file F --token T --mode M
// Modes:   normal          pending -> running (1st poll) -> succeeded (2nd poll)
//          slow            every status reply is delayed 1 s
//          interrupt       the first result GET closes mid-body; later GETs honour Range
//          interrupt-200   as interrupt, but later GETs ignore the Range and send the whole file with 200
//          interrupt-bad-range  as interrupt, but later GETs answer 206 for bytes 0- whatever offset was asked
//          hash-mismatch   the declared SHA-256 is not the served bytes' hash
//          truncated       the served GLB is cut short; size and hash are declared for the cut bytes
//          fail            the job ends failed
//          cancel          the job stays running until cancelled
//          drop-submit     the first submit commits its job, then the reply is lost (connection closed)
//          oversize-status every status reply is a 2 MiB JSON object
//          oversize-result the result is a 2 MiB GLB
//          bad-status      status replies carry an undocumented status value
//          submit-bad-id / submit-no-status / submit-bad-status
//                          the first submit commits its job, then answers 200 with an invalid job id, no status or
//                          an undocumented status; later submits answer normally
//          interrupt-cr-backwards / -beyond / -junk / -overlong
//                          as interrupt, but the resumption's 206 carries the right remaining bytes with a Content-Range
//                          whose last < first, last >= total, trailing junk, or a body longer than the advertised range
//          slow-result     the result's first 16 KiB arrive at once, then 1 KiB every 500 ms (Range ignored)
// GET /mock/stats returns {submits, jobs_created, result_requests, range_requests}.

#include "uzasset/assembly.hpp" // sha256_hex

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <string>
#include <thread>

using Json = nlohmann::json;

namespace {

struct Job {
    std::string id, request_hash, status = "pending", error;
    int polls = 0;
};

std::string token = "mock-token", mode = "normal", port_file;
std::mutex mutex;
std::map<std::string, Job> jobs;        // job id -> job
std::map<std::string, std::string> keys; // idempotency key -> job id
int submits = 0, result_requests = 0, range_requests = 0;
bool submit_dropped = false, submit_malformed = false, interrupted = false;
std::string glb, served, declared_sha;

std::string make_glb(std::size_t bin_bytes) {
    std::string json = R"({"asset":{"version":"2.0"},"buffers":[{"byteLength":)" + std::to_string(bin_bytes) + "}]}";
    while (json.size() % 4) json += ' ';
    std::string bin(bin_bytes, '\0');
    for (std::size_t i = 0; i < bin_bytes; ++i) bin[i] = static_cast<char>((i * 131 + 7) & 0xff);
    const auto u32 = [](std::uint32_t v) {
        return std::string{static_cast<char>(v & 0xff), static_cast<char>((v >> 8) & 0xff), static_cast<char>((v >> 16) & 0xff),
                           static_cast<char>((v >> 24) & 0xff)};
    };
    const std::uint32_t total = static_cast<std::uint32_t>(12 + 8 + json.size() + 8 + bin.size());
    return u32(0x46546C67u) + u32(2) + u32(total) + u32(static_cast<std::uint32_t>(json.size())) + u32(0x4E4F534Au) + json +
           u32(static_cast<std::uint32_t>(bin.size())) + u32(0x004E4942u) + bin;
}

int decode_char(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

bool base64_decode(const std::string& text, std::string& out) {
    if (text.size() % 4) return false;
    for (std::size_t i = 0; i < text.size(); i += 4) {
        int v[4];
        for (int k = 0; k < 4; ++k) v[k] = text[i + k] == '=' ? 0 : decode_char(text[i + k]);
        if (v[0] < 0 || v[1] < 0 || v[2] < 0 || v[3] < 0) return false;
        const unsigned triple = (v[0] << 18) | (v[1] << 12) | (v[2] << 6) | v[3];
        out += static_cast<char>((triple >> 16) & 0xff);
        if (text[i + 2] != '=') out += static_cast<char>((triple >> 8) & 0xff);
        if (text[i + 3] != '=') out += static_cast<char>(triple & 0xff);
    }
    return true;
}

void fail(httplib::Response& response, int status, const std::string& code) {
    response.status = status;
    response.set_content(Json{{"error", {{"code", code}, {"message", code}}}}.dump(), "application/json");
}

Json job_json(const Job& job) {
    Json out{{"job_id", job.id}, {"status", job.status}};
    if (!job.error.empty()) out["error"] = job.error;
    if (job.status == "succeeded")
        out["result"] = {{"path", "/v1/results/" + job.id + ".glb"}, {"size", served.size()}, {"sha256", declared_sha}};
    return out;
}

bool authorized(const httplib::Request& request, httplib::Response& response) {
    if (request.get_header_value("Authorization") == "Bearer " + token) return true;
    fail(response, 401, "unauthorized");
    return false;
}

} // namespace

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : std::string(); };
        if (arg == "--port-file") port_file = next();
        else if (arg == "--token") token = next();
        else if (arg == "--mode") mode = next();
        else { std::cerr << "unknown option " << arg << "\n"; return 2; }
    }
    if (port_file.empty()) { std::cerr << "--port-file is required\n"; return 2; }

    glb = make_glb(mode == "oversize-result" ? (2u << 20) : (256u << 10));
    served = mode == "truncated" ? glb.substr(0, glb.size() - 64) : glb;
    declared_sha = uzasset::assembly::sha256_hex(mode == "hash-mismatch" ? served + "x" : served);

    httplib::Server server;
    server.Post("/v1/jobs", [](const httplib::Request& request, httplib::Response& response) {
        if (!authorized(request, response)) return;
        const std::string key = request.get_header_value("Idempotency-Key");
        if (key.empty()) return fail(response, 400, "idempotency_key_required");
        const Json body = Json::parse(request.body, nullptr, false);
        if (body.is_discarded() || !body.contains("inputs") || !body["inputs"].is_array() || body["inputs"].empty())
            return fail(response, 400, "invalid_request");
        for (const auto& input : body["inputs"]) {
            std::string bytes;
            if (!input.contains("data_base64") || !base64_decode(input["data_base64"].get<std::string>(), bytes) ||
                uzasset::assembly::sha256_hex(bytes) != input.value("sha256", "") || bytes.size() != input.value("size", std::uint64_t{0}))
                return fail(response, 400, "input_hash_mismatch");
        }
        std::lock_guard lock(mutex);
        ++submits;
        const std::string hash = uzasset::assembly::sha256_hex(request.body);
        if (keys.count(key)) {
            const Job& job = jobs[keys[key]];
            if (job.request_hash != hash) return fail(response, 409, "idempotency_conflict");
            response.set_content(job_json(job).dump(), "application/json");
            return;
        }
        Job job;
        job.id = "job-" + std::to_string(jobs.size() + 1);
        job.request_hash = hash;
        keys[key] = job.id;
        jobs[job.id] = job;
        if (mode == "drop-submit" && !submit_dropped) { // committed, then the reply is lost mid-body
            submit_dropped = true;
            response.set_content_provider(64, "application/json", [](size_t, size_t, httplib::DataSink&) { return false; });
            return;
        }
        if (mode.starts_with("submit-") && !submit_malformed) { // committed, then an unusable 200 receipt
            submit_malformed = true;
            Json out = job_json(job);
            if (mode == "submit-bad-id") out["job_id"] = "job 1/../x";
            else if (mode == "submit-no-status") out.erase("status");
            else out["status"] = "exploded";
            response.set_content(out.dump(), "application/json");
            return;
        }
        response.set_content(job_json(job).dump(), "application/json");
    });
    server.Get(R"(/v1/jobs/([A-Za-z0-9_-]+))", [](const httplib::Request& request, httplib::Response& response) {
        if (!authorized(request, response)) return;
        if (mode == "slow") std::this_thread::sleep_for(std::chrono::seconds(1));
        std::lock_guard lock(mutex);
        const std::string id = request.matches[1];
        if (!jobs.count(id)) return fail(response, 404, "unknown_job");
        Job& job = jobs[id];
        ++job.polls;
        if (job.status == "pending" || job.status == "running") {
            if (job.polls == 1 || mode == "cancel") job.status = "running";
            else if (mode == "fail") { job.status = "failed"; job.error = "mock generation failed"; }
            else job.status = "succeeded";
        }
        Json out = job_json(job);
        if (mode == "oversize-status") out["padding"] = std::string(2u << 20, 'x');
        if (mode == "bad-status") out["status"] = "exploded";
        response.set_content(out.dump(), "application/json");
    });
    server.Post(R"(/v1/jobs/([A-Za-z0-9_-]+)/cancel)", [](const httplib::Request& request, httplib::Response& response) {
        if (!authorized(request, response)) return;
        std::lock_guard lock(mutex);
        const std::string id = request.matches[1];
        if (!jobs.count(id)) return fail(response, 404, "unknown_job");
        Job& job = jobs[id];
        if (job.status == "pending" || job.status == "running") job.status = "cancelled";
        response.set_content(job_json(job).dump(), "application/json");
    });
    server.Get(R"(/v1/results/([A-Za-z0-9_-]+)\.glb)", [](const httplib::Request& request, httplib::Response& response) {
        if (!authorized(request, response)) return;
        std::lock_guard lock(mutex);
        const std::string id = request.matches[1];
        if (!jobs.count(id) || jobs[id].status != "succeeded") return fail(response, 404, "no_result");
        ++result_requests;
        if (request.has_header("Range")) ++range_requests;
        if (interrupted && mode == "interrupt-200") { // an explicit 200 makes httplib send the whole body, no Range
            response.status = 200;
            response.set_content(served, "model/gltf-binary");
            return;
        }
        if (interrupted && mode == "interrupt-bad-range") { // a 206 whose Content-Range restarts at 0
            const_cast<httplib::Request&>(request).ranges.clear(); // the server object is not const; stop its own slicing
            response.status = 206;
            response.set_header("Content-Range", "bytes 0-" + std::to_string(served.size() - 1) + "/" + std::to_string(served.size()));
            response.set_content(served, "model/gltf-binary");
            return;
        }
        if (interrupted && mode.starts_with("interrupt-cr-")) { // the right remaining bytes, a malformed Content-Range
            const std::size_t first = request.ranges.empty() ? 0 : static_cast<std::size_t>(request.ranges[0].first);
            const_cast<httplib::Request&>(request).ranges.clear();
            const std::string total = std::to_string(served.size()), last = std::to_string(served.size() - 1);
            std::string range = "bytes " + std::to_string(first) + "-", body = served.substr(first);
            if (mode == "interrupt-cr-backwards") range += "0/" + total;
            else if (mode == "interrupt-cr-beyond") range += total + "/" + total;
            else if (mode == "interrupt-cr-junk") range += last + "/" + total + "x";
            else { range += last + "/" + total; body += "extra bytes"; }
            response.status = 206;
            response.set_header("Content-Range", range);
            response.set_content(body, "model/gltf-binary");
            return;
        }
        if (mode.starts_with("interrupt") && !interrupted) { // half the body, then the connection closes
            interrupted = true;
            response.set_content_provider(served.size(), "model/gltf-binary", [](size_t offset, size_t length, httplib::DataSink& sink) {
                const std::size_t half = served.size() / 2;
                if (offset >= half) return false;
                return sink.write(served.data() + offset, std::min(length, half - offset));
            });
            return;
        }
        if (mode == "slow-result") { // a burst, then a stall the client must be able to cancel
            response.set_content_provider(served.size(), "model/gltf-binary", [](size_t offset, size_t length, httplib::DataSink& sink) {
                constexpr std::size_t burst = 16u << 10;
                if (offset >= burst) std::this_thread::sleep_for(std::chrono::milliseconds(500));
                const std::size_t chunk = offset < burst ? burst - offset : (1u << 10);
                return sink.write(served.data() + offset, std::min({length, chunk, served.size() - offset}));
            });
            return;
        }
        response.set_content(served, "model/gltf-binary"); // httplib answers a Range with 206 + Content-Range
    });
    server.Get("/mock/stats", [](const httplib::Request&, httplib::Response& response) {
        std::lock_guard lock(mutex);
        response.set_content(Json{{"submits", submits}, {"jobs_created", jobs.size()}, {"result_requests", result_requests},
                                  {"range_requests", range_requests}}
                                 .dump(),
                             "application/json");
    });
    const int port = server.bind_to_any_port("127.0.0.1");
    if (port <= 0) return 2;
    std::ofstream(port_file) << port;
    server.listen_after_bind();
    return 0;
}
