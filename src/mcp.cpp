#include "uzasset/mcp.hpp"
#include "uzasset/jobs.hpp"
#include "uzasset/operations.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdio>
#include <fcntl.h>
#include <initializer_list>
#include <io.h>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace uzasset {
namespace {
using Json = nlohmann::json;

constexpr std::size_t kMaxLine = 64 * 1024;
constexpr int kMaxDepth = 32;
constexpr const char* kProtocolVersion = "2025-06-18";

// JSON-RPC error raised while handling one message; message texts are fixed literals.
struct RpcError {
    int code;
    const char* message;
};

[[noreturn]] void invalid_params() { throw RpcError{-32602, "Invalid params"}; }

// Strict parse: bounded nesting, duplicate keys rejected, UTF-8 validated by the lexer.
Json parse_message(const std::string& line) {
    std::vector<std::set<std::string>> keys;
    return Json::parse(line, [&](int depth, Json::parse_event_t event, Json& parsed) {
        if (depth > kMaxDepth) throw RpcError{-32600, "JSON nesting exceeds limit"};
        if (event == Json::parse_event_t::object_start) keys.emplace_back();
        else if (event == Json::parse_event_t::object_end) keys.pop_back();
        else if (event == Json::parse_event_t::key && !keys.back().insert(parsed.get<std::string>()).second)
            throw RpcError{-32600, "Duplicate object key"};
        return true;
    });
}

bool has_only(const Json& object, std::initializer_list<std::string_view> allowed) {
    for (const auto& item : object.items()) {
        bool known = false;
        for (const auto name : allowed) known = known || item.key() == name;
        if (!known) return false;
    }
    return true;
}

void require_object(const Json& value, std::initializer_list<std::string_view> allowed) {
    if (!value.is_object() || !has_only(value, allowed)) invalid_params();
}

void require_type(const Json& object, const char* name, bool (Json::*is)() const noexcept, bool required) {
    if (!object.contains(name)) {
        if (required) invalid_params();
        return;
    }
    if (!(object.at(name).*is)()) invalid_params();
}

void check_meta(const Json& params) { require_type(params, "_meta", &Json::is_object, false); }

Json integer_schema(std::int64_t low, std::int64_t high) {
    return {{"type", "integer"}, {"minimum", low}, {"maximum", high}};
}

void require_keys(const Json& value, const std::vector<std::string>& allowed) {
    if (!value.is_object()) invalid_params();
    for (const auto& item : value.items())
        if (std::find(allowed.begin(), allowed.end(), item.key()) == allowed.end()) invalid_params();
}

// MCP tool name of a registered operation: dots become underscores, then "_submit".
std::string submit_tool_name(const ops::Descriptor& d) {
    std::string name = d.name;
    std::replace(name.begin(), name.end(), '.', '_');
    return name + "_submit";
}

bool single_source(const ops::Descriptor& d) { return d.sources == std::vector<std::string>{"input"}; }

// The job request of one operation, the same body as POST /v1/jobs.
Json submit_schema(const ops::Descriptor& d) {
    const auto input = [&](std::size_t index) {
        const std::string& kind = ops::source_kind(d, index);
        const std::string what = kind == "json" ? "a UTF-8 .json file" : kind == "uzsource" ? "a .uzsource file" : kind == "fbx" ? "an .fbx file" : "a self-contained .glb";
        return Json{{"type", "string"}, {"minLength", 5}, {"maxLength", 1024},
            {"description", "Canonical relative path of " + what + " inside the service root, '/' separators"}};
    };
    const Json sha{{"type", "string"}, {"pattern", "^[0-9A-Fa-f]{64}$"},
        {"description", "SHA-256 of the input bytes; the job is refused on mismatch"}};
    Json properties{
        {"schema_version", {{"type", "integer"}, {"const", 1}}},
        {"operation", {{"type", "string"}, {"const", d.name}}},
        {"operation_version", {{"type", "integer"}, {"const", d.version}}},
        {"idempotency_key", {{"type", "string"}, {"pattern", "^[A-Za-z0-9_-]{1,64}$"}}},
        {"timeout_ms", integer_schema(1, 300000)},
        {"options", ops::parameters_schema(d)},
        {"expected_revision", {{"type", "string"}, {"enum", Json::array({"pinned", "current"})},
            {"description", "pinned (default): publish the snapshot's result; current: publish only if every live source "
                            "still has its pinned SHA-256, else the job fails with stale_revision"}}}};
    Json required = Json::array({"schema_version", "operation", "operation_version", "idempotency_key"});
    if (single_source(d)) {
        properties["input"] = input(0);
        properties["source_sha256"] = sha;
        required.push_back("input");
        required.push_back("source_sha256");
    } else {
        Json sources = Json::object();
        for (std::size_t i = 0; i < d.sources.size(); ++i)
            sources[d.sources[i]] = {{"type", "object"}, {"additionalProperties", false},
                {"required", Json::array({"input", "source_sha256"})},
                {"properties", {{"input", input(i)}, {"source_sha256", sha}}}};
        properties["sources"] = {{"type", "object"}, {"additionalProperties", false}, {"required", d.sources},
                                 {"properties", std::move(sources)}};
        required.push_back("sources");
    }
    return {{"type", "object"}, {"additionalProperties", false}, {"required", std::move(required)},
            {"properties", std::move(properties)}};
}

const Json& tools() {
    static const Json id_schema{{"type", "object"}, {"additionalProperties", false}, {"required", Json::array({"id"})},
        {"properties", {{"id", {{"type", "string"}, {"pattern", "^[0-9a-f]{32}$"},
            {"description", "Job id returned by a *_submit tool or jobs_list"}}}}}};
    static const Json empty_schema{{"type", "object"}, {"additionalProperties", false}, {"properties", Json::object()}};
    const auto tool = [](const std::string& name, const std::string& title, const std::string& description,
                         const Json& schema, bool read_only, bool destructive, bool idempotent) {
        return Json{{"name", name}, {"title", title}, {"description", description}, {"inputSchema", schema},
            {"annotations", {{"title", title}, {"readOnlyHint", read_only}, {"destructiveHint", destructive},
                {"idempotentHint", idempotent}, {"openWorldHint", false}}}};
    };
    static const Json list = [&] {
        Json all = Json::array();
        for (const auto& d : ops::registry())
            all.push_back(tool(submit_tool_name(d), "Submit " + d.name + " job",
                "Queue a local " + d.name + "@" + std::to_string(d.version) + " job (" + d.description +
                ") on its declared sources (.glb, or .json where declared) inside the service root. Reads the sources only; writes the receipt, report" +
                (d.writes_outputs ? " and output files" : "") + " in the job store. Diagnostic subset, not a "
                "production, artistic or owner approval.", submit_schema(d), false, false, true));
        all.push_back(tool("operations_list", "List operations",
            "List the registered operations with version, sources, parameter schema and capability labels.",
            empty_schema, true, false, true));
        all.push_back(tool("contracts_get", "Get service contracts",
            "Read the request, receipt, report, publication and retention compatibility contract of this job service.",
            empty_schema, true, false, true));
        all.push_back(tool("jobs_list", "List jobs", "List local job receipts, oldest first.", empty_schema, true, false, true));
        all.push_back(tool("jobs_get", "Get job", "Read one local job receipt.", id_schema, true, false, true));
        all.push_back(tool("jobs_cancel", "Cancel job", "Request cancellation of a queued or running local job.",
             id_schema, false, true, true));
        all.push_back(tool("jobs_report", "Get job report",
             "Read the verified report of a succeeded local job. Diagnostic subset, not a production approval.",
             id_schema, true, false, true));
        return Json{{"tools", std::move(all)}};
    }();
    return list;
}

// Schema-level check of a submit request; value ranges stay with JobService.
void check_submit(const ops::Descriptor& d, const Json& args) {
    std::vector<std::string> allowed{"schema_version", "operation", "operation_version", "idempotency_key",
                                     "timeout_ms", "options", "expected_revision"};
    allowed.push_back(single_source(d) ? "input" : "sources");
    if (single_source(d)) allowed.push_back("source_sha256");
    require_keys(args, allowed);
    for (const char* name : {"schema_version", "operation_version"}) require_type(args, name, &Json::is_number_integer, true);
    for (const char* name : {"operation", "idempotency_key"}) require_type(args, name, &Json::is_string, true);
    if (args.at("operation") != d.name) invalid_params();
    require_type(args, "timeout_ms", &Json::is_number_integer, false);
    require_type(args, "expected_revision", &Json::is_string, false);
    if (single_source(d)) {
        for (const char* name : {"input", "source_sha256"}) require_type(args, name, &Json::is_string, true);
    } else {
        require_type(args, "sources", &Json::is_object, true);
        const auto& sources = args.at("sources");
        require_keys(sources, d.sources);
        for (const auto& name : d.sources) {
            if (!sources.contains(name)) invalid_params();
            require_object(sources.at(name), {"input", "source_sha256"});
            for (const char* field : {"input", "source_sha256"}) require_type(sources.at(name), field, &Json::is_string, true);
        }
    }
    if (!args.contains("options")) return;
    try {
        ops::normalize_parameters(d.name, args.at("options"));
    } catch (const ops::ParameterError& error) {
        if (error.kind != ops::ParameterError::Kind::range) invalid_params();
    }
}

std::string job_id(const Json& args) {
    require_object(args, {"id"});
    require_type(args, "id", &Json::is_string, true);
    const auto& id = args.at("id").get_ref<const std::string&>();
    if (id.empty() || id.size() > 128) invalid_params();
    return id;
}

std::string safe_code(const std::string& code) {
    if (code.empty() || code.size() > 64) return "service_error";
    for (const char c : code)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return "service_error";
    return code;
}

Json call_tool(JobService& service, const std::string& name, const Json& args) {
    // Argument validation happens before dispatch so it maps to JSON-RPC errors.
    enum class Tool { submit, operations, contracts, list, get, cancel, report } tool;
    std::string id;
    const ops::Descriptor* operation = nullptr;
    for (const auto& d : ops::registry())
        if (name == submit_tool_name(d)) operation = &d;
    if (operation) { check_submit(*operation, args); tool = Tool::submit; }
    else if (name == "operations_list") { require_object(args, {}); tool = Tool::operations; }
    else if (name == "contracts_get") { require_object(args, {}); tool = Tool::contracts; }
    else if (name == "jobs_list") { require_object(args, {}); tool = Tool::list; }
    else if (name == "jobs_get") { id = job_id(args); tool = Tool::get; }
    else if (name == "jobs_cancel") { id = job_id(args); tool = Tool::cancel; }
    else if (name == "jobs_report") { id = job_id(args); tool = Tool::report; }
    else throw RpcError{-32602, "Unknown tool"};

    Json structured;
    bool is_error = false;
    try {
        switch (tool) {
        case Tool::submit: structured = service.submit(args); break;
        case Tool::operations: structured = {{"operations", ops::registry_json()}}; break;
        case Tool::contracts: structured = service.contracts(); break;
        case Tool::list: structured = {{"jobs", service.list()}}; break;
        case Tool::get: structured = service.get(id); break;
        case Tool::cancel: structured = service.cancel(id); break;
        case Tool::report: structured = service.report(id); break;
        }
        if (!structured.is_object()) throw RpcError{-32603, "Internal error"};
    } catch (const ServiceError& error) {
        structured = {{"error", {{"code", safe_code(error.code)}}}};
        is_error = true;
    } catch (const RpcError&) {
        throw;
    } catch (...) {
        structured = {{"error", {{"code", "internal_error"}}}};
        is_error = true;
    }
    return {{"content", Json::array({{{"type", "text"},
                {"text", structured.dump(-1, ' ', false, Json::error_handler_t::replace)}}})},
            {"structuredContent", structured}, {"isError", is_error}};
}

Json check_initialize(const Json& params) {
    require_object(params, {"protocolVersion", "capabilities", "clientInfo", "_meta"});
    check_meta(params);
    require_type(params, "protocolVersion", &Json::is_string, true);
    require_type(params, "capabilities", &Json::is_object, true);
    require_type(params, "clientInfo", &Json::is_object, true);
    const auto& version = params.at("protocolVersion").get_ref<const std::string&>();
    // YYYY-MM-DD revision string; any revision negotiates to the one this server implements.
    if (version.size() != 10 || version[4] != '-' || version[7] != '-') invalid_params();
    for (const std::size_t i : {0u, 1u, 2u, 3u, 5u, 6u, 8u, 9u})
        if (version[i] < '0' || version[i] > '9') invalid_params();
    const auto& client = params.at("clientInfo");
    // Every field of Implementation in MCP 2025-11-25; Claude Code sends description and websiteUrl.
    require_object(client, {"name", "version", "title", "description", "websiteUrl", "icons"});
    require_type(client, "name", &Json::is_string, true);
    require_type(client, "version", &Json::is_string, true);
    require_type(client, "title", &Json::is_string, false);
    require_type(client, "description", &Json::is_string, false);
    require_type(client, "websiteUrl", &Json::is_string, false);
    require_type(client, "icons", &Json::is_array, false);
    return {{"protocolVersion", kProtocolVersion}, {"capabilities", {{"tools", Json::object()}}},
            {"serverInfo", {{"name", "UzAsset3D"}, {"version", "0.1.0"}}},
            {"instructions", "Local native operation jobs (operations_list names them). Results are diagnostics, never production, "
                             "artistic or owner approval."}};
}

class Session {
public:
    explicit Session(JobService& service) : service_(service) {}

