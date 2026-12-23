// Mock of UzPainter's public MCP surface for the phase23 client tests. It implements the handshake
// (initialize, tools/list with `_meta["uzpainter/capability"]`, status, capabilities, the
// uzpainter://capabilities resource) and a synthetic project/fill/mask/export workflow with the
// revision, idempotency and lease rules of UzPainter docs/architecture/11-mcp-server.md §4.
// State persists in --state so a restarted mock (reconnect) sees the committed operation records.
//
// Options: --http (else stdio) --port-file F --token T --state F --protocol V
//          --external-edit       the first mutation finds the revision advanced by someone else
//          --lease-holder NAME   another owner holds the project lease (HTTP)
//          --disconnect-after-commit TOOL   commit the first TOOL call, then exit without replying
//          --job-never-finishes  export jobs stay running
//          --export-bit-depth N  PNG IHDR bit depth of exports (default 16)
//          --open-foreign        a project this client did not create is open at start
//          --no-meta TOOL        list TOOL without capability metadata
//          --stall-on TOOL       answer TOOL only after 3 s
//          --stall-read-on TOOL  answer TOOL, then stop reading stdin for 30 s (stdio)
//          --chatter-on TOOL     before answering TOOL, emit a notification every 20 ms for 3 s (stdio)
//          --flood-on TOOL N     before answering TOOL, emit N notifications at once (stdio)
//          --oversize-on TOOL    answer TOOL with a 2 MiB unterminated frame (stdio) or body (HTTP)
//          --bad-reply-on TOOL   answer TOOL with jsonrpc "1.0" (stdio) or a wrong id (HTTP)
//          --readback-drop NAME  resource_list omits the resource NAME; layer_list omits the node NAME;
//                                mesh_certificate omits the hash when NAME is "mesh" (a readback that does not name the file)
//          --readback-wrong-slot set_list reports each bound mesh map under another usage (AO <-> ID)
//          --readback-unbound    set_list reports no mesh map although resource_list lists the resource as used
//          --ignore-recipe-edits a second sync_stack answers with the first sync's nodes and reply (edits not applied)
//          --cancel-after-commit a cancelled job reports job.stopped after_commit (live shape: committed stays null)

#include "uzasset/assembly.hpp" // sha256_hex

#include <httplib.h>
#include <nlohmann/json.hpp>
#include <spng.h>

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using Json = nlohmann::json;

namespace {

struct Options {
    bool http = false;
    std::string port_file, token = "mock-token", state_path, protocol = "2025-11-25", lease_holder, disconnect_tool;
    bool external_edit = false, job_never_finishes = false, open_foreign = false, create_fails = false;
    bool job_result_missing = false, job_interrupted = false, receipt_uuid_mismatch = false, commit_unknown = false, stall_status_after_job = false;
    bool cancel_after_commit = false, readback_wrong_slot = false, readback_unbound = false, ignore_recipe_edits = false;
    int job_polls_needed = 2;
    int bit_depth = 16, flood_count = 0;
    std::string unkeyed, no_meta, stall_on, stall_read_on, chatter_on, flood_on, oversize_on, bad_reply_on, readback_drop;
} options;

double srgb_to_linear(double c) { return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); }

std::string file_sha256_or(const std::string& path, const std::string& fallback) {
    std::ifstream in(std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(path.data()), path.size())), std::ios::binary);
    if (!in) return fallback;
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return uzasset::assembly::sha256_hex(bytes);
}

Json state;
std::map<std::string, int> job_polls;
std::mutex mutex;

void save_state() {
    std::ofstream out(options.state_path, std::ios::binary | std::ios::trunc);
    out << state.dump(1);
}

void load_state() {
    std::ifstream in(options.state_path, std::ios::binary);
    if (in) {
        state = Json::parse(in);
        return;
    }
    state = {{"revision", 0}, {"mutations", 0}, {"operations", Json::object()}, {"project", nullptr}, {"layers", Json::array()},
             {"external_edit_done", false}, {"disconnect_done", false}, {"lease", nullptr}, {"resources", Json::array()},
             {"mesh_path", nullptr}, {"mesh_maps", Json::object()}, {"nodes", Json::array()}, {"next_uid", 1},
             {"last_sync", nullptr}};
    if (options.open_foreign) state["project"] = {{"project_uuid", "foreign-0000"}, {"path", "C:/authored/other.uzp"}, {"untitled", false}};
    if (!options.lease_holder.empty()) state["lease"] = options.lease_holder;
    save_state();
}

Json capability(const std::string& status, Json values = Json::array()) {
    return {{"uzpainter/capability", {{"status", status}, {"values", std::move(values)}}}};
}

