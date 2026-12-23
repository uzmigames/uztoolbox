// Read-only replay of a frozen production-v1 log: see production_inspect.hpp. The authority is
// Pipeline/production/run.py (event_hash, Production.__init__, check_chain, lifetime/history, state, accepted,
// changed_artifacts); every rule below names the runner code it reproduces.
#include "uzasset/production_inspect.hpp"

#include "uzasset/assembly.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <system_error>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>
#endif

namespace uzasset::production {
namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;

constexpr std::int64_t kMicrosPerHour = 3600000000LL;

// ---- Python-compatible JSON ---------------------------------------------------------------------------------------

// Validates number tokens while nlohmann parses: strict (a Python-written log) requires every float token to be
// Python's repr of its value; lenient (a recipe file, parsed by Python json.loads) only refuses integer tokens that
// overflowed 64 bits, whose Python int value nlohmann cannot hold.
struct NumberCheck : nlohmann::json_sax<Json> {
    bool strict{};
    std::string problem;
    std::size_t depth{}, nodes{};
    explicit NumberCheck(bool strict_mode) : strict(strict_mode) {}
    // Every value counts against kMaxJsonNodes and every container against kMaxJsonDepth, so the nlohmann DOM and the
    // recursive python_dumps only ever receive bounded input.
    bool count() {
        if (++nodes <= kMaxJsonNodes) return true;
        problem = "JSON has more than " + std::to_string(kMaxJsonNodes) + " values";
        return false;
    }
    bool open() {
        if (!count()) return false;
        if (++depth <= kMaxJsonDepth) return true;
        problem = "JSON nesting is deeper than " + std::to_string(kMaxJsonDepth);
        return false;
    }
    bool null() override { return count(); }
    bool boolean(bool) override { return count(); }
    bool number_integer(number_integer_t) override { return count(); }
    bool number_unsigned(number_unsigned_t) override { return count(); }
    bool number_float(number_float_t value, const string_t& token) override {
        if (!count()) return false;
        if (token.find_first_of(".eE") == std::string::npos) {
            problem = "integer " + token + " does not fit 64 bits";
            return false;
        }
        if (strict && (!std::isfinite(value) || python_float_repr(value) != token)) {
            problem = "number " + token + " is not Python's serialization of its value";
            return false;
        }
        return true;
    }
    bool string(string_t&) override { return count(); }
    bool binary(binary_t&) override { return count(); }
    bool start_object(std::size_t) override { return open(); }
    bool key(string_t&) override { return true; }
    bool end_object() override { --depth; return true; }
    bool start_array(std::size_t) override { return open(); }
    bool end_array() override { --depth; return true; }
    bool parse_error(std::size_t position, const std::string&, const nlohmann::detail::exception& error) override {
        problem = "malformed JSON at byte " + std::to_string(position) + ": " + error.what();
        return false;
    }
};

Json parse_checked(std::string_view text, bool strict) {
    NumberCheck check(strict);
    if (!Json::sax_parse(text.begin(), text.end(), &check)) {
        if (check.problem.rfind("malformed", 0) == 0) throw std::invalid_argument(check.problem);
        throw Unrepresentable(check.problem);
    }
    return Json::parse(text.begin(), text.end());
}

void dump_string(const std::string& s, std::string& out) {
    // json.encoder.py_encode_basestring: only '"', '\\' and C0 controls are escaped; everything else is raw UTF-8.
    out += '"';
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        default:
            if (c < 0x20) {
                char buffer[8];
                std::snprintf(buffer, sizeof buffer, "\\u%04x", static_cast<unsigned>(c));
                out += buffer;
            } else {
                out += static_cast<char>(c);
            }
        }
    }
    out += '"';
}

void dump(const Json& value, std::string& out) {
    switch (value.type()) {
    case Json::value_t::null: out += "null"; break;
    case Json::value_t::boolean: out += value.get<bool>() ? "true" : "false"; break;
    case Json::value_t::number_integer: out += std::to_string(value.get<std::int64_t>()); break;
    case Json::value_t::number_unsigned: out += std::to_string(value.get<std::uint64_t>()); break;
    case Json::value_t::number_float: out += python_float_repr(value.get<double>()); break;
    case Json::value_t::string: dump_string(value.get_ref<const std::string&>(), out); break;
    case Json::value_t::array: {
        out += '[';
        bool first = true;
        for (const Json& item : value) {
            if (!first) out += ", ";
            first = false;
            dump(item, out);
        }
        out += ']';
        break;
    }
    case Json::value_t::object: {
        // nlohmann objects are std::map ordered by UTF-8 bytes, which is Python's code-point order for sort_keys.
        out += '{';
        bool first = true;
        for (const auto& [key, item] : value.items()) {
            if (!first) out += ", ";
            first = false;
            dump_string(key, out);
            out += ": ";
            dump(item, out);
        }
        out += '}';
        break;
    }
    default: throw Unrepresentable("binary or discarded JSON values have no Python serialization");
    }
}

// Python truthiness of a JSON value (bool(x) after json.loads).
bool truthy(const Json& v) {
    switch (v.type()) {
    case Json::value_t::null: return false;
    case Json::value_t::boolean: return v.get<bool>();
    case Json::value_t::number_integer: return v.get<std::int64_t>() != 0;
    case Json::value_t::number_unsigned: return v.get<std::uint64_t>() != 0;
    case Json::value_t::number_float: return v.get<double>() != 0.0;
    case Json::value_t::string: return !v.get_ref<const std::string&>().empty();
    case Json::value_t::array:
    case Json::value_t::object: return !v.empty();
    default: return false;
    }
}

// dict.get(key, fallback) on a JSON object.
Json get(const Json& object, const char* key, const Json& fallback = nullptr) {
    auto it = object.find(key);
    return it == object.end() ? fallback : *it;
}

// ---- Python numbers used by the budget (int stays int; any float makes the sum a float) -------------------------

// A budget number as the runner adds it. Booleans (Python ints) and integers beyond int64 are refused: their Python
// arithmetic is not reproduced here.
Json budget_number(const Json& v, const std::string& what) {
    if (v.is_number_integer() && !v.is_number_unsigned()) return v;
    if (v.is_number_unsigned()) {
        if (v.get<std::uint64_t>() > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
            throw Unrepresentable(what + " integer beyond int64");
        return static_cast<std::int64_t>(v.get<std::uint64_t>());
    }
    if (v.is_number_float() && std::isfinite(v.get<double>())) return v;
    throw Unrepresentable(what + " is not a finite number");
}

Json py_add(const Json& a, const Json& b) {
    if (a.is_number_integer() && b.is_number_integer()) {
        const std::int64_t x = a.get<std::int64_t>(), y = b.get<std::int64_t>();
        if ((y > 0 && x > std::numeric_limits<std::int64_t>::max() - y) ||
            (y < 0 && x < std::numeric_limits<std::int64_t>::min() - y))
            throw Unrepresentable("budget sum overflows int64");
        return x + y;
    }
    return a.get<double>() + b.get<double>();
}

std::string py_str(const Json& number) {
    return number.is_number_float() ? python_float_repr(number.get<double>()) : std::to_string(number.get<std::int64_t>());
}

// timedelta(hours=h) in microseconds; a float whose microsecond count is not exact is refused rather than rounded
// differently from Python.
std::int64_t hours_us(const Json& hours) {
    if (hours.is_number_integer()) {
        const std::int64_t h = hours.get<std::int64_t>();
        if (h > 2000000 || h < -2000000) throw Unrepresentable("hours out of the supported range");
        return h * kMicrosPerHour;
    }
    const double us = hours.get<double>() * static_cast<double>(kMicrosPerHour);
    if (!std::isfinite(us) || std::fabs(us) > 9.0e15 || us != std::floor(us))
        throw Unrepresentable("hours " + python_float_repr(hours.get<double>()) + " is not a whole number of microseconds");
    return static_cast<std::int64_t>(us);
}

// ---- civil time (proleptic Gregorian, H. Hinnant's algorithms) ----------------------------------------------------

std::int64_t days_from_civil(std::int64_t y, unsigned m, unsigned d) {
    y -= m <= 2;
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

void civil_from_days(std::int64_t z, std::int64_t& y, unsigned& m, unsigned& d) {
    z += 719468;
    const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    y = static_cast<std::int64_t>(yoe) + era * 400 + (m <= 2);
}

int digits(std::string_view s, std::size_t at, std::size_t count) {
    if (at + count > s.size()) throw std::invalid_argument("truncated instant");
    int v = 0;
    for (std::size_t i = at; i < at + count; ++i) {
        if (s[i] < '0' || s[i] > '9') throw std::invalid_argument("instant has a non-digit");
        v = v * 10 + (s[i] - '0');
    }
    return v;
}

// ---- report helpers -----------------------------------------------------------------------------------------------

// A recorded evidence path must be relative to ROOT: rel() writes an absolute path for anything outside it.
bool inside_root(const std::string& path) {
    if (path.empty() || path.find('\\') != std::string::npos || path.find(':') != std::string::npos || path[0] == '/')
        return false;
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t stop = std::min(path.find('/', start), path.size());
        const std::string_view part(path.data() + start, stop - start);
        if (part.empty() || part == "." || part == "..") return false;
        start = stop + 1;
    }
    return true;
}

fs::path utf8_path(const std::string& text) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(text.data()), text.size()));
}

struct ReadRefused : std::invalid_argument {
    using std::invalid_argument::invalid_argument;
};
struct ReadMissing : ReadRefused {
    using ReadRefused::ReadRefused;
};
struct ReadTooLarge : ReadRefused {
    using ReadRefused::ReadRefused;
};

#ifdef _WIN32
struct Handle {
    HANDLE h = INVALID_HANDLE_VALUE;
    Handle() = default;
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() {
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
};

// The location an open handle actually names, after every symlink, junction and path trick has been resolved.
std::wstring final_path(HANDLE h, const std::string& what) {
    std::wstring buffer(512, L' ');
    for (;;) {
        const DWORD n = GetFinalPathNameByHandleW(h, buffer.data(), static_cast<DWORD>(buffer.size()),
                                                  FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (n == 0) throw ReadRefused("cannot resolve the location of " + what);
        if (n < buffer.size()) {
            buffer.resize(n);
            return buffer;
        }
        buffer.resize(static_cast<std::size_t>(n) + 1);
    }
}

void open_handle(Handle& file, const fs::path& path, bool directory, const std::string& what) {
    file.h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                         directory ? FILE_FLAG_BACKUP_SEMANTICS : FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file.h == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) throw ReadMissing(what + " is missing");
        throw ReadRefused("cannot open " + what);
    }
}
#endif