    bool output_ok() const { return output_ok_; }

    void reject_oversized() {
        std::fputs("uzasset mcp: dropped a message over 64 KiB\n", stderr);
        error(nullptr, -32600, "Message exceeds 64 KiB");
    }

    void handle(const std::string& line) {
        if (line.find_first_not_of(" \t\r") == std::string::npos) return;
        Json message;
        try {
            message = parse_message(line);
        } catch (const RpcError& rpc) {
            error(nullptr, rpc.code, rpc.message);
            return;
        } catch (const Json::exception&) {
            error(nullptr, -32700, "Parse error");
            return;
        }
        if (message.is_array()) { error(nullptr, -32600, "Batch requests are not supported"); return; }
        if (!message.is_object()) { error(nullptr, -32600, "Invalid Request"); return; }
        const bool has_id = message.contains("id");
        const bool valid_id = has_id && (message.at("id").is_string() || message.at("id").is_number_integer());
        if (!message.contains("method")) {
            // Responses from the client: this server sends no requests, so they are dropped silently.
            if (has_id && (message.contains("result") || message.contains("error"))) return;
            error(valid_id ? message.at("id") : Json(nullptr), -32600, "Invalid Request");
            return;
        }
        const bool well_formed = message.value("jsonrpc", Json()) == "2.0" &&
            has_only(message, {"jsonrpc", "id", "method", "params"}) && message.at("method").is_string();
        if (!has_id) {
            // Notifications never get a reply and never execute calls.
            if (well_formed && message.at("method") == "notifications/initialized" && state_ == State::initializing) {
                try {
                    const Json empty = Json::object();
                    const Json& params = message.contains("params") ? message.at("params") : empty;
                    require_object(params, {"_meta"});
                    check_meta(params);
                    state_ = State::ready;
                } catch (const RpcError&) {
                    // Invalid notifications cannot advance the handshake and get no reply.
                }
            }
            return;
        }
        if (!valid_id) { error(nullptr, -32600, "Invalid Request"); return; }
        const Json& id = message.at("id");
        if (!well_formed) { error(id, -32600, "Invalid Request"); return; }
        try {
            const Json empty = Json::object();
            const Json& params = message.contains("params") ? message.at("params") : empty;
            if (!params.is_object()) invalid_params();
            reply(id, dispatch(message.at("method").get_ref<const std::string&>(), params));
        } catch (const RpcError& rpc) {
            error(id, rpc.code, rpc.message);
        } catch (...) {
            error(id, -32603, "Internal error");
        }
    }

private:
    enum class State { fresh, initializing, ready };

