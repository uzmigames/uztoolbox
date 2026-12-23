// Production operations over a frozen runner log (production_inspect.hpp):
//   production.inspect  read-only replay of <root>/Creatures/<Family>/<Name>/Project/production.json and its pinned
//                       recipe at an explicit evaluation instant: recorded state, integrity errors, the stages
//                       verify() would invalidate and the policy it does not replay
//
// Pipeline/production/run.py stays the only writer: the operation writes no file besides its report, takes no lock
// and appends no event. The source is a tree: the recorded recipe paths and registered artifacts are relative to the
// runner ROOT, the folder that holds Creatures/. The descriptor carries "requires_tree_snapshot" and production_tree
// lists those files; a registered artifact that is missing is recorded as missing by the job service and reported.
#include "uzasset/operation_families.hpp"

#include "uzasset/production_inspect.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace uzasset::ops {
namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;
namespace prod = uzasset::production;

constexpr const char* kToolVersion = "0.1.0";
constexpr std::int64_t kMaxUnixSeconds = 253402300799;  // 9999-12-31T23:59:59Z

std::vector<std::string> segments(const std::string& text) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t stop = std::min(text.find('/', start), text.size());
        out.push_back(text.substr(start, stop - start));
        start = stop + 1;
    }
    return out;
}

std::string join(const std::vector<std::string>& parts, std::size_t first, std::size_t last) {
    std::string out;
    for (std::size_t i = first; i < last; ++i) out += (out.empty() ? "" : "/") + parts[i];
    return out;
}

// The runner layout: <root>/Creatures/<Family>/<Name>/Project/production.json (run.py locate/init).
bool runner_layout(const std::vector<std::string>& parts) {
    const std::size_t n = parts.size();
    return n >= 5 && parts[n - 1] == "production.json" && parts[n - 2] == "Project" && parts[n - 5] == "Creatures";
}

std::optional<SourceTree> production_tree(const std::string& source, const std::string& input, const std::string& text) {
    if (source != "log") return std::nullopt;
    const std::vector<std::string> parts = segments(input);
    if (!runner_layout(parts))
        throw std::invalid_argument("production.inspect expects <root>/Creatures/<Family>/<Name>/Project/production.json; "
                                    "got '" + input + "'");
    const Json data = prod::parse_python_json(text);
    SourceTree tree{join(parts, 0, parts.size() - 5), {}};
    const auto add = [&](const Json& path, const std::string& what) {
        if (!path.is_string()) throw std::invalid_argument(what + " is not a string path");
        const std::string value = path.get<std::string>();
        for (const std::string& part : segments(value))
            if (value.empty() || value.find('\\') != std::string::npos || value.find(':') != std::string::npos ||
                value.front() == '/' || part.empty() || part == "." || part == "..")
                throw SourceTreeEscape(what + " '" + value + "' leaves the runner root");
        tree.files.push_back(value);
    };
    if (!data.is_object() || !data.contains("events") || !data["events"].is_array())
        throw std::invalid_argument("production log has no events list");
    for (const Json& e : data["events"]) {
        if (!e.is_object() || !e.contains("data") || !e["data"].is_object() || !e.contains("action")) continue;
        const Json& d = e["data"];
        if ((e["action"] == "init" || e["action"] == "decision") && d.contains("recipe") && d["recipe"].is_string() &&
            !d["recipe"].get<std::string>().empty())
            add(d["recipe"], "recipe");
        if ((e["action"] == "result" || e["action"] == "accept" || e["action"] == "owner_continue") &&
            d.contains("artifacts") && d["artifacts"].is_object())
            for (const auto& [name, files] : d["artifacts"].items())
                if (files.is_array())
                    for (const Json& f : files)
                        if (f.is_object() && f.contains("path")) add(f["path"], "artifact " + name);
    }
    return tree;
}

Result production_inspect(const Json& parameters, const fs::path& log) {
    const Json& unix_s = parameters.at("evaluation_unix_s");
    if (!unix_s.is_number_integer())
        throw std::invalid_argument("evaluation_unix_s is required: the evaluation instant is an explicit input");
    const prod::Instant instant{unix_s.get<std::int64_t>() * 1000000, 0};
    // The snapshot keeps the tree layout: log = <root>/Creatures/<Family>/<Name>/Project/production.json.
    const fs::path root = log.parent_path().parent_path().parent_path().parent_path().parent_path();
    const std::u8string text = log.lexically_relative(root).generic_u8string();
    const std::string relative(reinterpret_cast<const char*>(text.data()), text.size());
    if (!runner_layout(segments(relative)))
        throw std::invalid_argument("production.inspect expects <root>/Creatures/<Family>/<Name>/Project/production.json");
    Json report = prod::inspect(root, relative, prod::isoformat(instant));
    report["operation"] = "production.inspect";
    report["operation_version"] = 1;
    report["tool_version"] = kToolVersion;
    Result result;
    result.diagnostics_pass = false;  // a replay never qualifies evidence: there is no pass
    result.report = std::move(report);
    return result;
}

std::vector<Descriptor> descriptors() {
    return {{"production.inspect", 1, {"log"},
             {integer_parameter("evaluation_unix_s", "--evaluation-unix-s", 0, static_cast<double>(kMaxUnixSeconds),
                                nullptr, "Evaluation instant in Unix seconds (UTC); required, the clock is never read")},
             {"production", "diagnostic", "read_only_sources", "requires_tree_snapshot", "native_worker_process"}, false,
             "Read-only replay of a frozen production-v1 log and its pinned recipe: recorded state, integrity errors, "
             "would-invalidate stages and unsupported policy (verdict invalid, unsupported or replayed; never pass)",
             {"json"}, &production_tree}};
}

Result run_family(const std::string& operation, const Json& parameters, const std::map<std::string, fs::path>& sources,
                  const fs::path&) {
    if (operation == "production.inspect") return production_inspect(parameters, sources.at("log"));
    throw std::invalid_argument("production family has no operation " + operation);
}

} // namespace

Family production_family() { return {descriptors(), &run_family}; }

} // namespace uzasset::ops