#ifdef _WIN32
// Incremental SHA-256 (Windows BCrypt, as assembly::sha256_hex), so an artifact is hashed in fixed-size chunks.
class StreamHash {
public:
    StreamHash() {
        if (BCryptOpenAlgorithmProvider(&alg_, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0)
            throw ReadRefused("BCrypt SHA256 unavailable");
        if (BCryptCreateHash(alg_, &hash_, nullptr, 0, nullptr, 0, 0) < 0) {
            BCryptCloseAlgorithmProvider(alg_, 0);
            throw ReadRefused("SHA256 failed");
        }
    }
    ~StreamHash() {
        BCryptDestroyHash(hash_);
        BCryptCloseAlgorithmProvider(alg_, 0);
    }
    StreamHash(const StreamHash&) = delete;
    StreamHash& operator=(const StreamHash&) = delete;
    void update(const char* data, std::size_t size) {
        if (BCryptHashData(hash_, reinterpret_cast<PUCHAR>(const_cast<char*>(data)), static_cast<ULONG>(size), 0) < 0)
            throw ReadRefused("SHA256 failed");
    }
    std::string hex() {
        unsigned char value[32];
        if (BCryptFinishHash(hash_, value, sizeof value, 0) < 0) throw ReadRefused("SHA256 failed");
        static constexpr char kDigits[] = "0123456789abcdef";
        std::string out;
        for (unsigned char b : value) {
            out += kDigits[b >> 4];
            out += kDigits[b & 15];
        }
        return out;
    }

private:
    BCRYPT_ALG_HANDLE alg_{};
    BCRYPT_HASH_HANDLE hash_{};
};
#endif

// The canonical root every read must stay under, resolved once through its own links. An empty root (a log given
// relative to the working directory) stands for the working directory.
fs::path resolve_root(const fs::path& given) {
    const fs::path root = given.empty() ? fs::current_path() : given;
#ifdef _WIN32
    Handle dir;
    open_handle(dir, root, true, "the root");
    return fs::path(final_path(dir.h, "the root"));
#else
    std::error_code ec;
    fs::path canonical = fs::canonical(root, ec);
    if (ec) throw ReadRefused("cannot resolve the root");
    return canonical;
#endif
}

bool under(const fs::path& resolved, const fs::path& root) {
    const fs::path rel = resolved.lexically_relative(root);
    return !rel.empty() && rel.is_relative() && *rel.begin() != ".." && rel != ".";
}

// Opens ROOT/rel, refuses it unless the opened file itself resolves under the canonical root (a symlink, junction or
// reparse ancestor leading elsewhere is refused), and streams at most `limit` bytes from that same handle to `sink`
// in chunks of `chunk` bytes: neither a path swap after the check nor a file growing after it was sized can bypass
// the containment or the bound.
template <class Sink>
void read_contained(const fs::path& root, const fs::path& resolved_root, const std::string& rel, std::uintmax_t limit,
                    std::size_t chunk, const std::string& what, Sink&& sink) {
    const fs::path path = root / utf8_path(rel);
    std::uintmax_t total = 0;
    std::vector<char> buffer(std::max<std::size_t>(chunk, 1));
#ifdef _WIN32
    Handle file;
    open_handle(file, path, false, what);
    if (!under(fs::path(final_path(file.h, what)), resolved_root)) throw ReadRefused(what + " resolves outside the root");
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file.h, &info)) throw ReadRefused("cannot inspect " + what);
    if (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) throw ReadMissing(what + " is not a regular file");
    for (;;) {
        DWORD n = 0;
        if (!ReadFile(file.h, buffer.data(), static_cast<DWORD>(std::min<std::size_t>(buffer.size(), 1u << 30)), &n, nullptr))
            throw ReadRefused("cannot read " + what);
        if (n == 0) return;
        total += n;
        if (total > limit) throw ReadTooLarge(what + " exceeds its size limit");
        sink(buffer.data(), static_cast<std::size_t>(n));
    }
#else
    std::error_code ec;
    if (!fs::exists(path, ec)) throw ReadMissing(what + " is missing");
    if (!fs::is_regular_file(path, ec)) throw ReadMissing(what + " is not a regular file");
    const fs::path resolved = fs::canonical(path, ec);
    if (ec || !under(resolved, resolved_root)) throw ReadRefused(what + " resolves outside the root");
    std::ifstream in(resolved, std::ios::binary);
    if (!in) throw ReadRefused("cannot open " + what);
    while (in) {
        in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const auto n = static_cast<std::size_t>(in.gcount());
        total += n;
        if (total > limit) throw ReadTooLarge(what + " exceeds its size limit");
        if (n) sink(buffer.data(), n);
    }
    if (in.bad()) throw ReadRefused("cannot read " + what);
#endif
}

std::string read_text(const fs::path& root, const fs::path& resolved_root, const std::string& rel, std::uintmax_t limit,
                      std::size_t chunk, const std::string& what) {
    std::string text;
    read_contained(root, resolved_root, rel, limit, chunk, what,
                   [&](const char* data, std::size_t n) { text.append(data, n); });
    return text;
}

// SHA-256 of an artifact, streamed in fixed-size chunks: memory stays at one chunk whatever the artifact size.
std::string hash_contained(const fs::path& root, const fs::path& resolved_root, const std::string& rel,
                           std::uintmax_t limit, std::size_t chunk, const std::string& what) {
#ifdef _WIN32
    StreamHash hash;
    read_contained(root, resolved_root, rel, limit, chunk, what,
                   [&](const char* data, std::size_t n) { hash.update(data, n); });
    return hash.hex();
#else
    return assembly::sha256_hex(read_text(root, resolved_root, rel, limit, chunk, what));
#endif
}

// Event actions: the ones state() reads per stage, and the observational ones it never reads. Anything else is
// unknown and refuses a conclusion.
const std::set<std::string> kStageActions{"open", "result", "review", "decision", "invalidated", "accept",
                                          "owner_continue", "restored", "review_format_authorized"};
// Observational: events state() never reads per stage. The resume blocks and texture-set changes are global
// records read by the budget projection (reconstruction.budget_decisions), visible_deadline and the pieces.
const std::set<std::string> kObservational{"references", "review_started", "panel_started", "panel", "astra", "pruned",
                                           "owner_resume_block", "panel_resume_block", "texture_sets", "orphan_set_aside"};

// Policy the replay never evaluates: always listed, so a consumer cannot read the report as a qualification.
const std::vector<std::string> kNotEvaluated{
    "references prerequisite freshness (require_references; preflight is replayed without it)",
    "owner quote verification against transcripts (owner_said)",
    "recipe adoption validation at decide time (the reopen events it appended are replayed as recorded)",
    "cross-session three-hour/three-method blocker budget (a coordinator record, not a runner counter)",
    "shared equipment bindings (shared_equipment.validate; a log with bindings is unsupported)",
    "hidden-donor (base) and after-checkpoint hair checkpoints (unsupported when recorded)"};

// run.py Production.format_incomplete: a failed review whose only differences are reviewers' structurally invalid
// PASS answers (every verdict passes with no differences) is not a verdict; one format completion may follow it.
const std::vector<std::string> kFormatReasons{
    "PASS requires every checklist item exactly once", "invalid or duplicate checklist item", "check must be an object",
    "check images must cite supplied image IDs once", "check requires a specific visible observation",
    "PASS must inspect every supplied image"};

struct Problem : std::runtime_error {
    using std::runtime_error::runtime_error;
};
// run.py Invalid and Blocked raised by the policy the replay reproduces (availability, assembled high, preflight).
struct RunInvalid : std::runtime_error {
    using std::runtime_error::runtime_error;
};
struct RunBlocked : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// datetime + timedelta (run.py Production.state): Python adds to the local wall time and raises OverflowError outside
// years 1..9999. The sum is checked before it is made, and a result Python would refuse is refused, never formatted.
void add_us(Instant& instant, std::int64_t us) {
    if ((us > 0 && instant.utc_us > std::numeric_limits<std::int64_t>::max() - us) ||
        (us < 0 && instant.utc_us < std::numeric_limits<std::int64_t>::min() - us))
        throw Unrepresentable("deadline arithmetic overflows 64-bit microseconds");
    instant.utc_us += us;
    static const std::int64_t min_local = days_from_civil(1, 1, 1) * 86400LL * 1000000LL;
    static const std::int64_t max_local = (days_from_civil(9999, 12, 31) + 1) * 86400LL * 1000000LL - 1;
    const std::int64_t offset_us = static_cast<std::int64_t>(instant.offset_minutes) * 60000000LL;
    if (instant.utc_us > max_local - offset_us || instant.utc_us < min_local - offset_us)
        throw Unrepresentable("deadline is outside Python datetime's years 1..9999");
}

class Replay {
public:
    Replay(fs::path root, const InspectLimits& limits, Instant now) : root_(std::move(root)), limits_(limits), now_(now) {}

    Json run(const std::string& log) {
        Json report{{"schema", "uzasset.production-inspect/1"}, {"evaluation_utc", isoformat(now_)}, {"log", log},
                    {"writes", Json::array()}, {"not_evaluated", kNotEvaluated}};
        try {
            load(log);
            if (integrity_.empty()) replay();
        } catch (const Unrepresentable& e) {
            integrity_.push_back(std::string("unrepresentable value: ") + e.what());
        } catch (const Problem& e) {
            integrity_.push_back(e.what());
        } catch (const std::invalid_argument& e) {
            integrity_.push_back(std::string("malformed: ") + e.what());
        } catch (const Json::exception& e) {
            integrity_.push_back(std::string("malformed: ") + e.what());
        }
        report["integrity_errors"] = integrity_;
        report["unsupported_policy"] = unsupported_;
        report["actions"] = actions_;
        if (!integrity_.empty()) {
            report["recorded_state"] = nullptr;
            report["would_invalidate"] = nullptr;
            report["recipe"] = nullptr;
            report["verdict"] = "invalid";
            report["available"] = nullptr;
            report["preflight"] = nullptr;
        } else {
            report["recorded_state"] = states_;
            report["would_invalidate"] = invalidate_;
            report["recipe"] = recipe_info_;
            report["pieces"] = pieces_;   // the init pieces with every recorded texture-set change applied
            report["available"] = {{"lanes", available_}, {"error", available_error_}, {"assembled_ready", assembled_ready_},
                                   {"visible_deadline", visible_deadline_}, {"assembled", assembled_}};
            report["preflight"] = preflight_;
            report["verdict"] = unsupported_.empty() ? "replayed" : "unsupported";
        }
        return report;
    }

private:
    std::string read(const std::string& rel, std::uintmax_t limit, const std::string& what) const {
        try {
            return read_text(root_, resolved_root_, rel, limit, limits_.read_chunk_bytes, what);
        } catch (const ReadRefused& e) {
            throw Problem(e.what());
        }
    }

