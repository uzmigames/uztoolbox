#include "uzasset/jobs.hpp"
#include "uzasset/gltf_import.hpp"
#include "uzasset/operations.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <deque>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <thread>
#include <vector>

#pragma comment(lib, "bcrypt.lib")

namespace uzasset {
namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;

constexpr std::uint64_t kMaxInputBytes = 64ull << 20;
constexpr std::uint32_t kMaxJsonChunk = 16u << 20;
constexpr std::uint64_t kMaxReportBytes = 64ull << 20;
constexpr std::size_t kMaxTreeFiles = 512;              // referenced files per source tree
constexpr std::uint64_t kMaxTreeBytes = 256ull << 20;   // bytes of the referenced files per source tree
constexpr DWORD kPollMs = 100;

const std::set<std::string> kTerminal{"succeeded", "failed", "cancelled"};
const std::set<std::string> kStates{"queued", "running", "cancel_requested", "succeeded", "failed", "cancelled"};

std::int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

[[noreturn]] void bad(int status, const char* code, const std::string& message) {
    throw ServiceError(status, code, message);
}

struct Handle {
    HANDLE h{nullptr};
    Handle() = default;
    explicit Handle(HANDLE value) : h(value == INVALID_HANDLE_VALUE ? nullptr : value) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& other) noexcept : h(other.h) { other.h = nullptr; }
    Handle& operator=(Handle&& other) noexcept {
        if (this != &other) { reset(); h = other.h; other.h = nullptr; }
        return *this;
    }
    ~Handle() { reset(); }
    void reset() { if (h) CloseHandle(h); h = nullptr; }
    explicit operator bool() const { return h != nullptr; }
};

std::string hex(const unsigned char* bytes, std::size_t size) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(size * 2);
    for (std::size_t i = 0; i < size; ++i) {
        out.push_back(digits[bytes[i] >> 4]);
        out.push_back(digits[bytes[i] & 15]);
    }
    return out;
}

bool is_hex(const std::string& value, std::size_t size) {
    return value.size() == size && std::all_of(value.begin(), value.end(),
        [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

bool valid_id(const std::string& id) { return is_hex(id, 32); }

std::string random_id() {
    unsigned char bytes[16];
    if (BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
        throw std::runtime_error("Secure random generator unavailable");
    return hex(bytes, sizeof(bytes));
}

class Sha256 {
public:
    Sha256() {
        if (BCryptOpenAlgorithmProvider(&alg_, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0 ||
            BCryptCreateHash(alg_, &hash_, nullptr, 0, nullptr, 0, 0) < 0) {
            close();
            throw std::runtime_error("SHA256 unavailable");
        }
    }
    ~Sha256() { close(); }
    void update(const unsigned char* data, std::size_t size) {
        if (BCryptHashData(hash_, const_cast<PUCHAR>(data), static_cast<ULONG>(size), 0) < 0)
            throw std::runtime_error("SHA256 failed");
    }
    std::string finish() {
        unsigned char value[32];
        if (BCryptFinishHash(hash_, value, sizeof(value), 0) < 0) throw std::runtime_error("SHA256 failed");
        return hex(value, sizeof(value));
    }
private:
    void close() {
        if (hash_) BCryptDestroyHash(hash_);
        if (alg_) BCryptCloseAlgorithmProvider(alg_, 0);
        hash_ = nullptr;
        alg_ = nullptr;
    }
    BCRYPT_ALG_HANDLE alg_{nullptr};
    BCRYPT_HASH_HANDLE hash_{nullptr};
};

bool is_reparse(const fs::path& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT);
}

// Every existing component below base (inclusive of the target) must be a plain entry.
bool has_reparse_below(const fs::path& base, const fs::path& relative) {
    fs::path current = base;
    if (is_reparse(current)) return true;
    for (const auto& part : relative) {
        current /= part;
        if (is_reparse(current)) return true;
    }
    return false;
}

bool path_prefix(const fs::path& parent, const fs::path& child, bool include_same) {
    auto p = parent.begin(), c = child.begin();
    for (; p != parent.end(); ++p, ++c) {
        if (c == child.end()) return false;
        const auto left = p->wstring(), right = c->wstring();
        if (CompareStringOrdinal(left.c_str(), static_cast<int>(left.size()), right.c_str(),
                                 static_cast<int>(right.size()), TRUE) != CSTR_EQUAL) return false;
    }
    return include_same || c != child.end();
}

bool within(const fs::path& parent, const fs::path& child) { return path_prefix(parent, child, false); }

bool same_or_within(const fs::path& parent, const fs::path& child) {
    return path_prefix(parent, child, true);
}

fs::path final_path(HANDLE handle) {
    const DWORD size = GetFinalPathNameByHandleW(handle, nullptr, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!size) throw std::runtime_error("Cannot resolve opened path");
    std::wstring path(size, L'\0');
    const DWORD written = GetFinalPathNameByHandleW(handle, path.data(), size, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (!written || written >= size) throw std::runtime_error("Cannot resolve opened path");
    path.resize(written);
    return fs::path(path);
}

fs::path final_directory(const fs::path& path) {
    Handle directory(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!directory) throw std::runtime_error("Cannot open configured directory");
    return final_path(directory.h);
}

// Nesting is bounded by a linear scan before a plain parse: the parse callback cost 3.2 s of service CPU on the 8 MB
// report of one asset.inspect job (73 ms without it).
Json parse_bounded(const std::string& text) {
    if (json_nesting_exceeds(text.data(), text.size(), 32)) bad(422, "json_depth_limit", "JSON nesting exceeds limit");
    return Json::parse(text, nullptr, false);
}

std::string text_hash(const std::string& text) {
    Sha256 sha;
    sha.update(reinterpret_cast<const unsigned char*>(text.data()), text.size());
    return sha.finish();
}

std::string read_small(const fs::path& path, std::uint64_t limit) {
    Handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!file) throw std::runtime_error("Cannot open store file");
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.h, &size) || size.QuadPart < 0 || static_cast<std::uint64_t>(size.QuadPart) > limit)
        throw std::runtime_error("Store file has an invalid size");
    std::string data(static_cast<std::size_t>(size.QuadPart), '\0');
    std::size_t done = 0;
    while (done < data.size()) {
        DWORD got = 0;
        const DWORD want = static_cast<DWORD>(std::min<std::size_t>(data.size() - done, 1u << 20));
        if (!ReadFile(file.h, data.data() + done, want, &got, nullptr) || got == 0)
            throw std::runtime_error("Cannot read store file");
        done += got;
    }
    return data;
}

void write_all(HANDLE file, const char* data, std::size_t size) {
    std::size_t done = 0;
    while (done < size) {
        DWORD wrote = 0;
        const DWORD want = static_cast<DWORD>(std::min<std::size_t>(size - done, 1u << 20));
        if (!WriteFile(file, data + done, want, &wrote, nullptr) || wrote == 0)
            throw std::runtime_error("Cannot write store file");
        done += wrote;
    }
}

// Durable replace in the same directory: write a new temporary file, flush, then rename over the target.
void atomic_write(const fs::path& target, const std::string& data) {
    const fs::path temp = target.parent_path() / (target.filename().wstring() + L"." + fs::path(random_id()).wstring() + L".tmp");
    {
        Handle file(CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!file) throw std::runtime_error("Cannot create store file");
        try {
            write_all(file.h, data.data(), data.size());
            if (!FlushFileBuffers(file.h)) throw std::runtime_error("Cannot flush store file");
        } catch (...) {
            file.reset();
            DeleteFileW(temp.c_str());
            throw;
        }
    }
    if (!MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temp.c_str());
        throw std::runtime_error("Cannot publish store file");
    }
}

// Appends one line durably (opened for append only, flushed); used for the store's retention log.
void append_line(const fs::path& target, const std::string& line) {
    Handle file(CreateFileW(target.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) throw std::runtime_error("Cannot open store log");
    write_all(file.h, line.data(), line.size());
    if (!FlushFileBuffers(file.h)) throw std::runtime_error("Cannot flush store log");
}

// ---- request validation ----

std::int64_t integer_field(const Json& value, const char* name, std::int64_t low, std::int64_t high) {
    if (!value.is_number_integer()) bad(400, "invalid_request", std::string(name) + " must be an integer");
    if (value.is_number_unsigned()) {
        const auto u = value.get<std::uint64_t>();
        if (u < static_cast<std::uint64_t>(low) || u > static_cast<std::uint64_t>(high))
            bad(422, "invalid_value", std::string(name) + " is out of range");
        return static_cast<std::int64_t>(u);
    }
    const auto v = value.get<std::int64_t>();
    if (v < low || v > high) bad(422, "invalid_value", std::string(name) + " is out of range");
    return v;
}

const std::string& string_field(const Json& value, const char* name) {
    if (!value.is_string()) bad(400, "invalid_request", std::string(name) + " must be a string");
    return value.get_ref<const std::string&>();
}

void only_keys(const Json& object, const std::set<std::string>& allowed, const char* where) {
    for (const auto& item : object.items())
        if (!allowed.count(item.key())) bad(400, "invalid_request", std::string("Unknown field in ") + where + ": " + item.key());
}

bool valid_key(const std::string& key) {
    return !key.empty() && key.size() <= 64 && std::all_of(key.begin(), key.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    });
}

std::wstring widen(const std::string& text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) bad(400, "invalid_request", "input is not valid UTF-8");
    std::wstring out(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), out.data(), size);
    return out;
}

// Every '/'-separated segment is a plain name: not empty, '.', '..', and without a trailing dot or space.
bool canonical_segments(const std::string& path, bool reject_devices) {
    std::size_t start = 0;
    while (true) {
        const auto end = path.find('/', start);
        const auto part = path.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (part.empty() || part == "." || part == ".." || part.back() == '.' || part.back() == ' ') return false;
        if (reject_devices) {  // CON, PRN, AUX, NUL, COM0-9 and LPT0-9 open devices, with or without an extension
            std::string stem = part.substr(0, part.find('.'));
            std::transform(stem.begin(), stem.end(), stem.begin(), [](char c) { return char(std::toupper(static_cast<unsigned char>(c))); });
            if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" ||
                (stem.size() == 4 && (stem.rfind("COM", 0) == 0 || stem.rfind("LPT", 0) == 0) && stem[3] >= '0' && stem[3] <= '9'))
                return false;
        }
        if (end == std::string::npos) return true;
        start = end + 1;
    }
}

