// phase23 1.1-1.2: the native UzPainter public-MCP client against tests/uzpainter_mock_server.
// Usage: uzpainter_client_tests <path to uzpainter_mock_server.exe>

#include "uzasset/uzpainter_client.hpp"
#include "uzasset/assembly.hpp"

#include <winsock2.h>
#include <windows.h>
#include <tlhelp32.h>
#include <spng.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace uzasset::uzpainter;
using namespace std::chrono_literals;

namespace {

int failures = 0;
int checks = 0;
fs::path mock;
fs::path root;

void check(bool condition, const std::string& what) {
    ++checks;
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << what << "\n";
    }
}

template <typename F>
std::string error_code(F&& action) {
    try {
        action();
    } catch (const ClientError& error) {
        return error.code;
    } catch (const TransportError&) {
        return "transport";
    }
    return "";
}

fs::path fresh_dir(const std::string& name) {
    const fs::path dir = root / name;
    fs::create_directories(dir);
    return dir;
}

Client::Connector stdio_connector(const fs::path& dir, std::vector<std::wstring> extra, TransportLimits limits = {}) {
    return [dir, extra, limits] {
        StdioOptions options;
        options.executable = mock;
        options.limits = limits;
        options.arguments = {L"--state", (dir / "state.json").wstring()};
        options.arguments.insert(options.arguments.end(), extra.begin(), extra.end());
        return spawn_stdio(options);
    };
}

// An HTTP mock child, killed with its job object at scope exit.
struct HttpMock {
    HANDLE job = nullptr;
    HANDLE process = nullptr;
    int port = 0;
    HttpMock(const fs::path& dir, const std::vector<std::wstring>& extra) {
        const fs::path port_file = dir / "port.txt";
        std::wstring command = L"\"" + mock.wstring() + L"\" --mcp --http --token secret --state \"" + (dir / "state.json").wstring() +
                               L"\" --port-file \"" + port_file.wstring() + L"\"";
        for (const auto& arg : extra) command += L" " + arg;
        job = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION info{};
        if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, nullptr,
                            &startup, &info))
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
    ~HttpMock() {
        if (job) CloseHandle(job);
        if (process) CloseHandle(process);
    }
};

void test_handshake_and_capability_gate() {
    const fs::path dir = fresh_dir("handshake");
    Client client(stdio_connector(dir, {}), dir / "journal.json");
    const Handshake& hs = client.connect();
    check(hs.protocol_version == "2025-11-25", "negotiated protocol is the offered 2025-11-25");
    check(hs.server_info.value("name", "") == "uzpainter-mock", "serverInfo recorded");
    check(hs.profile == "mock-profile", "profile read from uzpainter://capabilities");
    check(hs.capability_resource.is_object() && hs.capability_resource["tools"].size() == hs.tools.size(), "capability resource parsed");
    check(hs.capabilities["gaps"] == nlohmann::json::array({"capture"}), "capabilities tool result recorded");
    check(client.gate("layer_insert", {{"kind", "fill"}}).availability == Availability::available, "fill layer available");
    const Gate group = client.gate("layer_insert", {{"kind", "group"}});
    check(group.usable() && group.labelled_pending(), "group layer usable but labelled pending-evidence");
    check(client.gate("layer_insert", {{"kind", "paint"}}).availability == Availability::release_gap, "paint layer is a release gap");
    check(client.gate("capture").availability == Availability::release_gap, "capture tool is a release gap");
    check(client.gate("bake_start").availability == Availability::unavailable, "unlisted tool is unavailable");
    check(client.gate("export").labelled_pending(), "export is pending-evidence");
    client.create_project({{"mesh", "plane.obj"}});
    const int before = client.sends();
    check(error_code([&] { client.mutate("layer_insert", {{"kind", "paint"}}); }) == "capability_gap", "paint insert refused by the client");
    check(error_code([&] { client.mutate("capture", {}); }) == "capability_gap", "release-gap tool refused");
    check(client.sends() == before, "refused calls never reach the server");
    check(client.status()["mutations"] == 1, "only project_create was committed");
}

void test_protocol_negotiation() {
    const fs::path dir = fresh_dir("protocol");
    Client older(stdio_connector(dir, {L"--protocol", L"2025-06-18"}), dir / "journal.json");
    check(older.connect().protocol_version == "2025-06-18", "an older supported version offered by the server is accepted");
    older.disconnect();
    Client client(stdio_connector(dir, {L"--protocol", L"2024-01-01"}), dir / "journal2.json");
    check(error_code([&] { client.connect(); }) == "protocol_mismatch", "an unsupported offered version is refused");
}

void test_retry_same_pair_after_disconnect() {
    const fs::path dir = fresh_dir("retry");
    Client client(stdio_connector(dir, {L"--disconnect-after-commit", L"sync_stack"}), dir / "journal.json");
    client.connect();
    client.create_project({{"mesh", "plane.obj"}});
    const long long base = client.status()["revision"];
    const auto reply = client.mutate("sync_stack", {{"stack_json", "stack.json"}, {"masks_dir", "masks"}});
    check(reply.value("committed_revision", -1LL) == base + 1, "the retried reply is the recorded outcome");
    const auto& records = client.journal().records();
    check(records.size() == 2, "one journal record per mutation, none for the retry");
    check(records.back().expected_revision == base && records.back().state == "committed", "retry kept the original expected_revision");
    const auto st = client.status();
    check(st["mutations"] == 2 && st["revision"] == base + 1, "the retry did not duplicate the mutation");
    check(client.sends() == 3, "create + first send + exactly one retry");
    // The journal file holds the same key and revision (read directly: the live client owns the journal).
    std::ifstream journal_file(dir / "journal.json", std::ios::binary);
    const auto saved = nlohmann::json::parse(journal_file)["records"].back();
    check(saved["idempotency_key"] == records.back().idempotency_key && saved["expected_revision"] == base,
          "journal persists the key/revision pair");
    check(client.retry(records.back().idempotency_key).value("committed_revision", -1LL) == base + 1, "retry of a committed key replays");
}

void test_stale_revision() {
    const fs::path dir = fresh_dir("stale");
    Client client(stdio_connector(dir, {L"--external-edit"}), dir / "journal.json");
    client.connect();
    check(error_code([&] { client.create_project({{"mesh", "plane.obj"}}); }) == "stale_revision", "stale revision reported");
    const auto& record = client.journal().records().back();
    check(record.state == "refused" && record.outcome["error"]["details"]["expected"] == 0 &&
              record.outcome["error"]["details"]["current"] == 1,
          "conflict recorded with both revisions");
    check(client.status()["mutations"] == 0, "nothing committed over the outside edit");
    check(error_code([&] { client.retry(record.idempotency_key); }) == "not_retryable", "a refused mutation is not blindly re-executed");
}

void test_foreign_project_and_sources() {
    const fs::path dir = fresh_dir("foreign");
    Client client(stdio_connector(dir, {L"--open-foreign"}), dir / "journal.json");
    client.connect();
    check(error_code([&] { client.create_project({{"mesh", "plane.obj"}}); }) == "project_mismatch", "refuses a foreign open project");
    check(error_code([&] { client.mutate("layer_insert", {{"kind", "fill"}}); }) == "project_required", "no mutation of a foreign project");
    const fs::path dir2 = fresh_dir("sources");
    Client own(stdio_connector(dir2, {}), dir2 / "journal.json");
    own.connect();
    own.create_project({{"mesh", "plane.obj"}});
    const fs::path existing = dir2 / "authored.uzp";
    std::ofstream(existing) << "authored";
    check(error_code([&] { own.save_as(existing); }) == "authored_source", "save_as never overwrites an existing .uzp");
    check(error_code([&] { own.save_as(dir2 / "x.spp"); }) == "authored_source", "save_as never writes .spp");
    own.save_as(dir2 / "new.uzp");
    check(own.status()["project"]["path"] == (dir2 / "new.uzp").string(), "save_as to a new path commits");
}

void test_http_lease() {
    const fs::path dir = fresh_dir("http-held");
    HttpMock held(dir, {L"--lease-holder", L"other-agent"});
    check(held.port > 0, "HTTP mock started");
    Client client([&] { return connect_http({held.port, "secret"}); }, dir / "journal.json");
    check(client.connect().protocol_version == "2025-11-25", "HTTP handshake over SSE replies");
    check(client.is_http(), "HTTP transport");
    check(error_code([&] { client.create_project({{"mesh", "plane.obj"}}); }) == "lease_required", "HTTP mutation needs an explicit lease");
    check(error_code([&] { client.acquire_lease("toolbox"); }) == "lease_held", "another owner's lease is reported");
    client.disconnect();

    const fs::path dir2 = fresh_dir("http-free");
    HttpMock free_mock(dir2, {});
    Client own([&] { return connect_http({free_mock.port, "secret"}); }, dir2 / "journal.json");
    own.connect();
    own.acquire_lease("toolbox");
    own.create_project({{"mesh", "plane.obj"}});
    own.mutate("layer_insert", {{"kind", "fill"}});
    check(own.status()["mutations"] == 2, "lease holder commits over HTTP");
    Client wrong([&] { return connect_http({free_mock.port, "bad"}); }, dir2 / "journal-bad.json");
    check(error_code([&] { wrong.connect(); }) == "unauthorized", "wrong bearer token refused");
}

void test_export_polling_and_verification() {
    const fs::path dir = fresh_dir("export");
    Client client(stdio_connector(dir, {}), dir / "journal.json");
    client.connect();
    client.create_project({{"mesh", "plane.obj"}});
    const auto accepted = client.mutate("export", {{"output_dir", (dir / "maps").string()}});
    check(!accepted.contains("receipt_files") && client.journal().records().back().state == "accepted", "export reply is running only");
    const auto content = client.await_outcome(client.journal().records().back().idempotency_key, 2000ms);
    check(content.contains("result") && client.journal().records().back().state == "committed", "bounded polling ends in the job_result reply");
    const auto& file = content["receipt_files"][0];
    const ExportCheck verified = verify_png_export(file["path"].get<std::string>(), file["sha256"]);
    check(verified.bit_depth == 16 && verified.width == 4 && verified.sha256 == file["sha256"].get<std::string>(),"export readback hash and 16-bit header");
    check(error_code([&] { verify_png_export(file["path"].get<std::string>(), std::string(64, '0')); }) == "export_verification",
          "hash mismatch refused");

    const fs::path dir2 = fresh_dir("export8");
    Client eight(stdio_connector(dir2, {L"--export-bit-depth", L"8", L"--job-never-finishes"}), dir2 / "journal.json");
    eight.connect();
    eight.create_project({{"mesh", "plane.obj"}});
    const auto reply = eight.mutate_and_wait("export", {{"output_dir", (dir2 / "maps").string()}}, 2000ms);
    const auto started = std::chrono::steady_clock::now();
    check(error_code([&] { eight.poll_job("never-ends", 200ms, 20ms); }) == "poll_timeout", "polling is bounded");
    check(std::chrono::steady_clock::now() - started < 2s, "poll timeout returns promptly");
    const auto& f8 = reply["receipt_files"][0];
    check(error_code([&] { verify_png_export(f8["path"].get<std::string>(), f8["sha256"]); }) == "export_verification",
          "8-bit export refused where 16-bit is required");
}

TransportLimits quick_limits() {
    TransportLimits limits;
    limits.write_timeout = 300ms;
    limits.close_timeout = 500ms;
    return limits;
}