    fs::path root_, resolved_root_;
    InspectLimits limits_;
    Instant now_;
    Json events_ = Json::array();
    Json recipe_;
    Json pieces_;
    std::vector<std::string> integrity_, unsupported_;
    Json actions_ = Json::object();
    Json states_ = Json::array();
    Json invalidate_ = Json::object();
    Json recipe_info_ = Json::object();
    Json available_, available_error_, assembled_ready_, preflight_, visible_deadline_, assembled_;

    void unsupported(const std::string& what) {
        if (std::find(unsupported_.begin(), unsupported_.end(), what) == unsupported_.end()) unsupported_.push_back(what);
    }

    void evidence_path(const Json& value, const std::string& where) {
        if (!value.is_string()) throw Problem(where + ": evidence path is not a string");
        if (!inside_root(value.get<std::string>()))
            throw Problem(where + ": evidence path '" + value.get<std::string>() + "' leaves the root");
    }

    void artifacts_paths(const Json& artifacts, const std::string& where) {
        if (!artifacts.is_object()) throw Problem(where + ": artifacts is not an object");
        for (const auto& [name, files] : artifacts.items()) {
            if (!files.is_array()) throw Problem(where + ": artifacts." + name + " is not a list");
            for (const Json& f : files) {
                if (!f.is_object() || !f.contains("path") || !f.contains("sha256") || !f["sha256"].is_string())
                    throw Problem(where + ": artifact entry needs path and sha256");
                evidence_path(f["path"], where);
            }
        }
    }

    // Production.__init__ + check_chain, plus the event shape the runner always writes.
    void load(const std::string& log) {
        if (!inside_root(log)) throw Problem("log path '" + log + "' leaves the root");
        try {
            resolved_root_ = resolve_root(root_);
        } catch (const ReadRefused& e) {
            throw Problem(e.what());
        }
        const std::string text = read(log, limits_.max_log_bytes, "production log");
        const Json data = parse_python_json(text);
        if (!data.is_object()) throw Problem("production log is not an object");
        if (get(data, "schema") != "production-v1") {
            unsupported("unknown log schema " + get(data, "schema").dump());
            throw Problem("log schema is not production-v1");
        }
        for (const auto& [key, value] : data.items())
            if (key != "schema" && key != "events") unsupported("unknown top-level key '" + key + "'");
        const Json events = get(data, "events");
        if (!events.is_array()) throw Problem("events is not a list");
        if (events.empty()) throw Problem("empty log: no init event");
        if (events.size() > limits_.max_events) throw Problem("event count exceeds the inspection limit");
        Json prev = nullptr;
        for (std::size_t i = 0; i < events.size(); ++i) {
            const Json& e = events[i];
            const std::string at = "event " + std::to_string(i);
            if (!e.is_object()) throw Problem(at + " is not an object");
            if (get(e, "seq") != Json(i) || get(e, "prev") != prev || !get(e, "hash").is_string() ||
                get(e, "hash") != event_hash(e))
                throw Problem(at + " is not the runner's: broken seq/prev/hash chain (edited by hand)");
            static const std::set<std::string> keys{"seq", "utc", "action", "piece", "stage", "data", "prev", "hash"};
            for (const auto& [key, value] : e.items())
                if (!keys.count(key)) unsupported(at + ": unknown event key '" + key + "'");
            for (const char* key : {"utc", "action", "piece", "stage", "data"})
                if (!e.contains(key)) throw Problem(at + " lacks " + key);
            if (!e["utc"].is_string() || !e["action"].is_string() || !e["data"].is_object() ||
                !(e["piece"].is_string() || e["piece"].is_null()) || !(e["stage"].is_string() || e["stage"].is_null()))
                throw Problem(at + " has a malformed utc, action, piece, stage or data");
            parse_instant(e["utc"].get<std::string>());
            prev = e["hash"];
        }
        events_ = events;
        const Json& init = events_[0];
        if (init["action"] != "init") throw Problem("missing init: event 0 is '" + init["action"].get<std::string>() + "'");
        const Json& d = init["data"];
        if (!d.contains("recipe") || !d.contains("recipe_sha256") || !d["recipe_sha256"].is_string() ||
            !d.contains("pieces") || !d["pieces"].is_array() || !d.contains("refs") || !d["refs"].is_object())
            throw Problem("init event lacks recipe, recipe_sha256, pieces or refs");
        evidence_path(d["recipe"], "init recipe");
        for (const Json& p : d["pieces"])
            if (!p.is_object() || !p.contains("id") || !p["id"].is_string() || !p.contains("kind") || !p["kind"].is_string())
                throw Problem("init piece lacks a string id or kind");
        pieces_ = d["pieces"];
        classify();
        load_recipe();
    }

    void classify() {
        for (std::size_t i = 0; i < events_.size(); ++i) {
            const Json& e = events_[i];
            const std::string action = e["action"].get<std::string>();
            const std::string at = "event " + std::to_string(i) + " (" + action + ")";
            actions_[action] = actions_.value(action, 0) + 1;
            if (action == "init") {
                if (i != 0) unsupported(at + ": a second init");
            } else if (action == "shared_equipment" || action == "shared_equipment_invalidated") {
                unsupported(at + ": shared equipment bindings are outside the native runner by the scoped contract amendment of "
                                 "2026-11-03 (E2), reopened when a recipe contains {shared:} or a ledger records a shared binding");
            } else if (!kStageActions.count(action) && !kObservational.count(action)) {
                unsupported(at + ": unknown action");
            }
            const Json& d = e["data"];
            if ((action == "result" || action == "accept" || action == "owner_continue") && d.contains("artifacts"))
                artifacts_paths(d["artifacts"], at);
            if (action == "open" && d.contains("dir")) evidence_path(d["dir"], at + " dir");
            if (action == "decision" && truthy(get(d, "recipe"))) evidence_path(d["recipe"], at + " recipe");
            if (action == "decision" && truthy(get(d, "equipment_extension"))) {
                // Production.__init__: the extension's pieces (and references) replace the init's from here on; its
                // scoped checkpoint gates only the added equipment (checkpoint_scope)
                const Json extension = get(d, "equipment_extension");
                if (!extension.is_object() || !extension.contains("pieces") || !extension["pieces"].is_array() ||
                    !extension.contains("refs") || !extension["refs"].is_object() || !extension.contains("refs_sha256") ||
                    !extension["refs_sha256"].is_object())
                    throw Problem(at + ": equipment extension lacks pieces, refs or refs_sha256");
                for (const Json& p : extension["pieces"])
                    if (!p.is_object() || !p.contains("id") || !p["id"].is_string() || !p.contains("kind") || !p["kind"].is_string())
                        throw Problem(at + ": equipment extension piece lacks a string id or kind");
                pieces_ = extension["pieces"];
            }
            if (action == "texture_sets") {   // the owner's texture-set change of one painted piece (set_texture_sets)
                const Json sets = get(d, "texture_sets");
                bool known = false;
                for (Json& p : pieces_)
                    if (p["id"] == e["piece"] && sets.is_array()) {
                        p["texture_sets"] = sets;
                        known = true;
                    }
                if (!known) unsupported(at + ": texture sets of an unknown piece or without a list");
            }
            if (action == "owner_continue" && d.contains("preserved_artifacts") && d["preserved_artifacts"].is_array())
                for (const Json& move : d["preserved_artifacts"])
                    for (const char* key : {"original", "resolved"})
                        if (move.is_object() && move.contains(key) && move[key].is_object() && move[key].contains("path"))
                            evidence_path(move[key]["path"], at + " preserved artifact");
        }
    }

    // Production.__init__: the recipe is the file of the last adoption with a path, else the init recipe; the file,
    // not the snapshot, is what the runner reads. guard_recipe pins its raw SHA-256.
    void load_recipe() {
        std::string path = events_[0]["data"]["recipe"].get<std::string>();
        std::vector<std::string> pinned{events_[0]["data"]["recipe_sha256"].get<std::string>()};
        for (const Json& e : events_) {
            if (e["action"] != "decision") continue;
            if (truthy(get(e["data"], "recipe"))) path = e["data"]["recipe"].get<std::string>();
            if (truthy(get(e["data"], "recipe_sha256"))) {
                if (!e["data"]["recipe_sha256"].is_string()) throw Problem("decision recipe_sha256 is not a string");
                pinned.push_back(e["data"]["recipe_sha256"].get<std::string>());
            }
        }
        const std::string text = read(path, limits_.max_log_bytes, "recipe " + path);
        recipe_ = parse_checked(text, false);
        if (!recipe_.is_object() || get(recipe_, "schema") != "production-recipe-v1")
            unsupported("recipe " + path + " schema is not production-recipe-v1");
        if (!recipe_.contains("kinds") || !recipe_["kinds"].is_object()) throw Problem("recipe has no kinds object");
        const std::string sha = assembly::sha256_hex(text);
        recipe_info_ = {{"path", path}, {"sha256", sha}, {"pinned_sha256", pinned.back()},
                        {"matches_pin", sha == pinned.back()},
                        {"matches_init_snapshot", get(events_[0]["data"], "recipe_snapshot") == recipe_}};
        if (sha != pinned.back())
            unsupported("recipe " + path + " changed since it was pinned: every runner command but status blocks "
                        "(guard_recipe)");
    }

