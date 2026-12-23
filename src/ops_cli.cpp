#include "uzasset/ops_cli.hpp"

#include "uzasset/cli_support.hpp"
#include "uzasset/operations.hpp"

#include <nlohmann/json.hpp>

#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace uzasset::cli {
namespace {

using Json = nlohmann::json;
namespace fs = std::filesystem;

struct Arguments {
    std::vector<fs::path> positional;
    std::map<std::string, std::wstring> values;
    std::set<std::string> switches;
};

// Flags in `valued` take one value, flags in `boolean` none; anything else, or a repeated flag, is an error.
Arguments parse(int argc, wchar_t** argv, const std::set<std::string>& valued, const std::set<std::string>& boolean) {
    Arguments out;
    for (int i = 2; i < argc; ++i) {
        const std::string flag = utf8(argv[i]);
        if (flag.rfind("--", 0) != 0) {
            out.positional.emplace_back(argv[i]);
            continue;
        }
        if (out.values.count(flag) || out.switches.count(flag)) throw std::invalid_argument("Duplicate option: " + flag);
        if (boolean.count(flag)) {
            out.switches.insert(flag);
        } else if (valued.count(flag)) {
            if (++i == argc) throw std::invalid_argument("Missing option value: " + flag);
            out.values[flag] = argv[i];
        } else {
            throw std::invalid_argument("Unknown option: " + flag);
        }
    }
    return out;
}

double number(const std::string& flag, const std::string& text, double minimum, double maximum) {
    double value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() || !std::isfinite(value) || value < minimum || value > maximum)
        throw std::invalid_argument(flag + " expects a number in [" + std::to_string(minimum) + ", " + std::to_string(maximum) + "]: " + text);
    return value;
}

// The operation's parameters from its CLI flags, by the registry table; unset parameters keep their defaults.
Json parameters(const ops::Descriptor& d, const Arguments& a) {
    Json out = Json::object();
    for (const ops::Parameter& p : d.parameters) {
        if (p.kind == ops::ParameterKind::boolean) {
            if (a.switches.count(p.flag)) out[p.name] = !(p.default_value.is_boolean() && p.default_value.get<bool>());
            continue;
        }
        const auto it = a.values.find(p.flag);
        if (it == a.values.end()) continue;
        const std::string text = utf8(it->second);
        if (p.kind == ops::ParameterKind::ratios) {
            Json list = Json::array();
            std::size_t begin = 0;
            while (begin <= text.size()) {
                const std::size_t end = std::min(text.find(',', begin), text.size());
                const std::string part = text.substr(begin, end - begin);
                double value{};
                const auto [stop, error] = std::from_chars(part.data(), part.data() + part.size(), value);
                if (part.empty() || error != std::errc{} || stop != part.data() + part.size())
                    throw std::invalid_argument(p.flag + " expects comma-separated numbers: " + text);
                list.push_back(value);
                begin = end + 1;
            }
            out[p.name] = std::move(list);
            continue;
        }
        const double value = number(p.flag, text, p.minimum, p.maximum);
        if (p.kind == ops::ParameterKind::integer) {
            if (value != std::floor(value)) throw std::invalid_argument(p.flag + " expects an integer");
            out[p.name] = static_cast<std::uint64_t>(value);
        } else {
            out[p.name] = value;
        }
    }
    return ops::normalize_parameters(d.name, out);
}

std::set<std::string> flags(const ops::Descriptor& d, bool boolean, std::set<std::string> extra) {
    for (const ops::Parameter& p : d.parameters)
        if ((p.kind == ops::ParameterKind::boolean) == boolean) extra.insert(p.flag);
    return extra;
}

void emit(const Json& report, const Arguments& a) {
    const std::string text = report.dump(2, ' ', true) + '\n';
    const auto it = a.values.find("--output");
    if (it == a.values.end()) {
        std::cout << text;
    } else {
        publish_report(fs::path(it->second), text);
        std::cout << Json({{"report", utf8(fs::absolute(fs::path(it->second)).wstring())}}).dump() << '\n';
    }
    if (!std::cout) throw std::runtime_error("Cannot write standard output");
}