// A file referenced inside a source tree: relative, '/'-separated, canonical segments, no drive, stream or device.
bool canonical_tree_path(const std::string& path) {
    return !path.empty() && path.size() <= 1024 && path.front() != '/' && path.find('\\') == std::string::npos &&
           path.find(':') == std::string::npos && path.find('\0') == std::string::npos && canonical_segments(path, true);
}

// Canonical relative input: forward slashes, no empty, '.', '..', drive or stream components, a file with the
// extension of the source kind (.glb, or .json for a JSON source).
const std::string& canonical_input(const Json& value, const std::string& kind) {
    const auto& input = string_field(value, "input");
    if (input.empty() || input.size() > 1024) bad(422, "invalid_input", "input must be a relative path");
    if (input.find('\\') != std::string::npos || input.find(':') != std::string::npos || input.front() == '/' ||
        input.find('\0') != std::string::npos)
        bad(422, "invalid_input", "input must be a canonical relative path with '/' separators");
    if (!canonical_segments(input, false)) bad(422, "invalid_input", "input must be a canonical relative path");
    const std::string wanted = "." + kind;
    const std::string message = "Only " + wanted + " input is accepted for this source";
    if (input.size() <= wanted.size()) bad(422, "invalid_input", message);
    std::string ext = input.substr(input.size() - wanted.size());
    std::transform(ext.begin(), ext.end(), ext.begin(), [](char c) { return char(std::tolower(static_cast<unsigned char>(c))); });
    if (ext != wanted) bad(422, "invalid_input", message);
    widen(input);
    return input;
}

// Windows names compare case-insensitively: the key of a path in a tree snapshot ('/' separators).
std::wstring fold(std::wstring text) {
    CharUpperBuffW(text.data(), static_cast<DWORD>(text.size()));
    return text;
}
std::wstring fold(const std::string& text) { return fold(widen(text)); }

std::string utf8_name(const fs::path& path) {
    const auto text = path.u8string();
    return std::string(reinterpret_cast<const char*>(text.data()), text.size());
}

std::string source_hash(const Json& value) {
    auto sha = string_field(value, "source_sha256");
    std::transform(sha.begin(), sha.end(), sha.begin(), [](char c) { return (c >= 'A' && c <= 'F') ? char(c - 'A' + 'a') : c; });
    if (!is_hex(sha, 64)) bad(422, "invalid_value", "source_sha256 must be 64 hexadecimal characters");
    return sha;
}

// One source of a request: its declared name, canonical relative input and expected hash.
struct SourceRef {
    std::string name, input, sha256, kind;
    std::wstring snapshot() const { return widen(name) + L"." + widen(kind); }  // input.glb for single-source operations
};

// Test hook: UZASSET_TEST_FAULT=after_outputs|after_report ends the service process at that publication step, so
// the integration tests can prove that recovery withdraws a partial publication. Unset in normal use.
void fault_point(const char* step) {
    wchar_t value[32]{};
    const DWORD n = GetEnvironmentVariableW(L"UZASSET_TEST_FAULT", value, 32);
    if (n == 0 || n >= 32) return;
    std::wstring wanted(value, n), here;
    for (const char* c = step; *c; ++c) here.push_back(static_cast<wchar_t>(*c));
    if (wanted == here) TerminateProcess(GetCurrentProcess(), 86);
}

// Test hook: UZASSET_TEST_FAULT=pause_before_publish holds a finished job for 3 s before its revision check, so the
// tests can change a live source or a referenced file between the snapshot and the publication.
void fault_pause(const char* step) {
    wchar_t value[32]{};
    const DWORD n = GetEnvironmentVariableW(L"UZASSET_TEST_FAULT", value, 32);
    if (n == 0 || n >= 32) return;
    std::wstring wanted(value, n), here;
    for (const char* c = step; *c; ++c) here.push_back(static_cast<wchar_t>(*c));
    if (wanted == here) Sleep(3000);
}

// Test hook: UZASSET_TEST_FAULT=succeeded_receipt makes the succeeded-receipt commit throw (a failing disk write), so
// the tests can prove the published outputs and report are withdrawn at once, not only on the next start.
void fault_throw(const char* step) {
    wchar_t value[32]{};
    const DWORD n = GetEnvironmentVariableW(L"UZASSET_TEST_FAULT", value, 32);
    if (n == 0 || n >= 32) return;
    std::wstring wanted(value, n), here;
    for (const char* c = step; *c; ++c) here.push_back(static_cast<wchar_t>(*c));
    if (wanted == here) throw std::runtime_error("Injected receipt commit failure");
}

std::vector<SourceRef> source_refs(const Json& normalized) {
    const ops::Descriptor& descriptor = *ops::find(normalized.at("operation").get<std::string>());
    if (normalized.contains("input"))
        return {{"input", normalized.at("input").get<std::string>(), normalized.at("source_sha256").get<std::string>(),
                 ops::source_kind(descriptor, 0)}};
    std::vector<SourceRef> out;
    for (std::size_t i = 0; i < descriptor.sources.size(); ++i) {
        const auto& s = normalized.at("sources").at(descriptor.sources[i]);
        out.push_back({descriptor.sources[i], s.at("input").get<std::string>(), s.at("source_sha256").get<std::string>(),
                       ops::source_kind(descriptor, i)});
    }
    return out;
}

// Single-source operations take input + source_sha256; multi-source ones (bake.normal_ao) take
// sources: {name: {input, source_sha256}} with exactly the declared names. Options follow the registry.
Json normalize_request(const Json& request) {
    if (!request.is_object()) bad(400, "invalid_request", "Request must be a JSON object");
    only_keys(request, {"schema_version", "operation", "operation_version", "input", "source_sha256", "sources",
        "idempotency_key", "timeout_ms", "options", "expected_revision"}, "request");
    for (const char* name : {"schema_version", "operation", "operation_version", "idempotency_key"})
        if (!request.contains(name)) bad(400, "invalid_request", std::string("Missing field: ") + name);
    if (integer_field(request.at("schema_version"), "schema_version", 1, 1) != 1) bad(422, "invalid_value", "schema_version");
    const auto& operation = string_field(request.at("operation"), "operation");
    const ops::Descriptor* descriptor = ops::find(operation);
    if (!descriptor) bad(422, "unsupported_operation", "Unknown operation; GET /v1/operations lists the registry");
    if (integer_field(request.at("operation_version"), "operation_version", 1, 1000000) != descriptor->version)
        bad(422, "unsupported_operation_version", "operation_version is not supported");
    // Sources that reference other files (a reference package, an assembly with part meshes) need a snapshot of
    // their whole tree; the store copies it when the operation enumerates its files, and refuses it otherwise.
    if (std::find(descriptor->capabilities.begin(), descriptor->capabilities.end(), "requires_tree_snapshot") !=
            descriptor->capabilities.end() && !descriptor->tree)
        bad(422, "unsupported_source_tree",
            "This operation reads files referenced by its sources; the job store snapshots single files only. "
            "Run it with 'UzAsset3D op " + operation + "'.");
    const auto& key = string_field(request.at("idempotency_key"), "idempotency_key");
    if (!valid_key(key)) bad(422, "invalid_value", "idempotency_key must be 1..64 of A-Z a-z 0-9 _ -");
    std::int64_t timeout = 30000;
    if (request.contains("timeout_ms")) timeout = integer_field(request.at("timeout_ms"), "timeout_ms", 1, 300000);
    Json options;
    try {
        options = ops::normalize_parameters(operation, request.contains("options") ? request.at("options") : Json::object());
    } catch (const ops::ParameterError& error) {
        if (error.kind == ops::ParameterError::Kind::range) bad(422, "invalid_value", error.what());
        bad(400, "invalid_request", error.what());
    }
    Json out{{"schema_version", 1}, {"operation", operation}, {"operation_version", descriptor->version},
        {"idempotency_key", key}, {"timeout_ms", timeout}, {"options", options}};
    // An asset's revision is the SHA-256 of its bytes. "pinned" (the default, omitted from the normalized request so
    // receipts written before this field stay valid) runs on the snapshot whatever happens to the live source;
    // "current" also requires every live source to still hold its pinned revision when the result is published.
    if (request.contains("expected_revision")) {
        const auto& mode = string_field(request.at("expected_revision"), "expected_revision");
        if (mode != "pinned" && mode != "current")
            bad(422, "invalid_value", "expected_revision must be \"pinned\" or \"current\"");
        if (mode == "current") out["expected_revision"] = "current";
    }
    if (descriptor->sources == std::vector<std::string>{"input"}) {
        if (request.contains("sources")) bad(400, "invalid_request", "This operation takes input and source_sha256");
        for (const char* name : {"input", "source_sha256"})
            if (!request.contains(name)) bad(400, "invalid_request", std::string("Missing field: ") + name);
        out["input"] = canonical_input(request.at("input"), ops::source_kind(*descriptor, 0));
        out["source_sha256"] = source_hash(request.at("source_sha256"));
        return out;
    }
    if (request.contains("input") || request.contains("source_sha256"))
        bad(400, "invalid_request", "This operation takes sources");
    if (!request.contains("sources")) bad(400, "invalid_request", "Missing field: sources");
    const auto& given = request.at("sources");
    if (!given.is_object()) bad(400, "invalid_request", "sources must be an object");
    only_keys(given, std::set<std::string>(descriptor->sources.begin(), descriptor->sources.end()), "sources");
    Json sources = Json::object();
    for (std::size_t i = 0; i < descriptor->sources.size(); ++i) {
        const std::string& name = descriptor->sources[i];
        if (!given.contains(name)) bad(400, "invalid_request", "Missing source: " + name);
        const auto& source = given.at(name);
        if (!source.is_object()) bad(400, "invalid_request", "Each source must be an object");
        only_keys(source, {"input", "source_sha256"}, "source");
        for (const char* field : {"input", "source_sha256"})
            if (!source.contains(field)) bad(400, "invalid_request", std::string("Missing source field: ") + field);
        sources[name] = {{"input", canonical_input(source.at("input"), ops::source_kind(*descriptor, i))},
                         {"source_sha256", source_hash(source.at("source_sha256"))}};
    }
    out["sources"] = std::move(sources);
    return out;
}