    // Production.recipe_stages / stages / kind.
    Json stages(const std::string& piece) {
        std::string kind;
        for (const Json& p : pieces_)
            if (p["id"] == piece) { kind = p["kind"].get<std::string>(); break; }
        const Json overrides_all = get(recipe_, "piece_stage_overrides", Json::object());
        if (!overrides_all.is_object()) throw Problem("piece_stage_overrides must be an object");
        const Json overrides = get(overrides_all, piece.c_str(), Json::object());
        if (!overrides.is_object()) throw Problem("piece stage overrides must be objects");
        for (const auto& [id, o] : overrides.items())
            if (!o.is_object()) throw Problem("piece stage overrides must be objects");
        const Json kinds = recipe_["kinds"];
        if (!kinds.contains(kind) || !kinds[kind].is_object() || !kinds[kind].contains("stages") ||
            !kinds[kind]["stages"].is_array())
            throw Problem("recipe has no stages for kind '" + kind + "'");
        Json out = Json::array();
        for (const Json& stage : kinds[kind]["stages"]) {
            if (!stage.is_object() || !stage.contains("id") || !stage["id"].is_string())
                throw Problem("recipe stage lacks a string id");
            Json merged = stage;
            const Json o = get(overrides, stage["id"].get<std::string>().c_str(), Json::object());
            for (const auto& [key, value] : o.items()) merged[key] = value;
            out.push_back(std::move(merged));
        }
        return out;
    }

    std::vector<const Json*> lifetime(const std::string& piece, const std::string& stage) const {
        std::vector<const Json*> out;
        for (const Json& e : events_)
            if (e["piece"] == piece && e["stage"] == stage) out.push_back(&e);
        return out;
    }

    // Events of one stage after its last invalidation; a "restored" event brings back the history before the
    // invalidation it names (run.py restore_assembly / restore_adoption).
    std::vector<const Json*> history(const std::string& piece, const std::string& stage) const {
        std::vector<const Json*> out;
        std::map<std::string, std::vector<const Json*>> before;
        for (const Json* e : lifetime(piece, stage)) {
            if ((*e)["action"] == "invalidated") {
                before[(*e)["hash"].get<std::string>()] = out;
                out.clear();
            } else if ((*e)["action"] == "restored") {
                const Json& key = get((*e)["data"], "invalidation");
                if (!key.is_string() || !before.count(key.get<std::string>()))
                    throw Problem(piece + "/" + stage + ": restored event names no invalidation of this stage");
                out = before[key.get<std::string>()];
            } else {
                out.push_back(e);
            }
        }
        return out;
    }

    // resume_block.utc: an isoformat (Z allowed) that must carry a zero UTC offset.
    static Instant block_utc(const Json& value, const char* what) {
        if (!value.is_string()) throw Problem(std::string(what) + " is not a string");
        std::string text = value.get<std::string>();
        if (!text.empty() && text.back() == 'Z') text = text.substr(0, text.size() - 1) + "+00:00";
        const Instant t = parse_instant(text);
        if (t.offset_minutes != 0) throw Problem(std::string(what) + ": block timestamps must include UTC (+00:00 or Z)");
        return t;
    }

    static bool names_stage(const Json& stages, const std::string& piece, const std::string& stage) {
        if (!stages.is_array()) throw Problem("resume block stages is not a list");
        for (const Json& s : stages)
            if (s.is_array() && s.size() == 2 && s[0] == piece && s[1] == stage) return true;
        return false;
    }

    // min(time_box_h, stage_time_box_h["piece/stage"]) as a timedelta(hours=...) in microseconds.
    static std::int64_t stricter_box_us(const Json& data, const Json& time_box, const std::string& piece,
                                        const std::string& stage) {
        const Json boxes = get(data, "stage_time_box_h");
        const std::string key = piece + "/" + stage;
        if (!boxes.is_object() || !boxes.contains(key)) throw Problem("resume block lacks stage_time_box_h for " + key);
        const Json own = budget_number(boxes[key], "stage_time_box_h");
        const double a = time_box.get<double>(), b = own.get<double>();
        return hours_us(b < a ? own : time_box);   // Python min: the first argument on a tie
    }

    // reconstruction.budget_decisions: the stage's decisions plus one synthetic grant (1 attempt, 0 hours, a resume
    // deadline) per resume block that names the stage, in event order.
    std::vector<Json> budget_decisions(const std::string& piece, const std::string& stage, const Json& time_box) const {
        std::vector<Json> out;
        for (const Json& e : events_) {
            const std::string action = e["action"].get<std::string>();
            if (action == "decision") {
                if (e["piece"] == piece && e["stage"] == stage) out.push_back(e);
                continue;
            }
            if (action != "owner_resume_block" && action != "panel_resume_block") continue;
            const Json& data = e["data"];
            if (!names_stage(get(data, "stages"), piece, stage)) continue;
            Instant end = block_utc(get(data, "deadline_utc"), "deadline_utc");
            Instant boxed = block_utc(get(data, "started_utc"), "started_utc");
            add_us(boxed, stricter_box_us(data, time_box, piece, stage));
            if (boxed.utc_us < end.utc_us) end = boxed;
            const bool owner = action == "owner_resume_block";
            Json synthetic = e;
            synthetic["data"] = Json{{"by", owner ? "owner" : "panel"}, {"attempts", 1}, {"hours", 0},
                                     {owner ? "owner_resume_deadline" : "panel_resume_deadline", isoformat(end)},
                                     {"resume_block_id", get(data, "id")}};
            out.push_back(synthetic);
        }
        return out;
    }

    // reconstruction.deadline_cap: the last resume block naming the stage, when it is the panel's, caps the deadline.
    std::optional<Instant> deadline_cap(const std::string& piece, const std::string& stage, const Json* time_box) const {
        const Json* grant = nullptr;
        for (const Json& e : events_)
            if ((e["action"] == "owner_resume_block" || e["action"] == "panel_resume_block") &&
                names_stage(get(e["data"], "stages"), piece, stage))
                grant = &e;
        if (!grant || (*grant)["action"] != "panel_resume_block") return std::nullopt;
        const Json& data = (*grant)["data"];
        Instant end = block_utc(get(data, "deadline_utc"), "deadline_utc");
        if (time_box) {
            Instant boxed = block_utc(get(data, "started_utc"), "started_utc");
            add_us(boxed, stricter_box_us(data, *time_box, piece, stage));
            if (boxed.utc_us < end.utc_us) end = boxed;
        }
        return end;
    }

    static bool format_incomplete(const Json& data) {
        if (truthy(get(data, "passed")) || truthy(get(data, "format_completion_of"))) return false;
        const Json differences = get(data, "differences");
        if (!truthy(differences)) return false;
        if (!differences.is_array()) throw Problem("review differences is not a list");
        for (const Json& x : differences) {
            if (!x.is_string()) throw Problem("review difference is not a string");
            const std::string text = x.get<std::string>();
            bool any = false;
            for (const std::string& reason : kFormatReasons) {
                const std::string suffix = ": invalid stage review evidence: " + reason;
                any = any || (text.size() >= suffix.size() && text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0);
            }
            if (!any) return false;
        }
        const Json verdicts = get(data, "verdicts", Json::object());
        if (!verdicts.is_object()) throw Problem("review verdicts is not an object");
        for (const auto& [who, v] : verdicts.items())
            if (!v.is_object() || get(v, "pass") != Json(true) || truthy(get(v, "differences"))) return false;
        return true;
    }

    static const Json& field(const Json& event, const char* key) {
        const Json& d = event["data"];
        if (!d.contains(key)) throw Problem("event " + event["seq"].dump() + " (" + event["action"].get<std::string>() +
                                            ") lacks data." + key);
        return d[key];
    }

    // Production.continuation_provenance: undo each preserved move (resolved back to original, same sha256) on a copy
    // of the continuation's artifacts; it must then equal the result's artifacts.
    static bool continuation_provenance(const Json& data, const Json& original) {
        Json restored = get(data, "artifacts", Json::object());
        const Json moves = get(data, "preserved_artifacts", Json::array());
        if (!restored.is_object() || !moves.is_array()) throw Problem("owner_continue artifacts or moves are malformed");
        for (const Json& move : moves) {
            if (!move.is_object() || !move.contains("group") || !move["group"].is_string() || !move.contains("resolved") ||
                !move.contains("original") || !move["original"].is_object() || !move["resolved"].is_object())
                throw Problem("owner_continue preserved move is malformed");
            const std::string group = move["group"].get<std::string>();
            if (!restored.contains(group) || !restored[group].is_array()) return false;   // .get(group, []): a new list
            Json& items = restored[group];
            auto it = std::find(items.begin(), items.end(), move["resolved"]);
            if (it == items.end() || get(move["original"], "sha256") != get(move["resolved"], "sha256")) return false;
            *it = move["original"];
        }
        return restored == original;
    }