    Json dispatch(const std::string& method, const Json& params) {
        if (method == "initialize") {
            if (state_ != State::fresh) throw RpcError{-32600, "Already initialized"};
            Json result = check_initialize(params);
            state_ = State::initializing;
            return result;
        }
        if (method == "ping") {
            require_object(params, {"_meta"});
            check_meta(params);
            return Json::object();
        }
        if (method != "tools/list" && method != "tools/call") throw RpcError{-32601, "Method not found"};
        if (state_ != State::ready) throw RpcError{-32002, "Server not initialized"};
        if (method == "tools/list") {
            require_object(params, {"cursor", "_meta"});
            check_meta(params);
            if (params.contains("cursor")) throw RpcError{-32602, "Invalid cursor"};
            return tools();
        }
        require_object(params, {"name", "arguments", "_meta"});
        check_meta(params);
        require_type(params, "name", &Json::is_string, true);
        require_type(params, "arguments", &Json::is_object, false);
        const Json empty = Json::object();
        return call_tool(service_, params.at("name").get_ref<const std::string&>(),
                         params.contains("arguments") ? params.at("arguments") : empty);
    }

    void reply(const Json& id, Json result) {
        write({{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}});
    }

    void error(const Json& id, int code, const char* message) {
        write({{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}}}});
    }

    void write(const Json& message) {
        if (!output_ok_) return;
        auto text = message.dump(-1, ' ', false, Json::error_handler_t::replace);
        text.push_back('\n');
        output_ok_ = std::fwrite(text.data(), 1, text.size(), stdout) == text.size() && std::fflush(stdout) == 0;
        if (!output_ok_) std::fputs("uzasset mcp: stdout closed\n", stderr);
    }

    JobService& service_;
    State state_ = State::fresh;
    bool output_ok_ = true;
};
} // namespace