// Self-contained GLB: header, bounded JSON chunk, no external buffer or image URIs.
void check_glb(const fs::path& path, std::uint64_t file_size) {
    Handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) throw std::runtime_error("Cannot open snapshot");
    unsigned char header[20];
    DWORD got = 0;
    if (!ReadFile(file.h, header, sizeof(header), &got, nullptr) || got != sizeof(header))
        bad(422, "invalid_glb", "Input is not a GLB file");
    auto u32 = [&](int at) {
        return std::uint32_t(header[at]) | std::uint32_t(header[at + 1]) << 8 |
               std::uint32_t(header[at + 2]) << 16 | std::uint32_t(header[at + 3]) << 24;
    };
    if (u32(0) != 0x46546C67u || u32(4) != 2 || u32(8) != file_size)
        bad(422, "invalid_glb", "Input is not a glTF 2.0 binary file of the declared length");
    const std::uint32_t json_size = u32(12);
    if (u32(16) != 0x4E4F534Au || json_size == 0 || json_size > kMaxJsonChunk || 20ull + json_size > file_size)
        bad(422, "invalid_glb", "GLB JSON chunk is missing or out of bounds");
    std::string text(json_size, '\0');
    if (!ReadFile(file.h, text.data(), json_size, &got, nullptr) || got != json_size)
        bad(422, "invalid_glb", "Cannot read GLB JSON chunk");
    const Json gltf = parse_bounded(text);
    if (gltf.is_discarded() || !gltf.is_object()) bad(422, "invalid_glb", "GLB JSON chunk is not valid JSON");
    for (const char* group : {"buffers", "images"}) {
        if (!gltf.contains(group)) continue;
        if (!gltf.at(group).is_array()) bad(422, "invalid_glb", "GLB JSON has an invalid array");
        for (const auto& item : gltf.at(group))
            if (!item.is_object() || item.contains("uri"))
                bad(422, "external_resource", "GLB must be self-contained; external or data URIs are not accepted");
    }
}

// JSON source: strict UTF-8 JSON (the parser rejects invalid UTF-8), bounded nesting, one document.
void check_json(const fs::path& path, std::uint64_t file_size) {
    const std::string text = read_small(path, file_size);
    if (text.size() != file_size) bad(422, "invalid_json", "Cannot read the JSON source");
    if (parse_bounded(text).is_discarded()) bad(422, "invalid_json", "Input is not valid UTF-8 JSON");
}

// ---- process launch ----

std::wstring quote_arg(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) return arg;
    std::wstring out = L"\"";
    for (std::size_t i = 0;; ++i) {
        std::size_t slashes = 0;
        while (i < arg.size() && arg[i] == L'\\') { ++slashes; ++i; }
        if (i == arg.size()) { out.append(slashes * 2, L'\\'); break; }
        if (arg[i] == L'"') { out.append(slashes * 2 + 1, L'\\'); out.push_back(L'"'); }
        else { out.append(slashes, L'\\'); out.push_back(arg[i]); }
    }
    out.push_back(L'"');
    return out;
}

std::vector<wchar_t> environment_without_token() {
    std::vector<wchar_t> block;
    LPWCH env = GetEnvironmentStringsW();
    if (!env) throw std::runtime_error("Cannot read environment");
    for (const wchar_t* entry = env; *entry; entry += wcslen(entry) + 1) {
        const std::wstring item(entry);
        const auto eq = item.find(L'=', 1);
        const std::wstring name = item.substr(0, eq);
        if (_wcsicmp(name.c_str(), L"UZASSET_TOKEN") == 0) continue;
        block.insert(block.end(), item.begin(), item.end());
        block.push_back(L'\0');
    }
    FreeEnvironmentStringsW(env);
    if (block.empty()) block.push_back(L'\0');
    block.push_back(L'\0');
    return block;
}

struct Child {
    Handle job;
    Handle process;
    Handle port;  // job object notifications: tells a memory-limit kill apart from any other abnormal exit
};

// Drains the job's notifications up to its process-exit message (bounded wait) and reports whether the worker hit
// the per-process memory limit.
bool memory_limit_hit(const Child& child) {
    bool hit = false;
    const ULONGLONG until = GetTickCount64() + 2000;
    while (true) {
        DWORD message = 0;
        ULONG_PTR key = 0;
        LPOVERLAPPED data = nullptr;
        const ULONGLONG now = GetTickCount64();
        if (!child.port.h || now >= until ||
            !GetQueuedCompletionStatus(child.port.h, &message, &key, &data, static_cast<DWORD>(until - now)))
            return hit;
        if (message == JOB_OBJECT_MSG_PROCESS_MEMORY_LIMIT) hit = true;
        if (message == JOB_OBJECT_MSG_EXIT_PROCESS || message == JOB_OBJECT_MSG_ABNORMAL_EXIT_PROCESS ||
            message == JOB_OBJECT_MSG_ACTIVE_PROCESS_ZERO)
            return hit;
    }
}

// The worker runs the shared operation dispatcher: run-operation <operation.json> <staging-dir>.
Child launch(const fs::path& exe, const fs::path& spec, const fs::path& staging, const fs::path& cwd,
             std::uint64_t memory_limit) {
    std::wstring command = quote_arg(exe.wstring()) + L" run-operation " + quote_arg(spec.wstring()) + L" " +
        quote_arg(staging.wstring());
    std::vector<wchar_t> command_line(command.begin(), command.end());
    command_line.push_back(L'\0');
    auto env = environment_without_token();

    Child child;
    child.job = Handle(CreateJobObjectW(nullptr, nullptr));
    if (!child.job) throw std::runtime_error("Cannot create job object");
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_PROCESS_MEMORY |
        JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
    limits.ProcessMemoryLimit = static_cast<SIZE_T>(memory_limit);
    if (!SetInformationJobObject(child.job.h, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
        throw std::runtime_error("Cannot set job object limits");
    child.port = Handle(CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 1));
    JOBOBJECT_ASSOCIATE_COMPLETION_PORT notify{};
    notify.CompletionPort = child.port.h;
    if (!child.port ||
        !SetInformationJobObject(child.job.h, JobObjectAssociateCompletionPortInformation, &notify, sizeof(notify)))
        throw std::runtime_error("Cannot watch job object notifications");

    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    Handle nul(CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!nul) throw std::runtime_error("Cannot open NUL device");

    SIZE_T attr_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
    std::vector<unsigned char> attr_buffer(attr_size);
    auto attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_buffer.data());
    if (!InitializeProcThreadAttributeList(attributes, 1, 0, &attr_size)) throw std::runtime_error("Cannot prepare child");
    struct AttrGuard { LPPROC_THREAD_ATTRIBUTE_LIST list; ~AttrGuard() { DeleteProcThreadAttributeList(list); } } guard{attributes};
    HANDLE inherited[1] = {nul.h};
    if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof(inherited), nullptr, nullptr))
        throw std::runtime_error("Cannot restrict inherited handles");

    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = nul.h;
    startup.StartupInfo.hStdOutput = nul.h;
    startup.StartupInfo.hStdError = nul.h;
    startup.lpAttributeList = attributes;
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(exe.c_str(), command_line.data(), nullptr, nullptr, TRUE,
            CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT,
            env.data(), cwd.c_str(), &startup.StartupInfo, &info))
        throw std::runtime_error("Cannot start inspection process");
    child.process = Handle(info.hProcess);
    Handle thread(info.hThread);
    if (!AssignProcessToJobObject(child.job.h, child.process.h)) {
        TerminateProcess(child.process.h, 1);
        WaitForSingleObject(child.process.h, 5000);
        throw std::runtime_error("Cannot assign inspection process to its job object");
    }
    if (ResumeThread(thread.h) == static_cast<DWORD>(-1)) {
        TerminateJobObject(child.job.h, 1);
        WaitForSingleObject(child.process.h, 5000);
        throw std::runtime_error("Cannot resume inspection process");
    }
    return child;
}

void validate_receipt(const Json& r, const std::string& id) {
    if (!r.is_object()) throw std::runtime_error("Corrupt job receipt");
    for (const char* name : {"id", "state", "revision", "operation", "operation_version", "request",
                             "created_at_ms", "updated_at_ms"})
        if (!r.contains(name)) throw std::runtime_error("Corrupt job receipt: missing field");
    if (!r.at("id").is_string() || r.at("id") != id || !r.at("state").is_string() ||
        !kStates.count(r.at("state").get<std::string>()) || !r.at("revision").is_number_unsigned() ||
        !r.at("created_at_ms").is_number_integer() || !r.at("updated_at_ms").is_number_integer())
        throw std::runtime_error("Corrupt job receipt: invalid field");
    Json normalized;
    try { normalized = normalize_request(r.at("request")); } catch (const ServiceError&) {
        throw std::runtime_error("Corrupt job receipt: invalid request");
    }
    if (normalized != r.at("request") || r.at("operation") != normalized.at("operation") ||
        r.at("operation_version") != normalized.at("operation_version") ||
        r.contains("source_sha256") != normalized.contains("source_sha256") ||
        (r.contains("source_sha256") && r.at("source_sha256") != normalized.at("source_sha256")))
        throw std::runtime_error("Corrupt job receipt: request is not normalized");
    // Tree snapshots (absent from single-file receipts): root, source and the referenced files with their hashes.
    if (!r.contains("source_trees")) return;
    const auto& trees = r.at("source_trees");
    if (!trees.is_object()) throw std::runtime_error("Corrupt job receipt: invalid source_trees");
    const ops::Descriptor& descriptor = *ops::find(normalized.at("operation").get<std::string>());
    for (const auto& [name, tree] : trees.items()) {
        if (std::find(descriptor.sources.begin(), descriptor.sources.end(), name) == descriptor.sources.end() ||
            !tree.is_object() || !tree.contains("root") || !tree.at("root").is_string() || !tree.contains("source") ||
            !tree.at("source").is_string() || !canonical_tree_path(tree.at("source").get<std::string>()) ||
            !tree.contains("files") || !tree.at("files").is_array() ||
            (!tree.at("root").get<std::string>().empty() && !canonical_segments(tree.at("root").get<std::string>(), false)))
            throw std::runtime_error("Corrupt job receipt: invalid source tree");
        for (const auto& file : tree.at("files")) {
            const bool missing = file.is_object() && file.value("missing", false) == true;
            if (!file.is_object() || !file.contains("path") || !file.at("path").is_string() ||
                !canonical_tree_path(file.at("path").get<std::string>()) ||
                (!missing && (!file.contains("bytes") || !file.at("bytes").is_number_unsigned() ||
                              !file.contains("sha256") || !file.at("sha256").is_string() ||
                              !is_hex(file.at("sha256").get<std::string>(), 64))))
                throw std::runtime_error("Corrupt job receipt: invalid source tree file");
        }
    }
}

