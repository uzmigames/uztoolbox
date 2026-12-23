#pragma once
// Native read-only inspection of a frozen production log (Project/production.json, schema "production-v1") and the
// production recipe it pinned ("production-recipe-v1").
//
// Pipeline/production/run.py stays the only writer: this module never creates a lock, appends an event, adopts a
// recipe, runs a stage or writes any file. It replays the recorded chain and reports, separately:
//   recorded_state     per piece/stage, the legacy Production.state() and accepted() at the given evaluation UTC;
//   integrity_errors   reasons the log is not the runner's (empty log, no init, broken seq/prev/hash, malformed
//                      events, evidence paths leaving the root, values whose Python serialization is not reproduced);
//   would_invalidate   registered artifacts that are missing or changed under the root, and the stages verify()
//                      would invalidate (it is not called; nothing is appended);
//   available          Production.available() (the lanes that may move now: slice checkpoint, lanes, owner
//                      pre-slice scope, visible deadline, assembled-high dependencies), its error class, and
//                      assembled_ready() and visible_deadline();
//   preflight          the writes Production.preflight() would append (guard_recipe, verify, assembled-input
//                      invalidation) and the class it would raise, evaluated without require_references;
//   unsupported_policy recorded policy this replay does not reproduce (unknown actions or schemas, a recipe changed
//                      since its pin, unrepresentable numbers, owner equipment extensions, hidden-donor or
//                      after-checkpoint-kinds checkpoints, shared equipment bindings).
//   pieces             the init pieces with every recorded texture-set change (texture_sets events) applied.
// Replayed as run.py at HEAD (2026-11-02): restored events in a stage's history, owner and panel resume blocks
// (reconstruction.budget_decisions and deadline_cap: one extra attempt, the block's deadline, the panel's stricter
// box), format-incomplete reviews and the owner's review format window (review_format_authorized), the visible
// deadline's resume rules, and the owner continuation that releases the assembled-high checkpoint.
// The verdict is "invalid", "unsupported" or "replayed"; there is no pass: a replay never qualifies evidence.
//
// Event hash: SHA-256 of the UTF-8 text Python writes with json.dumps(event without "hash", sort_keys=True,
// ensure_ascii=False), i.e. ", " and ": " separators, raw Unicode, Python float repr. Every number token of the log
// must be reproduced exactly by that serialization, otherwise the log is refused (big integers, NaN, Infinity).
//
// The evaluation instant is an explicit input; the clock is never read.
#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>

namespace uzasset::production {

// A value the Python serialization cannot be reproduced for, or text that is not the runner's JSON.
struct Unrepresentable : std::invalid_argument {
    using std::invalid_argument::invalid_argument;
};

// Structural bounds of every parsed document (log and recipe), checked while parsing, before any tree is built.
inline constexpr std::size_t kMaxJsonDepth = 128;
inline constexpr std::size_t kMaxJsonNodes = 4000000;

// Parses JSON text written by Python json.dumps: every float token must equal python_float_repr of its value and
// integers must fit 64 bits. Throws Unrepresentable otherwise, or for nesting deeper than kMaxJsonDepth or more than
// kMaxJsonNodes values, and std::invalid_argument for malformed JSON.
nlohmann::json parse_python_json(std::string_view text);

// Python repr() of a finite double ("0.1", "1e-05", "1e+16", "-0.0"). Throws Unrepresentable for NaN/infinity.
std::string python_float_repr(double value);

// json.dumps(value, sort_keys=True, ensure_ascii=False) with the default separators.
std::string python_dumps(const nlohmann::json& value);

// run.event_hash: SHA-256 hex of python_dumps(event without "hash").
std::string event_hash(const nlohmann::json& event);

// A timezone-aware ISO-8601 instant as Python datetime.isoformat() writes it:
// YYYY-MM-DDTHH:MM:SS[.ffffff](+|-)HH:MM. Naive or other forms throw std::invalid_argument.
struct Instant {
    std::int64_t utc_us{};   // microseconds since 1970-01-01T00:00:00Z
    int offset_minutes{};    // the recorded UTC offset, kept for isoformat()
};
Instant parse_instant(std::string_view text);
std::string isoformat(const Instant& instant);

struct InspectLimits {
    std::uintmax_t max_log_bytes = 64u << 20;
    std::size_t max_events = 200000;
    std::uintmax_t max_artifact_bytes = 4ull << 30;  // a larger registered artifact is reported, not hashed
    std::size_t read_chunk_bytes = 1u << 20;         // every file is read, and every artifact hashed, in chunks
};

// Inspects <root>/<log> (log relative to root, '/'-separated) at `evaluation_utc` (Python isoformat, aware).
// root is the folder run.py's ROOT stands for (empty: the working directory); every recorded evidence path is
// relative to it. Every file read (log,
// recipe, artifact) is opened once, refused unless the opened file resolves under the canonical root (symlinks and
// junctions included), and read through that handle with a hard byte bound. A deadline outside Python datetime's
// years 1..9999, or one whose arithmetic overflows, is refused as an unrepresentable value.
// Returns the report described above; an unreadable, oversized or malformed log is an integrity error in it.
// Throws std::invalid_argument only for an evaluation instant that is not an aware isoformat.
nlohmann::json inspect(const std::filesystem::path& root, const std::string& log, std::string_view evaluation_utc,
                       const InspectLimits& limits = {});

} // namespace uzasset::production
