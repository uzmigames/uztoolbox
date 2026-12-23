#pragma once

// Native client for UzPainter's public MCP surface (phase23 1.1-1.2). It never uses the private
// uzp-ipc/1 pipe. Transports: an owned stdio child (`UzPainter.exe --mcp`, killed with its Job
// Object when the client closes) and authenticated loopback Streamable HTTP `/mcp` with an
// Mcp-Session-Id. Results are UzPainter's `structuredContent` objects ({result, ...} or {error}).

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace uzasset::uzpainter {

using Json = nlohmann::json;

// Protocol versions this client speaks, newest first. The server's offered version is accepted only
// when it is in this list (negotiated, never assumed).
const std::vector<std::string>& supported_protocol_versions();

// A transport-level failure (child exited, pipe closed, HTTP connection lost, limit exceeded). The
// outcome of an in-flight mutation is unknown when this is thrown.
struct TransportError : std::runtime_error {
    using std::runtime_error::runtime_error;
};
// The request's deadline passed (connect, write, read or draining unrelated messages).
struct TransportTimeout : TransportError {
    using TransportError::TransportError;
};

// A refusal decided by the client or reported by the server, with UzPainter's error code
// (capability_gap, stale_revision, lease_held, lease_required, project_mismatch, outcome_unknown,
// idempotency_conflict, protocol_mismatch, malformed_reply, poll_timeout, export_verification,
// authored_source, journal_locked, journal_invalid, mutation_requires_admission, invalid_arguments...).
struct ClientError : std::runtime_error {
    ClientError(std::string code_, std::string message, Json details_ = Json::object())
        : std::runtime_error(code_ + ": " + message), code(std::move(code_)), details(std::move(details_)) {}
    std::string code;
    Json details;
};

// Bounds applied by every transport.
struct TransportLimits {
    std::size_t max_frame_bytes = 16u << 20;   // one JSON-RPC frame (stdio line or HTTP body), both directions
    std::size_t max_skipped_frames = 4096;     // unrelated frames drained (and queued) while waiting for one reply
    std::chrono::milliseconds write_timeout{std::chrono::seconds(30)};
    std::chrono::milliseconds connect_timeout{std::chrono::seconds(10)};
    std::chrono::milliseconds close_timeout{std::chrono::seconds(5)};
};

class Transport {
public:
    virtual ~Transport() = default;
    // Sends one JSON-RPC request and returns the frame whose id matches, within `timeout` overall.
    virtual Json request(const Json& message, std::chrono::milliseconds timeout) = 0;
    virtual void notify(const Json& message, std::chrono::milliseconds timeout) = 0;
    virtual bool is_http() const = 0;
    virtual void close() = 0;
};

struct StdioOptions {
    std::filesystem::path executable;
    std::vector<std::wstring> arguments; // after `--mcp`
    TransportLimits limits;
    // Test seam: replaces AssignProcessToJobObject(job, process). Production leaves it empty.
    std::function<bool(void* job, void* process)> assign_to_job;
};
// Spawns `<executable> --mcp <arguments...>` with only its three pipe handles inherited, assigned to a
// kill-on-close Job Object before it runs. A failed assignment terminates and reaps that child only.
std::unique_ptr<Transport> spawn_stdio(const StdioOptions& options);

struct HttpOptions {
    int port = 0;                     // loopback only: the client always connects to 127.0.0.1
    std::string token;                // bearer token
    std::string path = "/mcp";
    TransportLimits limits;
};
std::unique_ptr<Transport> connect_http(const HttpOptions& options);

// Availability of a tool or of one argument value, from the tool's `_meta["uzpainter/capability"]`.
// A tool without that metadata is `unavailable`: absent evidence never counts as available.
enum class Availability { available, pending_evidence, release_gap, unavailable };
const char* to_string(Availability availability);

struct Gate {
    Availability availability = Availability::unavailable;
    std::string reason;
    bool usable() const { return availability == Availability::available || availability == Availability::pending_evidence; }
    bool labelled_pending() const { return availability == Availability::pending_evidence; }
};

struct Handshake {
    std::string protocol_version;   // negotiated
    Json server_info;               // initialize.serverInfo
    Json status;                    // status tool result
    Json capabilities;              // capabilities tool result
    Json tools;                     // tools/list tools array
    Json capability_resource;       // parsed uzpainter://capabilities document (null when unreadable)
    std::string profile;            // compat_profile from the resource or status, when present
    std::vector<std::string> invoked; // tools the handshake called successfully (status, capabilities)
};

// One mutation as persisted before its first admission: the original integer expected_revision and the
// idempotency key are retried together, never regenerated. Keys are scoped to project_uuid.
struct MutationRecord {
    std::string tool;
    Json arguments;                 // without idempotency_key / expected_revision
    std::string idempotency_key;
    long long expected_revision = 0;
    std::string project_uuid;       // empty only for project_create
    std::string state = "pending";  // pending | accepted | committed | failed | refused | unknown
    Json outcome;                   // structuredContent of the final reply, or {error}
    Json to_json() const;
    // Throws ClientError("journal_invalid") for a record that does not match the schema.
    static MutationRecord from_json(const Json& value);
};

// Durable journal of mutation records, owned by one writer: an exclusive `<journal>.lock` is held for the
// journal's lifetime (a second writer gets ClientError("journal_locked")). An existing journal that cannot be
// read or validated fails closed (ClientError("journal_invalid")); it is never treated as empty.
class MutationJournal {
public:
    static constexpr std::size_t max_records = 10000;
    static constexpr std::uintmax_t max_bytes = 64u << 20;
    explicit MutationJournal(std::filesystem::path path);
    ~MutationJournal();
    MutationJournal(const MutationJournal&) = delete;
    MutationJournal& operator=(const MutationJournal&) = delete;
    const std::vector<MutationRecord>& records() const { return records_; }
    MutationRecord& add(MutationRecord record);
    void save() const;
    MutationRecord* find(const std::string& key);
private:
    std::filesystem::path path_;
    void* lock_ = nullptr;
    std::vector<MutationRecord> records_;
};

struct ExportCheck {
    std::filesystem::path path;
    std::string sha256;
    int bit_depth = 0;
    int width = 0;
    int height = 0;
};
// Reads the file once; hashes those bytes and fully decodes the same bytes with the pinned spng (CRC
// errors fatal, every pixel row present). Throws ClientError("export_verification") for a mismatched hash,
// an undecodable/truncated/corrupt PNG or a bit depth other than `required_bit_depth`.
ExportCheck verify_png_export(const std::filesystem::path& path, const std::string& expected_sha256,
                              int required_bit_depth = 16, std::uintmax_t max_file_bytes = 1ull << 30);

// ---- Mesh/map transfer and recipe sync (phase23 1.2-1.3) ------------------------------------------------------------
// Every file a typed helper sends is read once, inspected and hashed BEFORE the mutation is admitted, and after the
// commit the project is read back through a read-only tool; the report says what was verified and what was not.
// Nothing below invents a pass: `verified` is false whenever the readback does not name the file by its hash.

// A mesh map to bind to a texture set: `usage` is one of UzPainter's mesh-map usages (AO, BentNormals, Curvature,
// Height, ID, Normal, Opacity, Position, Thickness, WorldSpaceNormal) and `path` a PNG under the resource root.
struct MapBinding {
    std::string usage;
    std::filesystem::path path;
};

// One file as it was sent and as the project reports it afterwards.
struct TransferredFile {
    std::string key;            // the mesh-map usage, the mask name of a recipe, or "mesh"
    std::string path;
    std::string sha256;         // SHA-256 of the bytes read before the send
    std::uint32_t width{}, height{};
    int bit_depth{};
    bool found{};               // the project's resource list holds an entry whose `sha256` is this hash and `used` is true
    bool bound{};               // the authoritative readback binds exactly this hash at the requested place (the texture
                                // set's mesh map of this usage; the mesh certificate's `mesh.sha256`; the mask effect)
    Json entry;                 // the readback value that was checked (null when none)
};

struct TransferReport {
    Json reply;                          // the committed structuredContent
    long long committed_revision{-1};
    std::vector<TransferredFile> files;
    Json readback;                       // the authoritative read-only reply (set_list; mesh_certificate)
    std::string readback_tool;
    Json resources;                      // resource_list {used_only: true} after the commit (mesh maps only)
    bool verified{};                     // every file bound at its exact place (and listed as used where applicable)
    std::vector<std::string> mismatches;
};

// Thrown before any send for a missing, oversized, undecodable PNG, an unknown usage, an empty map set or a bad recipe.
struct TransferInputError : ClientError {
    explicit TransferInputError(std::string message, Json details = Json::object())
        : ClientError("transfer_input", std::move(message), std::move(details)) {}
};

// The painter_layer_stack.py `sync` options as the public sync_stack tool takes them.
struct RecipeSyncOptions {
    std::string texture_set;             // the active set when empty
    std::string stack;                   // the set's active or first stack when empty
    std::string resource_prefix;
    std::string resource_group;
    std::vector<std::string> keep_visible;
};

struct RecipeSyncReport {
    std::string recipe_sha256;           // SHA-256 of the stack JSON as sent (canonical dump)
    std::vector<TransferredFile> masks;  // every <masks_dir>/<name>.png the stack names, hashed before the send
    long long expected_revision{-1};
    long long committed_revision{-1};
    Json reply;
    Json layers_after;                   // layer_list after the commit
    std::vector<std::string> expected_names;  // the title, every group name and every layer name of the stack
    std::vector<std::string> missing_names;   // expected names absent from layers_after
    // The semantic check of the committed state, node by node, addressed by the uids the sync reply returned
    // (`returned.sync`: root_uid, groups, layers), never by name alone: kinds, parents, visibility, each mask as a
    // bitmap effect whose resource SHA-256 is the mask file's, every uniform value (base colour decoded to the working
    // space, roughness, metalness, height, opacity), every base_tex bitmap by hash, and the hide rule for the other
    // root layers (keep_visible). A reply without uids falls back to names and refuses duplicate names as ambiguous.
    std::vector<std::string> mismatches;
    std::uint32_t nodes_checked{};
    bool verified{};                     // no mismatch and no missing name
};

// Validates a stack JSON of the painter_layer_stack.py form ({"title", "groups": [{"key", "name", "mask"?}],
// "layers": [{"id", "group", "name", "mask"?, "base"|"base_tex", ...}]) and returns the mask/texture names it
// references (each must exist as <masks_dir>/<name>.png). Throws TransferInputError.
std::vector<std::string> recipe_image_names(const Json& stack);
// The names a synced stack creates: the title, the group names and the layer names, in that order.
std::vector<std::string> recipe_node_names(const Json& stack);

class Client {
public:
    using Connector = std::function<std::unique_ptr<Transport>()>;
    // `connector` opens a fresh transport (also used to reconnect); the journal is opened exclusively.
    Client(Connector connector, std::filesystem::path journal_path);
    ~Client();

    // initialize (negotiated) + notifications/initialized + tools/list + status + capabilities +
    // resources/read uzpainter://capabilities.
    const Handshake& connect();
    void disconnect();
    const Handshake& handshake() const { return handshake_; }
    bool is_http() const;
    void set_request_timeout(std::chrono::milliseconds timeout) { timeout_ = timeout; }

    // Tool and argument-level gate: the listed tool's capability status, then each `values` entry whose
    // JSON pointer `argument` equals its `value` in `arguments`. Unlisted tool or no metadata => unavailable.
    Gate gate(const std::string& tool, const Json& arguments = Json::object()) const;
    // Honest per-tool label for reports: the capability status when metadata exists; otherwise
    // "ungated read-only (not capability-listed)" for read-only tools, "not capability-listed" for others and
    // "not listed" for tools absent from tools/list; ", invoked" is appended when the handshake called it.
    std::string tool_label(const std::string& tool) const;

    // Read-only tools only (status, job_status, set_list, ...); anything else is refused with
    // mutation_requires_admission. Returns structuredContent (throws ClientError for {error}).
    Json call(const std::string& tool, const Json& arguments = Json::object());
    Json status();

    // HTTP: explicit project lease. Stdio: implicit, nothing to do.
    void acquire_lease(const std::string& owner);
    void release_lease();
    bool lease_held() const { return lease_held_; }

    void bind_project(const std::string& uuid);
    const std::string& bound_project() const { return project_uuid_; }
    void require_bound_project_open();

    // The single admission path for every mutation (project_create included): capability gate, lease,
    // open-project identity, authored-source paths, then the record (original expected_revision +
    // idempotency_key) is persisted BEFORE the first send. A transport failure reconnects once and retries
    // exactly the persisted pair, except project_create, whose outcome becomes `outcome_unknown` (its key
    // belongs to a project whose identity a fresh supervisor cannot re-establish). Server refusals are
    // thrown, never retried.
    Json mutate(const std::string& tool, Json arguments, std::optional<long long> expected_revision = std::nullopt);
    // Retries a journaled pending record exactly as stored. The record's project must be the open project
    // (a fresh client restores its binding from the validated record and status); gate and lease are
    // checked again.
    Json retry(const std::string& idempotency_key);

    // An asynchronous reply ({status: running|accepted|queued, job_id}) journals the record as `accepted`, never
    // committed. await_outcome polls its job within `deadline`: succeeded => committed (project_create binds the
    // UUID from the terminal receipt or status); failed/cancelled/interrupted => `failed`, ClientError("job_failed");
    // deadline => the record stays accepted and ClientError("outcome_unknown"); retry() with the same key resolves it.
    Json await_outcome(const std::string& idempotency_key, std::chrono::milliseconds deadline);
    // Convenience create: mutate, then wait for the terminal outcome within `deadline`.
    Json create_project(const Json& arguments, std::chrono::milliseconds deadline = std::chrono::seconds(120));
    // Any long operation (project_open, project_save_as, export, mesh_reload...): mutate, then await the job.
    Json mutate_and_wait(const std::string& tool, const Json& arguments, std::chrono::milliseconds deadline);
    // project_save_as: refuses an existing target and any .spp path; never overwrites authored sources.
    Json save_as(const std::filesystem::path& target, const Json& extra = Json::object());

    // Polls job_status until a terminal state; each request gets only the remaining deadline. Invalid
    // deadline/interval => invalid_arguments; expiry (also during a stalled reply) => poll_timeout.
    Json poll_job(const std::string& job_id, std::chrono::milliseconds deadline, std::chrono::milliseconds interval);

    // job_cancel for an accepted (asynchronous) record: asks the running job to stop at its next checkpoint. The
    // acknowledgement is recorded in the journal outcome (`cancel_requested`); the record stays accepted, and the
    // terminal state (await_outcome or retry) decides: cancelled before its commit point => failed (job_failed), after
    // it or unknown => outcome_unknown, succeeded => committed. A record in any other state is not_cancellable.
    Json cancel(const std::string& idempotency_key);

    // Map transfer: binds PNG mesh maps to a texture set through set_mesh_maps. Each PNG is inspected (signature,
    // CRCs, full decode) and hashed before the mutation; afterwards set_list is read back and the named texture set's
    // mesh map of each usage must reference exactly that file's SHA-256 (another usage, another resource or no binding
    // is a mismatch), and resource_list {used_only: true} must list the hash as used. The mutation itself is mutate():
    // keyed, journaled, revision-checked.
    TransferReport set_mesh_maps(const std::string& texture_set, const std::vector<MapBinding>& maps,
                                 std::optional<long long> expected_revision = std::nullopt);
    // Mesh transfer: mesh_reload (a long job) of a mesh file under the mesh root, hashed before the send and awaited
    // within `deadline`; then mesh_certificate is read back and its `mesh.sha256` must equal the file's SHA-256.
    TransferReport reload_mesh(const std::filesystem::path& mesh, const Json& settings, std::chrono::milliseconds deadline);
    // Recipe sync: sync_stack with the painter_layer_stack.py stack JSON and its masks folder. The stack is validated,
    // every referenced image is inspected and hashed, the mutation is sent with `expected_revision` (the current
    // revision when omitted), and layer_list is read back: every group and layer name of the stack must exist.
    RecipeSyncReport sync_recipe(const Json& stack, const std::filesystem::path& masks_dir,
                                 const RecipeSyncOptions& options = {},
                                 std::optional<long long> expected_revision = std::nullopt);

    MutationJournal& journal() { return journal_; }
    int sends() const { return sends_; }

private:
    Json rpc(const std::string& method, const Json& params, std::optional<std::chrono::milliseconds> timeout = std::nullopt);
    Json tool_call(const std::string& tool, const Json& arguments, std::optional<std::chrono::milliseconds> timeout = std::nullopt);
    void admit(const std::string& tool, const Json& arguments, bool first_admission);
    Json send_record(MutationRecord& record);
    // `deadline`: the caller's absolute deadline; the identity check sends no request after it.
    void finish_commit(MutationRecord& record, const Json& outcome,
                       std::optional<std::chrono::steady_clock::time_point> deadline = std::nullopt);

    Connector connector_;
    std::unique_ptr<Transport> transport_;
    MutationJournal journal_;
    Handshake handshake_;
    long long next_id_ = 1;
    bool lease_held_ = false;
    std::string lease_owner_;
    std::string project_uuid_;
    int sends_ = 0;
    std::chrono::milliseconds timeout_{std::chrono::seconds(120)};
};

} // namespace uzasset::uzpainter