std::string handle_hash(HANDLE file, std::uint64_t& bytes) {
    LARGE_INTEGER zero{};
    if (!SetFilePointerEx(file, zero, nullptr, FILE_BEGIN)) throw std::runtime_error("Cannot rewind file");
    Sha256 sha;
    std::vector<unsigned char> buffer(1u << 20);
    bytes = 0;
    while (true) {
        DWORD got = 0;
        if (!ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &got, nullptr))
            throw std::runtime_error("Cannot read file");
        if (got == 0) break;
        bytes += got;
        sha.update(buffer.data(), got);
    }
    return sha.finish();
}

// A verification byte budget was reached; nothing past it was hashed.
struct VerifyLimit : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// budget (optional): the bytes still allowed; checked against the open handle's size and while reading.
std::string file_hash(const fs::path& path, std::uint64_t& bytes, const std::atomic<bool>* cancel = nullptr,
                      std::uint64_t* budget = nullptr) {
    Handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!file) throw std::runtime_error("Cannot open output file");
    if (budget) {
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(file.h, &size) || size.QuadPart < 0 || static_cast<std::uint64_t>(size.QuadPart) > *budget)
            throw VerifyLimit("output exceeds the remaining verification budget");
    }
    Sha256 sha;
    std::vector<unsigned char> buffer(1u << 20);
    bytes = 0;
    while (true) {
        DWORD want = static_cast<DWORD>(buffer.size());
        if (budget) want = static_cast<DWORD>(std::min<std::uint64_t>(want, *budget - bytes + 1));  // never past budget+1
        DWORD got = 0;
        if (!ReadFile(file.h, buffer.data(), want, &got, nullptr))
            throw std::runtime_error("Cannot read output file");
        if (got == 0) break;
        bytes += got;
        if (budget && bytes > *budget) throw VerifyLimit("output grew past the remaining verification budget");
        sha.update(buffer.data(), got);
        if (cancel && cancel->load()) throw std::runtime_error("Verification cancelled");
    }
    if (budget) *budget -= bytes;
    return sha.finish();
}

// The output directory holds exactly the listed plain files with their recorded sizes and hashes.
bool outputs_match(const fs::path& dir, const Json& outputs, const std::atomic<bool>* cancel = nullptr,
                   std::uint64_t* budget = nullptr) {
    if (!outputs.is_array()) return false;
    std::error_code ec;
    if (outputs.empty()) return !fs::exists(dir, ec);
    if (is_reparse(dir) || !fs::is_directory(dir, ec)) return false;
    std::size_t entries = 0;
    for (const auto& entry : fs::directory_iterator(dir)) {
        if (is_reparse(entry.path()) || !entry.is_regular_file()) return false;
        ++entries;
    }
    if (entries != outputs.size()) return false;
    for (const auto& o : outputs) {
        if (!o.is_object() || !o.contains("name") || !o.at("name").is_string() || !o.contains("sha256") ||
            !o.contains("bytes") || !o.at("bytes").is_number_unsigned()) return false;
        const fs::path name(widen(o.at("name").get<std::string>()));
        if (name != name.filename() || !fs::is_regular_file(dir / name, ec)) return false;
        std::uint64_t bytes = 0;
        if (!o.at("sha256").is_string() || file_hash(dir / name, bytes, cancel, budget) != o.at("sha256").get<std::string>() || bytes != o.at("bytes").get<std::uint64_t>()) return false;
    }
    return true;
}

} // namespace

namespace {
// Receipt only, validated as the service validates it; no report or output bytes are read.
StoredJob read_receipt(const fs::path& store, const std::string& id) {
    StoredJob job;
    job.id = id;
    try {
        if (!valid_id(id)) throw std::runtime_error("Job id is not a store job id");
        const fs::path dir = store / L"jobs" / fs::path(id);
        if (is_reparse(dir) || !fs::is_directory(dir)) throw std::runtime_error("Job folder is not a plain directory");
        const Json receipt = parse_bounded(read_small(dir / L"receipt.json", 1u << 20));
        if (receipt.is_discarded()) throw std::runtime_error("Corrupt job receipt");
        validate_receipt(receipt, id);
        job.receipt = receipt;
    } catch (const std::exception& error) {
        job.receipt = nullptr;
        job.problem = error.what();
    }
    return job;
}
} // namespace

StoredJob verify_stored_job(const fs::path& store, const std::string& id, std::uint64_t max_bytes,
                            const std::atomic<bool>* cancel) {
    StoredJob job = read_receipt(store, id);
    if (!job.receipt.is_object() || job.receipt.at("state") != "succeeded") {
        job.verified = job.receipt.is_object();
        return job;
    }
    const fs::path dir = store / L"jobs" / fs::path(id);
    const Json none = Json::array();
    const Json& outputs = job.receipt.contains("outputs") ? job.receipt.at("outputs") : none;
    const auto refuse = [&](const std::string& why) {
        job.limit = "not verified: limit (" + why + "; limits " + std::to_string(kMaxVerifiedOutputs) + " outputs, " +
                    std::to_string(max_bytes) + " bytes)";
        job.report_ok = job.outputs_ok = false;
        job.report_text.clear();
        return job;
    };
    // Declared sizes are untrusted: checked accumulation, then the actual bytes are budgeted while hashing.
    std::uint64_t declared = 0;
    if (!outputs.is_array() || outputs.size() > kMaxVerifiedOutputs) return refuse("output count");
    for (const auto& o : outputs) {
        if (!o.is_object() || !o.contains("bytes") || !o.at("bytes").is_number_unsigned()) return refuse("output size");
        const auto bytes = o.at("bytes").get<std::uint64_t>();
        if (bytes > max_bytes - declared) return refuse("declared output bytes");
        declared += bytes;
    }
    std::uint64_t budget = max_bytes;
    // The report is read once: the bytes hashed are the bytes returned for display.
    try {
        const Json sha = job.receipt.value("report_sha256", Json());
        std::string text = read_small(dir / L"report.json", std::min<std::uint64_t>(kMaxReportBytes, budget));
        budget -= text.size();
        if (cancel && cancel->load()) throw std::runtime_error("Verification cancelled");
        job.report_ok = sha.is_string() && is_hex(sha.get<std::string>(), 64) && text_hash(text) == sha.get<std::string>();
        if (job.report_ok) job.report_text = std::move(text);
    } catch (const std::exception&) {
        job.report_ok = false;
    }
    if (cancel && cancel->load()) throw std::runtime_error("Verification cancelled");
    try {
        job.outputs_ok = outputs_match(dir / L"outputs", outputs, cancel, &budget);
    } catch (const VerifyLimit& limit) {
        return refuse(limit.what());
    } catch (const std::exception&) {
        if (cancel && cancel->load()) throw;
        job.outputs_ok = false;
    }
    job.verified = true;
    return job;
}

std::vector<StoredJob> browse_job_store(const fs::path& store) {
    const fs::path jobs = store / L"jobs";
    std::error_code ec;
    if (is_reparse(store) || !fs::is_directory(store, ec) || is_reparse(jobs) || !fs::is_directory(jobs, ec))
        throw std::runtime_error("Not a job store: expected a plain directory with a jobs folder");
    std::vector<StoredJob> out;
    for (const auto& entry : fs::directory_iterator(jobs)) {
        const auto name = entry.path().filename().string();
        if (!valid_id(name) || !entry.is_directory()) continue;            // the service itself refuses such a store
        if (!fs::exists(entry.path() / L"receipt.json", ec)) continue;    // unaccepted submission, never a job
        if (out.size() == kMaxBrowsedJobs)
            throw std::runtime_error("Job store holds more than " + std::to_string(kMaxBrowsedJobs) + " jobs");
        out.push_back(read_receipt(store, name));
    }
    const auto created = [](const StoredJob& job) {
        return job.receipt.is_object() ? job.receipt.at("created_at_ms").get<std::int64_t>() : std::int64_t{0};
    };
    std::sort(out.begin(), out.end(), [&](const StoredJob& a, const StoredJob& b) {
        return created(a) != created(b) ? created(a) < created(b) : a.id < b.id;
    });
    return out;
}