    // Production.state.
    Json state(const std::string& piece, const std::string& stage, const Json& definition) {
        const auto life = lifetime(piece, stage);
        const auto h = history(piece, stage);
        std::vector<const Json*> opens_life;
        for (const Json* e : life)
            if ((*e)["action"] == "open") opens_life.push_back(e);
        if (!definition.contains("time_box_h")) throw Problem(piece + "/" + stage + ": recipe stage lacks time_box_h");
        const Json time_box = budget_number(definition["time_box_h"], "time_box_h");
        const std::vector<Json> decisions = budget_decisions(piece, stage, time_box);
        Json hours_sum = 0, attempts_sum = 0;
        for (const Json& e : decisions) {
            hours_sum = py_add(hours_sum, budget_number(get(e["data"], "hours", 0), "decision hours"));
            const Json a = get(e["data"], "attempts", 0);
            if (!a.is_number_integer()) throw Unrepresentable("decision attempts is not an integer");
            attempts_sum = py_add(attempts_sum, budget_number(a, "decision attempts"));
        }
        const Json hours = py_add(time_box, hours_sum);
        const Json base_attempts = get(definition, "attempts", 2);
        if (!base_attempts.is_number_integer()) throw Unrepresentable("stage attempts is not an integer");
        Json s{{"attempts_used", opens_life.size()},
               {"attempts_max", py_add(budget_number(base_attempts, "stage attempts"), attempts_sum)},
               {"started", opens_life.empty() ? Json(nullptr) : (*opens_life[0])["utc"]},
               {"time_box_h", hours}, {"status", "pending"}, {"attempt", nullptr}, {"token", nullptr},
               {"artifacts", Json::object()}, {"why", nullptr}, {"deadline", nullptr}};
        if (!opens_life.empty()) {
            Instant d = parse_instant(s["started"].get<std::string>());
            add_us(d, hours_us(time_box));
            for (const Json& e : decisions) {
                const Json& data = e["data"];
                if (get(data, "by") == "panel" && truthy(get(data, "panel_resume_deadline"))) {
                    if (!data["panel_resume_deadline"].is_string()) throw Problem("panel_resume_deadline is not a string");
                    d = parse_instant(data["panel_resume_deadline"].get<std::string>());
                } else if (get(data, "by") == "owner" && truthy(get(data, "owner_resume_deadline"))) {
                    if (!data["owner_resume_deadline"].is_string()) throw Problem("owner_resume_deadline is not a string");
                    d = parse_instant(data["owner_resume_deadline"].get<std::string>());
                } else {
                    add_us(d, hours_us(budget_number(get(data, "hours", 0), "decision hours")));
                }
            }
            s["deadline"] = isoformat(d);
        } else if (!decisions.empty()) {
            // a stage never opened but named by a resume block: its deadline is the block's (as recorded)
            Json resumed = nullptr;
            bool any = false;
            for (const Json& e : decisions)
                if (truthy(get(e["data"], "resume_block_id"))) {
                    resumed = get(e["data"], "panel_resume_deadline", get(e["data"], "owner_resume_deadline"));
                    any = true;
                }
            if (any) s["deadline"] = resumed;
        }
        if (const auto cap = deadline_cap(piece, stage, &time_box); cap && truthy(s["deadline"])) {
            if (!s["deadline"].is_string()) throw Problem("deadline is not a string");
            const Instant d = parse_instant(s["deadline"].get<std::string>());
            s["deadline"] = isoformat(cap->utc_us <= d.utc_us ? *cap : d);   // min(cap, deadline): cap on a tie
        }
        std::vector<const Json*> opens;
        for (const Json* e : h)
            if ((*e)["action"] == "open") opens.push_back(e);
        if (!opens.empty()) {
            const Json& last_open = *opens.back();
            s["attempt"] = field(last_open, "attempt");
            s["token"] = get(last_open["data"], "token");
            const std::int64_t open_seq = last_open["seq"].get<std::int64_t>();
            const Json* result = nullptr;
            const Json* review = nullptr;
            for (const Json* e : h) {
                if ((*e)["seq"].get<std::int64_t>() <= open_seq) continue;
                if (!result && (*e)["action"] == "result") result = e;
                if (!review && (*e)["action"] == "review" && !truthy(get((*e)["data"], "infrastructure")) &&
                    !format_incomplete((*e)["data"]))
                    review = e;
            }
            if (!result) {
                s["status"] = "open";
            } else if (!truthy(field(*result, "passed"))) {
                s["status"] = "failed";
                s["why"] = field(*result, "failures");
            } else if (truthy(get(definition, "review")) && !review) {
                s["status"] = "awaiting_review";
                s["artifacts"] = field(*result, "artifacts");
            } else if (review && !truthy(field(*review, "passed"))) {
                s["status"] = "failed";
                s["why"] = field(*review, "differences");
                // The last owner continuation after this review, bound to this attempt, result and review, whose
                // recorded artifacts restore (through its preserved moves) exactly the result's artifacts.
                const Json* continued = nullptr;
                for (const Json* e : h) {
                    if ((*e)["seq"].get<std::int64_t>() <= open_seq || (*e)["action"] != "owner_continue" ||
                        (*e)["seq"].get<std::int64_t>() <= (*review)["seq"].get<std::int64_t>())
                        continue;
                    const Json& data = (*e)["data"];
                    if (get(data, "attempt") == s["attempt"] && get(data, "result_hash") == (*result)["hash"] &&
                        get(data, "review_hash") == (*review)["hash"] &&
                        continuation_provenance(data, field(*result, "artifacts")))
                        continued = e;
                }
                if (continued) {
                    s["status"] = "done";
                    s["artifacts"] = field(*continued, "artifacts");
                    s["owner_continued"] = true;
                    s["retained_differences"] = field(*continued, "differences");
                }
            } else {
                s["status"] = "done";
                s["artifacts"] = field(*result, "artifacts");
            }
        }
        const std::string status = s["status"].get<std::string>();
        if ((status == "pending" || status == "failed") && !opens_life.empty() &&
            s["attempts_used"].get<std::int64_t>() >= s["attempts_max"].get<std::int64_t>()) {
            Json why = truthy(s["why"]) ? s["why"] : Json::array();
            if (!why.is_array()) throw Problem(piece + "/" + stage + ": failure reasons are not a list");
            why.push_back(std::to_string(opens_life.size()) + "/" + s["attempts_max"].dump() + " attempts spent");
            s["status"] = "blocked";
            s["why"] = why;
        }
        const std::string now_status = s["status"].get<std::string>();
        // the owner's format window (review_format_authorized) replaces the deadline of an awaiting review
        Json review_deadline = s["deadline"];
        if (now_status == "awaiting_review")
            for (const Json* e : h)
                if ((*e)["action"] == "review_format_authorized" && field(*e, "attempt") == s["attempt"])
                    review_deadline = field(*e, "deadline");
        if ((now_status == "pending" || now_status == "open" || now_status == "failed" || now_status == "awaiting_review") &&
            truthy(review_deadline)) {
            if (!review_deadline.is_string()) throw Problem("review deadline is not a string");
            if (now_.utc_us > parse_instant(review_deadline.get<std::string>()).utc_us) {   // strict now > deadline
                s["status"] = "blocked";
                s["why"] = Json::array({"time box of " + py_str(hours) + " h ran out at " + s["deadline"].get<std::string>()});
            }
        }
        return s;
    }

    // ---- availability, assembled high and preflight (Production.available, assembled_*, preflight) ----------------

    std::string kind_of(const std::string& piece) const {
        for (const Json& p : pieces_)
            if (p["id"] == piece) return p["kind"].get<std::string>();
        throw RunInvalid("unknown piece " + piece);   // run.py: StopIteration
    }

    static std::vector<std::string> ids_of(const Json& definitions) {
        std::vector<std::string> ids;
        for (const Json& d : definitions) ids.push_back(d["id"].get<std::string>());
        return ids;
    }

    // Python set(x) of a dict (its keys) or of a list of strings.
    static std::set<std::string> key_set(const Json& v) {
        std::set<std::string> out;
        if (v.is_object())
            for (const auto& [key, value] : v.items()) out.insert(key);
        else if (v.is_array())
            for (const Json& item : v)
                if (item.is_string()) out.insert(item.get<std::string>());
        return out;
    }

    Json state_of(const std::string& piece, const std::string& stage) {
        for (const Json& d : stages(piece))
            if (d["id"] == stage) return state(piece, stage, d);
        throw RunInvalid(piece + " has no stage " + stage);   // run.py stage_def: StopIteration
    }

    bool accepted_of(const std::string& piece, const std::string& stage) {
        const Json st = state_of(piece, stage);
        if (st["status"] != "done") return false;
        for (const Json* e : history(piece, stage))
            if ((*e)["action"] == "accept" && field(*e, "artifacts") == st["artifacts"]) return true;
        return false;
    }

    const Json* last_open(const std::string& piece, const std::string& stage) const {
        const Json* opened = nullptr;
        for (const Json* e : history(piece, stage))
            if ((*e)["action"] == "open") opened = e;
        return opened;
    }

    // Every registered file exists and still has its sha256.
    bool artifacts_intact(const Json& artifacts) { return !first_changed(artifacts); }

    // The first registered file (group by group) that is missing or no longer has its sha256.
    std::optional<std::string> first_changed(const Json& artifacts) {
        for (const auto& [name, files] : artifacts.items())
            for (const Json& f : files) {
                const std::string path = f["path"].get<std::string>();
                try {
                    if (hash_contained(root_, resolved_root_, path, limits_.max_artifact_bytes, limits_.read_chunk_bytes,
                                       "artifact " + path) != f["sha256"].get<std::string>())
                        return path;
                } catch (const ReadMissing&) {
                    return path;
                } catch (const ReadRefused& e) {
                    throw Problem(e.what());
                }
            }
        return std::nullopt;
    }

    // Production.assembled_config: the checkpoint and the one assembly piece, or nothing; RunInvalid when malformed.
    std::optional<std::pair<Json, std::string>> assembled_config() {
        const Json config = get(recipe_, "assembled_high_checkpoint");
        if (config.is_null()) return std::nullopt;
        if (!config.is_object() || get(config, "stage") != "assembled_high")
            throw RunInvalid("assembled_high_checkpoint requires stage assembled_high");
        const Json assembly_kind = get(recipe_, "assembly_kind");
        std::vector<std::string> assembly;
        for (const Json& p : pieces_)
            if (p["kind"] == assembly_kind) assembly.push_back(p["id"].get<std::string>());
        if (assembly.size() != 1) throw RunInvalid("assembled_high_checkpoint requires one existing assembly piece");
        const Json definitions = stages(assembly[0]);
        if (definitions.empty() || definitions[0]["id"] != "assembled_high")
            throw RunInvalid("assembled_high must be the first assembly stage");
        const Json& gate = definitions[0];
        const Json review = get(gate, "review", Json::object());
        if (!review.is_object()) throw RunInvalid("assembled_high review is not an object");
        const auto outputs = key_set(get(gate, "outputs", Json::object()));
        const auto images = key_set(get(review, "images", Json::array()));
        if (!outputs.count("scene") || !outputs.count("board") || !outputs.count("report") || !truthy(get(gate, "gates")) ||
            !truthy(get(review, "checklist")) || !images.count("ref:canonical") || !images.count("output:board"))
            throw RunInvalid("assembled_high requires scene, board, report, technical gate and reference review");
        const Json prerequisites = get(config, "prerequisites", Json::object());
        if (!prerequisites.is_object())
            throw RunInvalid("assembled_high prerequisites must cover every non-assembly kind; unknown kinds are forbidden");
        std::set<std::string> allowed = key_set(recipe_["kinds"]);
        if (assembly_kind.is_string()) allowed.erase(assembly_kind.get<std::string>());
        for (const Json& p : pieces_)
            if (p["id"] != assembly[0] && !prerequisites.contains(p["kind"].get<std::string>()))
                throw RunInvalid("assembled_high prerequisites must cover every non-assembly kind; unknown kinds are forbidden");
        for (const auto& [kind, end] : prerequisites.items())
            if (!allowed.count(kind))
                throw RunInvalid("assembled_high prerequisites must cover every non-assembly kind; unknown kinds are forbidden");
        if (!recipe_.contains("slice_kind")) throw RunInvalid("recipe lacks slice_kind");   // run.py: KeyError
        // Production.checkpoint_contract: the scoped forms (hair after the checkpoint, a hidden-donor base slice) need
        // the registered reference contract, which this replay does not read: fail closed as unsupported.
        const Json after = get(config, "after_checkpoint_kinds", Json::array());
        const Json slice_end = get(config, "slice_end", "high");
        const Json support_only = get(config, "support_only_slice", false);
        if (!after.is_array() || !(after.empty() || after == Json::array({"hair"})))
            throw RunInvalid("only realistic hair may be authored after the checkpoint");
        if (slice_end != "high" && slice_end != "base") throw RunInvalid("slice_end must be high or hidden-donor base");
        if (!support_only.is_boolean()) throw RunInvalid("support_only_slice must be boolean");
        if (support_only.get<bool>() && slice_end != "base") throw RunInvalid("support-only slice requires hidden-donor base");
        if (!after.empty() || slice_end != "high" || support_only.get<bool>() || config.contains("visible_delivery_slice"))
            unsupported("hidden-donor base / support-only slice / hair after the checkpoint are outside the native runner by the "
                        "scoped contract amendment of 2026-11-03 (E1), reopened when a current or adopted recipe declares them");
        for (const Json& p : pieces_) {
            const std::string id = p["id"].get<std::string>();
            if (id == assembly[0]) continue;
            const Json defs = stages(id);
            const auto ids = ids_of(defs);
            const Json& end = prerequisites[p["kind"].get<std::string>()];
            const auto at = end.is_string() ? std::find(ids.begin(), ids.end(), end.get<std::string>()) : ids.end();
            if (at == ids.end() || (end != "source" && end != "high" && end != "fit" && end != "base"))
                throw RunInvalid("assembled_high prerequisites must end at source, high or rigid fit");
            std::string required = p["kind"] == recipe_["slice_kind"] ? slice_end.get<std::string>() : "fit";
            if (required == "high" && std::find(ids.begin(), ids.end(), "high") == ids.end())
                required = "fit";   // a stylized recipe's slice is a part kind (source/fit), with no body high stage
            if (end == "base" && (p["kind"] != recipe_["slice_kind"] || ids.empty() || ids[0] != "base"))
                throw RunInvalid("hidden-donor base must be the slice first stage");
            if (end != required)
                throw RunInvalid("assembled_high requires " + required + " evidence for " + p["kind"].get<std::string>());
            for (std::size_t i = 0; i <= static_cast<std::size_t>(at - ids.begin()); ++i) {
                const std::string sid = ids[i];
                const auto outs = key_set(get(defs[i], "outputs", Json::object()));
                if (sid == "remesh" || sid == "low_uv" || sid == "uv" || sid == "bake" || sid == "paint" ||
                    outs.count("low") || outs.count("uv_report") || outs.count("maps") || outs.count("spp"))
                    throw RunInvalid("assembled_high prerequisite mixes downstream low/UV/bake/paint");
            }
        }
        return std::make_pair(config, assembly[0]);
    }