double seconds_since(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

// Review 1: failed spawn leaks nothing; a failed job assignment kills and reaps the owned child only.
void test_spawn_cleanup() {
    const fs::path dir = fresh_dir("spawn");
    StdioOptions missing;
    missing.executable = dir / "does-not-exist.exe";
    check(error_code([&] { spawn_stdio(missing); }) == "transport", "missing executable is a transport error");
    DWORD before = 0, after = 0;
    GetProcessHandleCount(GetCurrentProcess(), &before);
    for (int i = 0; i < 5; ++i) error_code([&] { spawn_stdio(missing); });
    GetProcessHandleCount(GetCurrentProcess(), &after);
    check(after <= before, "failed spawns leak no handles (" + std::to_string(before) + " -> " + std::to_string(after) + ")");

    DWORD child_pid = 0;
    StdioOptions refused;
    refused.executable = mock;
    refused.arguments = {L"--state", (dir / "state.json").wstring()};
    refused.assign_to_job = [&](void*, void* process) {
        child_pid = GetProcessId(static_cast<HANDLE>(process));
        return false;
    };
    check(error_code([&] { spawn_stdio(refused); }) == "transport", "failed job assignment is a transport error");
    HANDLE child = OpenProcess(SYNCHRONIZE, FALSE, child_pid);
    const bool gone = child == nullptr || WaitForSingleObject(child, 0) == WAIT_OBJECT_0;
    if (child) CloseHandle(child);
    check(child_pid != 0 && gone, "the unassigned child was terminated and reaped");
}

// Review 2: bounded transports.
void test_transport_bounds() {
    {
        const fs::path dir = fresh_dir("stall-stdin");
        Client client(stdio_connector(dir, {L"--stall-read-on", L"job_status"}, quick_limits()), dir / "journal.json");
        client.connect();
        error_code([&] { client.call("job_status", {{"job_id", "a"}}); }); // unknown_job, answered
        const auto start = std::chrono::steady_clock::now();
        check(error_code([&] { client.call("job_status", {{"job_id", std::string(4u << 20, 'j')}}); }) == "transport",
              "a write to a stalled stdin fails at the write deadline");
        check(seconds_since(start) < 3.0, "stalled write bounded");
    }
    {
        const fs::path dir = fresh_dir("oversize");
        TransportLimits limits = quick_limits();
        limits.max_frame_bytes = 1u << 20;
        Client client(stdio_connector(dir, {L"--oversize-on", L"job_status"}, limits), dir / "journal.json");
        client.connect();
        const auto start = std::chrono::steady_clock::now();
        check(error_code([&] { client.call("job_status", {{"job_id", "a"}}); }) == "transport", "oversized unterminated frame refused");
        check(seconds_since(start) < 3.0, "oversize detected without waiting for the frame end");
    }
    {
        const fs::path dir = fresh_dir("flood");
        TransportLimits limits = quick_limits();
        limits.max_skipped_frames = 100;
        Client client(stdio_connector(dir, {L"--flood-on", L"job_status", L"5000"}, limits), dir / "journal.json");
        client.connect();
        check(error_code([&] { client.call("job_status", {{"job_id", "a"}}); }) == "transport", "notification flood refused");
    }
    {
        const fs::path dir = fresh_dir("chatter");
        Client client(stdio_connector(dir, {L"--chatter-on", L"job_status"}, quick_limits()), dir / "journal.json");
        client.connect();
        client.set_request_timeout(300ms);
        const auto start = std::chrono::steady_clock::now();
        check(error_code([&] { client.call("job_status", {{"job_id", "a"}}); }) == "transport", "deadline applies while draining");
        check(seconds_since(start) < 1.5, "draining unrelated messages does not extend the deadline");
    }
    {
        const fs::path dir = fresh_dir("http-oversize");
        HttpMock server(dir, {L"--oversize-on", L"job_status"});
        HttpOptions options{server.port, "secret"};
        options.limits.max_frame_bytes = 1u << 20;
        Client client([&] { return connect_http(options); }, dir / "journal.json");
        client.connect();
        check(error_code([&] { client.call("job_status", {{"job_id", "a"}}); }) == "transport", "oversized HTTP body refused");
    }
}

// Review 3: full decode of the hashed bytes.
void test_png_decode() {
    const fs::path dir = fresh_dir("png");
    Client client(stdio_connector(dir, {}), dir / "journal.json");
    client.connect();
    client.create_project({{"mesh", "plane.obj"}});
    const auto content = client.mutate_and_wait("export", {{"output_dir", (dir / "maps").string()}}, 2000ms);
    const fs::path valid = content["receipt_files"][0]["path"].get<std::string>();
    check(verify_png_export(valid, "").bit_depth == 16, "valid 16-bit PNG decodes");
    std::ifstream in(valid, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    auto variant = [&](const std::string& name, const std::string& data) {
        const fs::path file = dir / name;
        std::ofstream(file, std::ios::binary) << data;
        return error_code([&] { verify_png_export(file, ""); });
    };
    check(variant("header.png", bytes.substr(0, 33)) == "export_verification", "header-only PNG refused");
    const size_t idat = bytes.find("IDAT");
    check(idat != std::string::npos, "fixture has IDAT");
    check(variant("truncated.png", bytes.substr(0, idat + 6)) == "export_verification", "truncated IDAT refused");
    std::string corrupt = bytes;
    corrupt[idat + 5] = static_cast<char>(corrupt[idat + 5] ^ 0x55);
    check(variant("crc.png", corrupt) == "export_verification", "CRC corruption refused");
}

// Review 4: one writer, fail closed.
void test_journal_ownership() {
    const fs::path dir = fresh_dir("journal");
    {
        Client first(stdio_connector(dir, {}), dir / "journal.json");
        check(error_code([&] { Client second(stdio_connector(dir, {}), dir / "journal.json"); }) == "journal_locked",
              "a second writer is refused");
    }
    std::ofstream(dir / "corrupt.json") << "{not json";
    check(error_code([&] { MutationJournal j(dir / "corrupt.json"); }) == "journal_invalid", "corrupt journal fails closed");
    fs::create_directories(dir / "dir.json");
    check(error_code([&] { MutationJournal j(dir / "dir.json"); }) == "journal_invalid", "unreadable journal fails closed");
    std::ofstream(dir / "schema.json") << R"({"format":"uzasset-uzpainter-journal/1","records":[{"tool":"sync_stack","arguments":{},)"
                                          R"("idempotency_key":"k","expected_revision":1,"project_uuid":"","state":"pending"}]})";
    check(error_code([&] { MutationJournal j(dir / "schema.json"); }) == "journal_invalid", "record without project identity refused");
    check(error_code([&] { MutationJournal j(dir / "journal.json"); }) == "", "the released journal reopens");
}

// Review 5: retry enforces the journaled project; project_create is never blindly retried.
void test_retry_project_identity() {
    const fs::path dir = fresh_dir("identity");
    std::string key;
    {
        int opened = 0;
        auto base = stdio_connector(dir, {L"--disconnect-after-commit", L"sync_stack"});
        Client a([&]() -> std::unique_ptr<Transport> {
            if (opened++ > 0) throw TransportError("offline");
            return base();
        }, dir / "journal.json");
        a.connect();
        a.create_project({{"mesh", "plane.obj"}});
        check(error_code([&] { a.mutate("sync_stack", {{"stack_json", "s.json"}}); }) == "transport", "reconnect failure surfaces");
        key = a.journal().records().back().idempotency_key;
        check(a.journal().records().back().state == "pending", "lost reply stays pending");
    }
    {
        Client b(stdio_connector(dir, {}), dir / "journal.json");
        b.connect();
        b.bind_project("another-project");
        check(error_code([&] { b.retry(key); }) == "project_mismatch", "a key is never sent to another project");
    }
    {
        Client c(stdio_connector(dir, {}), dir / "journal.json");
        c.connect();
        check(c.retry(key).contains("committed_revision"), "fresh client restores the record's project and replays");
        check(c.bound_project() == "mock-project-1" && c.status()["mutations"] == 2, "binding restored, no duplicate mutation");
    }
    const fs::path dir2 = fresh_dir("identity-create");
    Client d(stdio_connector(dir2, {L"--disconnect-after-commit", L"project_create"}), dir2 / "journal.json");
    d.connect();
    check(error_code([&] { d.create_project({{"mesh", "plane.obj"}}); }) == "outcome_unknown", "lost project_create is outcome_unknown");
    check(d.journal().records().back().state == "unknown", "recorded as unknown");
    d.connect();
    check(error_code([&] { d.retry(d.journal().records().back().idempotency_key); }) == "not_retryable", "never retried");
    check(d.status()["mutations"] == 1, "no second project created");
}

// Review 6-7: generic entry points cannot bypass admission; metadata and reply validation.
void test_admission_and_validation() {
    const fs::path dir = fresh_dir("admission");
    Client client(stdio_connector(dir, {L"--no-meta", L"sync_stack", L"--bad-reply-on", L"job_list"}), dir / "journal.json");
    client.connect();
    check(error_code([&] { client.call("layer_insert", {{"kind", "fill"}}); }) == "mutation_requires_admission", "call() refuses mutations");
    check(error_code([&] { client.call("project_create", {}); }) == "mutation_requires_admission", "call() refuses project_create");
    check(error_code([&] { client.mutate("status", {}); }) == "invalid_arguments", "mutate() refuses read tools");
    check(error_code([&] { client.mutate("layer_insert", {{"kind", "fill"}, {"idempotency_key", "x"}}); }) == "invalid_arguments",
          "caller cannot supply its own key");
    client.mutate("project_create", {{"mesh", "plane.obj"}});
    check(client.journal().records().back().state == "accepted", "generic project_create reply running => accepted, not committed");
    client.await_outcome(client.journal().records().back().idempotency_key, 2000ms);
    check(client.bound_project() == "mock-project-1", "awaited project_create binds the project");
    check(error_code([&] { client.mutate("project_create", {{"mesh", "plane.obj"}}); }) == "project_mismatch",
          "generic project_create refuses a second project");
    check(client.gate("sync_stack").availability == Availability::unavailable, "missing capability metadata is unavailable");
    check(error_code([&] { client.mutate("sync_stack", {{"stack_json", "s.json"}}); }) == "capability_gap", "no metadata, no mutation");
    check(error_code([&] { client.call("job_list", {{"limit", 1}}); }) == "malformed_reply", "non-2.0 JSON-RPC reply refused");

    const fs::path dir2 = fresh_dir("foreign-generic");
    Client foreign(stdio_connector(dir2, {L"--open-foreign"}), dir2 / "journal.json");
    foreign.connect();
    check(error_code([&] { foreign.mutate("project_create", {{"mesh", "plane.obj"}}); }) == "project_mismatch",
          "generic project_create refuses a foreign open project");

    const fs::path dir3 = fresh_dir("http-bad-id");
    HttpMock server(dir3, {L"--bad-reply-on", L"job_status"});
    Client http([&] { return connect_http({server.port, "secret"}); }, dir3 / "journal.json");
    http.connect();
    check(error_code([&] { http.call("job_status", {{"job_id", "a"}}); }) == "malformed_reply", "HTTP reply with another id refused");
}

// Review 8: polling passes the remaining deadline to each request.
void test_poll_deadline() {
    const fs::path dir = fresh_dir("poll-stall");
    // The poll deadline, not the write timeout, is under test: a 300 ms write timeout let a loaded machine time out
    // the connect handshake before polling started. Each write is still bounded by the remaining poll deadline.
    TransportLimits limits = quick_limits();
    limits.write_timeout = 5s;
    Client client(stdio_connector(dir, {L"--stall-on", L"job_status"}, limits), dir / "journal.json");
    client.connect();
    const auto start = std::chrono::steady_clock::now();
    check(error_code([&] { client.poll_job("job-x", 300ms, 50ms); }) == "poll_timeout", "stalled job_status ends at the poll deadline");
    check(seconds_since(start) < 1.5, "poll deadline shorter than the stalled reply is honoured");
    check(error_code([&] { client.poll_job("job-x", 300ms, 0ms); }) == "invalid_arguments", "zero interval refused");
    check(error_code([&] { client.poll_job("job-x", 100ms, 200ms); }) == "invalid_arguments", "interval above deadline refused");
}

// ---- review 04 ----

std::uint32_t crc32_of(const std::string& data, size_t from, size_t to) {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = from; i < to; ++i) {
        crc ^= static_cast<unsigned char>(data[i]);
        for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return crc ^ 0xFFFFFFFFu;
}

void put_be32(std::string& data, size_t at, std::uint32_t value) {
    for (int i = 0; i < 4; ++i) data[at + i] = static_cast<char>((value >> (24 - 8 * i)) & 0xff);
}

std::string encode_png(std::uint32_t w, std::uint32_t h, std::uint8_t color_type, std::uint8_t depth) {
    spng_ctx* ctx = spng_ctx_new(SPNG_CTX_ENCODER);
    spng_set_option(ctx, SPNG_ENCODE_TO_BUFFER, 1);
    spng_ihdr ihdr{};
    ihdr.width = w;
    ihdr.height = h;
    ihdr.bit_depth = depth;
    ihdr.color_type = color_type;
    spng_set_ihdr(ctx, &ihdr);
    const size_t channels = color_type == SPNG_COLOR_TYPE_TRUECOLOR ? 3 : 1;
    std::vector<unsigned char> pixels(w * h * channels * (depth / 8), 0x33);
    spng_encode_image(ctx, pixels.data(), pixels.size(), SPNG_FMT_PNG, SPNG_ENCODE_FINALIZE);
    size_t length = 0;
    int error = 0;
    void* png = spng_get_png_buffer(ctx, &length, &error);
    std::string out(static_cast<const char*>(png), length);
    std::free(png);
    spng_ctx_free(ctx);
    return out;
}

void test_png_limits() {
    const fs::path dir = fresh_dir("png-limits");
    auto verify = [&](const std::string& name, const std::string& data, std::uintmax_t cap = 1ull << 30) {
        const fs::path file = dir / name;
        std::ofstream(file, std::ios::binary) << data;
        return error_code([&] { verify_png_export(file, "", 16, cap); });
    };
    const std::string rgb16 = encode_png(3, 2, SPNG_COLOR_TYPE_TRUECOLOR, 16);
    check(verify("rgb16.png", rgb16) == "", "valid RGB16 passes");
    std::string huge = encode_png(4, 4, SPNG_COLOR_TYPE_GRAYSCALE, 16);
    put_be32(huge, 16, 100000);
    put_be32(huge, 20, 100000);
    put_be32(huge, 29, crc32_of(huge, 12, 29));
    check(verify("huge.png", huge) == "export_verification", "huge IHDR with small data refused before allocation");
    check(verify("cap.png", rgb16, 16) == "export_verification", "file above the byte cap refused");
    check(verify("no-iend.png", rgb16.substr(0, rgb16.size() - 12)) == "export_verification", "missing IEND refused");
    std::string bad_end = rgb16;
    bad_end.back() = static_cast<char>(bad_end.back() ^ 0x01);
    check(verify("bad-iend.png", bad_end) == "export_verification", "corrupt final chunk refused");
    check(verify("trailing.png", rgb16 + "x") == "export_verification", "trailing bytes refused");
}

// A scripted loopback HTTP server: one handler call per accepted connection, after the request head is read.
struct RawServer {
    SOCKET listener = INVALID_SOCKET;
    int port = 0;
    std::thread thread;
    RawServer(int connections, std::function<void(SOCKET, const std::string&)> handler) {
        WSADATA data{};
        WSAStartup(MAKEWORD(2, 2), &data);
        listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address));
        int length = sizeof(address);
        getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length);
        port = ntohs(address.sin_port);
        listen(listener, 4);
        thread = std::thread([this, connections, handler] {
            for (int i = 0; i < connections; ++i) {
                SOCKET client = accept(listener, nullptr, nullptr);
                if (client == INVALID_SOCKET) return;
                std::string head;
                char c = 0;
                while (head.find("\r\n\r\n") == std::string::npos && recv(client, &c, 1, 0) == 1) head.push_back(c);
                size_t body = 0;
                const auto at = head.find("Content-Length: ");
                if (at != std::string::npos) body = std::stoul(head.substr(at + 16));
                std::string payload(body, '\0');
                size_t got = 0;
                while (got < body) {
                    const int n = recv(client, payload.data() + got, static_cast<int>(body - got), 0);
                    if (n <= 0) break;
                    got += static_cast<size_t>(n);
                }
                handler(client, head + payload);
                closesocket(client);
            }
        });
    }
    ~RawServer() {
        closesocket(listener);
        if (thread.joinable()) thread.join();
    }
};

void send_all(SOCKET s, const std::string& data) { send(s, data.data(), static_cast<int>(data.size()), 0); }