Json service_contracts_json() {
    Json states = Json::array(), terminal = Json::array();
    for (const auto& s : kStates) states.push_back(s);
    for (const auto& s : kTerminal) terminal.push_back(s);
    return {
        {"schema_version", 1},
        {"compatibility", {
            {"policy", "Within schema_version 1 changes are additive: new optional request fields, new receipt and report "
                       "fields, new operations and new error codes. Clients ignore fields they do not know. A field is "
                       "never removed, renamed or given a new meaning without a new schema_version, and receipts written "
                       "by earlier builds of the same schema_version stay valid on recovery."},
            {"request_schema_versions", {1}}, {"receipt_schema_versions", {1}}, {"report_schema_versions", {1}}}},
        {"request", {
            {"required", {"schema_version", "operation", "operation_version", "idempotency_key"}},
            {"optional", {"input", "source_sha256", "sources", "timeout_ms", "options", "expected_revision"}},
            {"expected_revision", {
                {"values", {"pinned", "current"}}, {"default", "pinned"},
                {"meaning", "An asset revision is the SHA-256 of its bytes. pinned: the job runs on its snapshot and "
                            "publishes whatever happens to the live source. current: before publication every live "
                            "source and every file recorded in its source tree is opened with read-only sharing (other "
                            "writers and deletes are refused) and re-hashed; any difference, a missing file or a file "
                            "held open for writing fails the job with stale_revision and publishes nothing; the files "
                            "stay pinned until the succeeded receipt is committed. A dependency that was missing at "
                            "submission cannot be held absent, so current refuses it with unpinnable_dependency. The receipt's revision field is the receipt's own "
                            "update counter, not an asset revision."}}}}},
        {"receipt", {
            {"required", {"id", "state", "revision", "operation", "operation_version", "request", "created_at_ms",
                          "updated_at_ms"}},
            {"optional", {"source_sha256", "source_trees", "error", "worker_pid", "report_sha256", "outputs", "event"}},
            {"states", states}, {"terminal_states", terminal},
            {"events", "Each receipt carries the event that produced its current state, schema uzasset.job-event/1: "
                       "{schema, type (accepted | state_changed), from (null for accepted), to, revision, at_ms, error "
                       "(null or the error code)}; event.revision equals receipt.revision and event.to equals state. "
                       "Every atomic receipt rewrite increments revision by one (queued is 1). Only the current-state "
                       "event is kept, not a full transition history. A job interrupted by a stop or crash is failed "
                       "with error interrupted on the next start."},
            {"event_schema", {{"schema", "uzasset.job-event/1"},
                              {"required", {"schema", "type", "from", "to", "revision", "at_ms", "error"}},
                              {"types", {"accepted", "state_changed"}}}},
            {"errors", {"interrupted", "timeout", "invalid_report", "stale_revision", "unpinnable_dependency",
                        "withdrawal_failed", "snapshot_changed", "internal_error", "memory_limit",
                        "exit_code_<n>"}},
            {"worker_exit", "A worker that ends without its report fails the job with memory_limit when it exceeded "
                            "the per-process memory limit (job object notification), else exit_code_<n>."}}},
        {"report", {
            {"required", {"schema_version", "operation", "operation_version", "diagnostics_pass", "source_files"}},
            {"meaning", "diagnostics_pass is a diagnostic result, never production approval."}}},
        {"publication", {
            {"order", {"outputs directory (one rename)", "report.json", "succeeded receipt"}},
            {"recovery", "A failed succeeded-receipt commit withdraws the published outputs and report at once and the job "
                         "fails with internal_error; a job without a succeeded receipt loses any published outputs and "
                         "report on the next start; a "
                         "succeeded job whose report or outputs no longer match their hashes stops the service."}}},
        {"retention", {
            {"policy", "The store keeps at most max_jobs jobs. At capacity the oldest terminal job (updated_at_ms, then "
                       "id) is evicted: its folder is removed, its idempotency key is released and the eviction is "
                       "appended to retention.jsonl. Queued and running jobs are never evicted; a store full of them "
                       "answers 503 store_capacity. A request is validated and snapshotted before any eviction. An eviction "
                       "first renames the job folder into evicting/ (atomic), then appends the log line, then deletes "
                       "the folder; recovery completes any eviction found in evicting/ and never logs one twice. The "
                       "log keeps the newest 2048 entries once it exceeds 4096."},
            {"log", "retention.jsonl"}}}};
}

struct JobService::Impl {
    JobConfig config;
    fs::path root, store, jobs_dir, exe, final_root, final_store;
    Handle lock;
    std::mutex mutex;
    std::mutex submit_mutex;
    std::condition_variable wake;
    std::map<std::string, Json> jobs;
    std::map<std::string, std::string> by_key;
    std::deque<std::string> queue;
    std::vector<std::thread> workers;
    bool stopping{false};
    bool stopped{false};

    fs::path job_dir(const std::string& id) const { return jobs_dir / fs::path(id); }

    // Caller holds mutex.
    Json& update(const std::string& id, const std::string& state, const std::string& error = {},
                 std::optional<DWORD> pid = {}, const std::string& report_sha = {}, const Json& outputs = nullptr) {
        Json next = jobs.at(id);
        const std::string from = next.at("state").get<std::string>();
        next["state"] = state;
        next["revision"] = next.at("revision").get<std::uint64_t>() + 1;
        next["updated_at_ms"] = now_ms();
        if (!error.empty()) next["error"] = error;
        if (pid) next["worker_pid"] = *pid;
        if (!report_sha.empty()) next["report_sha256"] = report_sha;
        if (!outputs.is_null()) next["outputs"] = outputs;
        next["event"] = Json{{"schema", "uzasset.job-event/1"}, {"type", "state_changed"}, {"from", from}, {"to", state},
                             {"revision", next.at("revision")}, {"at_ms", next.at("updated_at_ms")},
                             {"error", error.empty() ? Json() : Json(error)}};
        if (state == "succeeded") fault_throw("succeeded_receipt");
        atomic_write(job_dir(id) / L"receipt.json", next.dump(2) + '\n');
        auto& slot = jobs[id];
        slot = std::move(next);
        return slot;
    }

    // Caller holds mutex. Bounded retention: at capacity the oldest terminal job (by updated_at_ms, then id) is
    // evicted, its folder removed and its idempotency key released; queued and running jobs are never evicted. Each
    // eviction is appended to <store>/retention.jsonl with the evicted receipt's identity and report hash.
    bool has_terminal() const {
        for (const auto& [id, receipt] : jobs)
            if (kTerminal.count(receipt.at("state").get<std::string>())) return true;
        return false;
    }

    std::set<std::string> logged_evictions;  // ids already present in retention.jsonl

    // Appends the eviction line once (deduplicated by id), bounds the log, then deletes the tombstoned folder. A crash
    // anywhere here leaves the folder in evicting/, which recovery completes.
    void finish_eviction(const fs::path& tomb, const std::string& id, const Json& receipt) {
        if (!logged_evictions.count(id)) {
            Json entry{{"schema_version", 1}, {"event", "evicted"}, {"id", id}, {"state", receipt.value("state", Json())},
                       {"revision", receipt.value("revision", Json())}, {"operation", receipt.value("operation", Json())},
                       {"idempotency_key", receipt.contains("request") ? receipt.at("request").value("idempotency_key", Json()) : Json()},
                       {"report_sha256", receipt.value("report_sha256", Json())}, {"evicted_at_ms", now_ms()}};
            append_line(store / L"retention.jsonl", entry.dump() + '\n');
            logged_evictions.insert(id);
            if (logged_evictions.size() > 4096) {
                std::vector<std::string> lines;
                std::istringstream in(read_small(store / L"retention.jsonl", 64u << 20));
                for (std::string line; std::getline(in, line);) if (!line.empty()) lines.push_back(line);
                std::string kept;
                logged_evictions.clear();
                for (std::size_t i = lines.size() > 2048 ? lines.size() - 2048 : 0; i < lines.size(); ++i) {
                    kept += lines[i] + '\n';
                    const Json parsed = parse_bounded(lines[i]);
                    if (!parsed.is_discarded() && parsed.contains("id")) logged_evictions.insert(parsed.at("id").get<std::string>());
                }
                atomic_write(store / L"retention.jsonl", kept);
            }
        }
        std::error_code ec;
        fs::remove_all(tomb, ec);  // a failed delete stays in evicting/ and is retried by the next recovery
    }

    bool evict_one_terminal() {
        const std::string* oldest = nullptr;
        std::int64_t oldest_at = 0;
        for (const auto& [id, receipt] : jobs) {
            if (!kTerminal.count(receipt.at("state").get<std::string>())) continue;
            const auto at = receipt.at("updated_at_ms").get<std::int64_t>();
            if (!oldest || at < oldest_at || (at == oldest_at && id < *oldest)) { oldest = &id; oldest_at = at; }
        }
        if (!oldest) return false;
        const std::string id = *oldest;
        const Json receipt = jobs.at(id);
        const fs::path tomb = store / L"evicting" / fs::path(id);
        // The rename is the commit point: after it the job is no longer accepted, before it nothing changed.
        if (!MoveFileExW(job_dir(id).c_str(), tomb.c_str(), MOVEFILE_WRITE_THROUGH))
            throw std::runtime_error("Cannot move the evicted job out of the store");
        by_key.erase(receipt.at("request").at("idempotency_key").get<std::string>());
        jobs.erase(id);
        fault_point("after_evict_rename");
        finish_eviction(tomb, id, receipt);
        return true;
    }

    void recover() {
        const fs::path evicting = store / L"evicting";
        if (!fs::exists(evicting)) fs::create_directory(evicting);
        if (is_reparse(evicting) || !fs::is_directory(evicting)) throw std::runtime_error("Eviction folder is not a plain directory");
        if (fs::exists(store / L"retention.jsonl")) {
            std::string text = read_small(store / L"retention.jsonl", 64u << 20);
            const auto end = text.rfind('\n');
            const std::string complete = end == std::string::npos ? std::string() : text.substr(0, end + 1);
            if (complete.size() != text.size()) {
                // An append interrupted mid-line leaves a torn tail without its newline: only that tail is dropped.
                atomic_write(store / L"retention.jsonl", complete);
                text = complete;
            }
            std::istringstream in(text);
            for (std::string line; std::getline(in, line);) {
                const Json parsed = parse_bounded(line);
                if (parsed.is_discarded() || !parsed.is_object() || !parsed.contains("id") || !parsed.at("id").is_string())
                    throw std::runtime_error("Retention log integrity check failed: a complete record is malformed");
                logged_evictions.insert(parsed.at("id").get<std::string>());
            }
        }
        for (const auto& entry : fs::directory_iterator(evicting)) {
            if (is_reparse(entry.path())) throw std::runtime_error("Unexpected entry in eviction folder");
            Json receipt = Json::object();
            try {
                receipt = parse_bounded(read_small(entry.path() / L"receipt.json", 1u << 20));
                if (receipt.is_discarded()) receipt = Json::object();
            } catch (const std::exception&) {}
            finish_eviction(entry.path(), entry.path().filename().string(), receipt);
        }
        if (!fs::exists(jobs_dir)) fs::create_directory(jobs_dir);
        if (is_reparse(jobs_dir) || !fs::is_directory(jobs_dir)) throw std::runtime_error("Job store is not a plain directory");
        std::vector<std::string> unaccepted;
        for (const auto& entry : fs::directory_iterator(jobs_dir)) {
            const auto name = entry.path().filename().string();
            if (!valid_id(name) || is_reparse(entry.path()) || !entry.is_directory())
                throw std::runtime_error("Unexpected entry in job store");
            const auto receipt_path = entry.path() / L"receipt.json";
            if (!fs::exists(receipt_path)) { unaccepted.push_back(name); continue; }
            const Json receipt = parse_bounded(read_small(receipt_path, 1u << 20));
            if (receipt.is_discarded()) throw std::runtime_error("Corrupt job receipt");
            validate_receipt(receipt, name);
            if (receipt.at("state") == "succeeded") {
                if (!receipt.contains("report_sha256") || !receipt.at("report_sha256").is_string() ||
                    !is_hex(receipt.at("report_sha256").get<std::string>(), 64) ||
                    text_hash(read_small(entry.path() / L"report.json", kMaxReportBytes)) != receipt.at("report_sha256").get<std::string>())
                    throw std::runtime_error("Completed job report integrity check failed");
                if (receipt.contains("outputs") && !outputs_match(entry.path() / L"outputs", receipt.at("outputs")))
                    throw std::runtime_error("Completed job output integrity check failed");
            } else {
                // Publication order is outputs, report, receipt: anything published without a succeeded
                // receipt was interrupted mid-publication and is withdrawn.
                std::error_code ignore;
                fs::remove_all(entry.path() / L"outputs", ignore);
                fs::remove_all(entry.path() / L"staging", ignore);
                fs::remove(entry.path() / L"report.json", ignore);
            }
            const auto key = receipt.at("request").at("idempotency_key").get<std::string>();
            if (by_key.count(key)) throw std::runtime_error("Duplicate idempotency key in job store");
            by_key[key] = name;
            jobs[name] = receipt;
            for (const auto& file : fs::directory_iterator(entry.path()))
                if (file.path().extension() == L".tmp" && !is_reparse(file.path())) fs::remove(file.path());
        }
        while (jobs.size() > config.max_jobs)
            if (!evict_one_terminal()) throw std::runtime_error("Job store exceeds its retention capacity");
        // A folder without a receipt was never accepted: it holds only a partial snapshot.
        for (const auto& id : unaccepted) fs::remove_all(job_dir(id));
        for (auto& [id, receipt] : jobs) {
            const auto state = receipt.at("state").get<std::string>();
            if (!kTerminal.count(state)) update(id, "failed", "interrupted");
        }
    }

