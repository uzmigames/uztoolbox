// Differential tests of the native production-log replay against the legacy runner.
// The oracle is Toolbox/tests/production/: frozen logs, recipes and artifacts of synthetic RunCase scenarios
// (Pipeline/production/tests/test_run.py, run in a temporary folder by make_fixtures.py, never a creature history)
// with the legacy state/accepted/changed_artifacts outputs captured at frozen instants in expected.json, plus the
// Python json.dumps serialization vectors in vectors.json. Corrupted and unknown inputs are derived here, in a
// temporary copy, by resealing the chain with the native event_hash (itself checked against the vectors first).
// Usage: production_inspect_tests <Toolbox/tests/production>
#include "uzasset/assembly.hpp"
#include "uzasset/production_inspect.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <string>

using namespace uzasset::production;
namespace fs = std::filesystem;
using Json = nlohmann::json;

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::cerr << "FAIL: " << what << '\n';
    }
}

std::string read(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::string sha256_hex_of(const std::string& bytes) { return uzasset::assembly::sha256_hex(bytes); }

void write(const fs::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
}

// Every file under dir with its bytes: the read-only proof compares this before and after.
std::map<std::string, std::string> snapshot(const fs::path& dir) {
    std::map<std::string, std::string> out;
    for (const auto& entry : fs::recursive_directory_iterator(dir))
        if (entry.is_regular_file()) out[entry.path().lexically_relative(dir).generic_string()] = read(entry.path());
    return out;
}

const char* kLog = "Creatures/Undead/Ghoul/Project/production.json";

// Positive differential coverage: legacy runs with a non-empty change set, and the widest invalidation they spanned.
int positive_changed_runs = 0;
// Availability coverage: runs compared, runs whose preflight writes, and states done by an owner continuation.
int availability_runs = 0, preflight_write_runs = 0, owner_continued_states = 0;
std::size_t widest_invalidation = 0;

// A temporary copy of one fixture whose log is replaced by `events` (resealed with the native hash when asked).
struct Copy {
    fs::path dir;
    explicit Copy(const fs::path& source) {
        dir = fs::temp_directory_path() /
              ("uzasset-prodinspect-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::copy(source, dir, fs::copy_options::recursive);
    }
    ~Copy() {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    Json log() const { return parse_python_json(read(dir / kLog)); }
    void put(Json data, bool reseal) const {
        if (reseal) {
            Json prev = nullptr;
            for (std::size_t i = 0; i < data["events"].size(); ++i) {
                Json& e = data["events"][i];
                e["seq"] = i;
                e["prev"] = prev;
                e["hash"] = event_hash(e);
                prev = e["hash"];
            }
        }
        write(dir / kLog, python_dumps(data));
    }
    Json inspect_at(const std::string& utc) const { return inspect(dir, kLog, utc); }
};

void test_vectors(const fs::path& fixtures) {
    const Json vectors = parse_python_json(read(fixtures / "vectors.json"));
    for (const Json& v : vectors) {
        const std::string text = v["text"].get<std::string>();
        check(python_dumps(v["value"]) == text, "python_dumps vector: " + text);
        Json sealed = v["value"];
        sealed["hash"] = "ignored";
        if (v["value"].contains("seq")) check(event_hash(sealed) == v["sha256"].get<std::string>(), "event_hash vector: " + text);
    }
    check(python_float_repr(1e16) == "1e+16" && python_float_repr(1e15) == "1000000000000000.0" &&
              python_float_repr(1e-05) == "1e-05" && python_float_repr(0.0001) == "0.0001" &&
              python_float_repr(-0.0) == "-0.0" && python_float_repr(0.5) == "0.5",
          "python_float_repr layout");
    bool refused = false;
    try { parse_python_json(R"({"x": 1.50})"); } catch (const Unrepresentable&) { refused = true; }
    check(refused, "a float token that is not Python's repr is refused");
    refused = false;
    try { parse_python_json(R"({"x": 123456789012345678901234567890})"); } catch (const Unrepresentable&) { refused = true; }
    check(refused, "an integer beyond 64 bits is refused");
    refused = false;
    try { parse_python_json(R"({"x": NaN})"); } catch (const std::invalid_argument&) { refused = true; }
    check(refused, "NaN is refused");
    const Instant i = parse_instant("2026-10-20T18:51:13.000250-03:00");
    check(isoformat(i) == "2026-10-20T18:51:13.000250-03:00", "isoformat round trip with offset and microseconds");
    refused = false;
    try { parse_instant("2026-10-20T18:51:13"); } catch (const std::invalid_argument&) { refused = true; }
    check(refused, "a naive instant is refused");
}

void compare_runs(const std::string& name, const fs::path& dir, const Json& runs) {
    for (const Json& run : runs) {
        const std::string at = name + " @ " + run["eval_utc"].get<std::string>();
        const Json report = inspect(dir, kLog, run["eval_utc"].get<std::string>());
        check(report["verdict"] != "pass" && report["verdict"] != "PASS", at + ": never a pass");
        check(report["evaluation_utc"] == run["eval_utc"], at + ": evaluation instant echoed");
        if (!run["error"].is_null()) {
            check(report["verdict"] == "invalid" && !report["integrity_errors"].empty(), at + ": legacy refused, native invalid");
            continue;
        }
        check(report["integrity_errors"].empty(), at + ": no integrity errors, got " + report["integrity_errors"].dump());
        const Json& states = report["recorded_state"];
        check(states.size() == run["states"].size(), at + ": stage count");
        for (std::size_t k = 0; k < run["states"].size() && k < states.size(); ++k) {
            const Json& want = run["states"][k];
            const Json& got = states[k];
            const std::string where = at + " " + want["piece"].get<std::string>() + "/" + want["stage"].get<std::string>();
            check(got["piece"] == want["piece"] && got["stage"] == want["stage"], where + ": order");
            check(got["state"] == want["state"], where + ": state\n  native " + got["state"].dump() + "\n  legacy " +
                                                     want["state"].dump());
            check(got["accepted"] == want["accepted"], where + ": accepted");
        }
        Json changed = Json::array();
        for (const Json& c : report["would_invalidate"]["changed"]) changed.push_back({c["piece"], c["stage"], c["path"]});
        check(changed == run["changed"], at + ": changed artifacts " + changed.dump());
        check(report["would_invalidate"]["stages"] == run["would_invalidate"], at + ": would-invalidate stages");
        check(report["verdict"] == "replayed",
              at + ": verdict " + report["verdict"].get<std::string>() + " " + report["unsupported_policy"].dump());
        if (run.contains("available")) {   // Production.available, assembled_ready and preflight writes
            const Json& av = report["available"];
            check(av["lanes"] == (run["available_error"].is_null() ? run["available"] : Json()) &&
                      av["error"] == run["available_error"],
                  at + ": available\n  native " + av.dump() + "\n  legacy " + run["available"].dump());
            check(av["assembled_ready"] == run["assembled_ready"], at + ": assembled_ready " + av["assembled_ready"].dump());
            check(report["preflight"]["error"] == run["preflight_error"] &&
                      report["preflight"]["writes"] == run["preflight_writes"],
                  at + ": preflight\n  native " + report["preflight"].dump() + "\n  legacy " +
                      run["preflight_writes"].dump());
            ++availability_runs;
            if (!run["preflight_writes"].empty()) ++preflight_write_runs;
            for (const Json& st : run["states"])
                if (st["state"].contains("owner_continued")) ++owner_continued_states;
        }
        if (!run["changed"].empty()) {
            ++positive_changed_runs;
            widest_invalidation = std::max(widest_invalidation, run["would_invalidate"].size());
        }
    }
}

void test_case(const fs::path& dir) {
    const std::string name = dir.filename().string();
    const Json expected = parse_python_json(read(dir / "expected.json"));
    check(expected.value("case", "") == name, name + ": expected.json names its own case");
    const auto before = snapshot(dir);
    compare_runs(name, dir, expected["runs"]);
    check(snapshot(dir) == before, name + ": the inspector wrote nothing");
    if (!expected.contains("mutation")) return;
    // The legacy oracle of the same fixture after an edit and a deletion outside the runner, captured before any
    // runner invalidation: the full changed list and the downstream order must agree.
    const Json& mutation = expected["mutation"];
    Copy c(dir);
    for (const Json& path : mutation["edit"]) {
        const fs::path file = c.dir / fs::path(path.get<std::string>());
        check(fs::is_regular_file(file), name + ": mutation edits an existing artifact");
        write(file, mutation["bytes"].get<std::string>());
    }
    for (const Json& path : mutation["delete"])
        check(fs::remove(c.dir / fs::path(path.get<std::string>())), name + ": mutation deletes an existing artifact");
    compare_runs(name + " (mutated)", c.dir, mutation["runs"]);
}


std::string last_utc(const Json& log) { return log["events"].back()["utc"].get<std::string>(); }

void test_fail_closed(const fs::path& fixtures) {
    const fs::path sequence = fixtures / "sequence_review_checkpoint";
    const Json base = parse_python_json(read(sequence / kLog));
    const std::string later = isoformat({parse_instant(last_utc(base)).utc_us + 60000000, 0});
    {
        Copy c(sequence);
        Json d = base;
        d["events"] = Json::array();
        c.put(d, false);
        check(c.inspect_at(later)["verdict"] == "invalid", "empty log is invalid");
    }
    {
        Copy c(sequence);
        Json d = base;
        d["events"].erase(0);
        c.put(d, true);
        const Json r = c.inspect_at(later);
        check(r["verdict"] == "invalid" && r["integrity_errors"].dump().find("missing init") != std::string::npos,
              "a log without init is invalid: " + r["integrity_errors"].dump());
    }
    {
        Copy c(sequence);
        Json d = base;
        d["events"][2]["data"]["attempt"] = 7;  // test_hand_edit_and_concurrent_writer
        c.put(d, false);
        check(c.inspect_at(later)["verdict"] == "invalid", "a hand-edited event breaks the hash chain");
        d["events"][2]["seq"] = 5;
        c.put(d, false);
        check(c.inspect_at(later)["verdict"] == "invalid", "a broken seq is invalid");
    }
    {
        Copy c(sequence);
        Json d = base;
        Json extra = d["events"].back();
        extra["action"] = "teleport";
        d["events"].push_back(extra);
        c.put(d, true);
        const Json r = c.inspect_at(later);
        check(r["verdict"] == "unsupported" && r["integrity_errors"].empty() &&
                  r["unsupported_policy"].dump().find("unknown action") != std::string::npos,
              "an unknown action is unsupported, not invalid, and not a pass");
    }
    for (const char* escape : {"../outside.blend", "C:/outside.blend", "/abs/outside.blend", "a\\b.blend"}) {
        Copy c(sequence);
        Json d = base;
        for (Json& e : d["events"])
            if (e["action"] == "result" && !e["data"]["artifacts"].empty()) {
                e["data"]["artifacts"].begin().value()[0]["path"] = escape;
                break;
            }
        c.put(d, true);
        check(c.inspect_at(later)["verdict"] == "invalid", std::string("out-of-root evidence path is invalid: ") + escape);
    }
    {
        Copy c(sequence);
        Json d = base;
        d["schema"] = "production-v2";
        c.put(d, false);
        const Json r = c.inspect_at(later);
        check(r["verdict"] == "invalid" && !r["unsupported_policy"].empty(), "an unknown schema refuses");
    }
    {
        Copy c(sequence);
        std::string text = read(c.dir / kLog);
        const std::size_t at = text.find("\"seq\": 1,");
        text.replace(at, 9, "\"seq\": 1.0,");
        write(c.dir / kLog, text);
        check(c.inspect_at(later)["verdict"] == "invalid", "a malformed seq type is invalid");
    }
    {
        // Registered artifact edited outside the runner: verify() would reopen from that stage; nothing is appended.
        Copy c(sequence);
        const Json r0 = c.inspect_at(later);
        std::string path;
        for (const Json& s : r0["recorded_state"])
            if (s["piece"] == "00-Body" && s["stage"] == "high") path = s["state"]["artifacts"]["high"][0]["path"];
        write(c.dir / fs::path(path), "edited outside the runner");
        const std::string log_before = read(c.dir / kLog);
        const Json r = c.inspect_at(later);
        check(r["would_invalidate"]["changed"].size() == 1 && r["would_invalidate"]["changed"][0]["stage"] == "high" &&
                  r["would_invalidate"]["stages"][0] == Json::array({"00-Body", "high"}),
              "stale artifact reported with its would-invalidate stages: " + r["would_invalidate"].dump());
        fs::remove(c.dir / fs::path(path));
        const Json m = c.inspect_at(later);
        check(m["would_invalidate"]["changed"][0]["reason"] == "missing", "missing artifact reported");
        check(read(c.dir / kLog) == log_before, "the log is unchanged after inspection");
    }
    {
        // A JSON document nested past kMaxJsonDepth is refused while parsing, before any tree or recursive hash.
        bool refused = false;
        try {
            parse_python_json(std::string(kMaxJsonDepth + 1, '[') + std::string(kMaxJsonDepth + 1, ']'));
        } catch (const Unrepresentable&) {
            refused = true;
        }
        check(refused, "nesting deeper than kMaxJsonDepth is refused");
        parse_python_json(std::string(kMaxJsonDepth, '[') + std::string(kMaxJsonDepth, ']'));  // at the bound: accepted
        Copy c(sequence);
        std::string text = python_dumps(base);
        const std::size_t init_data = text.find("\"data\": {");
        check(init_data != std::string::npos, "the log has event data");
        text.insert(init_data + 9, "\"deep\": " + std::string(100000, '[') + std::string(100000, ']') + ", ");
        write(c.dir / kLog, text);
        const Json r = c.inspect_at(later);
        check(r["verdict"] == "invalid" && r["integrity_errors"].dump().find("nesting") != std::string::npos,
              "a tiny deeply nested log is a structured refusal: " + r["integrity_errors"].dump());
    }
    {
        // Hard byte bound on the bytes actually read: an oversized log is refused; an oversized artifact is reported.
        Copy c(sequence);
        InspectLimits tiny;
        tiny.max_log_bytes = 64;
        const Json r = inspect(c.dir, kLog, later, tiny);
        check(r["verdict"] == "invalid" && r["integrity_errors"].dump().find("size limit") != std::string::npos,
              "a log over the byte cap is refused: " + r["integrity_errors"].dump());
        // Artifacts are hashed in streamed chunks: a 7-byte chunk crosses many boundaries and still matches the oracle.
        InspectLimits small;
        small.read_chunk_bytes = 7;
        const Json streamed = inspect(c.dir, kLog, later, small);
        check(streamed["verdict"] == "replayed" && streamed["would_invalidate"]["changed"].empty(),
              "chunked hashing reproduces every registered sha256: " + streamed["would_invalidate"].dump());
        // The byte cap applies to the bytes read: exactly the largest artifact passes, one byte less is refused.
        std::uintmax_t largest = 0;
        for (const Json& s : streamed["recorded_state"])
            for (const auto& [name, files] : s["state"]["artifacts"].items())
                for (const Json& f : files) largest = std::max(largest, fs::file_size(c.dir / fs::path(f["path"].get<std::string>())));
        check(largest > 7, "the fixture has an artifact larger than one chunk");
        small.max_artifact_bytes = largest;
        check(inspect(c.dir, kLog, later, small)["verdict"] == "replayed", "an artifact exactly at the byte cap is hashed");
        small.max_artifact_bytes = largest - 1;
        const Json a = inspect(c.dir, kLog, later, small);
        check(a["verdict"] == "unsupported" && a["unsupported_policy"].dump().find("hash limit") != std::string::npos,
              "an artifact one byte over the cap is reported, not hashed: " + a["unsupported_policy"].dump());
    }
    {
        // An empty root (log given relative to the working directory) stands for the working directory.
        Copy c(sequence);
        const fs::path cwd = fs::current_path();
        fs::current_path(c.dir);
        const Json r = inspect(fs::path(), kLog, later);
        fs::current_path(cwd);
        check(r["verdict"] == "replayed", "a relative log under the working directory replays: " + r["integrity_errors"].dump());
    }
    {
        // Deadlines Python's datetime cannot represent are refused, never formatted as a five-digit year.
        const fs::path late = fixtures / "late_result";
        const Json late_log = parse_python_json(read(late / kLog));
        Json open;
        for (const Json& e : late_log["events"])
            if (e["action"] == "open") open = e;
        check(open.is_object(), "late_result has an open event");
        auto shifted = [&](const std::string& open_utc, const Json& hours, int grants) {
            Copy c(late);
            Json d = late_log;
            for (Json& e : d["events"])
                if (e["action"] == "open") e["utc"] = open_utc;
            for (int i = 0; i < grants; ++i)
                d["events"].push_back({{"seq", 0}, {"utc", open_utc}, {"action", "decision"}, {"piece", open["piece"]},
                                       {"stage", open["stage"]}, {"prev", nullptr},
                                       {"data", {{"by", "panel"}, {"hours", hours}, {"attempts", 0}}}});
            c.put(d, true);
            return c.inspect_at(open_utc);
        };
        const Json upper = shifted("9999-12-31T23:30:00+00:00", Json(0), 0);
        check(upper["verdict"] == "invalid" && upper["integrity_errors"].dump().find("1..9999") != std::string::npos,
              "a deadline past year 9999 is refused: " + upper["integrity_errors"].dump());
        const Json offset = shifted("9999-12-31T22:30:00-01:00", Json(0), 0);
        check(offset["verdict"] == "invalid" && offset["integrity_errors"].dump().find("1..9999") != std::string::npos,
              "the retained offset counts toward the year bound: " + offset["integrity_errors"].dump());
        const Json lower = shifted("0001-01-01T00:30:00+00:00", Json(-2000000), 1);
        check(lower["verdict"] == "invalid" && lower["integrity_errors"].dump().find("1..9999") != std::string::npos,
              "a deadline before year 1 is refused: " + lower["integrity_errors"].dump());
        const Json many = shifted("2026-10-20T18:00:00+00:00", Json(2000000), 1500);
        check(many["verdict"] == "invalid" && many["integrity_errors"].dump().find("1..9999") != std::string::npos,
              "accumulated individually allowed grants are refused, not overflowed: " + many["integrity_errors"].dump());
        const Json fine = shifted("2026-10-20T18:00:00+00:00", Json(1), 1);
        check(fine["integrity_errors"].empty(), "an ordinary grant still replays: " + fine["integrity_errors"].dump());
    }
    {
        // Strict expiry: status still open exactly at the deadline, blocked one microsecond later.
        const fs::path late = fixtures / "late_result";
        const Json r = inspect(late, kLog, last_utc(parse_python_json(read(late / kLog))));
        const std::string deadline = r["recorded_state"][0]["state"]["deadline"].get<std::string>();
        const Instant d = parse_instant(deadline);
        check(inspect(late, kLog, deadline)["recorded_state"][0]["state"]["status"] == "open", "now == deadline is not expired");
        check(inspect(late, kLog, isoformat({d.utc_us + 1, d.offset_minutes}))["recorded_state"][0]["state"]["status"] == "blocked",
              "now > deadline is expired");
    }
    {
        // An infrastructure-only review never becomes an artistic pass: cut the log after the infrastructure review.
        const fs::path infra = fixtures / "infrastructure_review";
        Copy c(infra);
        Json d = c.log();
        std::size_t cut = 0;
        for (std::size_t i = 0; i < d["events"].size(); ++i)
            if (d["events"][i]["action"] == "review" && d["events"][i]["data"].value("infrastructure", false)) cut = i + 1;
        check(cut > 0, "the infrastructure fixture records an infrastructure review");
        d["events"].erase(d["events"].begin() + static_cast<std::ptrdiff_t>(cut), d["events"].end());
        c.put(d, false);
        const Json r = c.inspect_at(isoformat({parse_instant(last_utc(d)).utc_us + 60000000, 0}));
        bool awaiting = false;
        for (const Json& s : r["recorded_state"])
            if (s["piece"] == "00-Body" && s["stage"] == "paint") awaiting = s["state"]["status"] == "awaiting_review";
        check(awaiting, "infrastructure-only review leaves the stage awaiting review");
    }
}

// Frozen real histories (tests/production/history/<name>/, copied read-only by the root with make_fixtures.py
// --history NAME): the native state, acceptance and changed set must equal run.py's on every stage; the verdict may
// be "unsupported" for a policy the replay does not reproduce (reported, counted, never a pass).
void test_histories(const fs::path& fixtures) {
    const fs::path root = fixtures / "history";
    std::error_code ec;
    if (!fs::is_directory(root, ec)) {
        std::cout << "histories: none (tests/production/history is absent)\n";
        return;
    }
    int histories = 0, differing_stages = 0, stages = 0;
    for (const auto& entry : fs::directory_iterator(root)) {
        if (!entry.is_directory() || !fs::exists(entry.path() / "expected.json")) continue;
        const std::string name = entry.path().filename().string();
        const Json expected = parse_python_json(read(entry.path() / "expected.json"));
        if (!expected.value("history", false)) continue;
        ++histories;
        const std::string log = expected["creature"].get<std::string>() + "/Project/production.json";
        check(sha256_hex_of(read(entry.path() / fs::path(log))) == expected["ledger_sha256"].get<std::string>(),
              name + ": the copied ledger still has the recorded sha256");
        for (const Json& run : expected["runs"]) {
            const Json report = inspect(entry.path(), log, run["eval_utc"].get<std::string>());
            const std::string at = name + " @ " + run["eval_utc"].get<std::string>();
            if (!run["error"].is_null()) {
                check(report["verdict"] == "invalid", at + ": legacy refused, native invalid");
                continue;
            }
            check(report["integrity_errors"].empty(), at + ": no integrity errors, got " + report["integrity_errors"].dump());
            if (!report["integrity_errors"].empty()) continue;
            const Json& states = report["recorded_state"];
            check(states.size() == run["states"].size(), at + ": stage count");
            for (std::size_t k = 0; k < run["states"].size() && k < states.size(); ++k) {
                ++stages;
                const Json& want = run["states"][k];
                const Json& got = states[k];
                const bool same = got["piece"] == want["piece"] && got["stage"] == want["stage"] &&
                                  got["state"] == want["state"] && got["accepted"] == want["accepted"];
                if (!same) ++differing_stages;
                check(same, at + " " + want["piece"].get<std::string>() + "/" + want["stage"].get<std::string>() +
                                ": state\n  native " + got["state"].dump() + "\n  legacy " + want["state"].dump());
            }
            Json changed = Json::array();
            for (const Json& c : report["would_invalidate"]["changed"]) changed.push_back({c["piece"], c["stage"], c["path"]});
            check(changed == run["changed"], at + ": changed artifacts");
            std::cout << at << ": verdict " << report["verdict"].get<std::string>() << ", unsupported "
                      << report["unsupported_policy"].size() << '\n';
        }
    }
    std::cout << "histories: " << histories << ", stages compared " << stages << ", differing " << differing_stages << '\n';
}

// Root containment follows the opened file, not its spelling: a junction leaving the root is refused.
bool junction(const fs::path& link, const fs::path& target) {
    const std::string cmd = "mklink /J \"" + link.string() + "\" \"" + target.string() + "\" >NUL";
    return std::system(cmd.c_str()) == 0;
}

void test_links(const fs::path& fixtures) {
    const fs::path sequence = fixtures / "sequence_review_checkpoint";
    const std::string later =
        isoformat({parse_instant(last_utc(parse_python_json(read(sequence / kLog)))).utc_us + 60000000, 0});
    const fs::path outside =
        fs::temp_directory_path() /
        ("uzasset-prodinspect-outside-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(outside);
    {
        // The unchanged recipe, reached through a recipes junction to a sibling outside the root.
        Copy c(sequence);
        fs::copy(c.dir / "recipes", outside / "recipes", fs::copy_options::recursive);
        fs::remove_all(c.dir / "recipes");
        check(junction(c.dir / "recipes", outside / "recipes"), "recipes junction created");
        const Json r = c.inspect_at(later);
        check(r["verdict"] == "invalid" && r["integrity_errors"].dump().find("outside the root") != std::string::npos,
              "a recipes junction leaving the root is refused: " + r["integrity_errors"].dump());
        fs::remove(c.dir / "recipes");
    }
    {
        // An unchanged registered artifact whose folder is a junction to a copy outside the root.
        Copy c(sequence);
        const Json r0 = c.inspect_at(later);
        check(r0["verdict"] == "replayed", "the unlinked copy replays");
        std::string path;
        for (const Json& s : r0["recorded_state"])
            if (s["piece"] == "00-Body" && s["stage"] == "high") path = s["state"]["artifacts"]["high"][0]["path"];
        const fs::path parent = (c.dir / fs::path(path)).parent_path();
        fs::copy(parent, outside / "artifact-dir", fs::copy_options::recursive);
        fs::remove_all(parent);
        check(junction(parent, outside / "artifact-dir"), "artifact junction created");
        const Json r = c.inspect_at(later);
        check(r["verdict"] == "invalid" && r["integrity_errors"].dump().find("outside the root") != std::string::npos,
              "an artifact reached through a junction leaving the root is refused: " + r["integrity_errors"].dump());
        fs::remove(parent);
    }
    {
        // A junction whose target is inside the root is not an escape.
        Copy c(sequence);
        fs::rename(c.dir / "recipes", c.dir / "recipes-real");
        check(junction(c.dir / "recipes", c.dir / "recipes-real"), "inner junction created");
        check(c.inspect_at(later)["verdict"] == "replayed", "a junction staying inside the root still replays");
        fs::remove(c.dir / "recipes");
    }
    std::error_code ec;
    fs::remove_all(outside, ec);
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: production_inspect_tests <Toolbox/tests/production>\n";
        return 2;
    }
    const fs::path fixtures = argv[1];
    try {
        test_vectors(fixtures);
        int cases = 0;
        for (const auto& entry : fs::directory_iterator(fixtures))
            if (entry.is_directory() && fs::exists(entry.path() / "expected.json")) {
                test_case(entry.path());
                ++cases;
            }
        check(cases >= 16, "every oracle case ran");
        check(positive_changed_runs >= 8, "the oracle exercises non-empty change sets: " + std::to_string(positive_changed_runs));
        check(widest_invalidation >= 2, "an invalidation spans several stages: " + std::to_string(widest_invalidation));
        check(availability_runs >= 52, "availability compared on every oracle run: " + std::to_string(availability_runs));
        check(preflight_write_runs >= 8, "preflight writes compared: " + std::to_string(preflight_write_runs));
        check(owner_continued_states >= 4, "owner continuation replayed: " + std::to_string(owner_continued_states));
        test_histories(fixtures);
        test_links(fixtures);
        test_fail_closed(fixtures);
    } catch (const std::exception& e) {
        std::cerr << "FAIL: exception " << e.what() << '\n';
        ++failures;
    }
    if (failures) {
        std::cerr << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "production_inspect_tests: all passed\n";
    return 0;
}