    // Production.checkpoint_scope: when the last owner equipment extension introduced the assembled-high checkpoint,
    // the checkpoint gates only the pieces it added; otherwise (or without a checkpoint) every piece.
    std::optional<std::set<std::string>> checkpoint_scope() {
        const Json* extension = nullptr;
        for (auto it = events_.rbegin(); it != events_.rend() && !extension; ++it)
            if ((*it)["action"] == "decision" && truthy(get((*it)["data"], "equipment_extension"))) extension = &(*it)["data"]["equipment_extension"];
        if (!extension || !truthy(get(*extension, "scoped_checkpoint")) || !assembled_config()) return std::nullopt;
        const Json added = get(*extension, "added_ids");
        if (!added.is_array()) throw RunInvalid("KeyError: 'added_ids'");
        std::set<std::string> ids;
        for (const Json& id : added)
            if (id.is_string()) ids.insert(id.get<std::string>());
        return ids;
    }

    bool after_checkpoint(const Json& config, const Json& piece) const {
        const Json after = get(config, "after_checkpoint_kinds", Json::array());
        return after.is_array() && std::find(after.begin(), after.end(), piece["kind"]) != after.end();
    }

    // Production.assembled_inputs: the evidence the checkpoint's open recorded; RunBlocked when a part is not done or
    // an input changed. An owner-continued stage is done evidence, flagged with its retained differences; under a
    // scoped checkpoint the creature that existed before the extension is support (owner_continued_support).
    Json assembled_inputs(const Json& config, const std::string& assembly) {
        const auto scope = checkpoint_scope();
        Json evidence{{"config", config}, {"parts", Json::object()}};
        for (const Json& p : pieces_) {
            const std::string id = p["id"].get<std::string>();
            if (id == assembly || after_checkpoint(config, p)) continue;
            evidence["parts"][id] = Json::array();
            Json list = Json::array();
            for (const Json& d : stages(id)) {
                const std::string sid = d["id"].get<std::string>();
                const Json st = state(id, sid, d);
                const bool support = scope && !scope->count(id);
                if (st["status"] != "done") throw RunBlocked("assembled high needs done " + id + "/" + sid);
                if (const auto changed = first_changed(st["artifacts"])) throw RunBlocked("assembled high input changed: " + *changed);
                Json events = Json::array();
                for (const Json* e : history(id, sid))
                    if ((*e)["action"] == "result" || (*e)["action"] == "review") events.push_back((*e)["hash"]);
                Json entry{{"stage", d}, {"events", events}, {"artifacts", st["artifacts"]}};
                if (truthy(get(st, "owner_continued"))) {
                    if (support) {
                        entry["owner_continued_support"] = true;
                    } else {
                        entry["owner_continued"] = true;
                        entry["retained_differences"] = get(st, "retained_differences");
                    }
                }
                list.push_back(entry);
                if (d["id"] == config["prerequisites"][p["kind"].get<std::string>()]) break;
            }
            evidence["parts"][id] = list;
        }
        return evidence;
    }

    // Production.assembled_ready: an owner continuation (verified quote, recorded deviations) releases the checkpoint
    // too; it stays labelled owner_continued, never a panel pass.
    bool assembled_ready() {
        const auto setting = assembled_config();
        if (!setting) return true;
        const auto& [config, assembly] = *setting;
        const std::string stage = config["stage"].get<std::string>();
        const Json st = state_of(assembly, stage);
        if (st["status"] != "done") return false;
        if (!artifacts_intact(st["artifacts"])) return false;
        const Json* opened = last_open(assembly, stage);
        if (!opened) return false;
        try {
            return get((*opened)["data"], "assembled_inputs") == assembled_inputs(config, assembly);
        } catch (const RunBlocked&) {
            return false;
        }
    }

    // Production.requirements_met.
    bool requirements_met(const std::string& piece) {
        const Json requires_ = get(get(get(recipe_, "lanes", Json::object()), "requires", Json::object()),
                                   kind_of(piece).c_str(), Json::array());
        for (const Json& item : requires_) {
            const std::string text = item.get<std::string>();
            if (text == "*") {
                for (const Json& p : pieces_) {
                    if (p["id"] == piece) continue;
                    for (const Json& d : stages(p["id"].get<std::string>()))
                        if (state(p["id"].get<std::string>(), d["id"].get<std::string>(), d)["status"] != "done") return false;
                }
                continue;
            }
            const std::size_t slash = text.find('/');
            const std::string kind = text.substr(0, slash), stage = slash == std::string::npos ? "" : text.substr(slash + 1);
            const Json* target = nullptr;
            for (const Json& p : pieces_)
                if (p["kind"] == kind) { target = &p; break; }
            if (!target || state_of((*target)["id"].get<std::string>(), stage)["status"] != "done") return false;
        }
        return true;
    }

    // Production.owner_pre_slice_scope: only the last adoption with a snapshot, by the owner, whose snapshot holds the
    // same mapping as the current recipe.
    Json owner_pre_slice_scope(const char* key) {
        const Json* last = nullptr;
        for (const Json& e : events_)
            if (e["action"] == "decision" && truthy(get(e["data"], "recipe_snapshot"))) last = &e;
        if (!last || get((*last)["data"], "by") != "owner") return Json::object();
        const Json mapping = get(recipe_, key, Json::object());
        if (mapping != get((*last)["data"]["recipe_snapshot"], key, Json::object())) return Json::object();
        return mapping;
    }

    bool pre_slice_authorized(const std::string& piece, const std::string& stage) {
        const std::string kind = kind_of(piece);
        const Json sources = owner_pre_slice_scope("owner_pre_slice_sources");
        if (sources.is_object() && get(sources, kind.c_str()) == stage) return true;
        const Json through_scope = owner_pre_slice_scope("owner_pre_slice_through");
        const Json through = through_scope.is_object() ? get(through_scope, kind.c_str()) : Json();
        const auto ids = ids_of(stages(piece));
        const auto t = through.is_string() ? std::find(ids.begin(), ids.end(), through.get<std::string>()) : ids.end();
        const auto s = std::find(ids.begin(), ids.end(), stage);
        if (t == ids.end() || s == ids.end() || s > t) return false;
        return stage == ids[0] || requirements_met(piece);
    }

    // Production.delivery_slice: the first piece and the recipe's checkpoint (a hidden-donor support-only slice is
    // reported unsupported by assembled_config and falls back to the same pair here).
    std::pair<std::string, std::string> delivery_slice() {
        if (!recipe_.contains("owner_checkpoint_after") || !recipe_["owner_checkpoint_after"].is_string())
            throw Problem("recipe lacks owner_checkpoint_after");   // run.py: KeyError
        return {pieces_[0]["id"].get<std::string>(), recipe_["owner_checkpoint_after"].get<std::string>()};
    }

    // Production.visible_deadline.
    std::optional<Instant> visible_deadline() {
        const Json hours = get(recipe_, "slice_visible_deadline_h");
        if (!truthy(hours)) return std::nullopt;
        const auto slice = delivery_slice();
        Instant d = parse_instant(events_[0]["utc"].get<std::string>());
        add_us(d, hours_us(budget_number(hours, "slice_visible_deadline_h")));
        for (const Json& e : events_) {
            const std::string action = e["action"].get<std::string>();
            if (action == "owner_resume_block" || action == "panel_resume_block") {
                if (names_stage(get(e["data"], "stages"), slice.first, "paint"))
                    d = block_utc(get(e["data"], "deadline_utc"), "deadline_utc");
                continue;
            }
            if (action != "decision") continue;
            const Json& data = e["data"];
            // an older piece-targeted paint grant recorded the stage resume without its painted-slice clock
            const bool slice_paint_resume = get(data, "by") == "owner" && truthy(get(data, "owner_resume_deadline")) &&
                                            e["piece"] == slice.first && e["stage"] == "paint";
            if (!truthy(get(data, "visible_deadline"))) {
                if (slice_paint_resume) {
                    if (!data["owner_resume_deadline"].is_string()) throw Problem("owner_resume_deadline is not a string");
                    const Instant resumed = parse_instant(data["owner_resume_deadline"].get<std::string>());
                    if (resumed.utc_us > d.utc_us) d = resumed;   // max(deadline, resumed): the first on a tie
                }
                continue;
            }
            if (get(data, "by") == "owner" && truthy(get(data, "owner_resume_visible_deadline"))) {
                if (!data["owner_resume_visible_deadline"].is_string()) throw Problem("owner_resume_visible_deadline is not a string");
                d = parse_instant(data["owner_resume_visible_deadline"].get<std::string>());
            } else {
                add_us(d, hours_us(budget_number(get(data, "hours", 0), "decision hours")));
            }
        }
        if (const auto cap = deadline_cap(slice.first, "paint", nullptr); cap && cap->utc_us < d.utc_us) return cap;
        return d;
    }