// uv-islands, validate and lod: one positional source, report to stdout or a new --output file.
int single_source_command(const char* command, const char* operation, int argc, wchar_t** argv) {
    const ops::Descriptor& d = *ops::find(operation);
    const auto a = parse(argc, argv, flags(d, false, {"--output"}), flags(d, true, {}));
    if (a.positional.size() != 1) throw std::invalid_argument(std::string(command) + " expects exactly one source GLB/glTF");
    if (a.values.count("--output") && fs::exists(fs::path(a.values.at("--output"))))
        throw std::runtime_error("Output already exists; existing files are never overwritten");
    const auto result = ops::run(operation, parameters(d, a), {{"input", a.positional[0]}}, {});
    emit(result.report, a);
    return result.diagnostics_pass ? 0 : 2;
}

int bake_command(int argc, wchar_t** argv) {
    const ops::Descriptor& d = *ops::find("bake.normal_ao");
    const auto a = parse(argc, argv, flags(d, false, {"--low", "--high", "--output-dir"}), flags(d, true, {}));
    if (!a.positional.empty()) throw std::invalid_argument("bake takes --low, --high and --output-dir, no positional arguments");
    for (const char* required : {"--low", "--high", "--output-dir"})
        if (!a.values.count(required)) throw std::invalid_argument(std::string("bake requires ") + required);
    const fs::path out(a.values.at("--output-dir"));
    if (fs::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
    const auto result = ops::run(d.name, parameters(d, a),
                                 {{"low", fs::path(a.values.at("--low"))}, {"high", fs::path(a.values.at("--high"))}}, out);
    publish_report(out / "bake-report.json", result.report.dump(2, ' ', true) + '\n');
    std::cout << Json({{"report", utf8(fs::absolute(out / "bake-report.json").wstring())},
                       {"diagnostics_pass", result.diagnostics_pass}}).dump() << '\n';
    return result.diagnostics_pass ? 0 : 2;
}

fs::path utf8_path(const std::string& text) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(text.data()), text.size()));
}

// Generic shell over the registry, so an operation family needs no CLI code:
//   op <operation> [--source NAME=PATH]... [<input path>] [--output-dir DIR] [--output report.json] [parameter flags]
// An operation that writes outputs requires --output-dir (new directory; its report goes to DIR/report.json).
int generic_operation_command(int argc, wchar_t** argv) {
    if (argc < 3) throw std::invalid_argument("op expects an operation name; see UzAsset3D operations");
    const std::string name = utf8(argv[2]);
    const ops::Descriptor* d = ops::find(name);
    if (!d) throw std::invalid_argument("Unknown operation: " + name);
    std::map<std::string, fs::path> sources;
    std::vector<wchar_t*> rest = {argv[0], argv[1]};
    for (int i = 3; i < argc; ++i) {
        if (utf8(argv[i]) != "--source") {
            rest.push_back(argv[i]);
            continue;
        }
        if (++i == argc) throw std::invalid_argument("Missing option value: --source");
        const std::wstring pair(argv[i]);
        const auto eq = pair.find(L'=');
        if (eq == std::wstring::npos || eq == 0) throw std::invalid_argument("--source expects NAME=PATH");
        const std::string key = utf8(pair.substr(0, eq));
        if (!sources.emplace(key, fs::path(pair.substr(eq + 1))).second) throw std::invalid_argument("Duplicate source: " + key);
    }
    const auto a = parse(static_cast<int>(rest.size()), rest.data(), flags(*d, false, {"--output", "--output-dir"}),
                         flags(*d, true, {}));
    if (a.positional.size() == 1 && d->sources == std::vector<std::string>{"input"} && sources.empty())
        sources["input"] = a.positional[0];
    else if (!a.positional.empty())
        throw std::invalid_argument("op takes sources as --source NAME=PATH (a single positional path only for 'input')");
    if (d->writes_outputs) {
        if (!a.values.count("--output-dir")) throw std::invalid_argument(name + " writes files: --output-dir is required");
        if (a.values.count("--output")) throw std::invalid_argument(name + " writes its report into --output-dir");
        const fs::path out(a.values.at("--output-dir"));
        if (fs::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
        const auto result = ops::run(name, parameters(*d, a), sources, out);
        publish_report(out / "report.json", result.report.dump(2, ' ', true) + '\n');
        std::cout << Json({{"report", utf8(fs::absolute(out / "report.json").wstring())},
                           {"diagnostics_pass", result.diagnostics_pass}}).dump() << '\n';
        return result.diagnostics_pass ? 0 : 2;
    }
    if (a.values.count("--output-dir")) throw std::invalid_argument(name + " writes no files; use --output for its report");
    if (a.values.count("--output") && fs::exists(fs::path(a.values.at("--output"))))
        throw std::runtime_error("Output already exists; existing files are never overwritten");
    const auto result = ops::run(name, parameters(*d, a), sources, {});
    emit(result.report, a);
    return result.diagnostics_pass ? 0 : 2;
}

// Internal entry of the job worker process: run-operation <operation.json> <staging-dir>. The job service writes
// operation.json (operation, parameters, sources); the report goes to staging/report.json and files to
// staging/outputs, which the service publishes only after the process exits with 0 or 2.
int run_operation_spec(int argc, wchar_t** argv) {
    if (argc != 4) throw std::invalid_argument("run-operation expects <operation.json> <staging-dir>");
    const fs::path staging(argv[3]);
    if (!fs::is_directory(staging)) throw std::invalid_argument("run-operation requires an existing staging directory");
    std::ifstream in(fs::path(argv[2]), std::ios::binary);
    if (!in) throw std::runtime_error("Cannot open operation spec");
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (text.size() > (1u << 20)) throw std::invalid_argument("Operation spec exceeds 1 MiB");
    const Json spec = Json::parse(text);
    if (!spec.is_object() || !spec.contains("operation") || !spec.at("operation").is_string() ||
        !spec.contains("parameters") || !spec.contains("sources") || !spec.at("sources").is_object())
        throw std::invalid_argument("Invalid operation spec");
    std::map<std::string, fs::path> sources;
    for (const auto& item : spec.at("sources").items()) {
        if (!item.value().is_string()) throw std::invalid_argument("Invalid operation spec source");
        sources[item.key()] = utf8_path(item.value().get<std::string>());
    }
    const auto result = ops::run(spec.at("operation").get<std::string>(), spec.at("parameters"), sources,
                                 staging / "outputs");
    publish_report(staging / "report.json", result.report.dump(2, ' ', true) + '\n');
    return result.diagnostics_pass ? 0 : 2;
}

} // namespace