Json tools_list() {
    Json tools = Json::array();
    // Keyed tools declare idempotency_key/expected_revision, as the real schemas do; --unkeyed replaces one schema.
    auto add = [&](const std::string& name, Json meta) {
        Json properties = Json::object();
        properties["idempotency_key"] = {{"type", "string"}};
        properties["expected_revision"] = {{"type", "integer"}};
        Json schema = Json::object();
        schema["type"] = "object";
        schema["properties"] = properties;
        tools.push_back({{"name", name}, {"inputSchema", schema}, {"_meta", std::move(meta)}});
    };
    for (const char* name : {"status", "capabilities", "job_status", "job_result", "job_cancel", "project_create", "project_open", "mesh_reload",
                             "project_save_as", "project_close", "set_mesh_maps", "sync_stack", "mask_set", "resource_list", "mesh_certificate",
                             "layer_list", "set_list"})
        add(name, name == options.no_meta ? Json::object() : capability("available"));
    add("layer_insert", capability("available", Json::array({{{"argument", "/kind"}, {"value", "fill"}, {"status", "available"}},
                                                             {{"argument", "/kind"}, {"value", "group"}, {"status", "pending-evidence"}},
                                                             {{"argument", "/kind"}, {"value", "paint"}, {"status", "release-gap"}}})));
    add("export", capability("pending-evidence"));
    for (auto& tool : tools) // real shape for a tool without a document commit point: no key, no revision
        if (tool["name"] == options.unkeyed)
            tool["inputSchema"] = {{"type", "object"}, {"additionalProperties", false},
                                   {"properties", {{"path", {{"type", "string"}}}, {"output_dir", {{"type", "string"}}}, {"wait", {{"type", "boolean"}}}}}};
    add("capture", capability("release-gap"));
    if (options.http) {
        add("lease_acquire", capability("available"));
        add("lease_release", capability("available"));
    }
    return tools;
}

Json ok(Json content) { return {{"structuredContent", content}, {"content", Json::array({{{"type", "text"}, {"text", "ok"}}})}}; }
Json refuse(const std::string& code, Json details) {
    return {{"structuredContent", {{"error", {{"code", code}, {"message", code}, {"details", std::move(details)}}}}}, {"isError", true}};
}

void write_png(const std::filesystem::path& path, int bit_depth) {
    spng_ctx* ctx = spng_ctx_new(SPNG_CTX_ENCODER);
    spng_set_option(ctx, SPNG_ENCODE_TO_BUFFER, 1);
    spng_ihdr ihdr{};
    ihdr.width = 4;
    ihdr.height = 4;
    ihdr.bit_depth = static_cast<uint8_t>(bit_depth);
    ihdr.color_type = SPNG_COLOR_TYPE_GRAYSCALE;
    spng_set_ihdr(ctx, &ihdr);
    std::vector<unsigned char> pixels(static_cast<size_t>(4 * 4 * (bit_depth / 8)), 0x5a);
    spng_encode_image(ctx, pixels.data(), pixels.size(), SPNG_FMT_PNG, SPNG_ENCODE_FINALIZE);
    size_t length = 0;
    int error = 0;
    void* png = spng_get_png_buffer(ctx, &length, &error);
    std::ofstream(path, std::ios::binary).write(static_cast<const char*>(png), static_cast<std::streamsize>(length));
    std::free(png);
    spng_ctx_free(ctx);
}