    Json submit(const Json& request) {
        const Json normalized = normalize_request(request);
        std::lock_guard serial(submit_mutex);
        std::optional<Json> replay;
        {
            std::lock_guard guard(mutex);
            if (stopping) bad(503, "shutting_down", "Service is shutting down");
            const auto key = normalized.at("idempotency_key").get<std::string>();
            if (const auto found = by_key.find(key); found != by_key.end()) {
                replay = jobs.at(found->second);
                if (replay->at("request") != normalized)
                    bad(409, "idempotency_conflict", "Idempotency key was used with a different request");
            } else if (jobs.size() >= config.max_jobs && !has_terminal()) {
                // Early answer only; eviction happens at the commit below, after validation and snapshot.
                bad(503, "store_capacity", "Job store is full of unfinished jobs");
            }
        }
        if (replay) {
            // The request pins only the named sources; a referenced file that differs now is a different request.
            if (replay->contains("source_trees")) check_live_trees(replay->at("source_trees"));
            return *replay;
        }

        std::vector<std::pair<SourceRef, fs::path>> sources;
        for (const auto& ref : source_refs(normalized)) {
            const fs::path relative = fs::path(widen(ref.input)).make_preferred();
            const fs::path source = (root / relative).lexically_normal();
            if (!within(root, source) || same_or_within(store, source) || has_reparse_below(root, relative))
                bad(422, "invalid_input", "input must resolve inside the root and outside the job store");
            std::error_code ec;
            if (!fs::is_regular_file(source, ec)) bad(422, "invalid_input", "input does not exist or is not a file");
            sources.emplace_back(ref, source);
        }

        const std::string id = random_id();
        const fs::path dir = job_dir(id);
        if (!CreateDirectoryW(dir.c_str(), nullptr)) throw std::runtime_error("Cannot create job folder");
        try {
            const ops::Descriptor& descriptor = *ops::find(normalized.at("operation").get<std::string>());
            Json trees = Json::object();
            for (const auto& [ref, source] : sources) {
                const std::uint64_t size = snapshot_source(source, dir / ref.snapshot(), ref.sha256, ref.kind);
                if (!descriptor.tree) continue;
                const std::string text = read_small(dir / ref.snapshot(), size);
                std::optional<ops::SourceTree> tree;
                try {
                    tree = descriptor.tree(ref.name, ref.input, text);
                } catch (const ops::SourceTreeEscape& error) {
                    bad(422, "source_tree_escape", error.what());
                } catch (const std::invalid_argument& error) {
                    bad(422, "invalid_source", error.what());
                }
                if (tree) trees[ref.name] = snapshot_tree(ref, *tree, dir);
            }

            std::lock_guard guard(mutex);
            if (stopping) bad(503, "shutting_down", "Service is shutting down");
            while (jobs.size() >= config.max_jobs)
                if (!evict_one_terminal()) bad(503, "store_capacity", "Job store is full of unfinished jobs");
            const auto t = now_ms();
            Json receipt{{"id", id}, {"state", "queued"}, {"revision", 1u}, {"operation", normalized.at("operation")},
                {"operation_version", normalized.at("operation_version")}, {"request", normalized},
                {"created_at_ms", t}, {"updated_at_ms", t},
                {"event", {{"schema", "uzasset.job-event/1"}, {"type", "accepted"}, {"from", nullptr}, {"to", "queued"},
                           {"revision", 1u}, {"at_ms", t}, {"error", nullptr}}}};
            if (normalized.contains("source_sha256")) receipt["source_sha256"] = normalized.at("source_sha256");
            if (!trees.empty()) receipt["source_trees"] = std::move(trees);
            atomic_write(dir / L"receipt.json", receipt.dump(2) + '\n');
            jobs[id] = receipt;
            by_key[normalized.at("idempotency_key").get<std::string>()] = id;
            queue.push_back(id);
            wake.notify_one();
            return receipt;
        } catch (...) {
            std::error_code ignore;
            fs::remove_all(dir, ignore);
            throw;
        }
    }

    struct Copied {
        std::uint64_t bytes{};
        std::string sha256;
    };