    bool lanes_open() {
        const auto slice = delivery_slice();
        return truthy(get(get(recipe_, "lanes", Json::object()), "after_checkpoint")) && accepted_of(slice.first, slice.second);
    }

    static Json with_status(Json st, const char* status, const std::string& why) {
        st["status"] = status;
        st["why"] = Json::array({why});
        return st;
    }

    // Production.checkpoint_lanes: before the assembled-high checkpoint, the source/fit preparation of the gated pieces
    // (every non-assembly piece, or only the scope), then the checkpoint itself.
    Json checkpoint_lanes(const Json& config, const std::string& assembly, const std::optional<std::set<std::string>>& scope) {
        Json preparation = Json::array();
        for (const Json& p : pieces_) {
            const std::string id = p["id"].get<std::string>();
            if (id == assembly || after_checkpoint(config, p) || (scope && !scope->count(id))) continue;
            for (const Json& d : stages(id)) {
                const std::string sid = d["id"].get<std::string>();
                Json st = state(id, sid, d);
                // An owner-continued stage advances the lane; it stays labelled owner_continued, never a panel pass.
                if (st["status"] != "done") {
                    if (sid == "fit" && !requirements_met(id))
                        st = with_status(st, "blocked", "rigid fit dependencies not passed; body/low_uv would create a "
                                                        "checkpoint cycle");
                    preparation.push_back(Json::array({id, sid, st}));
                    break;
                }
                if (d["id"] == config["prerequisites"][p["kind"].get<std::string>()]) break;
            }
        }
        if (!preparation.empty()) return preparation;
        try {
            assembled_inputs(config, assembly);
        } catch (const RunBlocked&) {
            return Json::array();
        }
        Json st = state_of(assembly, config["stage"].get<std::string>());
        if (st["status"] == "done")
            st = with_status(st, st["attempts_used"].get<std::int64_t>() >= st["attempts_max"].get<std::int64_t>()
                                     ? "blocked" : "failed",
                             "assembled high approval is stale; original attempts and deadline retained");
        return Json::array({Json::array({assembly, config["stage"], st})});
    }

    static void extend_lanes(Json& into, const Json& more) {
        for (const Json& lane : more) into.push_back(lane);
    }

    // Production.available: [piece, stage, state] of every lane that may move now. Equipment an owner extension added
    // runs beside the existing creature: its pieces pass their own assembled-high checkpoint (scope), the creature's
    // lanes keep moving.
    Json available() {
        const auto setting = assembled_config();
        const auto scope = checkpoint_scope();
        if (scope && setting && truthy(get(setting->first, "support_only_slice")))
            throw RunBlocked("hidden-donor support routing cannot use scoped equipment-extension lanes");
        if (scope) {
            const auto& [config, assembly] = *setting;
            std::vector<std::string> creature;
            for (const Json& p : pieces_)
                if (!scope->count(p["id"].get<std::string>()) && p["id"] != assembly) creature.push_back(p["id"].get<std::string>());
            Json lanes = slice_lanes(creature);
            if (!assembled_ready()) {
                extend_lanes(lanes, checkpoint_lanes(config, assembly, scope));
                return lanes;
            }
            // the equipment's later stages are not held by the creature's slice checkpoint or deadline; each still
            // needs the assembled-high checkpoint (require_assembled)
            for (const Json& p : pieces_) {
                const std::string id = p["id"].get<std::string>();
                if (!scope->count(id)) continue;
                for (const Json& d : stages(id)) {
                    const Json st = state(id, d["id"].get<std::string>(), d);
                    if (st["status"] != "done") {
                        lanes.push_back(Json::array({id, d["id"], st}));
                        break;
                    }
                }
            }
            return lanes;
        }
        if (setting && !assembled_ready()) return checkpoint_lanes(setting->first, setting->second, std::nullopt);
        std::vector<std::string> all;
        for (const Json& p : pieces_) all.push_back(p["id"].get<std::string>());
        return slice_lanes(all);
    }

    // Production.slice_lanes: the slice route over `pieces` (ids in piece order): the first pending piece alone before
    // the slice checkpoint (or its owner-authorized sources), one stage per piece whose requirements are met after it.
    Json slice_lanes(const std::vector<std::string>& pieces) {
        const auto [slice_piece, checkpoint] = delivery_slice();
        const auto deadline = visible_deadline();
        const bool pre_slice = !lanes_open();
        Json lanes = Json::array();
        for (const std::string& id : pieces) {
            for (const Json& d : stages(id)) {
                const std::string sid = d["id"].get<std::string>();
                Json st = state(id, sid, d);
                if (st["status"] != "done") {
                    const bool source_authorized = pre_slice && pre_slice_authorized(id, sid);
                    if (!source_authorized && deadline && now_.utc_us > deadline->utc_us &&
                        state_of(slice_piece, "paint")["status"] != "done" && st["status"] != "blocked")
                        st = with_status(st, "blocked", "no painted slice by " + isoformat(*deadline) + ": report to the owner");
                    lanes.push_back(Json::array({id, sid, st}));
                    break;
                }
                if (id == slice_piece && sid == checkpoint && !accepted_of(id, checkpoint)) {
                    st["status"] = "awaiting_owner";
                    lanes.push_back(Json::array({id, sid, st}));
                    break;
                }
            }
        }
        if (lanes.empty()) return lanes;
        if (!lanes_open()) {
            Json sources = Json::array();
            for (const Json& lane : lanes)
                if (pre_slice_authorized(lane[0].get<std::string>(), lane[1].get<std::string>())) sources.push_back(lane);
            if (!sources.empty()) return sources;
            return Json::array({lanes[0]});
        }
        Json out = Json::array();
        for (const Json& lane : lanes)
            if (lane[0] == slice_piece || requirements_met(lane[0].get<std::string>())) out.push_back(lane);
        return out;
    }

    // Production.preflight without require_references: guard_recipe, verify(quiet) and the assembled-input
    // invalidation, as the writes it would append and the class of what it raises.
    Json preflight(const Json& changed, const Json& invalidate_stages) {
        Json writes = Json::array();
        if (!recipe_info_["matches_pin"].get<bool>()) return {{"error", "Blocked"}, {"writes", writes}};
        if (!changed.empty()) {
            Json reason = Json::array();
            for (const Json& c : changed) reason.push_back(c["path"]);
            for (const Json& ps : invalidate_stages)
                writes.push_back({{"action", "invalidated"}, {"piece", ps[0]}, {"stage", ps[1]}, {"data", {{"reason", reason}}}});
            return {{"error", "Blocked"}, {"writes", writes}};
        }
        const auto setting = assembled_config();
        if (setting) {
            const auto& [config, assembly] = *setting;
            const std::string stage = config["stage"].get<std::string>();
            if (const Json* opened = last_open(assembly, stage)) {
                Json current;
                try {
                    current = assembled_inputs(config, assembly);
                } catch (const RunBlocked&) {
                    current = nullptr;
                }
                if (get((*opened)["data"], "assembled_inputs") != current) {
                    const Json reason = Json::array({"assembled high inputs changed"});
                    writes.push_back({{"action", "invalidated"}, {"piece", assembly}, {"stage", stage}, {"data", {{"reason", reason}}}});
                    for (const Json& p : pieces_) {
                        const std::string id = p["id"].get<std::string>();
                        const auto ids = ids_of(stages(id));
                        std::size_t start = 1;   // Production.checkpoint_downstream_start(part, config, assembly, 1)
                        if (id != assembly && after_checkpoint(config, p)) {
                            start = 0;
                        } else if (id != assembly) {
                            const auto at = std::find(ids.begin(), ids.end(),
                                                      config["prerequisites"][p["kind"].get<std::string>()].get<std::string>());
                            if (at == ids.end()) throw RunInvalid("prerequisite stage missing");   // run.py: ValueError
                            start = static_cast<std::size_t>(at - ids.begin()) + 1;
                        }
                        for (std::size_t i = start; i < ids.size(); ++i)
                            if (!history(id, ids[i]).empty())
                                writes.push_back({{"action", "invalidated"}, {"piece", id}, {"stage", ids[i]},
                                                  {"data", {{"reason", reason}}}});
                    }
                }
            }
        }
        return {{"error", nullptr}, {"writes", writes}};
    }

    // Runs one policy evaluation, reporting run.py's exception class instead of propagating it.
    template <class F>
    static Json guarded(F&& f, Json& error) {
        try {
            error = nullptr;
            return f();
        } catch (const RunBlocked&) {
            error = "Blocked";
        } catch (const RunInvalid&) {
            error = "Invalid";
        } catch (const Problem&) {
            error = "Invalid";
        } catch (const Json::exception&) {
            error = "Invalid";
        }
        return nullptr;
    }