// Executes one admitted mutation and returns its structuredContent.
Json execute(const std::string& tool, const Json& args) {
    Json content{{"result", {{"status", "committed"}}}, {"revision", state["revision"]}};
    if (tool == "project_create" || tool == "project_open") {
        state["project"] = {{"project_uuid", "mock-project-1"}, {"path", nullptr}, {"untitled", true}};
        state["layers"] = Json::array();
        state["resources"] = Json::array();
        state["mesh_maps"] = Json::object();
        state["nodes"] = Json::array();
        state["next_uid"] = 1;
        state["last_sync"] = nullptr;
        if (args.contains("mesh") && args["mesh"].is_string()) state["mesh_path"] = args["mesh"];
    } else if (tool == "project_close") {
        state["project"] = nullptr;
    } else if (tool == "project_save_as") {
        state["project"]["path"] = args.at("path");
    } else if (tool == "mesh_reload") {
        state["mesh_path"] = args.value("path", Json());
    } else if (tool == "set_mesh_maps") {
        // Live shapes (2026-11-02): each bound PNG becomes a project resource (resource_list: name, sha256, url with
        // ?version=<sha256>, usage, used) and the set's mesh_maps (set_list) reference it per usage.
        const Json maps = args.value("maps", Json::object());
        Json imported = Json::array();
        for (const auto& [usage, value] : maps.items()) {
            if (!value.is_object() || !value.contains("path")) continue;
            const std::string path = value["path"].get<std::string>();
            const std::string sha = file_sha256_or(path, "unreadable");
            const std::string stem = std::filesystem::path(path).stem().string();
            state["resources"].push_back({{"name", stem}, {"sha256", sha}, {"url", "resource://project/" + stem + "?version=" + sha},
                                          {"usage", "TEXTURE"}, {"group", nullptr}, {"origin", path}, {"mime", "image/png"}, {"used", true}});
            imported.push_back(sha);
            std::string slot = usage;
            if (options.readback_wrong_slot) slot = usage == "AO" ? "ID" : (usage == "ID" ? "AO" : usage + "_other");
            if (!options.readback_unbound)
                state["mesh_maps"][slot] = {{"resource", "resource://project/" + stem + "?version=" + sha}, {"sha256", sha}};
        }
        content["result"]["imported"] = imported;
        state["layers"].push_back({{"tool", tool}, {"kind", ""}});
    } else if (tool == "sync_stack") {
        // Live semantics: the stack JSON becomes a root group with its groups and fill layers; every mask or base_tex
        // image is imported from masks_dir as a resource and bound by a bitmap effect / source carrying its SHA-256;
        // uniform base colours are stored as working (linear) values; the other root layers are hidden unless a
        // keep_visible prefix names them. The reply returns the uids (`returned.sync`).
        const Json stack = args.value("stack_json", Json());
        const std::string masks_dir = args.value("masks_dir", "");
        const std::string prefix = args.value("resource_prefix", "");
        if (options.ignore_recipe_edits && state["last_sync"].is_object()) {
            content["result"] = state["last_sync"]["result"];  // the old nodes stay, the old reply is repeated
        } else if (stack.is_object()) {
            auto next_uid = [&]() { const long long uid = state["next_uid"].get<long long>(); state["next_uid"] = uid + 1; return uid; };
            auto image_sha = [&](const std::string& name) {
                const std::string path = masks_dir + "/" + name + ".png";
                const std::string sha = file_sha256_or(path, "unreadable");
                state["resources"].push_back({{"name", prefix + name}, {"sha256", sha}, {"url", "resource://project/" + prefix + name + "?version=" + sha},
                                              {"usage", "TEXTURE"}, {"group", args.value("resource_group", "")}, {"origin", path},
                                              {"mime", "image/png"}, {"used", true}});
                return sha;
            };
            Json created = Json::array(), groups = Json::array(), layers = Json::array(), imported_names = Json::array(), hidden = Json::array();
            auto add_mask = [&](Json& node, const std::string& mask) {
                const long long effect = next_uid();
                node["params"]["mask"] = {{"background", "Black"}, {"enabled", true}, {"effects", Json::array({effect})}};
                state["nodes"].push_back({{"uid", effect}, {"node", "effect"}, {"kind", "fill"}, {"name", mask}, {"parent", node["uid"]}, {"slot", "Mask"},
                                          {"visible", true}, {"params", {{"fill", {{"source", {{"type", "bitmap"}, {"color_space", "Data"},
                                                                                                 {"resource", {{"alias", nullptr}, {"sha256", image_sha(mask)}}}}}}}}}});
                imported_names.push_back(mask);
                created.push_back(effect);
            };
            // Hide the other root layers first (keep_visible prefixes stay visible).
            for (auto& node : state["nodes"]) {
                if (node.value("node", "") != "layer" || !node.value("parent", Json()).is_null()) continue;
                bool keep = false;
                for (const auto& p : args.value("keep_visible", Json::array())) keep = keep || node.value("name", "").rfind(p.get<std::string>(), 0) == 0;
                if (!keep && node.value("visible", true)) {
                    node["visible"] = false;
                    hidden.push_back({{"name", node["name"]}, {"uid", node["uid"]}});
                }
            }
            const long long root = next_uid();
            state["nodes"].push_back({{"uid", root}, {"node", "layer"}, {"kind", "group"}, {"name", stack.value("title", "")}, {"parent", nullptr},
                                      {"slot", "Substack"}, {"visible", true}, {"params", {{"mask", nullptr}, {"children", Json::array()}}}});
            created.push_back(root);
            std::map<std::string, long long> group_uid;
            for (const auto& group : stack.value("groups", Json::array())) {
                const long long uid = next_uid();
                Json node{{"uid", uid}, {"node", "layer"}, {"kind", "group"}, {"name", group.value("name", "")}, {"parent", root},
                          {"slot", "Substack"}, {"visible", true}, {"params", {{"mask", nullptr}, {"children", Json::array()}}}};
                if (group.value("mask", Json()).is_string()) add_mask(node, group["mask"].get<std::string>());
                state["nodes"].push_back(node);
                group_uid[group.value("key", "")] = uid;
                groups.push_back({{"key", group.value("key", "")}, {"name", group.value("name", "")}, {"uid", uid}});
                created.push_back(uid);
            }
            for (const auto& layer : stack.value("layers", Json::array())) {
                const long long uid = next_uid();
                Json sources = Json::object();
                Json active = Json::array();
                if (layer.contains("base_tex")) {
                    sources["BaseColor"] = {{"type", "bitmap"}, {"color_space", "sRGB"}, {"resource", {{"alias", nullptr}, {"sha256", image_sha(layer["base_tex"].get<std::string>())}}}};
                    imported_names.push_back(layer["base_tex"]);
                } else {
                    Json rgb = Json::array();
                    double peak = 0.0;
                    for (const auto& v : layer.value("base", Json::array({0, 0, 0}))) peak = std::max(peak, v.get<double>());
                    for (const auto& v : layer.value("base", Json::array({0, 0, 0}))) rgb.push_back(srgb_to_linear(peak > 1.0 ? v.get<double>() / 255.0 : v.get<double>()));
                    sources["BaseColor"] = {{"type", "uniform_color"}, {"color_space", "Working"}, {"rgb", rgb}};
                }
                active.push_back("BaseColor");
                const std::pair<const char*, const char*> scalars[] = {{"rough", "SpecularRoughness"}, {"metal", "BaseMetalness"}, {"spec", "SpecularWeight"}, {"height", "Height"}};
                for (const auto& [field, channel] : scalars)
                    if (layer.contains(field)) {
                        const double v = layer[field].get<double>();
                        sources[channel] = {{"type", "uniform_color"}, {"color_space", "Working"}, {"rgb", {v, v, v}}};
                        active.push_back(channel);
                    }
                Json node{{"uid", uid}, {"node", "layer"}, {"kind", "fill"}, {"name", layer.value("name", "")}, {"parent", group_uid[layer.value("group", "")]},
                          {"slot", "Substack"}, {"visible", true},
                          {"params", {{"mask", nullptr}, {"blending", {{"BaseColor", {{"mode", "Normal"}, {"opacity", layer.value("op", 1.0)}}}}},
                                      {"fill", {{"active_channels", active}, {"source_mode", "Split"}, {"sources", sources}}}}}};
                if (layer.value("mask", Json()).is_string()) add_mask(node, layer["mask"].get<std::string>());
                state["nodes"].push_back(node);
                layers.push_back({{"group", layer.value("group", "")}, {"name", layer.value("name", "")}, {"uid", uid}});
                created.push_back(uid);
            }
            content["result"]["created"] = created;
            content["result"]["hidden"] = hidden;
            content["result"]["returned"] = {{"sync", {{"root_uid", root}, {"groups", groups}, {"layers", layers}, {"imported", imported_names},
                                                       {"hidden", hidden}, {"deleted", Json::array()}, {"skipped", Json::array()}}}};
            state["last_sync"] = content;
        }
    } else if (tool == "layer_insert" || tool == "mask_set") {
        const long long uid = state["next_uid"].get<long long>();
        state["next_uid"] = uid + 1;
        state["nodes"].push_back({{"uid", uid}, {"node", "layer"}, {"kind", args.value("kind", "fill")}, {"name", args.value("name", "")},
                                  {"parent", nullptr}, {"slot", "Substack"}, {"visible", true}, {"params", {{"mask", nullptr}}}});
        state["layers"].push_back({{"tool", tool}, {"kind", args.value("kind", "")}, {"name", args.value("name", "")}});
        content["result"]["returned"] = {{"created", true}, {"node", uid}};
    } else if (tool == "export") {
        const std::filesystem::path dir = args.at("output_dir").get<std::string>();
        std::filesystem::create_directories(dir);
        const auto file = dir / "plane_BaseColor.png";
        write_png(file, options.bit_depth);
        std::ifstream in(file, std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        content["receipt_files"] = Json::array({{{"path", file.string()}, {"sha256", uzasset::assembly::sha256_hex(bytes)}}});
    }
    state["revision"] = state["revision"].get<long long>() + 1;
    state["mutations"] = state["mutations"].get<int>() + 1;
    content["committed_revision"] = state["revision"];
    content["receipt"] = {{"project_uuid", state["project"].is_object() ? state["project"]["project_uuid"] : Json()}, {"admission", "executed"},
                          {"committed_revision", state["revision"]}};
    if (options.receipt_uuid_mismatch && (tool == "project_create" || tool == "project_open")) content["receipt"]["project_uuid"] = "mock-project-other";
    return content;
}

bool is_mutation(const std::string& tool) {
    return tool == "project_create" || tool == "project_open" || tool == "mesh_reload" || tool == "project_save_as" || tool == "layer_insert" || tool == "sync_stack" ||
           tool == "mask_set" || tool == "set_mesh_maps" || tool == "export" || tool == "project_close";
}

// Read-only readbacks of the committed state (shapes after the live descriptions of resource_list, mesh_certificate
// and layer_list: entries carry name, sha256, url, usage, group, origin and bound; the certificate the mesh file's
// SHA-256; the layer list every node's uid, kind and name).
Json readback(const std::string& tool, const Json& args) {
    if (tool == "resource_list") {
        Json entries = Json::array();
        for (const auto& entry : state["resources"]) {
            if (entry.value("name", "") == options.readback_drop) continue;
            if (args.value("used_only", false) && !entry.value("used", false)) continue;
            entries.push_back(entry);
        }
        return ok({{"result", {{"resources", entries}, {"count", entries.size()}}}});
    }
    if (tool == "mesh_certificate") {
        // Live shape (2026-11-02): {certificate: {corners, faces, hashes, mesh: {materials, objects, triangles, units},
        // status, uv}, hashes, mesh: {sha256, source}, revision}; the file's SHA-256 is result.mesh.sha256.
        const Json path = state.value("mesh_path", Json());
        Json result{{"certificate", {{"status", "pass"}, {"mesh", {{"materials", Json::array({"uzp_plane"})}, {"objects", 1}, {"triangles", 2}}}}},
                    {"hashes", {{"positions", std::string(64, '1')}}}, {"revision", state["revision"]}};
        result["mesh"] = {{"source", path}};
        if (path.is_string() && options.readback_drop != "mesh") result["mesh"]["sha256"] = file_sha256_or(path.get<std::string>(), "missing");
        return ok({{"result", result}});
    }
    if (tool == "layer_list") {
        Json nodes = Json::array();
        for (const auto& node : state["nodes"]) {
            if (node.value("name", "") == options.readback_drop) continue;
            nodes.push_back(node);
        }
        return ok({{"result", {{"nodes", nodes}, {"stack", ""}, {"texture_set", "uzp_plane"}}}});
    }
    if (tool == "set_list") {
        Json set{{"name", "uzp_plane"}, {"original_name", "uzp_plane"}, {"resolution", {{"width", 256}, {"height", 256}}},
                 {"mesh_maps", state["mesh_maps"]}, {"stacks", Json::array({{{"name", ""}, {"layers", state["nodes"].size()}}})}, {"uv_tiles", {1001}}};
        return ok({{"result", {{"revision", state["revision"]}, {"texture_sets", Json::array({set})}}}});
    }
    if (tool == "job_cancel") {
        const std::string id = args.value("job_id", "");
        if (!state.contains("jobs") || !state["jobs"].contains(id)) return refuse("unknown_job", {{"job_id", id}});
        Json& job = state["jobs"][id];
        const bool done = job_polls[id] >= options.job_polls_needed;
        if (!done) {
            // Live shape: the terminal summary keeps committed null and the job block says where the work stopped.
            job["state"] = "cancelled";
            job["committed"] = nullptr;
            job["stopped"] = options.cancel_after_commit ? "after_commit" : "before_commit";
            job["error_code"] = "cancelled";
            if (!options.cancel_after_commit) {
                job["committed_revision"] = nullptr;
                state["revision"] = state["revision"].get<long long>() - 1;  // the admitted work never committed
                state["mutations"] = state["mutations"].get<int>() - 1;
            }
            job_polls[id] = options.job_polls_needed;  // the next status is terminal
            save_state();
        }
        return ok({{"result", {{"job_id", id}, {"cancel", done ? "finished" : "requested"}, {"status", done ? "finished" : "cancel_requested"}}}});
    }
    return Json();
}

// Returns the tools/call result, or exits the process for an injected disconnect after commit.
Json tool_call(const std::string& tool, Json args, const std::string& owner) {
    if (tool == "status" && options.stall_status_after_job && state.contains("jobs") && !state.value("status_stalled", false)) {
        state["status_stalled"] = true; // one delayed status reply, once a job exists
        save_state();
        std::this_thread::sleep_for(std::chrono::seconds(3));
    }
    if (tool == "status")
        return ok({{"result", {{"revision", state["revision"]}, {"project", state["project"]}, {"mutations", state["mutations"]},
                               {"profile", "mock-profile"}, {"lease_holder", state["lease"]}}}});
    if (tool == "capabilities") return ok({{"result", {{"gaps", Json::array({"capture"})}, {"profile", "mock-profile"}}}});
    if (tool == "lease_acquire") {
        if (!state["lease"].is_null() && state["lease"] != args.value("owner", ""))
            return refuse("lease_held", {{"holder", state["lease"]}, {"since", "2026-10-20T00:00:00Z"}, {"active_job", nullptr}});
        state["lease"] = args.value("owner", "");
        save_state();
        return ok({{"result", {{"status", "held"}}}});
    }
    if (tool == "lease_release") {
        state["lease"] = nullptr;
        save_state();
        return ok({{"result", {{"status", "released"}}}});
    }
    // Real-shaped (uzpainter_supervisor/admission.py job_status/job_result): job_status is the ledger summary only,
    // job_result is the finished job's reply as answered (result + receipt), or an error when it has none.
    if (tool == "job_status" || tool == "job_result") {
        const std::string id = args.value("job_id", "");
        const bool known = state.contains("jobs") && state["jobs"].contains(id);
        if (!known && options.job_never_finishes && tool == "job_status") // a synthetic job that never ends
            return ok({{"result", {{"job_id", id}, {"status", "running"}, {"committed", false}}}});
        if (!known) return refuse("unknown_job", {{"job_id", id}});
        const Json& job = state["jobs"][id];
        bool done = true;
        if (tool == "job_status") done = ++job_polls[id] >= options.job_polls_needed;
        else done = job_polls[id] >= options.job_polls_needed;
        const std::string terminal = options.job_interrupted ? "interrupted" : job["state"].get<std::string>();
        if (tool == "job_result") {
            if (!done) return refuse("job_running", {{"job_id", id}, {"status", "running"}});
            if (options.job_result_missing || terminal == "interrupted")
                return refuse(terminal == "succeeded" ? "succeeded" : terminal, {{"job_id", id}, {"status", terminal}, {"resolution", nullptr}});
            if (job["reply"].contains("error")) return {{"structuredContent", job["reply"]}, {"isError", true}};
            return ok(job["reply"]);
        }
        Json committed_block = Json();
        if (done && job["committed"].is_boolean())
            committed_block = options.commit_unknown ? Json{{"committed", nullptr}, {"source", "no_commit_event"}}
                                                     : Json{{"committed", job["committed"].get<bool>()}, {"source", "job_event"}};
        Json job_block = Json();
        if (done && job.contains("stopped")) job_block = {{"id", id}, {"status", terminal}, {"cancel_requested", true}, {"committed", nullptr}, {"stopped", job["stopped"]}};
        return ok({{"result", {{"job_id", id}, {"tool", job["tool"]}, {"long", true}, {"status", done ? terminal : "running"},
                               {"progress", done ? 1.0 : 0.5}, {"message", nullptr}, {"committed", committed_block},
                               {"cancel_requested", false}, {"project_uuid", job["project_uuid"]}, {"idempotency_key", job["key"]},
                               {"committed_revision", done ? job["committed_revision"] : Json()}, {"error_code", done ? job["error_code"] : Json()},
                               {"created", "2026-10-20T00:00:00Z"}, {"finished", done ? Json("2026-10-20T00:00:01Z") : Json()},
                               {"job", job_block}, {"resolution", nullptr}}}});
    }
    if (tool == "layer_insert" && args.value("kind", "") == "paint")
        return refuse("capability_gap", {{"tool", tool}, {"type", "NotYetSupported"}});
    if (const Json read = readback(tool, args); !read.is_null()) return read;
    if (!is_mutation(tool)) return refuse("unknown_tool", {{"tool", tool}});

    if (tool == options.unkeyed) {
        if (args.contains("idempotency_key") || args.contains("expected_revision"))
            return refuse("invalid_arguments", {{"errors", Json::array({{{"argument", "/"}, {"rule", "additionalProperties"}}})}});
        const Json content = execute(tool, args);
        save_state();
        return ok(content);
    }
    if (!args.contains("idempotency_key") || !args.contains("expected_revision")) return refuse("invalid_arguments", {{"tool", tool}});
    const std::string key = args["idempotency_key"];
    const long long expected = args["expected_revision"];
    args.erase("idempotency_key");
    args.erase("expected_revision");
    const std::string request_hash = uzasset::assembly::sha256_hex(Json{{"tool", tool}, {"arguments", args}}.dump());
    auto& operations = state["operations"];
    if (operations.contains(key)) { // known key precedes revision validation
        if (operations[key]["request_hash"] != request_hash)
            return refuse("idempotency_conflict", {{"key", key}, {"committed_revision", operations[key]["outcome"]["committed_revision"]}});
        return ok(operations[key]["outcome"]);
    }
    if (options.http && (state["lease"].is_null() || state["lease"] != owner))
        return refuse("lease_held", {{"holder", state["lease"]}, {"since", "2026-10-20T00:00:00Z"}, {"active_job", nullptr}});
    if (options.external_edit && !state["external_edit_done"].get<bool>()) {
        state["revision"] = state["revision"].get<long long>() + 1; // an edit made outside this client
        state["layers"].push_back({{"tool", "external"}});
        state["external_edit_done"] = true;
        save_state();
    }
    if (expected != state["revision"].get<long long>())
        return refuse("stale_revision", {{"expected", expected}, {"current", state["revision"]}});
    Json content;
    if (tool == "project_create" || tool == "project_open" || tool == "project_save_as" || tool == "export" || tool == "mesh_reload") {
        // Real-shaped long job: the reply is {job_id, running}; job_status later reports the terminal outcome.
        const std::string job = "create-job-" + key.substr(key.size() - 6);
        Json job_row{{"tool", tool}, {"key", key}};
        if (options.create_fails && tool == "project_create") {
            const Json error{{"code", "synthetic_failure"}, {"message", "synthetic failure"}, {"details", Json::object()}};
            job_row.update({{"state", "failed"}, {"committed", false}, {"committed_revision", nullptr}, {"error_code", "synthetic_failure"},
                            {"project_uuid", nullptr}, {"reply", {{"error", error}}}});
        } else {
            const Json committed = execute(tool, args); // the final reply job_result returns (export files only there)
            job_row.update({{"state", "succeeded"}, {"committed", true}, {"committed_revision", committed["committed_revision"]},
                            {"error_code", nullptr}, {"project_uuid", committed["receipt"]["project_uuid"]}, {"reply", committed}});
        }
        if (!state.contains("jobs")) state["jobs"] = Json::object();
        state["jobs"][job] = job_row;
        content = {{"result", {{"job_id", job}, {"status", "running"}}}};
    } else {
        content = execute(tool, args);
    }
    operations[key] = {{"request_hash", request_hash}, {"outcome", content}};
    save_state();
    if (tool == options.disconnect_tool && !state["disconnect_done"].get<bool>()) {
        state["disconnect_done"] = true;
        save_state();
        std::fflush(stdout);
        std::_Exit(3); // committed, reply lost
    }
    return ok(content);
}

Json handle(const Json& message, const std::string& owner) {
    const std::string method = message.value("method", "");
    const Json params = message.value("params", Json::object());
    Json result;
    if (method == "initialize") {
        result = {{"protocolVersion", options.protocol}, {"capabilities", {{"tools", Json::object()}, {"resources", Json::object()}}},
                  {"serverInfo", {{"name", "uzpainter-mock"}, {"version", "0.0-test"}}}};
    } else if (method == "tools/list") {
        result = {{"tools", tools_list()}};
    } else if (method == "tools/call") {
        result = tool_call(params.value("name", ""), params.value("arguments", Json::object()), owner);
    } else if (method == "resources/read" && params.value("uri", "") == "uzpainter://capabilities") {
        Json document{{"compat_profile", "mock-profile"}, {"tools", Json::array()}};
        for (const auto& tool : tools_list())
            document["tools"].push_back({{"tool", tool["name"]}, {"status", tool["_meta"].value("uzpainter/capability", Json::object()).value("status", "unlisted")}});
        result = {{"contents", Json::array({{{"uri", "uzpainter://capabilities"}, {"mimeType", "application/json"}, {"text", document.dump()}}})}};
    } else {
        return {{"jsonrpc", "2.0"}, {"id", message.value("id", Json())}, {"error", {{"code", -32601}, {"message", "method not found"}}}};
    }
    return {{"jsonrpc", "2.0"}, {"id", message.value("id", Json())}, {"result", result}};
}

int run_stdio() {
    std::string line;
    while (std::getline(std::cin, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const Json message = Json::parse(line, nullptr, false);
        if (message.is_discarded() || !message.contains("id")) continue; // notifications
        std::lock_guard lock(mutex);
        const std::string tool = message.value("method", "") == "tools/call" ? message["params"].value("name", "") : "";
        if (!tool.empty() && tool == options.chatter_on) {
            for (int i = 0; i < 150; ++i) {
                std::cout << R"({"jsonrpc":"2.0","method":"notifications/progress","params":{"progress":)" << i << "}}\n" << std::flush;
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        }
        if (!tool.empty() && tool == options.flood_on)
            for (int i = 0; i < options.flood_count; ++i) std::cout << R"({"jsonrpc":"2.0","method":"notifications/message","params":{}})" << "\n";
        if (!tool.empty() && tool == options.oversize_on) {
            std::cout << std::string(2u << 20, 'x') << std::flush;
            std::this_thread::sleep_for(std::chrono::seconds(30));
        }
        if (!tool.empty() && tool == options.stall_on) std::this_thread::sleep_for(std::chrono::seconds(3));
        Json reply = handle(message, "stdio");
        static bool bad_reply_sent = false; // once: the commit stands, only its reply is malformed
        if (!tool.empty() && tool == options.bad_reply_on && !bad_reply_sent) {
            reply["jsonrpc"] = "1.0";
            bad_reply_sent = true;
        }
        std::cout << reply.dump() << "\n" << std::flush;
        if (!tool.empty() && tool == options.stall_read_on) std::this_thread::sleep_for(std::chrono::seconds(30));
    }
    return 0;
}

int run_http() {
    httplib::Server server;
    std::map<std::string, std::string> owners; // session -> lease owner name used by its lease_acquire
    int sessions = 0;
    server.Post("/mcp", [&](const httplib::Request& request, httplib::Response& response) {
        std::lock_guard lock(mutex);
        if (request.get_header_value("Authorization") != "Bearer " + options.token) { response.status = 401; return; }
        const Json message = Json::parse(request.body, nullptr, false);
        if (message.is_discarded()) { response.status = 400; return; }
        std::string session = request.get_header_value("Mcp-Session-Id");
        if (message.value("method", "") == "initialize") {
            session = "session-" + std::to_string(++sessions);
            response.set_header("Mcp-Session-Id", session);
        } else if (!owners.count(session) && session.rfind("session-", 0) != 0) {
            response.status = 404;
            return;
        }
        if (!message.contains("id")) { response.status = 202; return; }
        if (message.value("method", "") == "tools/call" && message["params"].value("name", "") == "lease_acquire")
            owners[session] = message["params"]["arguments"].value("owner", "");
        const std::string owner = owners.count(session) ? owners[session] : std::string();
        const std::string tool = message.value("method", "") == "tools/call" ? message["params"].value("name", "") : "";
        if (!tool.empty() && tool == options.oversize_on) {
            response.set_content(std::string(2u << 20, 'x'), "text/event-stream");
            return;
        }
        Json reply = handle(message, owner);
        if (!tool.empty() && tool == options.bad_reply_on) reply["id"] = 999999;
        response.set_content("event: message\ndata: " + reply.dump() + "\n\n", "text/event-stream");
    });
    server.Delete("/mcp", [&](const httplib::Request&, httplib::Response& response) { response.status = 200; });
    const int port = server.bind_to_any_port("127.0.0.1");
    if (port <= 0) return 2;
    std::ofstream(options.port_file) << port;
    server.listen_after_bind();
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : std::string(); };
        if (arg == "--mcp") continue;
        else if (arg == "--http") options.http = true;
        else if (arg == "--port-file") options.port_file = next();
        else if (arg == "--token") options.token = next();
        else if (arg == "--state") options.state_path = next();
        else if (arg == "--protocol") options.protocol = next();
        else if (arg == "--external-edit") options.external_edit = true;
        else if (arg == "--lease-holder") options.lease_holder = next();
        else if (arg == "--disconnect-after-commit") options.disconnect_tool = next();
        else if (arg == "--job-never-finishes") options.job_never_finishes = true;
        else if (arg == "--create-fails") options.create_fails = true;
        else if (arg == "--job-result-missing") options.job_result_missing = true;
        else if (arg == "--job-interrupted") options.job_interrupted = true;
        else if (arg == "--unkeyed") options.unkeyed = next();
        else if (arg == "--commit-unknown") options.commit_unknown = true;
        else if (arg == "--stall-status-after-job") options.stall_status_after_job = true;
        else if (arg == "--receipt-uuid-mismatch") options.receipt_uuid_mismatch = true;
        else if (arg == "--job-polls") options.job_polls_needed = std::stoi(next());
        else if (arg == "--export-bit-depth") options.bit_depth = std::stoi(next());
        else if (arg == "--open-foreign") options.open_foreign = true;
        else if (arg == "--no-meta") options.no_meta = next();
        else if (arg == "--stall-on") options.stall_on = next();
        else if (arg == "--stall-read-on") options.stall_read_on = next();
        else if (arg == "--chatter-on") options.chatter_on = next();
        else if (arg == "--flood-on") { options.flood_on = next(); options.flood_count = std::stoi(next()); }
        else if (arg == "--oversize-on") options.oversize_on = next();
        else if (arg == "--bad-reply-on") options.bad_reply_on = next();
        else if (arg == "--readback-drop") options.readback_drop = next();
        else if (arg == "--readback-wrong-slot") options.readback_wrong_slot = true;
        else if (arg == "--readback-unbound") options.readback_unbound = true;
        else if (arg == "--ignore-recipe-edits") options.ignore_recipe_edits = true;
        else if (arg == "--cancel-after-commit") options.cancel_after_commit = true;
        else { std::cerr << "unknown option " << arg << "\n"; return 2; }
    }
    if (options.state_path.empty()) { std::cerr << "--state is required\n"; return 2; }
    load_state();
    return options.http ? run_http() : run_stdio();
}