void test_http_absolute_deadline() {
    RawServer server(3, [](SOCKET s, const std::string& request) {
        if (request.rfind("DELETE", 0) == 0) {
            send_all(s, "HTTP/1.1 200 OK\r\nContent-Length: 1073741824\r\n\r\n");
            const std::string block(64u << 10, 'd');
            const auto end = std::chrono::steady_clock::now() + 5s;
            while (std::chrono::steady_clock::now() < end && send(s, block.data(), static_cast<int>(block.size()), 0) > 0) {}
            return;
        }
        if (request.find("\"initialize\"") != std::string::npos) {
            const std::string body = R"({"jsonrpc":"2.0","id":1,"result":{"protocolVersion":"2025-11-25"}})";
            send_all(s, "HTTP/1.1 200 OK\r\nMcp-Session-Id: raw-1\r\nContent-Type: application/json\r\nContent-Length: " +
                            std::to_string(body.size()) + "\r\n\r\n" + body);
            return;
        }
        send_all(s, "HTTP/1.1 200 OK\r\nX-Slow: "); // dribble the headers: every read makes progress, none completes
        const auto end = std::chrono::steady_clock::now() + 4s;
        while (std::chrono::steady_clock::now() < end && send(s, "a", 1, 0) == 1) std::this_thread::sleep_for(50ms);
    });
    auto transport = connect_http({server.port, "t"});
    transport->request({{"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"}, {"params", {{"protocolVersion", "2025-11-25"}}}}, 2s);
    auto start = std::chrono::steady_clock::now();
    check(error_code([&] {
              transport->request({{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/call"}, {"params", {{"name", "job_status"}}}}, 300ms);
          }) == "transport",
          "dribbled HTTP headers end at the deadline");
    check(seconds_since(start) < 1.5, "dribbled headers bounded by the absolute deadline");
    start = std::chrono::steady_clock::now();
    transport->close();
    check(seconds_since(start) < 2.0, "a huge DELETE reply is capped, not read to the end");
}

size_t mock_processes() {
    size_t count = 0;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry))
        if (_wcsicmp(entry.szExeFile, L"uzpainter_mock_server.exe") == 0) ++count;
    CloseHandle(snapshot);
    return count;
}

// The race under test is the cancelled blocked write (the mock stops reading stdin after its first job_status
// reply). The handshake and the trigger run with a comfortable write timeout so a loaded machine cannot expire
// them; only the large blocked request runs under the short deadline. Production bounds every write by
// min(request deadline, write_timeout), so the per-request deadline exercises the same cancellation path.
void test_write_timeout_race() {
    for (int round = 0; round < 4; ++round) {
        const fs::path dir = fresh_dir("race-" + std::to_string(round));
        TransportLimits limits = quick_limits();
        limits.write_timeout = 2s;
        Client client(stdio_connector(dir, {L"--stall-read-on", L"job_status"}, limits), dir / "journal.json");
        client.connect();
        check(error_code([&] { client.call("job_status", {{"job_id", "a"}}); }) == "unknown_job",
              "trigger answered before the mock stops reading, round " + std::to_string(round));
        client.set_request_timeout(std::chrono::milliseconds(50 + 40 * round));
        const auto start = std::chrono::steady_clock::now();
        check(error_code([&] { client.call("job_status", {{"job_id", std::string(2u << 20, 'r')}}); }) == "transport",
              "expired write round " + std::to_string(round));
        check(seconds_since(start) < 2.0, "expired write bounded round " + std::to_string(round));
    }
    check(mock_processes() == 0, "no mock child left after expired writes");
}

void test_generic_save_as_and_journal() {
    const fs::path dir = fresh_dir("generic-save");
    Client client(stdio_connector(dir, {}), dir / "journal.json");
    client.connect();
    check(error_code([&] { client.mutate("sync_stack", {{"stack_json", "s.json"}}); }) == "project_required",
          "project-scoped mutation before a project is refused");
    check(client.journal().records().empty(), "no invalid record written before project creation");
    client.create_project({{"mesh", "plane.obj"}});
    const fs::path existing = dir / "authored.uzp";
    std::ofstream(existing) << "authored";
    const int sends = client.sends();
    check(error_code([&] { client.mutate("project_save_as", {{"path", existing.string()}}); }) == "authored_source",
          "generic project_save_as refuses an existing .uzp");
    std::ifstream in(existing);
    std::string kept((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    check(kept == "authored" && client.sends() == sends, "refused before sending, bytes unchanged");
    const size_t records = client.journal().records().size();
    check(error_code([&] { client.mutate("layer_insert", {{"kind", "fill"}}, -1); }) == "invalid_arguments", "negative revision refused");
    check(error_code([&] { client.mutate("layer_insert", {{"kind", "fill"}, {"blob", std::string(65u << 20, 'b')}}); }) == "journal_full",
          "journal above its reopenable size refuses atomically");
    check(client.journal().records().size() == records, "no record added by refused mutations");
    client.disconnect();
}

void test_ambiguous_reply_keeps_key() {
    const fs::path dir = fresh_dir("ambiguous");
    Client client(stdio_connector(dir, {L"--bad-reply-on", L"sync_stack"}), dir / "journal.json");
    client.connect();
    client.create_project({{"mesh", "plane.obj"}});
    check(error_code([&] { client.mutate("sync_stack", {{"stack_json", "s.json"}}); }) == "outcome_unknown",
          "a malformed reply after commit is outcome_unknown, not a refusal");
    const auto record = client.journal().records().back();
    check(record.state == "pending", "the record stays pending");
    check(client.retry(record.idempotency_key).contains("committed_revision"), "retry with the same key returns the commit");
    check(client.status()["mutations"] == 2 && client.journal().records().size() == 2, "no new key, no duplicate mutation");
}

// Items 7-8: live status shape (project.project_uuid) and honest tool labels.
void test_live_status_shape_and_labels() {
    const fs::path dir = fresh_dir("live-shape");
    Client foreign(stdio_connector(dir, {L"--open-foreign", L"--no-meta", L"status"}), dir / "journal.json");
    const Handshake& hs = foreign.connect();
    check(hs.status["project"].contains("project_uuid") && !hs.status["project"].contains("uuid"), "mock emits the live status shape");
    check(error_code([&] { foreign.create_project({{"mesh", "plane.obj"}}); }) == "project_mismatch",
          "a foreign open project (live shape) is refused, not treated as empty");
    check(foreign.tool_label("status") == "ungated read-only (not capability-listed), invoked", "status labelled honestly");
    check(foreign.tool_label("capabilities") == "available, invoked", "capabilities labelled with its metadata and invocation");
    check(foreign.tool_label("capture") == "release-gap" && foreign.tool_label("bake_start") == "not listed", "other labels");
    const fs::path dir2 = fresh_dir("live-bound");
    Client own(stdio_connector(dir2, {}), dir2 / "journal.json");
    own.connect();
    own.create_project({{"mesh", "plane.obj"}});
    check(own.bound_project() == "mock-project-1", "bound from the live shape");
    own.mutate("layer_insert", {{"kind", "fill"}});
    check(own.status()["mutations"] == 2, "a bound project with the live shape is admitted");
}

// Asynchronous mutation replies: running is accepted, the job decides.
void test_async_outcomes() {
    {
        const fs::path dir = fresh_dir("async-ok");
        Client client(stdio_connector(dir, {L"--job-polls", L"3"}), dir / "journal.json");
        client.connect();
        const auto terminal = client.create_project({{"mesh", "plane.obj"}}, 2000ms);
        check(terminal.contains("result") && terminal["receipt"]["project_uuid"] == "mock-project-1", "running then the job_result reply");
        check(client.journal().records().size() == 1 && client.journal().records().back().state == "committed", "committed once");
        check(client.bound_project() == "mock-project-1" && client.status()["mutations"] == 1, "UUID bound, one mutation");
    }
    {
        const fs::path dir = fresh_dir("async-fail");
        Client client(stdio_connector(dir, {L"--create-fails"}), dir / "journal.json");
        client.connect();
        const int sends = client.sends();
        check(error_code([&] { client.create_project({{"mesh", "plane.obj"}}, 2000ms); }) == "job_failed", "running then failed");
        check(client.journal().records().back().state == "failed" && client.bound_project().empty(), "failed job is not committed");
        check(client.sends() == sends + 1 && client.journal().records().size() == 1, "no new key sent");
        check(client.status()["mutations"] == 0, "nothing committed");
    }
    {
        const fs::path dir = fresh_dir("async-deadline");
        Client client(stdio_connector(dir, {L"--job-polls", L"8"}), dir / "journal.json");
        client.connect();
        check(error_code([&] { client.create_project({{"mesh", "plane.obj"}}, 60ms); }) == "outcome_unknown", "deadline while running");
        const auto record = client.journal().records().back();
        check(record.state == "accepted" && client.bound_project().empty(), "stays accepted, not bound");
        const auto resolved = client.retry(record.idempotency_key);
        check(resolved.contains("receipt") && client.bound_project() == "mock-project-1", "same-key retry resolves it");
        check(client.journal().records().size() == 1 && client.status()["mutations"] == 1, "no new key, one mutation");
    }
}

// Root review 1176: job_status is a summary, job_result the outcome; accepted jobs are resolved, never resent;
// a create/open receipt is validated before it becomes a durable success.
void test_job_result_and_recovery() {
    {
        const fs::path dir = fresh_dir("summary-vs-result");
        Client client(stdio_connector(dir, {}), dir / "journal.json");
        client.connect();
        client.create_project({{"mesh", "plane.obj"}}, 2000ms);
        client.mutate("export", {{"output_dir", (dir / "maps").string()}});
        const std::string key = client.journal().records().back().idempotency_key;
        const std::string job = client.journal().records().back().outcome["result"]["job_id"];
        const Json summary = client.poll_job(job, 2000ms, 20ms);
        check(summary.value("status", "") == "succeeded" && !summary.contains("receipt_files") && !summary.contains("receipt"),
              "job_status is the summary only");
        const Json reply = client.await_outcome(key, 2000ms);
        check(reply.contains("receipt_files") && reply["receipt"]["committed_revision"].is_number_integer(), "job_result keeps receipt and files");
        check(client.journal().find(key)->outcome == reply, "the journal holds the job_result reply");
    }
    {
        const fs::path dir = fresh_dir("result-missing");
        Client client(stdio_connector(dir, {L"--job-result-missing"}), dir / "journal.json");
        client.connect();
        check(error_code([&] { client.create_project({{"mesh", "plane.obj"}}, 2000ms); }) == "outcome_unknown", "no job_result, no success");
        check(client.journal().records().back().state == "accepted" && client.bound_project().empty(), "unavailable result stays accepted, not committed");
    }
    {
        const fs::path dir = fresh_dir("interrupted");
        Client client(stdio_connector(dir, {L"--job-interrupted"}), dir / "journal.json");
        client.connect();
        const std::string code = error_code([&] { client.create_project({{"mesh", "plane.obj"}}, 2000ms); });
        const auto& record = client.journal().records().back();
        check(code == "outcome_unknown" && record.state == "unknown" && record.outcome["error"]["details"]["committed"] == "yes",
              "interrupted after its commit point is unresolved, not failed");
    }
    {
        // Live 2026-10-21: project_save_as/export/project_close refuse idempotency_key and expected_revision.
        const fs::path dir = fresh_dir("unkeyed-save-as");
        Client client(stdio_connector(dir, {L"--unkeyed", L"project_save_as"}), dir / "journal.json");
        client.connect();
        client.create_project({{"mesh", "plane.obj"}}, 2000ms);
        client.save_as(dir / "saved.uzp", {{"wait", true}});
        check(client.journal().records().back().state == "committed" && client.status()["project"]["path"] == (dir / "saved.uzp").string(),
              "a tool whose schema has no key is sent without key and revision");
    }
    {
        // Root review 1186: an unkeyed export that committed but answered a malformed reply is sent once, never again.
        const fs::path dir = fresh_dir("unkeyed-malformed");
        std::string key;
        fs::path png;
        std::string bytes_before;
        {
            Client client(stdio_connector(dir, {L"--unkeyed", L"export", L"--bad-reply-on", L"export"}), dir / "journal.json");
            client.connect();
            client.create_project({{"mesh", "plane.obj"}}, 2000ms);
            const int sends = client.sends();
            check(error_code([&] { client.mutate("export", {{"output_dir", (dir / "maps").string()}}); }) == "outcome_unknown",
                  "unkeyed malformed reply is outcome_unknown");
            key = client.journal().records().back().idempotency_key;
            png = dir / "maps" / "plane_BaseColor.png";
            std::ifstream in(png, std::ios::binary);
            bytes_before.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            check(client.journal().records().back().state == "unknown" && client.sends() == sends + 1, "one actual send, explicit unknown");
            check(error_code([&] { client.retry(key); }) == "not_retryable" && client.sends() == sends + 1, "no resend in the same client");
            check(client.status()["mutations"] == 2, "the export committed once");
        }
        {
            Client reopened(stdio_connector(dir, {L"--unkeyed", L"export"}), dir / "journal.json");
            reopened.connect();
            check(reopened.journal().find(key)->state == "unknown", "unknown survives the journal reopen");
            check(error_code([&] { reopened.retry(key); }) == "not_retryable", "reopened journal never resends it");
            reopened.journal().find(key)->state = "pending"; // a record left pending by an older client
            check(error_code([&] { reopened.retry(key); }) == "outcome_unknown" && reopened.sends() == 0, "a pending unkeyed record is never resent");
            std::ifstream in(png, std::ios::binary);
            const std::string bytes_after((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            check(reopened.status()["mutations"] == 2 && bytes_after == bytes_before && !bytes_after.empty(), "existing bytes unchanged, no second export");
        }
    }
    {
        const fs::path dir = fresh_dir("commit-unknown");
        Client client(stdio_connector(dir, {L"--create-fails", L"--commit-unknown"}), dir / "journal.json");
        client.connect();
        check(error_code([&] { client.create_project({{"mesh", "plane.obj"}}, 2000ms); }) == "outcome_unknown", "null commit is not a failure");
        check(client.journal().records().back().state == "unknown" &&
                  client.journal().records().back().outcome["error"]["details"]["committed"] == "unknown", "unknown is never flattened to false");
        const fs::path dir2 = fresh_dir("commit-false");
        Client failed(stdio_connector(dir2, {L"--create-fails"}), dir2 / "journal.json");
        failed.connect();
        check(error_code([&] { failed.create_project({{"mesh", "plane.obj"}}, 2000ms); }) == "job_failed", "{committed:false} object is a failure");
    }
    for (const char* stall : {"--stall-on", "--stall-status-after-job"}) {
        const std::string name = stall;
        const fs::path dir = fresh_dir("delayed" + name);
        std::vector<std::wstring> extra{L"--stall-status-after-job"};
        if (name == "--stall-on") extra = {L"--stall-on", L"job_result"};
        std::string key;
        int sends = 0;
        {
            Client client(stdio_connector(dir, extra, quick_limits()), dir / "journal.json");
            client.connect();
            const auto start = std::chrono::steady_clock::now();
            check(error_code([&] { client.create_project({{"mesh", "plane.obj"}}, 1000ms); }) == "outcome_unknown", name + ": delayed reply");
            check(seconds_since(start) < 1.8, name + ": bounded by the same absolute deadline");
            key = client.journal().records().back().idempotency_key;
            sends = client.sends();
            check(client.journal().records().back().state == "accepted" && client.bound_project().empty(), name + ": no false committed record");
        }
        Client fresh(stdio_connector(dir, {}), dir / "journal.json");
        fresh.connect();
        check(fresh.journal().find(key)->state == "accepted", name + ": accepted survives the journal reopen");
        fresh.retry(key);
        check(fresh.sends() == 0 && sends == 1 && fresh.bound_project() == "mock-project-1" && fresh.status()["mutations"] == 1 &&
                  fresh.journal().find(key)->state == "committed", name + ": recovered by job id with zero new sends");
    }
    {
        const fs::path dir = fresh_dir("open-recovery");
        std::string key;
        {
            Client client(stdio_connector(dir, {L"--job-polls", L"8"}), dir / "journal.json");
            client.connect();
            check(error_code([&] { client.mutate_and_wait("project_open", {{"path", (dir / "p.uzp").string()}}, 60ms); }) == "outcome_unknown",
                  "project_open deadline");
            key = client.journal().records().back().idempotency_key;
        }
        Client fresh(stdio_connector(dir, {L"--job-polls", L"2"}), dir / "journal.json");
        fresh.connect();
        const int sends = fresh.sends();
        const Json reply = fresh.retry(key);
        check(fresh.bound_project() == "mock-project-1" && reply.contains("receipt"), "accepted project_open recovers after reconnect");
        check(fresh.sends() == sends && fresh.status()["mutations"] == 1 && fresh.journal().records().size() == 1, "recovery resends nothing");
    }
    {
        const fs::path dir = fresh_dir("create-recovery");
        Client client(stdio_connector(dir, {L"--job-polls", L"8"}), dir / "journal.json");
        client.connect();
        check(error_code([&] { client.create_project({{"mesh", "plane.obj"}}, 60ms); }) == "outcome_unknown", "create deadline");
        const int sends = client.sends();
        client.retry(client.journal().records().back().idempotency_key);
        check(client.sends() == sends && client.journal().records().size() == 1 && client.status()["mutations"] == 1,
              "accepted create recovery issues no new create and no new key");
    }
    {
        const fs::path dir = fresh_dir("export-foreign");
        std::string key;
        {
            Client client(stdio_connector(dir, {L"--job-polls", L"8"}), dir / "journal.json");
            client.connect();
            client.create_project({{"mesh", "plane.obj"}}, 2000ms);
            check(error_code([&] { client.mutate_and_wait("export", {{"output_dir", (dir / "maps").string()}}, 60ms); }) == "outcome_unknown",
                  "export deadline");
            key = client.journal().records().back().idempotency_key;
        }
        Json state = Json::parse(std::ifstream(dir / "state.json"));
        state["project"]["project_uuid"] = "foreign-0000";
        std::ofstream(dir / "state.json", std::ios::trunc) << state.dump();
        Client fresh(stdio_connector(dir, {}), dir / "journal.json");
        fresh.connect();
        check(error_code([&] { fresh.retry(key); }) == "project_mismatch", "accepted export with a foreign project open is refused");
        check(fresh.journal().find(key)->state == "accepted", "the refused recovery leaves the record accepted");
    }
    {
        const fs::path dir = fresh_dir("mismatch");
        std::string key;
        {
            Client client(stdio_connector(dir, {L"--receipt-uuid-mismatch"}), dir / "journal.json");
            client.connect();
            check(error_code([&] { client.create_project({{"mesh", "plane.obj"}}, 2000ms); }) == "project_mismatch", "receipt UUID differs from status");
            key = client.journal().records().back().idempotency_key;
            check(client.journal().records().back().state == "mismatched" && client.bound_project().empty(), "mismatch is not a durable success");
        }
        Client reopened(stdio_connector(dir, {}), dir / "journal.json");
        reopened.connect();
        check(reopened.journal().find(key)->state == "mismatched", "mismatched survives a journal reopen");
        check(error_code([&] { reopened.retry(key); }) == "not_retryable" && reopened.bound_project().empty(), "retry reports no bound success");
    }
}

// Every long public operation replies running first; the terminal result arrives only through job_status.
void test_long_operations() {
    struct Case { const char* tool; std::function<Json(const fs::path&)> args; bool needs_project; };
    const std::vector<Case> cases{
        {"project_open", [](const fs::path& d) { return Json{{"path", (d / "existing.uzp").string()}}; }, false},
        {"project_save_as", [](const fs::path& d) { return Json{{"path", (d / "saved.uzp").string()}}; }, true},
        {"export", [](const fs::path& d) { return Json{{"output_dir", (d / "maps").string()}}; }, true},
        {"mesh_reload", [](const fs::path& d) { return Json{{"path", (d / "plane.obj").string()}}; }, true},
    };
    for (const auto& c : cases) {
        const std::string name = c.tool;
        const fs::path dir = fresh_dir("long-" + name);
        Client client(stdio_connector(dir, {L"--job-polls", L"3"}), dir / "journal.json");
        client.connect();
        if (c.needs_project) client.create_project({{"mesh", "plane.obj"}}, 2000ms);
        const size_t before = client.journal().records().size();
        const auto reply = client.mutate(c.tool, c.args(dir));
        check(reply["result"]["status"] == "running" && client.journal().records().back().state == "accepted", name + ": running is accepted");
        const auto terminal = client.await_outcome(client.journal().records().back().idempotency_key, 2000ms);
        check(terminal.contains("result") && client.journal().records().back().state == "committed", name + ": terminal commits");
        if (name == "export") check(terminal.contains("receipt_files"), "export files arrive in the terminal result");
        if (name == "project_open") check(client.bound_project() == "mock-project-1", "project_open binds after the job");
        check(client.journal().records().size() == before + 1, name + ": one record");

        const fs::path dir2 = fresh_dir("long-wait-" + name);
        Client waiting(stdio_connector(dir2, {L"--job-polls", L"3"}), dir2 / "journal.json");
        waiting.connect();
        if (c.needs_project) waiting.create_project({{"mesh", "plane.obj"}}, 2000ms);
        check(waiting.mutate_and_wait(c.tool, c.args(dir2), 2000ms).contains("receipt"), name + ": convenience call waits");

        const fs::path dir3 = fresh_dir("long-deadline-" + name);
        Client late(stdio_connector(dir3, {L"--job-polls", L"8"}), dir3 / "journal.json");
        late.connect();
        if (c.needs_project) late.create_project({{"mesh", "plane.obj"}}, 2000ms);
        check(error_code([&] { late.mutate_and_wait(c.tool, c.args(dir3), 60ms); }) == "outcome_unknown", name + ": deadline is outcome_unknown");
        check(late.journal().records().back().state == "accepted", name + ": record stays accepted");
    }
}

void test_dribble_repeated() {
    for (int round = 0; round < 3; ++round) {
        RawServer server(1, [](SOCKET s, const std::string&) {
            send_all(s, "HTTP/1.1 200 OK\r\nX-Slow: ");
            const auto end = std::chrono::steady_clock::now() + 2s;
            while (std::chrono::steady_clock::now() < end && send(s, "a", 1, 0) == 1) std::this_thread::sleep_for(20ms);
        });
        auto transport = connect_http({server.port, "t"});
        const auto start = std::chrono::steady_clock::now();
        check(error_code([&] {
                  transport->request({{"jsonrpc", "2.0"}, {"id", 1}, {"method", "tools/list"}}, std::chrono::milliseconds(50 + 50 * round));
              }) == "transport",
              "dribble round " + std::to_string(round));
        check(seconds_since(start) < 1.0, "dribble round bounded " + std::to_string(round));
        transport->close();
    }
}


// A PNG of given pixels (row-major, top row first, `channels` x depth/8 bytes per texel) through the pinned spng.
std::string encode_png_pixels(std::uint32_t w, std::uint32_t h, std::uint8_t color_type, std::uint8_t depth,
                              const std::vector<unsigned char>& pixels) {
    spng_ctx* ctx = spng_ctx_new(SPNG_CTX_ENCODER);
    spng_set_option(ctx, SPNG_ENCODE_TO_BUFFER, 1);
    spng_ihdr ihdr{};
    ihdr.width = w;
    ihdr.height = h;
    ihdr.bit_depth = depth;
    ihdr.color_type = color_type;
    spng_set_ihdr(ctx, &ihdr);
    spng_encode_image(ctx, pixels.data(), pixels.size(), SPNG_FMT_PNG, SPNG_ENCODE_FINALIZE);
    size_t length = 0;
    int error = 0;
    void* png = spng_get_png_buffer(ctx, &length, &error);
    std::string out(static_cast<const char*>(png), length);
    std::free(png);
    spng_ctx_free(ctx);
    return out;
}

// 16-bit grey: value(x, y) big-endian; 8-bit grey or RGB: value bytes per channel.
void write_grey16_png(const fs::path& path, std::uint32_t w, std::uint32_t h, const std::function<std::uint16_t(std::uint32_t, std::uint32_t)>& value) {
    std::vector<unsigned char> pixels;
    pixels.reserve(static_cast<size_t>(w) * h * 2);
    for (std::uint32_t y = 0; y < h; ++y)
        for (std::uint32_t x = 0; x < w; ++x) {
            const std::uint16_t v = value(x, y);
            pixels.push_back(static_cast<unsigned char>(v >> 8));
            pixels.push_back(static_cast<unsigned char>(v & 0xff));
        }
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << encode_png_pixels(w, h, SPNG_COLOR_TYPE_GRAYSCALE, 16, pixels);
}

void write_grey8_png(const fs::path& path, std::uint32_t w, std::uint32_t h, const std::function<std::uint8_t(std::uint32_t, std::uint32_t)>& value) {
    std::vector<unsigned char> pixels;
    pixels.reserve(static_cast<size_t>(w) * h);
    for (std::uint32_t y = 0; y < h; ++y)
        for (std::uint32_t x = 0; x < w; ++x) pixels.push_back(value(x, y));
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << encode_png_pixels(w, h, SPNG_COLOR_TYPE_GRAYSCALE, 8, pixels);
}

void write_rgb8_png(const fs::path& path, std::uint32_t w, std::uint32_t h, const std::function<std::array<std::uint8_t, 3>(std::uint32_t, std::uint32_t)>& value) {
    std::vector<unsigned char> pixels;
    pixels.reserve(static_cast<size_t>(w) * h * 3);
    for (std::uint32_t y = 0; y < h; ++y)
        for (std::uint32_t x = 0; x < w; ++x) {
            const auto rgb = value(x, y);
            pixels.insert(pixels.end(), rgb.begin(), rgb.end());
        }
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << encode_png_pixels(w, h, SPNG_COLOR_TYPE_TRUECOLOR, 8, pixels);
}

// The UzPainter parity plane (20 cm square, material uzp_plane) at `half` cm half-size.
void write_plane_obj(const fs::path& path, double half) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << "o uzp_plane\n"
        << "v -" << half << " 0.0 " << half << "\nv " << half << " 0.0 " << half << "\nv " << half << " 0.0 -" << half << "\nv -" << half
        << " 0.0 -" << half << "\n"
        << "vt 0.0 0.0\nvt 1.0 0.0\nvt 1.0 1.0\nvt 0.0 1.0\nvn 0.0 1.0 0.0\nusemtl uzp_plane\n"
        << "f 1/1/1 2/2/1 3/3/1\nf 1/1/1 3/3/1 4/4/1\n";
}

Json recipe_stack() {
    return Json{{"title", "ToolboxRecipe"},
                {"groups", Json::array({{{"key", "main"}, {"name", "Recipe main"}, {"mask", nullptr}}})},
                {"layers", Json::array({{{"id", "C01"}, {"group", "main"}, {"name", "Recipe blue"}, {"mask", "M_left"},
                                          {"base", {0.0, 0.0, 1.0}}, {"rough", 0.5}, {"metal", 0.0}},
                                         {{"id", "C02"}, {"group", "main"}, {"name", "Recipe texture"}, {"mask", nullptr},
                                          {"base_tex", "T_base"}, {"op", 0.5}}})}};
}

// Phase23 1.2-1.3 against the mock: every file hashed before the send, every readback checked by hash and name.
void test_transfer_and_sync() {
    const fs::path dir = fresh_dir("transfer");
    write_grey16_png(dir / "ao.png", 8, 8, [](std::uint32_t x, std::uint32_t) { return static_cast<std::uint16_t>(x * 8000); });
    write_rgb8_png(dir / "id.png", 8, 8, [](std::uint32_t x, std::uint32_t) { return std::array<std::uint8_t, 3>{x < 4 ? std::uint8_t(255) : std::uint8_t(0), 0, 0}; });
    write_plane_obj(dir / "plane.obj", 10.0);
    write_plane_obj(dir / "plane_v2.obj", 15.0);
    const fs::path masks = dir / "masks";
    write_grey8_png(masks / "M_left.png", 8, 8, [](std::uint32_t x, std::uint32_t) { return x < 4 ? std::uint8_t(255) : std::uint8_t(0); });
    write_rgb8_png(masks / "T_base.png", 8, 8, [](std::uint32_t, std::uint32_t) { return std::array<std::uint8_t, 3>{10, 20, 30}; });
    std::ofstream(dir / "bad.png", std::ios::binary) << "not a png";

    Client client(stdio_connector(dir, {}), dir / "journal.json");
    client.connect();
    client.create_project({{"mesh", (dir / "plane.obj").string()}});
    const long long base = client.status()["revision"];
    const int sends = client.sends();
    check(error_code([&] { client.set_mesh_maps("uzp_plane", {{"Weird", dir / "ao.png"}}); }) == "transfer_input", "unknown usage refused");
    check(error_code([&] { client.set_mesh_maps("uzp_plane", {{"AO", dir / "missing.png"}}); }) == "transfer_input", "missing PNG refused");
    check(error_code([&] { client.set_mesh_maps("uzp_plane", {{"AO", dir / "bad.png"}}); }) == "transfer_input", "invalid PNG refused");
    check(error_code([&] { client.set_mesh_maps("uzp_plane", {{"AO", dir / "ao.png"}, {"AO", dir / "id.png"}}); }) == "transfer_input", "usage twice refused");
    check(error_code([&] { client.set_mesh_maps("uzp_plane", {}); }) == "transfer_input", "empty map set refused");
    check(client.sends() == sends && client.journal().records().size() == 1, "refused transfers reach neither the server nor the journal");

    const TransferReport maps = client.set_mesh_maps("uzp_plane", {{"AO", dir / "ao.png"}, {"ID", dir / "id.png"}});
    check(maps.verified && maps.mismatches.empty() && maps.files.size() == 2, "both maps bound at their usage and listed as used");
    check(maps.files[0].key == "AO" && maps.files[0].bit_depth == 16 && maps.files[0].width == 8 && maps.files[0].found && maps.files[0].bound,
          "AO inspected before the send, bound at usage AO afterwards");
    check(maps.files[1].key == "ID" && maps.files[1].bit_depth == 8 && maps.files[1].found && maps.files[1].bound, "ID bound at usage ID");
    check(maps.committed_revision == base + 1 && maps.readback_tool == "set_list", "one committed revision; set_list is the authority");
    check(client.journal().records().back().tool == "set_mesh_maps" && client.journal().records().back().state == "committed",
          "the transfer is a journaled, committed mutation");
    check(maps.readback["result"]["texture_sets"][0]["mesh_maps"].size() == 2 && maps.resources["result"]["resources"].size() == 2, "readbacks recorded");
    check(error_code([&] { client.set_mesh_maps("no_such_set", {{"AO", dir / "ao.png"}}); }) == "" , "an unknown set is a mismatch, not an exception");
    {
        const TransferReport other = client.set_mesh_maps("no_such_set", {{"AO", dir / "ao.png"}});
        check(!other.verified && !other.mismatches.empty() && other.mismatches[0].find("no_such_set") != std::string::npos,
              "a set the readback does not list is never verified");
    }

    const TransferReport mesh = client.reload_mesh(dir / "plane_v2.obj", Json::object(), 2000ms);
    check(mesh.verified && mesh.files.size() == 1 && mesh.files[0].key == "mesh" && mesh.files[0].found, "mesh_certificate carries the reloaded file's hash");
    check(client.journal().records().back().tool == "mesh_reload" && client.journal().records().back().state == "committed", "mesh_reload awaited and committed");
    check(error_code([&] { client.reload_mesh(dir / "missing.obj", Json::object(), 2000ms); }) == "transfer_input", "missing mesh refused before the send");

    Json stack = recipe_stack();
    check(recipe_image_names(stack) == std::vector<std::string>{"M_left", "T_base"}, "recipe images listed once each");
    check(recipe_node_names(stack) == std::vector<std::string>{"ToolboxRecipe", "Recipe main", "Recipe blue", "Recipe texture"}, "recipe node names");
    Json broken = stack;
    broken["layers"][0]["mask"] = "M_missing";
    const int before_sync = client.sends();
    check(error_code([&] { client.sync_recipe(broken, masks); }) == "transfer_input", "a mask the folder lacks is refused before the send");
    broken = stack;
    broken["layers"][0]["group"] = "nope";
    check(error_code([&] { client.sync_recipe(broken, masks); }) == "transfer_input", "a layer of an unknown group is refused");
    broken = stack;
    broken["layers"][0].erase("base");
    check(error_code([&] { client.sync_recipe(broken, masks); }) == "transfer_input", "a layer without base or base_tex is refused");
    check(error_code([&] { client.sync_recipe(stack, dir / "no-such-folder"); }) == "transfer_input", "a missing masks folder is refused");
    check(client.sends() == before_sync, "refused recipes never reach the server");
    RecipeSyncOptions options;
    options.resource_prefix = "tb_";
    options.resource_group = "toolbox";
    options.keep_visible = {"ToolboxLiveRed"};
    client.mutate("layer_insert", {{"kind", "fill"}, {"name", "KeepMe"}});
    client.mutate("layer_insert", {{"kind", "fill"}, {"name", "HideMe"}});
    options.keep_visible = {"Keep"};
    const RecipeSyncReport synced = client.sync_recipe(stack, masks, options);
    check(synced.verified && synced.missing_names.empty() && synced.mismatches.empty() && synced.masks.size() == 2,
          "every stack node, mask hash, value, parent and the hide rule verified after the sync");
    check(synced.nodes_checked == 5, "root, group, two layers and the mask effect checked (" + std::to_string(synced.nodes_checked) + ")");
    check(synced.masks[0].key == "M_left" && synced.masks[0].bit_depth == 8 && !synced.masks[0].sha256.empty(), "masks hashed before the send");
    check(synced.recipe_sha256.size() == 64 && synced.committed_revision == synced.expected_revision + 1, "recipe hashed; one revision");
    check(client.journal().records().back().tool == "sync_stack" && client.journal().records().back().arguments["resource_prefix"] == "tb_",
          "sync_stack journaled with its options");
    // Duplicate names are addressed by uid, never by name.
    Json twins = stack;
    twins["layers"][1]["name"] = "Recipe blue";
    twins["layers"][1]["id"] = "C02b";
    const RecipeSyncReport twinned = client.sync_recipe(twins, masks, options);
    check(twinned.verified && twinned.mismatches.empty(), "two layers of one name verify through the reply's uids");
    const TransferReport after = client.set_mesh_maps("uzp_plane", {{"Normal", dir / "id.png"}});
    check(after.verified, "a later transfer still verifies");
    check(error_code([&] { client.sync_recipe(stack, masks, options, synced.expected_revision); }) == "stale_revision",
          "a recipe sent with an old revision is refused by the server");
    check(client.journal().records().back().state == "refused", "the stale sync is a refused record");

    // Readbacks that do not name the file at its place are reported, never passed.
    const fs::path dir2 = fresh_dir("transfer-drop");
    write_grey16_png(dir2 / "ao.png", 4, 4, [](std::uint32_t, std::uint32_t) { return std::uint16_t(1); });
    Client dropped(stdio_connector(dir2, {L"--readback-drop", L"ao"}), dir2 / "journal.json");
    dropped.connect();
    dropped.create_project({{"mesh", "plane.obj"}});
    const TransferReport missing = dropped.set_mesh_maps("uzp_plane", {{"AO", dir2 / "ao.png"}});
    check(!missing.verified && !missing.files[0].found && missing.files[0].bound, "a resource list without the hash is not verified even when the slot is bound");
    const fs::path dir5 = fresh_dir("transfer-wrong-slot");
    write_grey16_png(dir5 / "ao.png", 4, 4, [](std::uint32_t, std::uint32_t) { return std::uint16_t(1); });
    write_rgb8_png(dir5 / "id.png", 4, 4, [](std::uint32_t, std::uint32_t) { return std::array<std::uint8_t, 3>{9, 9, 9}; });
    Client wrong_slot(stdio_connector(dir5, {L"--readback-wrong-slot"}), dir5 / "journal.json");
    wrong_slot.connect();
    wrong_slot.create_project({{"mesh", "plane.obj"}});
    const TransferReport swapped = wrong_slot.set_mesh_maps("uzp_plane", {{"AO", dir5 / "ao.png"}, {"ID", dir5 / "id.png"}});
    check(!swapped.verified && !swapped.files[0].bound && swapped.files[0].found && swapped.mismatches.size() == 2 &&
              swapped.mismatches[0].find("bound under usage ID") != std::string::npos,
          "a hash bound under another usage fails that usage and names where it went");
    const fs::path dir6 = fresh_dir("transfer-unbound");
    write_grey16_png(dir6 / "ao.png", 4, 4, [](std::uint32_t, std::uint32_t) { return std::uint16_t(1); });
    Client unbound(stdio_connector(dir6, {L"--readback-unbound"}), dir6 / "journal.json");
    unbound.connect();
    unbound.create_project({{"mesh", "plane.obj"}});
    const TransferReport absent = unbound.set_mesh_maps("uzp_plane", {{"AO", dir6 / "ao.png"}});
    check(!absent.verified && !absent.files[0].bound && absent.files[0].found && absent.mismatches[0].find("no mesh map bound") != std::string::npos,
          "a used resource without the set's binding is not verified");
    const fs::path dir7 = fresh_dir("sync-ignored");
    write_grey8_png(dir7 / "masks" / "M_left.png", 4, 4, [](std::uint32_t, std::uint32_t) { return std::uint8_t(255); });
    write_rgb8_png(dir7 / "masks" / "T_base.png", 4, 4, [](std::uint32_t, std::uint32_t) { return std::array<std::uint8_t, 3>{1, 2, 3}; });
    Client ignoring(stdio_connector(dir7, {L"--ignore-recipe-edits"}), dir7 / "journal.json");
    ignoring.connect();
    ignoring.create_project({{"mesh", "plane.obj"}});
    check(ignoring.sync_recipe(recipe_stack(), dir7 / "masks").verified, "the first sync applies");
    write_grey8_png(dir7 / "masks" / "M_left.png", 4, 4, [](std::uint32_t x, std::uint32_t) { return x < 2 ? std::uint8_t(255) : std::uint8_t(0); });
    Json edited = recipe_stack();
    edited["layers"][0]["base"] = {1.0, 0.0, 0.0};
    edited["layers"][0]["rough"] = 0.25;
    edited["layers"][1]["op"] = 0.75;
    const RecipeSyncReport ignored = ignoring.sync_recipe(edited, dir7 / "masks");
    const auto mentions = [&](const char* text) {
        return std::any_of(ignored.mismatches.begin(), ignored.mismatches.end(), [&](const std::string& m) { return m.find(text) != std::string::npos; });
    };
    check(!ignored.verified && ignored.missing_names.empty(), "a backend that keeps the old nodes under the same names is not verified");
    check(mentions("mask bitmap is") && mentions("BaseColor is") && mentions("SpecularRoughness is") && mentions("opacity is"),
          "the unapplied mask bytes, colour, roughness and opacity are each named");
    const fs::path dir3 = fresh_dir("transfer-drop-mesh");
    write_plane_obj(dir3 / "plane.obj", 10.0);
    Client dropped_mesh(stdio_connector(dir3, {L"--readback-drop", L"mesh"}), dir3 / "journal.json");
    dropped_mesh.connect();
    dropped_mesh.create_project({{"mesh", (dir3 / "plane.obj").string()}});
    check(!dropped_mesh.reload_mesh(dir3 / "plane.obj", Json::object(), 2000ms).verified, "a certificate without the hash is not verified");
    const fs::path dir4 = fresh_dir("sync-drop");
    write_grey8_png(dir4 / "masks" / "M_left.png", 4, 4, [](std::uint32_t, std::uint32_t) { return std::uint8_t(255); });
    write_rgb8_png(dir4 / "masks" / "T_base.png", 4, 4, [](std::uint32_t, std::uint32_t) { return std::array<std::uint8_t, 3>{1, 2, 3}; });
    Client dropped_layer(stdio_connector(dir4, {L"--readback-drop", L"Recipe blue"}), dir4 / "journal.json");
    dropped_layer.connect();
    dropped_layer.create_project({{"mesh", "plane.obj"}});
    const RecipeSyncReport partial = dropped_layer.sync_recipe(recipe_stack(), dir4 / "masks");
    check(!partial.verified && partial.missing_names == std::vector<std::string>{"Recipe blue"}, "a node missing from layer_list is named, not passed");
}

// Cancellation: an intent whose outcome the terminal job state decides.
void test_cancellation() {
    {
        const fs::path dir = fresh_dir("cancel");
        Client client(stdio_connector(dir, {L"--job-polls", L"8"}), dir / "journal.json");
        client.connect();
        client.create_project({{"mesh", "plane.obj"}}, 2000ms);
        client.mutate("export", {{"output_dir", (dir / "maps").string()}});
        const std::string key = client.journal().records().back().idempotency_key;
        check(client.journal().records().back().state == "accepted", "export accepted, running");
        check(error_code([&] { client.cancel("no-such-key"); }) == "unknown_key", "unknown key");
        const Json ack = client.cancel(key);
        check(ack["result"]["status"] == "cancel_requested", "cancel acknowledged");
        check(client.journal().find(key)->state == "accepted" && client.journal().find(key)->outcome.contains("cancel_requested"),
              "the record stays accepted with the intent recorded");
        check(error_code([&] { client.await_outcome(key, 2000ms); }) == "job_failed", "cancelled before its commit point is a failed mutation");
        check(client.journal().find(key)->state == "failed", "failed record");
        check(error_code([&] { client.cancel(key); }) == "not_cancellable", "a terminal record cannot be cancelled");
        check(client.status()["mutations"] == 1, "nothing committed by the cancelled export");
    }
    {
        const fs::path dir = fresh_dir("cancel-after-commit");
        Client client(stdio_connector(dir, {L"--job-polls", L"8", L"--cancel-after-commit"}), dir / "journal.json");
        client.connect();
        client.create_project({{"mesh", "plane.obj"}}, 2000ms);
        client.mutate("export", {{"output_dir", (dir / "maps").string()}});
        const std::string key = client.journal().records().back().idempotency_key;
        client.cancel(key);
        check(error_code([&] { client.await_outcome(key, 2000ms); }) == "outcome_unknown", "cancelled after its commit point is unresolved, not failed");
        check(client.journal().find(key)->state == "unknown", "unknown record");
    }
    {
        const fs::path dir = fresh_dir("cancel-finished");
        Client client(stdio_connector(dir, {L"--job-polls", L"1"}), dir / "journal.json");
        client.connect();
        client.create_project({{"mesh", "plane.obj"}}, 2000ms);
        client.mutate("export", {{"output_dir", (dir / "maps").string()}});
        const std::string key = client.journal().records().back().idempotency_key;
        const std::string job = client.journal().records().back().outcome["result"]["job_id"];
        client.poll_job(job, 2000ms, 20ms);  // terminal before the cancel arrives
        check(client.cancel(key)["result"]["status"] == "finished", "cancel of a finished job is acknowledged as finished");
        check(client.await_outcome(key, 2000ms).contains("receipt") && client.journal().find(key)->state == "committed", "the finished job commits");
    }
}

// Every `name` string anywhere in a reply (the live layer_list shape is nested).
void collect_names_for_test(const Json& value, std::set<std::string>& names) {
    if (value.is_object()) {
        for (const auto& [key, child] : value.items()) {
            if (key == "name" && child.is_string()) names.insert(child.get<std::string>());
            collect_names_for_test(child, names);
        }
    } else if (value.is_array()) {
        for (const auto& child : value) collect_names_for_test(child, names);
    }
}

std::string open_project_uuid_of(const Json& status) {
    const Json project = status.value("project", Json());
    const Json uuid = project.is_object() ? project.value("project_uuid", Json()) : Json();
    return uuid.is_string() ? uuid.get<std::string>() : std::string();
}

// --live-workflow: the phase23 bounded public-MCP fixture (one owned synthetic project, stdio implicit lease).
// Every step is recorded in <fixture>/evidence.json; a failed step is recorded with its error, never retried.
std::string file_sha256(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return "missing";
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return uzasset::assembly::sha256_hex(bytes);
}

// UzPainter processes started from the package under test (the folder of `exe`). Instances of other installations
// (other lanes, the owner's Painter) are neither counted nor touched; a process whose image cannot be read counts when
// its name matches, so the count never reports a survivor as gone.
int count_uzpainter_processes(const fs::path& exe) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return -1;
    const fs::path package = exe.parent_path();
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    int count = 0;
    for (BOOL more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry)) {
        std::wstring name = entry.szExeFile;
        std::transform(name.begin(), name.end(), name.begin(), ::towlower);
        if (name.rfind(L"uzpainter", 0) != 0 || entry.th32ProcessID == GetCurrentProcessId()) continue; // never this harness
        bool ours = true;
        if (HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID)) {
            wchar_t image[4096];
            DWORD size = static_cast<DWORD>(std::size(image));
            if (QueryFullProcessImageNameW(process, 0, image, &size)) {
                std::error_code error;
                ours = fs::equivalent(fs::path(std::wstring(image, size)).parent_path(), package, error);
            }
            CloseHandle(process);
        }
        if (ours) ++count;
    }
    CloseHandle(snapshot);
    return count;
}

// Top-level argument names absent from the tool's live inputSchema.properties.
Json schema_difference(const Handshake& hs, const std::string& tool, const Json& arguments) {
    Json unknown = Json::array();
    for (const auto& entry : hs.tools) {
        if (entry.value("name", "") != tool) continue;
        const Json properties = entry.value("inputSchema", Json::object()).value("properties", Json::object());
        for (const auto& [key, value] : arguments.items())
            if (!properties.contains(key)) unknown.push_back(key);
        return unknown;
    }
    return Json::array({"(tool not listed)"});
}

// Decodes a PNG with the pinned spng to RGBA16 and compares every interior texel (1 px border excluded) with the
// expected RGB of `expected(x, y)`; alpha must be 65535. Records the counts, the first mismatch and the texels at
// a few probe columns, and passes only with zero mismatches on a 256 x 256 16-bit image.
using ExpectedRgb = std::function<std::array<uint16_t, 3>(uint32_t x, uint32_t y)>;
Json decode_png_expect(const fs::path& path, const ExpectedRgb& expected) {
    std::ifstream in(path, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    Json out{{"path", path.string()}, {"sha256", uzasset::assembly::sha256_hex(bytes)}};
    spng_ctx* ctx = spng_ctx_new(0);
    spng_set_crc_action(ctx, SPNG_CRC_ERROR, SPNG_CRC_ERROR);
    spng_set_png_buffer(ctx, bytes.data(), bytes.size());
    spng_ihdr ihdr{};
    size_t size = 0;
    int error = spng_get_ihdr(ctx, &ihdr);
    if (!error) error = spng_decoded_image_size(ctx, SPNG_FMT_RGBA16, &size);
    std::vector<uint16_t> pixels(size / 2);
    if (!error) error = spng_decode_image(ctx, pixels.data(), size, SPNG_FMT_RGBA16, 0);
    spng_ctx_free(ctx);
    if (error) {
        out["decode_error"] = spng_strerror(error);
        out["pass"] = false;
        return out;
    }
    out["width"] = ihdr.width;
    out["height"] = ihdr.height;
    out["bit_depth"] = ihdr.bit_depth;
    out["color_type"] = ihdr.color_type;
    long long bad = 0, interior = 0;
    Json first_mismatch;
    for (uint32_t y = 1; y + 1 < ihdr.height; ++y)
        for (uint32_t x = 1; x + 1 < ihdr.width; ++x) {
            const uint16_t* p = &pixels[(static_cast<size_t>(y) * ihdr.width + x) * 4];
            const auto e = expected(x, y);
            ++interior;
            if (p[0] != e[0] || p[1] != e[1] || p[2] != e[2] || p[3] != 65535) {
                if (bad == 0) first_mismatch = {{"x", x}, {"y", y}, {"rgba", {p[0], p[1], p[2], p[3]}}, {"expected", {e[0], e[1], e[2], 65535}}};
                ++bad;
            }
        }
    Json probes = Json::array();
    for (uint32_t x : {uint32_t(1), uint32_t(64), uint32_t(126), uint32_t(127), uint32_t(128), uint32_t(129), uint32_t(192), uint32_t(254)}) {
        if (x >= ihdr.width || ihdr.height < 3) continue;
        const uint16_t* p = &pixels[(static_cast<size_t>(ihdr.height / 2) * ihdr.width + x) * 4];
        probes.push_back({{"x", x}, {"rgba", {p[0], p[1], p[2], p[3]}}});
    }
    out["interior_texels"] = interior;
    out["interior_mismatches"] = bad;
    out["first_mismatch"] = first_mismatch;
    out["mid_row_probes"] = probes;
    out["pass"] = ihdr.width == 256 && ihdr.height == 256 && ihdr.bit_depth == 16 && bad == 0 && interior > 0;
    return out;
}

// Reads a PNG to RGBA16 and returns the mid-row texel at x (or null): a probe for mask-boundary evidence.
Json png_texel(const fs::path& path, uint32_t x) {
    std::ifstream in(path, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    spng_ctx* ctx = spng_ctx_new(0);
    spng_set_png_buffer(ctx, bytes.data(), bytes.size());
    spng_ihdr ihdr{};
    size_t size = 0;
    int error = spng_get_ihdr(ctx, &ihdr);
    if (!error) error = spng_decoded_image_size(ctx, SPNG_FMT_RGBA16, &size);
    std::vector<uint16_t> pixels(size / 2);
    if (!error) error = spng_decode_image(ctx, pixels.data(), size, SPNG_FMT_RGBA16, 0);
    spng_ctx_free(ctx);
    if (error || x >= ihdr.width) return Json();
    const uint16_t* p = &pixels[(static_cast<size_t>(ihdr.height / 2) * ihdr.width + x) * 4];
    return Json{p[0], p[1], p[2], p[3]};
}

int run_live_workflow(const fs::path& exe, const fs::path& fixture_arg) {
    const auto started = std::chrono::steady_clock::now();
    const auto elapsed = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count(); };
    const fs::path fixture = fs::absolute(fixture_arg);
    if (fs::exists(fixture)) {
        std::cerr << "the fixture must be a new folder: " << fixture.string() << "\n";
        return 2;
    }
    for (const char* sub : {"inputs", "projects", "exports/out", "mesh", "resources", "bake_mesh", "crash", "temp"})
        fs::create_directories(fixture / sub);
    Json evidence{{"format", "uzasset-uzpainter-live-workflow/1"}, {"fixture", fixture.string()}, {"steps", Json::array()}};
    const auto save = [&] { std::ofstream(fixture / "evidence.json", std::ios::trunc) << evidence.dump(1); };
    const auto step = [&](const std::string& name, bool pass, Json observed) {
        evidence["steps"].push_back({{"step", name}, {"pass", pass}, {"t_s", elapsed()}, {"observed", std::move(observed)}});
        save();
        std::cout << (pass ? "PASS " : "FAIL ") << name << "\n";
    };
    const auto failure = [](const std::exception& error) {
        if (const auto* client_error = dynamic_cast<const ClientError*>(&error))
            return Json{{"error", client_error->code}, {"message", error.what()}, {"details", client_error->details}};
        return Json{{"error", "exception"}, {"message", error.what()}};
    };
    evidence["executable"] = {{"path", exe.string()}, {"sha256", file_sha256(exe)}};
    const fs::path source_mesh = "E:/UzmiGames/UzPainter/parity/fixtures/meshes/plane.obj";
    const fs::path mesh = fixture / "inputs" / "plane.obj";
    fs::copy_file(source_mesh, mesh);
    evidence["input"] = {{"source", source_mesh.string()}, {"source_sha256", file_sha256(source_mesh)}, {"copy", mesh.string()},
                         {"copy_sha256", file_sha256(mesh)}};
    evidence["processes_before"] = count_uzpainter_processes(exe);
    if (evidence["processes_before"] != 0) {
        step("preflight", false, {{"reason", "UzPainter processes already running; nothing launched"}});
        return 1;
    }
    SetEnvironmentVariableW(L"UZP_HEADLESS", L"1");
    SetEnvironmentVariableW(L"UZP_NO_CACHE", L"1");
    SetEnvironmentVariableW(L"TEMP", (fixture / "temp").wstring().c_str());
    SetEnvironmentVariableW(L"TMP", (fixture / "temp").wstring().c_str());
    const std::wstring roots = L"project=" + (fixture / "projects").wstring() + L";mesh=" + (fixture / "inputs").wstring() +
                               L";bake_mesh=" + (fixture / "bake_mesh").wstring() + L";resource=" + (fixture / "resources").wstring() +
                               L";export=" + (fixture / "exports").wstring();
    std::vector<std::wstring> arguments{L"--output-root", (fixture / "exports" / "out").wstring(), L"--crash-dir", (fixture / "crash").wstring(),
                                        L"--ledger", (fixture / "ledger.sqlite3").wstring(), L"--roots", roots};
    Json printable = Json::array();
    for (const auto& argument : arguments) printable.push_back(fs::path(argument).string());
    evidence["launch"] = {{"arguments", printable}, {"environment", {{"UZP_HEADLESS", "1"}, {"UZP_NO_CACHE", "1"}, {"TEMP", (fixture / "temp").string()}}},
                          {"transport", "stdio, CREATE_NO_WINDOW, kill-on-close Job Object, implicit writer lease"}};
    save();

    // One connector per hidden instance: the same package, the same roots, a ledger of its own per instance name.
    const auto connector_for = [&](const std::wstring& instance, std::vector<std::wstring> extra = {}) {
        return [=]() -> std::unique_ptr<Transport> {
            StdioOptions options;
            options.executable = exe;
            options.arguments = arguments;
            if (instance != L"a") options.arguments[5] = (fixture / (L"ledger-" + instance + L".sqlite3")).wstring();
            options.arguments.insert(options.arguments.end(), extra.begin(), extra.end());
            return spawn_stdio(options);
        };
    };
    auto client_ptr = std::make_unique<Client>(connector_for(L"a"), fixture / "journal.json");
    Client& client = *client_ptr;
    client.set_request_timeout(std::chrono::seconds(60));
    bool ok = true;
    long long revision_before_close = -1;
    fs::path exported_png;  // the BaseColor PNG of step 7, compared with the capture of step 7d
    const auto last_record = [&]() -> const MutationRecord& { return client.journal().records().back(); };
    const auto record_json = [&](const MutationRecord& record) {
        return Json{{"tool", record.tool}, {"idempotency_key", record.idempotency_key}, {"expected_revision", record.expected_revision},
                    {"state", record.state}, {"outcome", record.outcome}};
    };
    try {
        const Handshake& hs = client.connect();
        std::ofstream(fixture / "raw-tools-list.json") << hs.tools.dump(1);
        std::ofstream(fixture / "raw-status.json") << hs.status.dump(1);
        std::ofstream(fixture / "raw-capability-resource.json") << hs.capability_resource.dump(1);
        evidence["negotiation"] = {{"protocol", hs.protocol_version}, {"server", hs.server_info}, {"profile", hs.profile},
                                   {"capabilities", hs.capabilities}};
        const Json project = hs.status.value("project", Json::object());
        const bool empty = project.value("project_uuid", Json()).is_null() && project.value("path", Json()).is_null() &&
                           hs.status.value("revision", Json()).is_null();
        step("0_admission_empty", empty, {{"status", hs.status}});
        if (!empty) throw ClientError("project_mismatch", "a project is already open; nothing is created");

        // 1. project_create
        const Json create_args{{"mesh", mesh.string()}, {"settings", {{"default_texture_resolution", 256}}}, {"wait", true}};
        evidence["schema_differences"]["project_create"] = schema_difference(hs, "project_create", create_args);
        try {
            const Json reply = client.create_project(create_args, std::chrono::seconds(90));
            const Json status = client.status();
            const bool pass = !client.bound_project().empty() && open_project_uuid_of(status) == client.bound_project() &&
                              status.value("revision", Json()).is_number_integer();
            step("1_project_create", pass, {{"record", record_json(last_record())}, {"status", status}});
            ok = ok && pass;
        } catch (const std::exception& error) {
            step("1_project_create", false, {{"failure", failure(error)}, {"journal", client.journal().records().empty() ? Json() : record_json(last_record())}});
            throw;
        }

        // 2. set_list
        Json set_name;
        try {
            const Json sets = client.call("set_list", Json::object());
            const Json list = sets.value("result", Json::object()).value("texture_sets", Json::array());
            bool pass = list.is_array() && list.size() == 1;
            if (pass) set_name = list[0].value("name", Json());
            pass = pass && set_name == "uzp_plane";
            step("2_set_list", pass, {{"reply", sets}});
            ok = ok && pass;
        } catch (const std::exception& error) {
            step("2_set_list", false, {{"failure", failure(error)}});
            ok = false;
        }

        // 3. layer_insert + same-key replay + stale refusal
        Json uid;
        const Json layer_args{{"kind", "fill"}, {"name", "ToolboxLiveRed"}, {"params", {{"active_channels", {"BaseColor"}}}}};
        evidence["schema_differences"]["layer_insert"] = schema_difference(hs, "layer_insert", layer_args);
        try {
            const long long before = client.status().value("revision", 0LL);
            const Json reply = client.mutate("layer_insert", layer_args);
            const MutationRecord first = last_record();
            const Json returned = reply.value("result", Json::object()).value("returned", Json::object());
            const Json node = returned.is_object() ? returned.value("node", Json()) : Json();
            uid = node.is_object() ? node.value("uid", Json()) : node;
            const long long after = client.status().value("revision", 0LL);
            const bool inserted = !uid.is_null() && after == before + 1;
            step("3a_layer_insert", inserted, {{"record", record_json(first)}, {"revision_before", before}, {"revision_after", after}, {"uid", uid}});

            // Replay: the SAME persisted key, original expected revision and arguments, resent through retry().
            client.journal().find(first.idempotency_key)->state = "pending";
            const Json replay = client.retry(first.idempotency_key);
            const Json replay_returned = replay.value("result", Json::object()).value("returned", Json::object());
            const Json replay_node = replay_returned.is_object() ? replay_returned.value("node", Json()) : Json();
            const Json replay_uid = replay_node.is_object() ? replay_node.value("uid", Json()) : replay_node;
            const long long after_replay = client.status().value("revision", 0LL);
            const bool replayed = replay_uid == uid && after_replay == after;
            step("3b_same_key_replay", replayed, {{"reply", replay}, {"revision_after_replay", after_replay}});

            const std::string stale = error_code([&] { client.mutate("layer_insert", layer_args, first.expected_revision); });
            const Json layers = client.call("layer_list", Json::object());
            const long long after_stale = client.status().value("revision", 0LL);
            const bool refused = stale == "stale_revision" && after_stale == after;
            step("3c_stale_revision", refused, {{"code", stale}, {"record", record_json(last_record())}, {"revision_after_stale", after_stale},
                                                {"layer_list", layers}});
            ok = ok && inserted && replayed && refused;
        } catch (const std::exception& error) {
            step("3_layer_insert", false, {{"failure", failure(error)}});
            ok = false;
        }

        // 4. source_set red
        if (!uid.is_null()) {
            const Json source_args{{"uid", uid}, {"channel", "BaseColor"},
                                   {"source", {{"kind", "uniform_color"}, {"color", {1, 0, 0}}, {"color_space", "sRGB"}}}};
            evidence["schema_differences"]["source_set"] = schema_difference(hs, "source_set", source_args);
            try {
                client.mutate("source_set", source_args);
                const Json layers = client.call("layer_list", Json::object());
                step("4_source_set", last_record().state == "committed", {{"record", record_json(last_record())}, {"layer_list", layers}});
                ok = ok && last_record().state == "committed";
            } catch (const std::exception& error) {
                step("4_source_set", false, {{"failure", failure(error)}});
                ok = false;
            }
        }

        // 5. project_save_as
        const fs::path saved = fixture / "projects" / "plane.uzp";
        std::string saved_hash;
        try {
            const std::string uuid = client.bound_project();
            client.save_as(saved, {{"wait", true}});
            const Json status = client.status();
            saved_hash = file_sha256(saved);
            const bool pass = fs::exists(saved) && open_project_uuid_of(status) == uuid;
            step("5_project_save_as", pass, {{"record", record_json(last_record())}, {"status", status}, {"sha256", saved_hash},
                                             {"bytes", fs::exists(saved) ? static_cast<long long>(fs::file_size(saved)) : -1}});
            ok = ok && pass;
        } catch (const std::exception& error) {
            step("5_project_save_as", false, {{"failure", failure(error)}});
            ok = false;
        }

        // 5b. Map transfer: two synthetic mesh maps bound through set_mesh_maps, read back by hash from resource_list.
        const fs::path ao_png = fixture / "resources" / "toolbox_ao.png";
        const fs::path id_png = fixture / "resources" / "toolbox_id.png";
        write_grey16_png(ao_png, 256, 256, [](std::uint32_t x, std::uint32_t) { return static_cast<std::uint16_t>(x * 257); });
        write_rgb8_png(id_png, 256, 256, [](std::uint32_t x, std::uint32_t) {
            return x < 128 ? std::array<std::uint8_t, 3>{255, 0, 0} : std::array<std::uint8_t, 3>{0, 255, 0};
        });
        evidence["schema_differences"]["set_mesh_maps"] =
            schema_difference(hs, "set_mesh_maps", {{"texture_set", "uzp_plane"}, {"maps", {{"AO", {{"path", ao_png.string()}}}}}});
        try {
            const TransferReport maps = client.set_mesh_maps("uzp_plane", {{"AO", ao_png}, {"ID", id_png}});
            Json files = Json::array();
            for (const auto& f : maps.files)
                files.push_back({{"key", f.key}, {"path", f.path}, {"sha256", f.sha256}, {"width", f.width}, {"height", f.height},
                                 {"bit_depth", f.bit_depth}, {"found", f.found}, {"bound", f.bound}, {"entry", f.entry}});
            step("5b_set_mesh_maps", maps.verified, {{"record", record_json(last_record())}, {"reply", maps.reply}, {"files", files},
                                                      {"readback_tool", maps.readback_tool}, {"readback", maps.readback}, {"resource_list", maps.resources},
                                                      {"mismatches", maps.mismatches}, {"committed_revision", maps.committed_revision}});
            ok = ok && maps.verified;
        } catch (const std::exception& error) {
            step("5b_set_mesh_maps", false, {{"failure", failure(error)}});
            ok = false;
        }

        // 5c. Recipe sync: the painter_layer_stack.py stack through sync_stack, every node read back from layer_list.
        const fs::path masks_dir = fixture / "resources" / "masks";
        write_grey8_png(masks_dir / "M_left.png", 256, 256, [](std::uint32_t x, std::uint32_t) { return x < 128 ? std::uint8_t(255) : std::uint8_t(0); });
        write_rgb8_png(masks_dir / "T_base.png", 256, 256, [](std::uint32_t, std::uint32_t) { return std::array<std::uint8_t, 3>{0, 255, 0}; });
        Json stack = recipe_stack();
        stack["layers"].erase(1);  // one masked uniform layer: blue on the left half over the red fill
        RecipeSyncOptions sync_options;
        sync_options.resource_prefix = "tb_";
        sync_options.resource_group = "toolbox";
        sync_options.keep_visible = {"ToolboxLiveRed"};
        evidence["schema_differences"]["sync_stack"] =
            schema_difference(hs, "sync_stack", {{"stack_json", stack}, {"masks_dir", masks_dir.string()}, {"resource_prefix", "tb_"},
                                                 {"resource_group", "toolbox"}, {"keep_visible", Json::array({"ToolboxLiveRed"})}});
        bool synced_ok = false;
        try {
            const RecipeSyncReport synced = client.sync_recipe(stack, masks_dir, sync_options);
            Json masks = Json::array();
            for (const auto& f : synced.masks) masks.push_back({{"key", f.key}, {"sha256", f.sha256}, {"bit_depth", f.bit_depth}});
            Json tree;
            try {
                tree = client.call("snapshot_layer_tree", Json::object());
            } catch (const std::exception& error) {
                tree = failure(error);
            }
            synced_ok = synced.verified;
            step("5c_sync_recipe", synced.verified,
                 {{"record", record_json(last_record())}, {"recipe_sha256", synced.recipe_sha256}, {"masks", masks},
                  {"expected_revision", synced.expected_revision}, {"committed_revision", synced.committed_revision}, {"reply", synced.reply},
                  {"expected_names", synced.expected_names}, {"missing_names", synced.missing_names}, {"mismatches", synced.mismatches},
                  {"nodes_checked", synced.nodes_checked}, {"layer_list", synced.layers_after}, {"layer_tree", tree}});
            ok = ok && synced.verified;
            // The same recipe with the revision it was built on is stale now: refused, nothing changed.
            const long long before_stale = client.status().value("revision", 0LL);
            const std::string code = error_code([&] { client.sync_recipe(stack, masks_dir, sync_options, synced.expected_revision); });
            const long long after_stale = client.status().value("revision", 0LL);
            const bool refused = code == "stale_revision" && after_stale == before_stale;
            step("5d_sync_recipe_stale", refused, {{"code", code}, {"record", record_json(last_record())}, {"revision", after_stale}});
            ok = ok && refused;
        } catch (const std::exception& error) {
            step("5c_sync_recipe", false, {{"failure", failure(error)}});
            ok = false;
        }

        // 6-7. export dry run, then the real export
        const fs::path export_dir = fixture / "exports" / "red";
        const Json config{
            {"exportPath", export_dir.generic_string()},
            {"defaultExportPreset", "toolbox-basecolor"},
            {"exportPresets", {{{"name", "toolbox-basecolor"},
                                {"maps", {{{"fileName", "$textureSet_BaseColor"},
                                           {"channels", {{{"destChannel", "R"}, {"srcChannel", "R"}, {"srcMapType", "documentMap"}, {"srcMapName", "baseColor"}},
                                                         {{"destChannel", "G"}, {"srcChannel", "G"}, {"srcMapType", "documentMap"}, {"srcMapName", "baseColor"}},
                                                         {{"destChannel", "B"}, {"srcChannel", "B"}, {"srcMapType", "documentMap"}, {"srcMapName", "baseColor"}}}}}}}}}},
            {"exportList", {{{"rootPath", "uzp_plane"}}}},
            {"exportParameters", {{{"parameters", {{"fileFormat", "png"}, {"bitDepth", "16"}, {"dithering", false}, {"paddingAlgorithm", "passthrough"}}}}}}};
        evidence["schema_differences"]["export"] = schema_difference(hs, "export", {{"config", config}, {"dry_run", true}, {"wait", true}});
        try {
            client.mutate_and_wait("export", {{"config", config}, {"dry_run", true}, {"wait", true}}, std::chrono::seconds(60));
            const bool no_png = !fs::exists(export_dir) || fs::is_empty(export_dir);
            step("6_export_dry_run", last_record().state == "committed" && no_png, {{"record", record_json(last_record())}, {"no_png_yet", no_png}});
            ok = ok && last_record().state == "committed" && no_png;
        } catch (const std::exception& error) {
            step("6_export_dry_run", false, {{"failure", failure(error)}});
            ok = false;
        }
        try {
            client.mutate_and_wait("export", {{"config", config}, {"wait", true}}, std::chrono::seconds(90));
            Json pngs = Json::array();
            bool pass = last_record().state == "committed";
            // Map precision: with the synced recipe on top, the left half is the recipe's blue (its 8-bit mask is
            // white there) and the right half the red fill kept visible; both are exact 16-bit codes.
            const ExpectedRgb expected = synced_ok
                ? ExpectedRgb([](uint32_t x, uint32_t) { return x < 128 ? std::array<uint16_t, 3>{0, 0, 65535} : std::array<uint16_t, 3>{65535, 0, 0}; })
                : ExpectedRgb([](uint32_t, uint32_t) { return std::array<uint16_t, 3>{65535, 0, 0}; });
            if (fs::exists(export_dir))
                for (const auto& entry : fs::recursive_directory_iterator(export_dir))
                    if (entry.path().extension() == ".png") {
                        pngs.push_back(decode_png_expect(entry.path(), expected));
                        exported_png = entry.path();
                    }
            pass = pass && pngs.size() == 1 && pngs[0].value("pass", false);
            step("7_export", pass, {{"record", record_json(last_record())}, {"expected", synced_ok ? "left blue (masked recipe), right red" : "red"},
                                    {"pngs", pngs}});
            ok = ok && pass;
        } catch (const std::exception& error) {
            step("7_export", false, {{"failure", failure(error)}});
            ok = false;
        }

        // 7d. Texture-space preview (panel decision 2026-11-02, render parity B): capture base_color of the same revision
        // must equal the export texel for texel, every texel of every channel. The capture path must be absolute and
        // inside the project's output root (<fixture>/exports/out; the server refuses any other path).
        try {
            const fs::path capture_path = fixture / "exports" / "out" / "parity" / "base_color.png";
            client.mutate_and_wait("capture", {{"mode", "base_color"}, {"path", capture_path.generic_string()}, {"texture_set", "uzp_plane"}},
                                   std::chrono::seconds(90));
            const fs::path captured = fs::is_regular_file(capture_path) ? capture_path : fs::path{};
            Json observed{{"record", record_json(last_record())}, {"captured", captured.string()}, {"exported", exported_png.string()}};
            bool pass = !captured.empty() && !exported_png.empty();
            if (pass) {
                const auto read16 = [](const fs::path& path, spng_ihdr& ihdr) {
                    std::ifstream in(path, std::ios::binary);
                    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                    spng_ctx* ctx = spng_ctx_new(0);
                    spng_set_png_buffer(ctx, bytes.data(), bytes.size());
                    size_t size = 0;
                    int error = spng_get_ihdr(ctx, &ihdr);
                    if (!error) error = spng_decoded_image_size(ctx, SPNG_FMT_RGBA16, &size);
                    std::vector<uint16_t> pixels(size / 2);
                    if (!error) error = spng_decode_image(ctx, pixels.data(), size, SPNG_FMT_RGBA16, 0);
                    spng_ctx_free(ctx);
                    if (error) pixels.clear();
                    return pixels;
                };
                spng_ihdr a{}, b{};
                const auto cap = read16(captured, a);
                const auto exp = read16(exported_png, b);
                long long differing = 0;
                const bool same_size = !cap.empty() && cap.size() == exp.size() && a.width == b.width && a.height == b.height;
                if (same_size)
                    for (size_t i = 0; i < cap.size(); i += 4)
                        if (cap[i] != exp[i] || cap[i + 1] != exp[i + 1] || cap[i + 2] != exp[i + 2]) ++differing;
                observed["captured_size"] = {a.width, a.height, a.bit_depth};
                observed["exported_size"] = {b.width, b.height, b.bit_depth};
                observed["texels_compared"] = same_size ? static_cast<long long>(cap.size() / 4) : 0LL;
                observed["texels_differing"] = differing;
                observed["captured_sha256"] = file_sha256(captured);
                pass = same_size && differing == 0;
            }
            step("7d_capture_base_color_equals_export", pass, observed);
            ok = ok && pass;
        } catch (const std::exception& error) {
            step("7d_capture_base_color_equals_export", false, {{"failure", failure(error)}});
            ok = false;
        }

        // 7b. Cancellation: a 4096 export started without wait, cancelled at once; the terminal job state decides and
        // the client's classification must agree with it (cancelled before commit => failed; after => unknown;
        // finished => committed). No new generation is published for a cancelled export.
        const fs::path cancel_dir = fixture / "exports" / "cancel";
        try {
            Json big = config;
            big["exportPath"] = cancel_dir.generic_string();
            big["exportParameters"][0]["parameters"]["sizeLog2"] = 12;
            const Json accepted = client.mutate("export", {{"config", big}, {"wait", false}});
            const std::string key = last_record().idempotency_key;
            const std::string job = accepted.value("result", Json::object()).value("job_id", "");
            const Json ack = client.cancel(key);
            const std::string outcome = error_code([&] { client.await_outcome(key, std::chrono::seconds(120)); });
            const Json terminal = client.call("job_status", {{"job_id", job}}).value("result", Json::object());
            const std::string terminal_state = terminal.value("status", "");
            const Json commit = terminal.value("committed", Json());
            const Json job_block = terminal.value("job", Json());
            const std::string stopped = job_block.is_object() ? job_block.value("stopped", "") : "";
            const bool committed_true = (commit.is_object() && commit.value("committed", Json()) == true) || stopped == "after_commit";
            const bool committed_false = (commit.is_object() && commit.value("committed", Json()) == false) || stopped == "before_commit";
            bool consistent = false;
            if (terminal_state == "cancelled" && committed_false) consistent = outcome == "job_failed" && last_record().state == "failed";
            else if (terminal_state == "cancelled") consistent = outcome == "outcome_unknown" && last_record().state == "unknown";
            else if (terminal_state == "succeeded") consistent = outcome.empty() && last_record().state == "committed";
            const bool generation = fs::exists(cancel_dir / "current.json");
            const bool published_rule = terminal_state == "succeeded" ? generation : !generation || committed_true;
            step("7b_cancellation", consistent && published_rule,
                 {{"acknowledgement", ack}, {"client_outcome", outcome.empty() ? "committed" : outcome}, {"record", record_json(last_record())},
                  {"terminal", terminal}, {"generation_published", generation}, {"classification_consistent", consistent}});
            ok = ok && consistent && published_rule;
        } catch (const std::exception& error) {
            step("7b_cancellation", false, {{"failure", failure(error)}});
            ok = false;
        }

        // 7c. Mesh transfer: the same plane at another size reloaded, the certificate read back by the file's hash.
        const fs::path mesh_v2 = fixture / "inputs" / "plane_v2.obj";
        write_plane_obj(mesh_v2, 15.0);
        evidence["schema_differences"]["mesh_reload"] = schema_difference(hs, "mesh_reload", {{"path", mesh_v2.string()}, {"wait", false}});
        try {
            const TransferReport reloaded = client.reload_mesh(mesh_v2, Json::object(), std::chrono::seconds(90));
            Json sets;
            try {
                sets = client.call("set_list", Json::object());
            } catch (const std::exception& error) {
                sets = failure(error);
            }
            step("7c_mesh_reload", reloaded.verified,
                 {{"record", record_json(last_record())}, {"mesh_sha256", reloaded.files.at(0).sha256}, {"reply", reloaded.reply},
                  {"certificate", reloaded.readback}, {"found", reloaded.files.at(0).found}, {"mismatches", reloaded.mismatches}, {"set_list", sets}});
            ok = ok && reloaded.verified;
        } catch (const std::exception& error) {
            step("7c_mesh_reload", false, {{"failure", failure(error)}});
            ok = false;
        }

        // 8. rechecks, a save of everything above, and closing only the bound project. The .uzp is the project's
        // store: every commit after save_as (5b, 5c, 7c) is written into it, so its hash changes by design and is
        // recorded, not required unchanged; the input mesh copy must still hash as copied.
        try {
            const Json status = client.status();
            const bool input_kept = file_sha256(mesh) == evidence["input"]["copy_sha256"].get<std::string>();
            const std::string saved_before_save = file_sha256(saved);
            const bool same_project = open_project_uuid_of(status) == client.bound_project();
            client.require_bound_project_open();
            client.mutate_and_wait("project_save", {{"mode", "full"}}, std::chrono::seconds(60));
            revision_before_close = client.status().value("revision", -1LL);
            client.mutate("project_close", Json::object());
            const Json closed = client.status();
            const bool pass = input_kept && same_project && open_project_uuid_of(closed).empty() && client.bound_project().empty();
            step("8_rechecks_and_close", pass, {{"input_hash_kept", input_kept}, {"saved_sha256_at_save_as", saved_hash},
                                                 {"saved_sha256_before_save", saved_before_save}, {"status_before_close", status},
                                                 {"revision_before_close", revision_before_close}, {"record", record_json(last_record())},
                                                 {"status_after_close", closed}, {"saved_sha256_after_save", file_sha256(saved)}});
            ok = ok && pass;
        } catch (const std::exception& error) {
            step("8_rechecks_and_close", false, {{"failure", failure(error)}});
            ok = false;
        }

        // 9. Revised outside the Toolbox: a second hidden instance (its own ledger and journal) opens the saved project,
        // inserts a layer, saves and closes. The first client reopens it: a mutation built on the revision it knew
        // before closing is refused as stale and changes nothing; one built on the current revision commits.
        try {
            Json outside;
            {
                Client other(connector_for(L"b"), fixture / "journal-b.json");
                other.set_request_timeout(std::chrono::seconds(60));
                other.connect();
                other.mutate_and_wait("project_open", {{"path", saved.string()}, {"wait", false}}, std::chrono::seconds(90));
                const long long opened_at = other.status().value("revision", -1LL);
                other.mutate("layer_insert", {{"kind", "fill"}, {"name", "OutsideEdit"}, {"params", {{"active_channels", {"BaseColor"}}}}});
                const long long edited_at = other.status().value("revision", -1LL);
                other.mutate_and_wait("project_save", {{"mode", "full"}}, std::chrono::seconds(60));
                other.mutate("project_close", Json::object());
                outside = {{"revision_at_open", opened_at}, {"revision_after_edit", edited_at}, {"saved_sha256", file_sha256(saved)},
                           {"status_after_close", other.status()}};
                other.disconnect();
            }
            client.mutate_and_wait("project_open", {{"path", saved.string()}, {"wait", false}}, std::chrono::seconds(90));
            const long long reopened_at = client.status().value("revision", -1LL);
            const std::string stale = error_code([&] {
                client.mutate("layer_insert", {{"kind", "fill"}, {"name", "StaleAfterOutsideEdit"}, {"params", {{"active_channels", {"BaseColor"}}}}},
                              revision_before_close);
            });
            const Json stale_record = record_json(last_record());
            const long long after_stale = client.status().value("revision", -1LL);
            const Json layers = client.call("layer_list", Json::object());
            std::set<std::string> names;
            collect_names_for_test(layers, names);
            const bool stale_absent = !names.count("StaleAfterOutsideEdit") && names.count("OutsideEdit");
            client.mutate("layer_insert", {{"kind", "fill"}, {"name", "FreshAfterOutsideEdit"}, {"params", {{"active_channels", {"BaseColor"}}}}});
            const long long after_fresh = client.status().value("revision", -1LL);
            const bool pass = revision_before_close >= 0 && outside.value("revision_after_edit", -1LL) > outside.value("revision_at_open", -1LL) &&
                              reopened_at > revision_before_close && stale == "stale_revision" && after_stale == reopened_at && stale_absent &&
                              last_record().state == "committed" && after_fresh == reopened_at + 1;
            step("9_outside_edit_stale", pass,
                 {{"outside_client", outside}, {"revision_before_close", revision_before_close}, {"revision_after_reopen", reopened_at},
                  {"stale_code", stale}, {"stale_record", stale_record}, {"revision_after_stale", after_stale}, {"outside_layer_listed", names.count("OutsideEdit") > 0},
                  {"stale_layer_absent", !names.count("StaleAfterOutsideEdit")}, {"fresh_record", record_json(last_record())}, {"revision_after_fresh", after_fresh}});
            ok = ok && pass;
        } catch (const std::exception& error) {
            step("9_outside_edit_stale", false, {{"failure", failure(error)}});
            ok = false;
        }

        // 10. Recovery across a real transport loss: a 4096 export is accepted, then the client (and with it the hidden
        // supervisor) is torn down. A fresh client on the same journal reopens the project and resolves the accepted
        // record by its job id, never by resending it. The terminal classification is whatever the ledger says.
        try {
            const fs::path lost_dir = fixture / "exports" / "lost";
            Json big = config;
            big["exportPath"] = lost_dir.generic_string();
            big["exportParameters"][0]["parameters"]["sizeLog2"] = 12;
            const Json accepted = client.mutate("export", {{"config", big}, {"wait", false}});
            const std::string key = last_record().idempotency_key;
            const std::string job = accepted.value("result", Json::object()).value("job_id", "");
            const size_t records_before = client.journal().records().size();
            client_ptr.reset();  // stdin closed, then the Job Object: the supervisor and its worker are gone
            const int survivors = count_uzpainter_processes(exe);
            Client fresh(connector_for(L"a"), fixture / "journal.json");
            fresh.set_request_timeout(std::chrono::seconds(60));
            fresh.connect();
            const std::string state_before = fresh.journal().find(key)->state;
            fresh.mutate_and_wait("project_open", {{"path", saved.string()}, {"wait", false}}, std::chrono::seconds(90));
            const int sends_before = fresh.sends();
            const std::string code = error_code([&] { fresh.retry(key); });
            const MutationRecord& record = *fresh.journal().find(key);
            Json ledger;
            try {
                ledger = fresh.call("job_status", {{"job_id", job}});
            } catch (const std::exception& error) {
                ledger = failure(error);
            }
            const bool not_resent = fresh.journal().records().size() == records_before + 1 && record.state != "pending" &&
                                    (record.state == "committed" || record.state == "failed" || record.state == "unknown" || record.state == "accepted");
            const bool pass = survivors == 0 && state_before == "accepted" && not_resent;
            step("10_transport_loss_recovery", pass,
                 {{"job_id", job}, {"processes_after_teardown", survivors}, {"state_in_reopened_journal", state_before}, {"retry_code", code.empty() ? "resolved" : code},
                  {"record", record_json(record)}, {"sends_after_reopen", fresh.sends() - sends_before}, {"ledger_job_status", ledger},
                  {"generation_published", fs::exists(lost_dir / "current.json")}});
            ok = ok && pass;
            fresh.mutate("project_close", Json::object());
            fresh.disconnect();
        } catch (const std::exception& error) {
            step("10_transport_loss_recovery", false, {{"failure", failure(error)}});
            ok = false;
        }

        // 11. HTTP lease contention: one hidden instance serving Streamable HTTP with a bearer token; client A holds
        // the lease and creates a project, client B is refused the lease, reads anyway and cannot mutate; after A
        // releases, B acquires and commits.
        try {
            const std::string token = "toolbox-live-" + std::to_string(GetCurrentProcessId());
            Json http_evidence;
            bool pass = false;
            for (int attempt = 0; attempt < 3 && !pass; ++attempt) {
                const int port = 47731 + attempt * 7 + static_cast<int>(GetCurrentProcessId() % 50);
                const std::wstring address = L"127.0.0.1:" + std::to_wstring(port);
                auto server = connector_for(L"http", {L"--mcp-http", address, L"--token", std::wstring(token.begin(), token.end())})();
                HttpOptions options_a{port, token};
                Client a([&] { return connect_http(options_a); }, fixture / "journal-http-a.json");
                Client b([&] { return connect_http(options_a); }, fixture / "journal-http-b.json");
                a.set_request_timeout(std::chrono::seconds(60));
                b.set_request_timeout(std::chrono::seconds(60));
                std::string connect_error;
                const auto start = std::chrono::steady_clock::now();
                bool connected = false;
                while (!connected && std::chrono::steady_clock::now() - start < std::chrono::seconds(20)) {
                    try {
                        a.connect();
                        connected = true;
                    } catch (const std::exception& error) {
                        connect_error = error.what();
                        std::this_thread::sleep_for(std::chrono::milliseconds(250));
                    }
                }
                if (!connected) {
                    http_evidence["attempt_" + std::to_string(attempt)] = {{"port", port}, {"connect_error", connect_error}};
                    server->close();
                    continue;
                }
                a.acquire_lease("toolbox-http-a");
                const fs::path mesh_http = fixture / "inputs" / "plane_http.obj";
                write_plane_obj(mesh_http, 10.0);
                a.create_project({{"mesh", mesh_http.string()}, {"settings", {{"default_texture_resolution", 256}}}, {"wait", false}}, std::chrono::seconds(90));
                b.connect();
                const std::string held = error_code([&] { b.acquire_lease("toolbox-http-b"); });
                Json b_read;
                try {
                    b_read = b.call("set_list", Json::object());
                } catch (const std::exception& error) {
                    b_read = failure(error);
                }
                b.bind_project(a.bound_project());
                const std::string b_refused = error_code([&] {
                    b.mutate("layer_insert", {{"kind", "fill"}, {"name", "HttpB"}, {"params", {{"active_channels", {"BaseColor"}}}}});
                });
                a.mutate("layer_insert", {{"kind", "fill"}, {"name", "HttpA"}, {"params", {{"active_channels", {"BaseColor"}}}}});
                const long long after_a = a.status().value("revision", -1LL);
                a.release_lease();
                const std::string b_acquired = error_code([&] { b.acquire_lease("toolbox-http-b"); });
                const std::string b_commit = error_code([&] {
                    b.mutate("layer_insert", {{"kind", "fill"}, {"name", "HttpB"}, {"params", {{"active_channels", {"BaseColor"}}}}});
                });
                const long long after_b = b.status().value("revision", -1LL);
                // The HTTP project was never saved: closing it discards it explicitly (project_close {discard}).
                const std::string closed = error_code([&] { b.mutate("project_close", {{"discard", true}}); });
                pass = held == "lease_held" && b_read.contains("result") && b_refused == "lease_required" && after_a >= 0 && b_acquired.empty() &&
                       b_commit.empty() && after_b == after_a + 1 && closed.empty();
                http_evidence["attempt_" + std::to_string(attempt)] = {
                    {"port", port}, {"handshake", a.handshake().protocol_version}, {"lease_held_code", held}, {"b_read", b_read},
                    {"b_mutation_without_lease", b_refused}, {"revision_after_a", after_a}, {"b_acquire_after_release", b_acquired.empty() ? "held" : b_acquired},
                    {"b_commit", b_commit.empty() ? "committed" : b_commit}, {"revision_after_b", after_b}, {"close", closed.empty() ? "committed" : closed}};
                a.disconnect();
                b.disconnect();
                server->close();
            }
            // The Job Object kills the serving instance and its worker on close; the process table may lag by a moment.
            const auto gone_start = std::chrono::steady_clock::now();
            int survivors = count_uzpainter_processes(exe);
            while (survivors != 0 && std::chrono::steady_clock::now() - gone_start < std::chrono::seconds(5)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                survivors = count_uzpainter_processes(exe);
            }
            http_evidence["processes_after"] = survivors;
            http_evidence["seconds_until_gone"] = std::chrono::duration<double>(std::chrono::steady_clock::now() - gone_start).count();
            step("11_http_lease_contention", pass && survivors == 0, http_evidence);
            ok = ok && pass;
        } catch (const std::exception& error) {
            step("11_http_lease_contention", false, {{"failure", failure(error)}});
            ok = false;
        }
    } catch (const std::exception& error) {
        evidence["aborted"] = failure(error);
        ok = false;
    }
    const auto close_start = std::chrono::steady_clock::now();
    if (client_ptr) client_ptr->disconnect();
    const double close_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - close_start).count();
    evidence["cleanup"] = {{"close_seconds", close_s},
                           {"shutdown", close_s < 4.9 ? "natural exit after stdin EOF (before the 5 s close timeout)"
                                                      : "Job Object termination after the 5 s close timeout"},
                           {"processes_after", count_uzpainter_processes(exe)}};
    evidence["elapsed_s"] = elapsed();
    evidence["pass"] = ok && evidence["cleanup"]["processes_after"] == 0;
    save();
    std::cout << "evidence: " << (fixture / "evidence.json").string() << "\n";
    return evidence["pass"].get<bool>() ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: uzpainter_client_tests <uzpainter_mock_server.exe>\n"
                     "       uzpainter_client_tests --live <UzPainter.exe> <scratch dir>   (read-only handshake)\n";
        return 2;
    }
    if (std::string(argv[1]) == "--live-workflow" && argc >= 4) return run_live_workflow(argv[2], argv[3]);
    if (std::string(argv[1]) == "--live" && argc >= 4) {
        // Read-only qualification of an installed build: initialize, tools/list, status, capabilities and
        // the capabilities resource. No project is opened and nothing is mutated.
        const fs::path scratch = fs::absolute(argv[3]);
        fs::create_directories(scratch / "out");
        Client client(
            [&] {
                StdioOptions options;
                options.executable = argv[2];
                options.arguments = {L"--output-root", (scratch / "out").wstring(), L"--crash-dir", (scratch / "crashes").wstring(),
                                     L"--ledger", (scratch / "ledger.sqlite3").wstring()};
                return spawn_stdio(options);
            },
            scratch / "journal.json");
        try {
            const Handshake& hs = client.connect();
            nlohmann::json tools = nlohmann::json::object();
            for (const auto& tool : hs.tools) tools[tool.value("name", "")] = client.tool_label(tool.value("name", ""));
            std::cout << nlohmann::json{{"protocol", hs.protocol_version}, {"server", hs.server_info}, {"profile", hs.profile},
                                        {"status", hs.status}, {"capabilities", hs.capabilities}, {"tools", tools},
                                        {"resource_readable", hs.capability_resource.is_object()}}
                             .dump(1)
                      << "\n";
            return 0;
        } catch (const std::exception& error) {
            std::cout << "{\"handshake_error\": " << nlohmann::json(error.what()).dump() << "}\n";
            return 1;
        }
    }
    mock = fs::absolute(argv[1]);
    root = fs::temp_directory_path() / ("uzpainter-client-tests-" + std::to_string(GetCurrentProcessId()));
    fs::remove_all(root);
    fs::create_directories(root);
    const std::vector<std::pair<const char*, std::function<void()>>> tests{
        {"handshake_and_capability_gate", test_handshake_and_capability_gate},
        {"protocol_negotiation", test_protocol_negotiation},
        {"retry_same_pair_after_disconnect", test_retry_same_pair_after_disconnect},
        {"stale_revision", test_stale_revision},
        {"foreign_project_and_sources", test_foreign_project_and_sources},
        {"http_lease", test_http_lease},
        {"export_polling_and_verification", test_export_polling_and_verification},
        {"spawn_cleanup", test_spawn_cleanup},
        {"transport_bounds", test_transport_bounds},
        {"png_decode", test_png_decode},
        {"journal_ownership", test_journal_ownership},
        {"retry_project_identity", test_retry_project_identity},
        {"admission_and_validation", test_admission_and_validation},
        {"poll_deadline", test_poll_deadline},
        {"png_limits", test_png_limits},
        {"http_absolute_deadline", test_http_absolute_deadline},
        {"write_timeout_race", test_write_timeout_race},
        {"generic_save_as_and_journal", test_generic_save_as_and_journal},
        {"ambiguous_reply_keeps_key", test_ambiguous_reply_keeps_key},
        {"live_status_shape_and_labels", test_live_status_shape_and_labels},
        {"async_outcomes", test_async_outcomes},
        {"long_operations", test_long_operations},
        {"job_result_and_recovery", test_job_result_and_recovery},
        {"dribble_repeated", test_dribble_repeated},
        {"transfer_and_sync", test_transfer_and_sync},
        {"cancellation", test_cancellation},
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