    // Copies one plain file of the root (outside the store) and hashes the exact copied bytes, not the source that
    // may still change. A file outside [minimum, limit] bytes fails with size_code and size_message.
    Copied copy_verified(const fs::path& source, const fs::path& target, std::uint64_t minimum, std::uint64_t limit,
                         const std::string& what, const char* place_code, const char* size_code,
                         const std::string& size_message) {
        std::uint64_t size = 0;
        {
            Handle in(CreateFileW(source.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
            if (!in) bad(422, place_code, what + " cannot be opened");
            BY_HANDLE_FILE_INFORMATION info{};
            if (!GetFileInformationByHandle(in.h, &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
                bad(422, place_code, what + " must be a plain file");
            const auto opened_source = final_path(in.h);
            if (!within(final_root, opened_source) || same_or_within(final_store, opened_source))
                bad(422, place_code, "Opened " + what + " is outside the root or inside the job store");
            const std::uint64_t declared = (std::uint64_t(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
            if (declared < minimum || declared > limit) bad(422, size_code, size_message);
            Handle out(CreateFileW(target.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
            if (!out) throw std::runtime_error("Cannot create snapshot");
            std::vector<char> buffer(1u << 20);
            while (true) {
                DWORD got = 0;
                if (!ReadFile(in.h, buffer.data(), static_cast<DWORD>(buffer.size()), &got, nullptr))
                    throw std::runtime_error("Cannot read input");
                if (got == 0) break;
                size += got;
                if (size > limit) bad(422, size_code, size_message);
                write_all(out.h, buffer.data(), got);
            }
            if (!FlushFileBuffers(out.h)) throw std::runtime_error("Cannot flush snapshot");
        }
        if (size < minimum) bad(422, size_code, size_message);
        std::uint64_t read = 0;
        const std::string sha = file_hash(target, read);
        if (read != size) throw std::runtime_error("Snapshot size changed");
        return {size, sha};
    }

    // Copies one source into the job folder, checks the exact copied bytes and returns their size.
    std::uint64_t snapshot_source(const fs::path& source, const fs::path& snapshot, const std::string& expected_sha,
                                  const std::string& kind) {
        const Copied copied = copy_verified(source, snapshot, 1, kMaxInputBytes, "input", "invalid_input",
                                            "input_too_large", "input must be 1 byte to 64 MiB");
        if (copied.sha256 != expected_sha) bad(409, "hash_mismatch", "source_sha256 does not match the input bytes");
        if (kind == "json") check_json(snapshot, copied.bytes);
        else if (kind == "glb") check_glb(snapshot, copied.bytes);  // a .uzsource or an .fbx is checked by its operation, in the worker
        return copied.bytes;
    }

    // Copies the files a source references into <job>/tree/<source>/, below its tree root, with the protections of
    // an input: canonical paths inside the root, outside the store, no reparse point on the way, at most
    // kMaxTreeFiles files of 64 MiB each and kMaxTreeBytes together. The source snapshot moves to its place in the
    // tree. A referenced file that does not exist is recorded as missing and left for the operation to report.
    Json snapshot_tree(const SourceRef& ref, const ops::SourceTree& tree, const fs::path& dir) {
        const std::string prefix = tree.root.empty() ? std::string() : tree.root + "/";
        if (ref.input.size() <= prefix.size() ||  // a whole-component prefix of a canonical input is canonical
            ref.input.compare(0, prefix.size(), prefix) != 0)
            throw std::logic_error("The tree root is not a prefix of the source input");
        const std::string source_relative = ref.input.substr(prefix.size());
        if (tree.files.size() > kMaxTreeFiles)
            bad(422, "source_tree_too_large", "A source may reference at most " + std::to_string(kMaxTreeFiles) + " files");
        const std::string size_message = "Referenced files must be at most 64 MiB each and " +
                                         std::to_string(kMaxTreeBytes >> 20) + " MiB together";
        struct Entry {
            std::string path;
            fs::path live;
            bool present{};
        };
        std::set<std::wstring> seen{fold(source_relative)};
        std::vector<Entry> entries;
        std::uint64_t declared_total = 0;
        for (const auto& path : tree.files) {
            if (!canonical_tree_path(path))
                bad(422, "source_tree_escape", "Referenced file '" + path + "' is not a canonical path inside its tree");
            if (!seen.insert(fold(path)).second) continue;
            const fs::path relative = fs::path(widen(prefix + path)).make_preferred();
            const fs::path live = (root / relative).lexically_normal();
            if (!within(root, live) || same_or_within(store, live) || has_reparse_below(root, relative))
                bad(422, "source_tree_escape",
                    "Referenced file '" + path + "' leaves the root, enters the job store or crosses a reparse point");
            std::error_code ec;
            Entry entry{path, live, fs::is_regular_file(live, ec)};
            if (entry.present) {
                const std::uint64_t size = fs::file_size(live, ec);
                if (ec) throw std::runtime_error("Cannot size a referenced file");
                declared_total += size;
                if (size > kMaxInputBytes || declared_total > kMaxTreeBytes) bad(422, "source_tree_too_large", size_message);
            }
            entries.push_back(std::move(entry));
        }
        const fs::path base = dir / L"tree" / fs::path(widen(ref.name));
        const fs::path source_target = base / fs::path(widen(source_relative)).make_preferred();
        fs::create_directories(source_target.parent_path());
        if (!MoveFileExW((dir / ref.snapshot()).c_str(), source_target.c_str(), MOVEFILE_WRITE_THROUGH))
            throw std::runtime_error("Cannot place the source snapshot in its tree");
        Json files = Json::array();
        std::uint64_t total = 0;
        for (const auto& entry : entries) {
            if (!entry.present) {
                files.push_back({{"path", entry.path}, {"missing", true}});
                continue;
            }
            const fs::path target = base / fs::path(widen(entry.path)).make_preferred();
            fs::create_directories(target.parent_path());
            const Copied copied = copy_verified(entry.live, target, 0, std::min(kMaxInputBytes, kMaxTreeBytes - total),
                                                "referenced file '" + entry.path + "'", "source_tree_escape",
                                                "source_tree_too_large", size_message);
            total += copied.bytes;
            files.push_back({{"path", entry.path}, {"bytes", copied.bytes}, {"sha256", copied.sha256}});
        }
        return {{"root", tree.root}, {"source", source_relative}, {"files", std::move(files)}, {"bytes", total}};
    }

    // Idempotent replay: every file a recorded tree references must still be what the job snapshotted.
    void check_live_trees(const Json& trees) {
        for (const auto& [name, tree] : trees.items()) {
            const std::string root_text = tree.at("root").get<std::string>();
            const std::string prefix = root_text.empty() ? std::string() : root_text + "/";
            for (const auto& file : tree.at("files")) {
                const std::string path = file.at("path").get<std::string>();
                const fs::path relative = fs::path(widen(prefix + path)).make_preferred();
                const fs::path live = (root / relative).lexically_normal();
                std::error_code ec;
                bool same = !has_reparse_below(root, relative);
                if (same && file.value("missing", false)) {
                    same = !fs::is_regular_file(live, ec);
                } else if (same) {
                    try {
                        std::uint64_t bytes = 0;
                        same = fs::is_regular_file(live, ec) && file_hash(live, bytes) == file.at("sha256").get<std::string>() &&
                               bytes == file.at("bytes").get<std::uint64_t>();
                    } catch (const std::runtime_error&) {
                        same = false;
                    }
                }
                if (!same)
                    bad(409, "source_tree_changed", "Referenced file '" + path + "' of source '" + name +
                        "' changed since the job was submitted; submit with a new idempotency_key");
            }
        }
    }

    // Before running: the tree snapshot holds exactly the source and the referenced files recorded at submission,
    // plain files with their recorded hashes.
    bool tree_intact(const fs::path& dir, const std::string& name, const Json& tree, const std::string& source_sha) {
        try {
            const fs::path base = dir / L"tree" / fs::path(widen(name));
            std::error_code ec;
            if (is_reparse(dir / L"tree") || is_reparse(base) || !fs::is_directory(base, ec)) return false;
            std::map<std::wstring, std::pair<std::optional<std::uint64_t>, std::string>> expected;
            expected[fold(tree.at("source").get<std::string>())] = {std::nullopt, source_sha};
            for (const auto& file : tree.at("files"))
                if (!file.value("missing", false))
                    expected[fold(file.at("path").get<std::string>())] = {file.at("bytes").get<std::uint64_t>(),
                                                                          file.at("sha256").get<std::string>()};
            std::size_t found = 0;
            for (auto it = fs::recursive_directory_iterator(base); it != fs::recursive_directory_iterator(); ++it) {
                if (is_reparse(it->path())) return false;
                if (it->is_directory()) continue;
                if (!it->is_regular_file()) return false;
                const auto e = expected.find(fold(it->path().lexically_relative(base).generic_wstring()));
                if (e == expected.end()) return false;
                std::uint64_t bytes = 0;
                if (file_hash(it->path(), bytes) != e->second.second || (e->second.first && bytes != *e->second.first))
                    return false;
                ++found;
            }
            return found == expected.size();
        } catch (const std::exception&) {
            return false;
        }
    }


    struct Published {
        std::string report_sha;
        Json outputs;  // null for operations without outputs
    };

    // Opens a live file with read-only sharing (other writers and deletes refused while the handle lives) and
    // checks its hash; nullopt when it is missing, held for writing, a reparse point or different.
    std::optional<Handle> pin_live(const fs::path& relative, const std::string& sha256, std::optional<std::uint64_t> size) {
        if (has_reparse_below(root, relative)) return std::nullopt;
        const fs::path live = (root / relative).lexically_normal();
        Handle file(CreateFileW(live.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
        if (!file) return std::nullopt;
        try {
            std::uint64_t bytes = 0;
            if (handle_hash(file.h, bytes) != sha256 || (size && bytes != *size)) return std::nullopt;
        } catch (const std::exception&) {
            return std::nullopt;
        }
        return file;
    }

    // expected_revision=current: every live source and every file of its recorded tree still holds its pinned
    // revision; the returned handles keep them unchanged until they are released after the receipt commit.
    std::optional<std::vector<Handle>> pin_live_sources(const Json& request, const Json& trees, std::string& refusal) {
        std::vector<Handle> pins;
        for (const auto& ref : source_refs(request)) {
            auto pin = pin_live(fs::path(widen(ref.input)).make_preferred(), ref.sha256, std::nullopt);
            if (!pin) return std::nullopt;
            pins.push_back(std::move(*pin));
        }
        for (const auto& [name, tree] : trees.items()) {
            const std::string root_text = tree.at("root").get<std::string>();
            const std::string prefix = root_text.empty() ? std::string() : root_text + "/";
            for (const auto& file : tree.at("files")) {
                const fs::path relative = fs::path(widen(prefix + file.at("path").get<std::string>())).make_preferred();
                if (file.value("missing", false)) {
                    // An absent file cannot be held absent through the commit: strict publication refuses it.
                    refusal = "unpinnable_dependency";
                    return std::nullopt;
                }
                auto pin = pin_live(relative, file.at("sha256").get<std::string>(), file.at("bytes").get<std::uint64_t>());
                if (!pin) return std::nullopt;
                pins.push_back(std::move(*pin));
            }
        }
        return pins;
    }

    // Caller holds mutex: cancellation cannot be acknowledged across the commit boundary. Publication order is
    // outputs directory (one rename), report, then the succeeded receipt; recovery withdraws any prefix of it.
    std::optional<Published> publish_results(const std::string& id, const Json& request, std::int64_t deadline) {
        const fs::path dir = job_dir(id);
        const fs::path staging = dir / L"staging" / L"report.json";
        const fs::path staged_outputs = dir / L"staging" / L"outputs";
        const ops::Descriptor& descriptor = *ops::find(request.at("operation").get<std::string>());
        std::error_code ec;
        if (!fs::is_regular_file(staging, ec) || is_reparse(staging)) return std::nullopt;
        const auto text = read_small(staging, kMaxReportBytes);
        const Json report = parse_bounded(text);
        if (report.is_discarded() || !report.is_object() || report.value("schema_version", Json()) != 1 ||
            report.value("operation", Json()) != request.at("operation") ||
            report.value("operation_version", Json()) != request.at("operation_version") ||
            !report.contains("diagnostics_pass") || !report.at("diagnostics_pass").is_boolean())
            return std::nullopt;
        // Each source's report entry names exactly the snapshot hash: source_files, then <name>_source_files.
        for (const auto& ref : source_refs(request)) {
            const std::string field = ref.name == descriptor.sources.front() ? "source_files" : ref.name + "_source_files";
            if (!report.contains(field) || !report.at(field).is_array() || report.at(field).size() != 1 ||
                !report.at(field)[0].is_object() || report.at(field)[0].value("sha256", Json()) != ref.sha256)
                return std::nullopt;
        }
        Json outputs = descriptor.writes_outputs ? Json::array() : Json(nullptr);
        if (fs::exists(staged_outputs, ec)) {
            if (!descriptor.writes_outputs || !report.contains("files") || !report.at("files").is_array()) return std::nullopt;
            std::set<std::string> listed;
            for (const auto& name : report.at("files")) {
                if (!name.is_string()) return std::nullopt;
                listed.insert(name.get<std::string>());
            }
            Json found = Json::array();
            if (is_reparse(staged_outputs) || !fs::is_directory(staged_outputs, ec)) return std::nullopt;
            for (const auto& entry : fs::directory_iterator(staged_outputs)) {
                if (is_reparse(entry.path()) || !entry.is_regular_file()) return std::nullopt;
                const std::string name = utf8_name(entry.path().filename());
                if (!listed.count(name)) return std::nullopt;
                std::uint64_t bytes = 0;
                const std::string sha = file_hash(entry.path(), bytes);
                found.push_back({{"name", name}, {"bytes", bytes}, {"sha256", sha}});
            }
            if (found.size() != listed.size()) return std::nullopt;
            outputs = std::move(found);
        } else if (descriptor.writes_outputs && report.contains("files") && !report.at("files").empty()) {
            return std::nullopt;
        }
        const std::string sha = text_hash(text);
        if (now_ms() >= deadline) return std::nullopt;
        const fs::path published_outputs = dir / L"outputs";
        fs::remove_all(published_outputs, ec);
        if (outputs.is_array() && !outputs.empty() &&
            !MoveFileExW(staged_outputs.c_str(), published_outputs.c_str(), MOVEFILE_WRITE_THROUGH))
            return std::nullopt;
        fault_point("after_outputs");
        try {
            atomic_write(dir / L"report.json", text);
        } catch (...) {
            fs::remove_all(published_outputs, ec);
            throw;
        }
        fault_point("after_report");
        if (now_ms() >= deadline) {
            fs::remove(dir / L"report.json", ec);
            fs::remove_all(published_outputs, ec);
            return std::nullopt;
        }
        fs::remove(staging, ec);
        return Published{sha, outputs};
    }

    void run(const std::string& id) {
        Json request, trees;
        {
            std::lock_guard guard(mutex);
            const auto& receipt = jobs.at(id);
            if (receipt.at("state") != "queued") return;
            request = receipt.at("request");
            trees = receipt.value("source_trees", Json::object());
            const auto deadline = receipt.at("created_at_ms").get<std::int64_t>() + request.at("timeout_ms").get<std::int64_t>();
            if (now_ms() >= deadline) { update(id, "failed", "timeout"); return; }
        }
        const fs::path dir = job_dir(id);
        // Re-hash every tree snapshot: the operation runs on exactly the files recorded at submission.
        for (const auto& ref : source_refs(request)) {
            if (trees.contains(ref.name) && !tree_intact(dir, ref.name, trees.at(ref.name), ref.sha256)) {
                std::lock_guard guard(mutex);
                if (jobs.at(id).at("state") == "queued") update(id, "failed", "snapshot_changed");
                return;
            }
        }
        const fs::path staging = dir / L"staging";
        std::error_code ec;
        fs::remove_all(staging, ec);
        if (!CreateDirectoryW(staging.c_str(), nullptr)) {
            std::lock_guard guard(mutex);
            update(id, "failed", "internal_error");
            return;
        }
        std::int64_t deadline;
        Child child;
        {
            std::lock_guard guard(mutex);
            if (jobs.at(id).at("state") != "queued") return;
            deadline = jobs.at(id).at("created_at_ms").get<std::int64_t>() + request.at("timeout_ms").get<std::int64_t>();
            try {
                Json spec{{"operation", request.at("operation")}, {"parameters", request.at("options")},
                          {"sources", Json::object()}};
                for (const auto& ref : source_refs(request))
                    spec["sources"][ref.name] = utf8_name(
                        trees.contains(ref.name)
                            ? dir / L"tree" / fs::path(widen(ref.name)) /
                                  fs::path(widen(trees.at(ref.name).at("source").get<std::string>())).make_preferred()
                            : dir / ref.snapshot());
                atomic_write(dir / L"operation.json", spec.dump(2) + '\n');
                child = launch(exe, dir / L"operation.json", staging, dir, config.memory_limit_bytes);
            } catch (const std::exception&) {
                update(id, "failed", "launch_failed");
                return;
            }
            try {
                update(id, "running", {}, GetProcessId(child.process.h));
            } catch (...) {
                TerminateJobObject(child.job.h, 1);
                WaitForSingleObject(child.process.h, 5000);
                throw;
            }
        }

        std::string outcome;
        while (true) {
            const DWORD waited = WaitForSingleObject(child.process.h, kPollMs);
            std::lock_guard guard(mutex);
            if (stopping) outcome = "interrupted";
            else if (jobs.at(id).at("state") == "cancel_requested") outcome = "cancelled";
            else if (now_ms() >= deadline) outcome = "timeout";
            else if (waited == WAIT_FAILED) outcome = "wait_failed";
            if (!outcome.empty()) break;
            if (waited == WAIT_OBJECT_0) break;
        }
        if (!outcome.empty()) {
            TerminateJobObject(child.job.h, 1);
            WaitForSingleObject(child.process.h, 10000);
            fs::remove_all(staging, ec);
            std::lock_guard guard(mutex);
            if (outcome == "cancelled") update(id, "cancelled");
            else update(id, "failed", outcome);
            return;
        }
        DWORD code = 1;
        GetExitCodeProcess(child.process.h, &code);
        const bool memory_limited = code != 0 && code != 2 && memory_limit_hit(child);
        child.job.reset();  // kill-on-close removes anything the child left behind
        fault_pause("pause_before_publish");
        std::lock_guard guard(mutex);
        if (stopping) outcome = "interrupted";
        else if (jobs.at(id).at("state") == "cancel_requested") outcome = "cancelled";
        else if (now_ms() >= deadline) outcome = "timeout";
        std::optional<Published> published;
        std::vector<Handle> pins;  // released when run() returns, after the receipt commit
        if (outcome.empty() && (code == 0 || code == 2) && request.value("expected_revision", "pinned") == "current") {
            std::string refusal = "stale_revision";
            auto held = pin_live_sources(request, trees, refusal);
            if (held) pins = std::move(*held);
            else outcome = refusal;
        }
        if (outcome.empty() && (code == 0 || code == 2)) {
            try { published = publish_results(id, request, deadline); }
            catch (const std::exception&) {}
            if (!published && now_ms() >= deadline) outcome = "timeout";
        }
        fs::remove_all(staging, ec);
        if (outcome == "cancelled") {
            update(id, "cancelled");
        } else if (!outcome.empty()) {
            update(id, "failed", outcome);
        } else if (published) {
            try {
                update(id, "succeeded", {}, {}, published->report_sha, published->outputs);
            } catch (...) {
                // Publication order is outputs, report, receipt: without the succeeded receipt the published prefix
                // is withdrawn now, so no reader sees artifacts of a job that did not succeed.
                std::error_code report_ec, outputs_ec;
                fs::remove(dir / L"report.json", report_ec);
                fs::remove_all(dir / L"outputs", outputs_ec);
                if (report_ec || outputs_ec) {
                    // The receipt still says running, so the report endpoint refuses it and the next start withdraws
                    // the rest; record the failed withdrawal when the receipt can still be written.
                    try { update(id, "failed", "withdrawal_failed"); return; } catch (...) {}
                }
                throw;  // the worker records failed/internal_error
            }
        } else {
            update(id, "failed", (code == 0 || code == 2) ? "invalid_report"
                                 : memory_limited       ? "memory_limit"
                                                        : "exit_code_" + std::to_string(code));
        }
    }

    void worker() {
        while (true) {
            std::string id;
            {
                std::unique_lock guard(mutex);
                wake.wait(guard, [&] { return stopping || !queue.empty(); });
                if (stopping) return;
                id = queue.front();
                queue.pop_front();
            }
            try {
                run(id);
            } catch (const std::exception&) {
                std::lock_guard guard(mutex);
                try {
                    if (!kTerminal.count(jobs.at(id).at("state").get<std::string>())) update(id, "failed", "internal_error");
                } catch (const std::exception&) {}
            }
        }
    }

    void stop() {
        {
            std::lock_guard guard(mutex);
            if (stopped) return;
            stopping = true;
            stopped = true;
        }
        wake.notify_all();
        for (auto& thread : workers)
            if (thread.joinable()) thread.join();
        workers.clear();
        lock.reset();
    }
};

JobService::JobService(JobConfig config) : impl_(std::make_unique<Impl>()) {
    auto& s = *impl_;
    if (config.max_jobs == 0 || config.worker_count == 0 || config.memory_limit_bytes == 0)
        throw std::invalid_argument("Job service limits must be positive");
    std::error_code ec;
    if (!fs::is_directory(config.root, ec)) throw std::invalid_argument("Root must be an existing directory");
    s.root = fs::canonical(config.root);
    if (!fs::exists(config.store, ec)) fs::create_directories(config.store);
    if (is_reparse(fs::absolute(config.store))) throw std::invalid_argument("Store must not be a reparse point");
    s.store = fs::canonical(config.store);
    if (!fs::is_directory(s.store)) throw std::invalid_argument("Store must be a directory");
    if (s.store == s.root || same_or_within(s.store, s.root))
        throw std::invalid_argument("Store must not be the root or contain it");
    s.final_root = final_directory(s.root);
    s.final_store = final_directory(s.store);
    if (!fs::is_regular_file(config.executable, ec)) throw std::invalid_argument("Executable must be an existing file");
    s.exe = fs::canonical(config.executable);
    s.jobs_dir = s.store / L"jobs";
    s.config = std::move(config);
    s.lock = Handle(CreateFileW((s.store / L"service.lock").c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!s.lock) throw std::runtime_error("Job store is locked by another service");
    s.recover();
    for (std::size_t i = 0; i < s.config.worker_count; ++i) s.workers.emplace_back([&s] { s.worker(); });
}

nlohmann::json JobService::contracts() const { return service_contracts_json(); }

JobService::~JobService() {
    if (impl_) impl_->stop();
}

nlohmann::json JobService::submit(const nlohmann::json& request) { return impl_->submit(request); }

nlohmann::json JobService::list() {
    std::lock_guard guard(impl_->mutex);
    Json out = Json::array();
    std::vector<const Json*> ordered;
    for (const auto& [id, receipt] : impl_->jobs) ordered.push_back(&receipt);
    std::sort(ordered.begin(), ordered.end(), [](const Json* a, const Json* b) {
        return a->at("created_at_ms").get<std::int64_t>() < b->at("created_at_ms").get<std::int64_t>();
    });
    for (const auto* receipt : ordered) out.push_back(*receipt);
    return out;
}

nlohmann::json JobService::get(const std::string& id) {
    if (!valid_id(id)) bad(404, "not_found", "Unknown job");
    std::lock_guard guard(impl_->mutex);
    const auto found = impl_->jobs.find(id);
    if (found == impl_->jobs.end()) bad(404, "not_found", "Unknown job");
    return found->second;
}

nlohmann::json JobService::cancel(const std::string& id) {
    if (!valid_id(id)) bad(404, "not_found", "Unknown job");
    std::lock_guard guard(impl_->mutex);
    const auto found = impl_->jobs.find(id);
    if (found == impl_->jobs.end()) bad(404, "not_found", "Unknown job");
    const auto state = found->second.at("state").get<std::string>();
    if (state == "queued") {
        auto& q = impl_->queue;
        q.erase(std::remove(q.begin(), q.end(), id), q.end());
        return impl_->update(id, "cancelled");
    }
    if (state == "running") return impl_->update(id, "cancel_requested");
    return found->second;
}

nlohmann::json JobService::report(const std::string& id) {
    if (!valid_id(id)) bad(404, "not_found", "Unknown job");
    std::string text, expected_hash;
    {
        // The read happens under the store lock, so an eviction (which renames the folder under the same lock) can
        // never remove the report between the state check and the read.
        std::lock_guard guard(impl_->mutex);
        const auto found = impl_->jobs.find(id);
        if (found == impl_->jobs.end()) bad(404, "not_found", "Unknown job");
        if (found->second.at("state") != "succeeded") bad(409, "not_ready", "Report exists only for succeeded jobs");
        expected_hash = found->second.at("report_sha256").get<std::string>();
        text = read_small(impl_->job_dir(id) / L"report.json", kMaxReportBytes);
    }
    if (text_hash(text) != expected_hash) throw std::runtime_error("Stored report integrity check failed");
    const Json parsed = parse_bounded(text);
    if (parsed.is_discarded()) throw std::runtime_error("Stored report is corrupt");
    return parsed;
}

void JobService::shutdown() { impl_->stop(); }

} // namespace uzasset