void run_mcp_stdio(JobService& service) {
    // Binary mode keeps '\n' framing intact; the CRT would otherwise translate CRLF.
    if (_setmode(_fileno(stdin), _O_BINARY) == -1 || _setmode(_fileno(stdout), _O_BINARY) == -1)
        throw std::runtime_error("Cannot configure MCP streams");
    Session session(service);
    std::string line;
    line.reserve(kMaxLine);
    bool oversized = false;
    char buffer[4096];
    int count = 0;
    // _read returns available pipe bytes; fread can wait for a full block and stall requests.
    while (session.output_ok() && (count = _read(_fileno(stdin), buffer, sizeof buffer)) > 0) {
        for (int i = 0; i < count && session.output_ok(); ++i) {
            const char c = buffer[i];
            if (c == '\n') {
                if (oversized) session.reject_oversized();
                else session.handle(line);
                oversized = false;
                line.clear();
            } else if (!oversized) {
                if (line.size() == kMaxLine) { oversized = true; line.clear(); }
                else line.push_back(c);
            }
        }
    }
    if (count < 0) throw std::runtime_error("Cannot read MCP stream");
    if (session.output_ok()) {
        if (oversized) session.reject_oversized();
        else session.handle(line);
    }
    service.shutdown();
}

} // namespace uzasset