const char* operation_usage() {
    return "  UzAsset3D uv-islands <source.glb|gltf> [--width N] [--height N] [--density-floor PX_CM] [--padding PX]\n"
           "      [--gap-search PX] [--output report.json]\n"
           "  UzAsset3D validate <source.glb|gltf> [--self-intersections] [--max-intersection-pairs N] [--output report.json]\n"
           "  UzAsset3D lod <source.glb|gltf> [--ratios 1,0.5,0.25] [--samples N] [--uv-weight W] [--lock-seams]\n"
           "      [--unlock-borders] [--output report.json]\n"
           "  UzAsset3D bake --low low.glb --high high.glb --output-dir DIR [--resolution N] [--cage M] [--ray M]\n"
           "      [--ao-samples N] [--ao-distance M] [--padding PX] [--seed N] [--threads N] [--min-coverage F]\n"
           "      [--averaged-high-normals] [--allow-failed]\n"
           "  UzAsset3D operations                       List every registered operation, its sources and parameters\n"
           "  UzAsset3D op <operation> [--source NAME=PATH]... [<input>] [--output-dir DIR | --output report.json]\n"
           "      [parameter flags]                     Run any registered operation (flags from 'operations')\n";
}

std::optional<int> run_operation_command(int argc, wchar_t** argv) {
    if (argc < 2) return std::nullopt;
    const std::string command = utf8(argv[1]);
    if (command == "uv-islands") return single_source_command("uv-islands", "uv.islands", argc, argv);
    if (command == "validate") return single_source_command("validate", "geometry.validate", argc, argv);
    if (command == "lod") return single_source_command("lod", "geometry.lod", argc, argv);
    if (command == "bake") return bake_command(argc, argv);
    if (command == "run-operation") return run_operation_spec(argc, argv);
    if (command == "op") return generic_operation_command(argc, argv);
    if (command == "operations" && argc == 2) {
        std::cout << ops::registry_json().dump(2, ' ', true) << '\n';
        return 0;
    }
    return std::nullopt;
}

} // namespace uzasset::cli
