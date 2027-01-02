#pragma once
// The single dispatcher of the native operations shared by every frontend: the CLI, the job worker process
// (and through it the HTTP API and MCP). An operation is a pure function from normalized parameters and resolved
// source paths to a report and the list of files it wrote into its output directory.
#include "uzasset/indexed_mesh.hpp"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace uzasset::ops {

enum class ParameterKind { integer, number, boolean, ratios };

// A source that references other files (a reference package, an assembly document and its part meshes). The job
// service copies its tree into the job snapshot, so the operation runs on the snapshot and never on the live files.
struct SourceTree {
    std::string root;                // the tree root: a whole-component prefix of the source input ("" = service root)
    std::vector<std::string> files;  // referenced files relative to root, '/'-separated, canonical (no '.', '..', ':')
};

// A reference that leaves its tree: absolute, a drive or stream name, '..', or outside the folder the operation reads.
struct SourceTreeEscape : std::invalid_argument {
    using std::invalid_argument::invalid_argument;
};

// Enumerates the files `source` references, from its bytes; `input` is its canonical '/'-separated path relative to
// the service root. std::nullopt: that source is a single file. Throws SourceTreeEscape for an escaping reference and
// std::invalid_argument for content the operation cannot use.
using TreeEnumerator = std::optional<SourceTree> (*)(const std::string& source, const std::string& input,
                                                     const std::string& text);

struct Parameter {
    std::string name;          // JSON name, the same in job requests, MCP tools and reports
    std::string flag;          // CLI flag of the same parameter
    ParameterKind kind{};
    double minimum{};          // numeric range; ratios: each item in (0, 1], strictly decreasing
    double maximum{};          // +infinity when unbounded
    bool exclusive_minimum{};
    nlohmann::json default_value;  // null: derived from other parameters (documented in description)
    std::string description;
};

struct Descriptor {
    std::string name;
    int version{};
    std::vector<std::string> sources;       // {"input"} for one source; named sources otherwise (bake: low, high)
    std::vector<Parameter> parameters;
    std::vector<std::string> capabilities;  // capability and runtime labels
    bool writes_outputs{};                  // writes files into the output directory besides its report
    std::string description;
    std::vector<std::string> source_kinds;  // aligned with sources: "glb", "json", "uzsource", "fbx" or "blend"; empty = every source is glb
    TreeEnumerator tree{};                  // set for capability "requires_tree_snapshot": the files to snapshot
    std::vector<std::string> optional_sources{};  // of the sources: run() and the command line do without them; a job and an MCP tool name every source
};

// The kind of the source at `index` of the descriptor: "glb", "json", "uzsource", "fbx" or "blend"; also the extension of its file.
const std::string& source_kind(const Descriptor& descriptor, std::size_t index);

// Unknown parameter, wrong JSON type or value out of range; the message names the parameter.
struct ParameterError : std::invalid_argument {
    enum class Kind { unknown, type, range } kind;
    ParameterError(Kind error_kind, const std::string& message) : std::invalid_argument(message), kind(error_kind) {}
};

const std::vector<Descriptor>& registry();
const Descriptor* find(const std::string& name);  // nullptr when the operation is not registered

// The registry as JSON: name, version, sources, source_kinds, parameters JSON schema, capabilities, writes_outputs.
nlohmann::json registry_json();
nlohmann::json parameters_schema(const Descriptor& descriptor);

// Checks given parameters (an object) against the descriptor and returns them with every default filled in.
// Throws ParameterError; std::invalid_argument for an unregistered operation.
nlohmann::json normalize_parameters(const std::string& operation, const nlohmann::json& parameters);

struct Result {
    nlohmann::json report;
    std::vector<std::filesystem::path> outputs;  // files written into output_dir
    bool diagnostics_pass{};
};

// Runs a registered operation on normalized parameters. sources maps every declared source name to a path.
// An operation that writes outputs creates output_dir itself, which must not exist beforehand, and writes only
// there. Throws on invalid input; never writes outside output_dir.
Result run(const std::string& operation, const nlohmann::json& parameters,
           const std::map<std::string, std::filesystem::path>& sources, const std::filesystem::path& output_dir);

// ---- Extension point: an operation family lives in its own src/ops_<family>.cpp ----------------------------------
// It returns its descriptors and a runner; operations.cpp lists every family once (one line each), so families are
// added in parallel without touching each other. The runner receives parameters already normalized against its
// descriptor and the declared sources; it obeys the same output_dir rule as run().
using FamilyRunner = Result (*)(const std::string& operation, const nlohmann::json& parameters,
                                const std::map<std::string, std::filesystem::path>& sources,
                                const std::filesystem::path& output_dir);
struct Family {
    std::vector<Descriptor> descriptors;
    FamilyRunner run{};
};

// Parameter builders shared by every family.
Parameter integer_parameter(const char* name, const char* flag, double minimum, double maximum, nlohmann::json fallback,
                            const char* text);
Parameter number_parameter(const char* name, const char* flag, double minimum, double maximum, nlohmann::json fallback,
                           const char* text, bool exclusive_minimum = false);
Parameter boolean_parameter(const char* name, const char* flag, const char* text);

// A glTF/GLB source as the operations read it: world metres, positions welded exactly, UVs in the UDIM convention
// (v' = 1 - v), with its file hashes and importer limitations.
struct MeshSource {
    IndexedMesh mesh;
    nlohmann::json files = nlohmann::json::array();
    std::vector<std::string> limitations;
};
MeshSource load_mesh_source(const std::filesystem::path& path);

// The common report header: schema, operation, version, tool version, source hashes, coordinate contract, limitations.
nlohmann::json report_header(const std::string& operation, int version, const MeshSource& source);

} // namespace uzasset::ops