    void policy() {
        available_ = guarded([&] { return available(); }, available_error_);
        // What Production.require_assembled reads: the checkpoint, the parts' prerequisite stages, and whether the
        // current inputs can be built and equal the ones the checkpoint's last open recorded.
        Json assembled_error;
        assembled_ = guarded([&]() -> Json {
            const auto setting = assembled_config();
            if (!setting) return nullptr;
            const auto& [config, assembly] = *setting;
            const std::string stage = config["stage"].get<std::string>();
            const auto scope = checkpoint_scope();
            Json scoped = nullptr;   // checkpoint_scope: the pieces the checkpoint gates when an extension introduced it
            if (scope) scoped = Json(std::vector<std::string>(scope->begin(), scope->end()));
            Json out{{"piece", assembly}, {"stage", stage}, {"prerequisites", config["prerequisites"]},
                     {"after_checkpoint_kinds", get(config, "after_checkpoint_kinds", Json::array())}, {"scope", scoped},
                     {"inputs_error", nullptr}, {"inputs_message", nullptr}, {"opened_inputs_match", false}};
            try {
                const Json inputs = assembled_inputs(config, assembly);
                const Json* opened = last_open(assembly, stage);
                out["opened_inputs_match"] = opened && get((*opened)["data"], "assembled_inputs") == inputs;
            } catch (const RunBlocked& e) {
                out["inputs_error"] = "Blocked";
                out["inputs_message"] = e.what();
            }
            return out;
        }, assembled_error);
        if (!assembled_error.is_null()) assembled_ = {{"error", assembled_error}};
        Json deadline_error;
        visible_deadline_ = guarded([&]() -> Json {
            const auto d = visible_deadline();
            return d ? Json(isoformat(*d)) : Json();
        }, deadline_error);
        Json ignored;
        assembled_ready_ = guarded([&]() -> Json {
            if (get(recipe_, "assembled_high_checkpoint").is_null()) return nullptr;
            return assembled_ready();
        }, ignored);
        if (!ignored.is_null()) assembled_ready_ = ignored;
        Json error;
        Json result = guarded([&] { return preflight(invalidate_["changed"], invalidate_["stages"]); }, error);
        preflight_ = result.is_null() ? Json{{"error", error}, {"writes", Json::array()}} : result;
    }

    void replay() {
        std::vector<std::pair<std::string, std::string>> order;
        std::vector<Json> recorded;
        for (const Json& p : pieces_) {
            const std::string piece = p["id"].get<std::string>();
            for (const Json& definition : stages(piece)) {
                const std::string stage = definition["id"].get<std::string>();
                Json st = state(piece, stage, definition);
                // Production.accepted: an accept event in the current history bound to exactly these artifacts.
                bool accepted = false;
                if (st["status"] == "done")
                    for (const Json* e : history(piece, stage))
                        if ((*e)["action"] == "accept" && field(*e, "artifacts") == st["artifacts"]) accepted = true;
                order.emplace_back(piece, stage);
                recorded.push_back({{"piece", piece}, {"stage", stage}, {"state", st}, {"accepted", accepted},
                                    {"history_events", history(piece, stage).size()},
                                    {"lifetime_events", lifetime(piece, stage).size()}});
            }
        }
        // Stage events naming a piece/stage the recipe does not have are never read by state(): report them.
        // Observational events carry their own labels (the references panel records "character"/"references").
        for (const Json& e : events_) {
            if ((e["piece"].is_null() && e["stage"].is_null()) || !kStageActions.count(e["action"].get<std::string>()))
                continue;
            const bool known = std::any_of(order.begin(), order.end(), [&](const auto& ps) {
                return e["piece"] == ps.first && e["stage"] == ps.second;
            });
            if (!known)
                unsupported("event " + e["seq"].dump() + " names " + e["piece"].dump() + "/" + e["stage"].dump() +
                            ", which the recipe order does not contain");
        }
        states_ = recorded;
        // Production.changed_artifacts and the stages verify() would invalidate (it is not called).
        Json changed = Json::array();
        std::optional<std::size_t> first;
        for (std::size_t i = 0; i < recorded.size(); ++i) {
            for (const auto& [name, files] : recorded[i]["state"]["artifacts"].items()) {
                for (const Json& f : files) {
                    const std::string path = f["path"].get<std::string>();
                    std::string reason;
                    try {
                        if (hash_contained(root_, resolved_root_, path, limits_.max_artifact_bytes,
                                           limits_.read_chunk_bytes, "artifact " + path) != f["sha256"].get<std::string>())
                            reason = "sha256 differs";
                    } catch (const ReadMissing&) {
                        reason = "missing";
                    } catch (const ReadTooLarge&) {
                        unsupported(path + ": registered artifact exceeds the inspection hash limit");
                        continue;
                    } catch (const ReadRefused& e) {
                        throw Problem(e.what());
                    }
                    if (reason.empty()) continue;
                    changed.push_back({{"piece", order[i].first}, {"stage", order[i].second}, {"path", path},
                                       {"reason", reason}});
                    if (!first) first = i;
                }
            }
        }
        Json stages_out = Json::array();
        if (first)
            for (std::size_t i = *first; i < order.size(); ++i)
                if (!history(order[i].first, order[i].second).empty())
                    stages_out.push_back(Json::array({order[i].first, order[i].second}));
        invalidate_ = {{"changed", changed}, {"stages", stages_out}};
        policy();
    }
};

} // namespace

Json parse_python_json(std::string_view text) { return parse_checked(text, true); }

std::string python_float_repr(double value) {
    if (!std::isfinite(value)) throw Unrepresentable("NaN and infinity are not valid JSON");
    // Shortest round-trip digits, as Python's repr (dtoa mode 0); then Python's layout: fixed notation for a decimal
    // point position in (-4, 16], exponent notation with at least two exponent digits otherwise.
    std::array<char, 64> buffer{};
    const auto [end, ec] = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value, std::chars_format::scientific);
    if (ec != std::errc()) throw Unrepresentable("float formatting failed");
    std::string text(buffer.data(), end);
    std::string sign;
    if (!text.empty() && text[0] == '-') {
        sign = "-";
        text.erase(0, 1);
    }
    const std::size_t e = text.find('e');
    std::string mantissa = text.substr(0, e);
    const int exponent = std::stoi(text.substr(e + 1));
    std::string digits_only;
    for (char c : mantissa)
        if (c != '.') digits_only += c;
    while (digits_only.size() > 1 && digits_only.back() == '0') digits_only.pop_back();
    const int decpt = exponent + 1;
    const int n = static_cast<int>(digits_only.size());
    std::string out;
    if (value == 0.0) return sign + "0.0";
    if (decpt <= -4 || decpt > 16) {
        out = digits_only.substr(0, 1);
        if (n > 1) out += "." + digits_only.substr(1);
        const int exp10 = decpt - 1;
        char tail[16];
        std::snprintf(tail, sizeof tail, "e%c%02d", exp10 < 0 ? '-' : '+', exp10 < 0 ? -exp10 : exp10);
        out += tail;
    } else if (decpt <= 0) {
        out = "0." + std::string(static_cast<std::size_t>(-decpt), '0') + digits_only;
    } else if (decpt >= n) {
        out = digits_only + std::string(static_cast<std::size_t>(decpt - n), '0') + ".0";
    } else {
        out = digits_only.substr(0, static_cast<std::size_t>(decpt)) + "." + digits_only.substr(static_cast<std::size_t>(decpt));
    }
    return sign + out;
}

std::string python_dumps(const Json& value) {
    std::string out;
    dump(value, out);
    return out;
}

std::string event_hash(const Json& event) {
    Json body = event;
    body.erase("hash");
    return assembly::sha256_hex(python_dumps(body));
}

Instant parse_instant(std::string_view s) {
    // YYYY-MM-DDTHH:MM:SS[.ffffff](+|-)HH:MM
    if (s.size() < 25 || s[4] != '-' || s[7] != '-' || s[10] != 'T' || s[13] != ':' || s[16] != ':')
        throw std::invalid_argument("instant '" + std::string(s) + "' is not an aware isoformat");
    const int y = digits(s, 0, 4), mo = digits(s, 5, 2), d = digits(s, 8, 2);
    const int hh = digits(s, 11, 2), mi = digits(s, 14, 2), ss = digits(s, 17, 2);
    std::size_t at = 19;
    std::int64_t micro = 0;
    if (s[at] == '.') {
        if (s.size() < at + 7 + 6) throw std::invalid_argument("instant fraction is not six digits");
        micro = digits(s, at + 1, 6);
        at += 7;
    }
    if (s.size() != at + 6 || (s[at] != '+' && s[at] != '-') || s[at + 3] != ':')
        throw std::invalid_argument("instant '" + std::string(s) + "' has no +HH:MM offset");
    const int oh = digits(s, at + 1, 2), om = digits(s, at + 4, 2);
    static const int mdays[] = {31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    if (y < 1 || mo < 1 || mo > 12 || d < 1 || d > mdays[mo - 1] || (mo == 2 && d == 29 && !leap) || hh > 23 ||
        mi > 59 || ss > 59 || oh > 23 || om > 59)
        throw std::invalid_argument("instant '" + std::string(s) + "' is out of range");
    const int offset = (s[at] == '-' ? -1 : 1) * (oh * 60 + om);
    const std::int64_t local_s = days_from_civil(y, static_cast<unsigned>(mo), static_cast<unsigned>(d)) * 86400 +
                                 hh * 3600 + mi * 60 + ss;
    return {(local_s - static_cast<std::int64_t>(offset) * 60) * 1000000 + micro, offset};
}

std::string isoformat(const Instant& instant) {
    const std::int64_t local_us = instant.utc_us + static_cast<std::int64_t>(instant.offset_minutes) * 60000000;
    std::int64_t secs = local_us / 1000000, micro = local_us % 1000000;
    if (micro < 0) { micro += 1000000; --secs; }
    std::int64_t days = secs / 86400, rem = secs % 86400;
    if (rem < 0) { rem += 86400; --days; }
    std::int64_t y{};
    unsigned m{}, d{};
    civil_from_days(days, y, m, d);
    char out[64];
    const int off = instant.offset_minutes < 0 ? -instant.offset_minutes : instant.offset_minutes;
    if (micro)
        std::snprintf(out, sizeof out, "%04lld-%02u-%02uT%02lld:%02lld:%02lld.%06lld%c%02d:%02d", static_cast<long long>(y),
                      m, d, static_cast<long long>(rem / 3600), static_cast<long long>(rem % 3600 / 60),
                      static_cast<long long>(rem % 60), static_cast<long long>(micro),
                      instant.offset_minutes < 0 ? '-' : '+', off / 60, off % 60);
    else
        std::snprintf(out, sizeof out, "%04lld-%02u-%02uT%02lld:%02lld:%02lld%c%02d:%02d", static_cast<long long>(y), m, d,
                      static_cast<long long>(rem / 3600), static_cast<long long>(rem % 3600 / 60),
                      static_cast<long long>(rem % 60), instant.offset_minutes < 0 ? '-' : '+', off / 60, off % 60);
    return out;
}

Json inspect(const fs::path& root, const std::string& log, std::string_view evaluation_utc, const InspectLimits& limits) {
    const Instant now = parse_instant(evaluation_utc);
    return Replay(root, limits, now).run(log);
}

} // namespace uzasset::production
