// Known-answer tests for the native reference package, construction contract and modeling readiness.
// Every case builds a synthetic creature folder in a temp directory; nothing under Creatures/ is read.
// `references_tests --write-fixture <dir>` writes the complete ready fixture and exits, so the Python gate
// (Pipeline/production/reference_gate.py) can validate the same JSON and images for parity.
#include "uzasset/references.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

using namespace uzasset::references;
namespace fs = std::filesystem;
using ojson = nlohmann::ordered_json;

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::cerr << "FAIL: " << what << '\n';
    }
}

// ---- Minimal valid image encoders (stored-deflate PNG; structural baseline JPEG) ----
std::uint32_t crc32(const std::string& data) {
    std::uint32_t c = 0xFFFFFFFFu;
    for (unsigned char byte : data) {
        c ^= byte;
        for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
    }
    return c ^ 0xFFFFFFFFu;
}

void put_be32(std::string& s, std::uint32_t v) {
    for (int shift = 24; shift >= 0; shift -= 8) s.push_back(static_cast<char>((v >> shift) & 0xFF));
}

std::string chunk(const std::string& type, const std::string& data) {
    std::string out;
    put_be32(out, static_cast<std::uint32_t>(data.size()));
    out += type + data;
    put_be32(out, crc32(type + data));
    return out;
}

std::string png(std::uint32_t w, std::uint32_t h, std::array<unsigned char, 3> rgb) {
    std::string raw;
    for (std::uint32_t y = 0; y < h; ++y) {
        raw.push_back(0);
        for (std::uint32_t x = 0; x < w; ++x)
            for (unsigned char c : rgb) raw.push_back(static_cast<char>(c));
    }
    std::string z{"\x78\x01", 2};
    for (std::size_t pos = 0; pos < raw.size(); pos += 65535) {
        const std::size_t len = std::min<std::size_t>(65535, raw.size() - pos);
        z.push_back(pos + len == raw.size() ? 1 : 0);
        z.push_back(static_cast<char>(len & 0xFF));
        z.push_back(static_cast<char>(len >> 8));
        z.push_back(static_cast<char>(~len & 0xFF));
        z.push_back(static_cast<char>((~len >> 8) & 0xFF));
        z += raw.substr(pos, len);
    }
    std::uint32_t a = 1, b = 0;
    for (unsigned char byte : raw) {
        a = (a + byte) % 65521;
        b = (b + a) % 65521;
    }
    put_be32(z, (b << 16) | a);
    std::string ihdr;
    put_be32(ihdr, w);
    put_be32(ihdr, h);
    ihdr += std::string{"\x08\x02\x00\x00\x00", 5};
    return std::string{"\x89PNG\r\n\x1a\n", 8} + chunk("IHDR", ihdr) + chunk("IDAT", z) + chunk("IEND", "");
}

std::string jpeg(std::uint16_t w, std::uint16_t h, bool with_eoi = true) {
    std::string s{"\xFF\xD8", 2};
    s += std::string{"\xFF\xE0\x00\x10JFIF\x00\x01\x01\x00\x00\x01\x00\x01\x00\x00", 18};
    s += std::string{"\xFF\xC0\x00\x0B\x08", 5};
    s.push_back(static_cast<char>(h >> 8));
    s.push_back(static_cast<char>(h & 0xFF));
    s.push_back(static_cast<char>(w >> 8));
    s.push_back(static_cast<char>(w & 0xFF));
    s += std::string{"\x01\x01\x11\x00", 4};
    s += std::string{"\xFF\xDA\x00\x08\x01\x01\x00\x00\x3F\x00", 10};
    s += std::string{"\x12\x34\xFF\x00\x56", 5};
    if (with_eoi) s += std::string{"\xFF\xD9", 2};
    return s;
}

void write(const fs::path& path, const std::string& bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << bytes;
}

// ---- Fixture: the Python test_run fixture shape, extended with slot/attachment/hair/sets/delivery ----
struct Fixture {
    fs::path root;
    bool keep{false};
    bool auto_provenance{true}; // save() gives every named image without an entry a generated provenance
    ojson package;
    ojson contract;

    explicit Fixture(const fs::path& dir) : root(dir) {
        fs::remove_all(root);
        const std::pair<const char*, std::array<unsigned char, 3>> images[] = {
            {"front.png", {10, 20, 30}},          {"anatomy-front.png", {40, 50, 60}},
            {"anatomy-back.png", {70, 80, 90}},   {"anatomy-side.png", {100, 110, 120}},
            {"details-face.png", {130, 140, 150}}, {"details-hand-front.png", {160, 170, 180}},
            {"details-hand-back.png", {190, 200, 210}}, {"robe.png", {3, 101, 205}},
            {"robe-back.png", {4, 102, 206}}};
        for (const auto& [name, rgb] : images) write(root / "Concept" / name, png(16, 12, rgb));
        write(root / "Concept/process.md", "# Reference process record (test)\n");
        package = ojson::parse(R"({
            "schema": "reference-package-v1",
            "canonical": "Concept/front.png",
            "equipped": {"front": "Concept/front.png"},
            "anatomy": {"front": "Concept/anatomy-front.png", "back": "Concept/anatomy-back.png",
                        "side": "Concept/anatomy-side.png"},
            "details": {"face": "Concept/details-face.png", "hand_front": "Concept/details-hand-front.png",
                        "hand_back": "Concept/details-hand-back.png"},
            "pieces": {"Robe": {"image": "Concept/robe.png", "views": {"back": "Concept/robe-back.png"},
                                "placement": "body slot: collar to shins", "side": "both", "slot": "body_garment",
                                "attachment": {"socket": "spine_03"}}},
            "contract": "Concept/contract.json"})");
        contract = ojson::parse(R"({
            "schema": "asset-contract-v1", "height_m": 1.8, "construction": "Test construction contract",
            "hair": "not applicable: bald skull",
            "texture_sets": {"00-Body": ["Body"], "Robe": ["Robe_A"]},
            "delivery": {"mesh": "one combined skinned mesh", "materials": ["skin", "cloth"]}})");
        save();
    }
    ~Fixture() {
        std::error_code ec;
        if (!keep) fs::remove_all(root, ec);
    }
    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;

    void save() {
        if (auto_provenance) {
            std::vector<std::string> paths;
            for (const char* group : {"equipped", "anatomy", "details"})
                if (package.contains(group) && package[group].is_object())
                    for (const auto& [name, path] : package[group].items())
                        if (path.is_string()) paths.push_back(path.get<std::string>());
            if (package.contains("canonical") && package["canonical"].is_string()) paths.push_back(package["canonical"]);
            if (package.contains("pieces") && package["pieces"].is_object())
                for (const auto& [id, piece] : package["pieces"].items()) {
                    if (!piece.is_object()) continue;
                    if (piece.contains("image") && piece["image"].is_string()) paths.push_back(piece["image"]);
                    if (piece.contains("views") && piece["views"].is_object())
                        for (const auto& [name, path] : piece["views"].items())
                            if (path.is_string()) paths.push_back(path.get<std::string>());
                }
            // Rebuilt from the images named now, so an image a test replaced leaves no stale entry.
            ojson provenance = ojson::object();
            for (const auto& path : paths)
                provenance[path] = package.contains("provenance") && package["provenance"].contains(path)
                                       ? package["provenance"][path]
                                       : ojson{{"origin", "generated"}, {"tool", "image_gen"},
                                               {"record", "Concept/process.md"}};
            package["provenance"] = std::move(provenance);
        }
        write(root / "Concept/reference-package.json", package.dump(2));
        write(root / "Concept/contract.json", contract.dump(2));
    }
    ReadinessReport run(const ReadinessOptions& options = {}) {
        save();
        return check_manifest(root, "Concept/reference-package.json", options);
    }
    // The Python gate's visible_regions variant (test_reference_gate.visible_package).
    void make_visible() {
        package["details"]["face"] = package["anatomy"]["front"];
        package["details"]["face_profile"] = package["anatomy"]["side"];
        ojson covered;
        for (const char* region : {"torso", "arms", "pelvis", "legs", "feet"}) covered[region] = {"Robe"};
        contract["anatomy_scope"] = {{"mode", "visible_regions"}, {"visible_regions", {"head_neck", "hands"}},
                                     {"covered_regions", covered}};
    }
};

std::vector<DeclaredPiece> runner_pieces() {
    return {{"00-Body", "body"}, {"Eyes", "separate_part"}, {"Robe", "garment"}};
}

bool has(const ReadinessReport& r, IssueKind kind, const std::string& item) {
    for (const auto& issue : r.issues)
        if (issue.kind == kind && issue.item == item) return true;
    return false;
}

std::string dump(const ReadinessReport& r) {
    std::string s;
    for (const auto& i : r.issues)
        s += "\n    [" + std::string(to_string(i.kind)) + "] " + i.item + ": " + i.message;
    return s;
}

fs::path temp_root(const std::string& name) {
    return fs::temp_directory_path() /
           ("uzasset_references_tests_" + name + "_" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
}

// ---- Tests ----
void test_complete_package_ready() {
    Fixture f(temp_root("ready"));
    ReadinessOptions options;
    options.declared_pieces = runner_pieces();
    options.expected_canonical = "Concept\\front.png";
    const auto r = f.run(options);
    check(r.ready, "complete package is ready" + dump(r));
    const std::vector<std::string> labels{"canonical", "equipped:front", "anatomy:front", "anatomy:back",
                                          "anatomy:side", "details:face", "details:hand_front",
                                          "details:hand_back", "piece:Robe", "piece:Robe:back"};
    check(r.labels == labels, "labels follow the Python gate order");
    check(r.hashes.size() == 12, "hashes cover the 9 distinct images, the process record, contract and manifest");
    check(r.hashes.count("Concept/process.md") == 1, "the provenance record is hashed");
    check(r.hashes.count("Concept/reference-package.json") && r.hashes.count("Concept/contract.json"),
          "manifest and contract are hashed");
    check(r.images.at("anatomy:back").format == "png" && r.images.at("anatomy:back").width == 16 &&
              r.images.at("anatomy:back").height == 12,
          "PNG header dimensions read");
    // The same JSON through the typed loaders.
    const auto contract = load_contract(f.contract.dump());
    check(contract.issues.empty() && contract.value.height_m == 1.8 &&
              contract.value.hair->technique == HairTechnique::not_applicable &&
              contract.value.anatomy_scope.mode == "full_body",
          "contract loader");
    const auto package = load_package(f.package.dump());
    check(package.issues.empty() && package.value.pieces.size() == 1 &&
              package.value.pieces[0].attachment->socket == "spine_03",
          "package loader keeps equipment attachment");
}

void test_each_missing_view_named() {
    Fixture f(temp_root("views"));
    f.package["anatomy"].erase("back");
    f.package["details"].erase("hand_back");
    f.package["equipped"] = ojson::object();
    f.package.erase("canonical");
    f.package["anatomy"]["three_quarter"] = "Concept/robe.png";
    const auto r = f.run();
    check(!r.ready, "incomplete package is not ready");
    check(has(r, IssueKind::missing_view, "anatomy:back"), "anatomy:back named" + dump(r));
    check(has(r, IssueKind::missing_view, "details:hand_back"), "details:hand_back named");
    check(has(r, IssueKind::missing_view, "equipped"), "empty equipped named");
    check(has(r, IssueKind::missing_view, "canonical"), "missing canonical named");
    check(has(r, IssueKind::invalid_field, "anatomy:three_quarter"), "anatomy accepts exactly front/back/side");

    // Quadruped archetype: the recipe's reference_details replace the humanoid set.
    Fixture q(temp_root("quadruped"));
    ReadinessOptions options;
    options.required_details = required_details_from_recipe(R"({"reference_details": ["skull", "legs"]})");
    auto r2 = q.run(options);
    check(has(r2, IssueKind::missing_view, "details:skull") && has(r2, IssueKind::missing_view, "details:legs"),
          "quadruped details named");
    check(!has(r2, IssueKind::missing_view, "details:face"), "humanoid face not required for a quadruped");
    check(required_details_from_recipe("{}") == humanoid_details(), "no reference_details -> humanoid set");
    bool threw = false;
    try {
        required_details_from_recipe(R"({"reference_details": "skull"})");
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    check(threw, "reference_details of the wrong type throws");
}

void test_changed_image_detected_by_hash() {
    Fixture f(temp_root("hash"));
    const auto registered = f.run();
    check(registered.ready, "baseline ready" + dump(registered));
    ReadinessOptions options;
    for (const auto& [path, sha] : registered.hashes) {
        std::string windows = path;
        std::replace(windows.begin(), windows.end(), '/', '\\'); // as the Python runner records on Windows
        options.recorded_hashes[windows] = sha;
    }
    check(f.run(options).ready, "unchanged files match the recorded hashes");
    write(f.root / "Concept/anatomy-back.png", png(16, 12, {1, 2, 3}));
    auto r = f.run(options);
    check(!r.ready && has(r, IssueKind::hash_mismatch, "Concept/anatomy-back.png"), "changed image detected" + dump(r));
    check(r.issues.size() == 1, "only the changed image is reported");
    fs::remove(f.root / "Concept/details-face.png");
    r = f.run(options);
    check(has(r, IssueKind::missing_file, "details:face") && has(r, IssueKind::missing_file, "Concept/details-face.png"),
          "deleted image reported as missing for its label and its record");
    write(f.root / "Concept/details-face.png", png(16, 12, {130, 140, 150}));
    write(f.root / "Concept/face-profile.png", png(16, 12, {41, 42, 43}));
    f.package["details"]["face_profile"] = "Concept/face-profile.png";
    r = f.run(options);
    check(has(r, IssueKind::not_registered, "Concept/face-profile.png"), "a new view needs registration");
    check(has(r, IssueKind::hash_mismatch, "Concept/reference-package.json"), "the edited manifest is stale");
}

void test_traversal_rejected_before_reading() {
    Fixture f(temp_root("traversal"));
    const fs::path outside = f.root / "outside.png";
    write(outside, png(4, 4, {9, 9, 9}));
    std::string why;
    for (const std::string value : {"../outside.png", "Concept/../outside.png", "Concept/../../outside.png",
                                    "Concept\\..\\outside.png", "outside.png", "Other/x.png", "Concept",
                                    "/Concept/front.png", "C:/Concept/front.png", "Concept/front.png:stream", "",
                                    "   "})
        check(!resolve_inside(f.root, value, why), "rejected: '" + value + "'");
    const auto u8 = outside.generic_u8string();
    check(!resolve_inside(f.root, std::string(reinterpret_cast<const char*>(u8.data()), u8.size()), why),
          "absolute path to an existing file rejected");
    check(resolve_inside(f.root, "Concept/./front.png", why).has_value(), "a plain Concept path resolves");

    f.package["anatomy"]["back"] = "Concept/../outside.png";
    const auto r = f.run();
    check(has(r, IssueKind::unsafe_path, "anatomy:back"), "escape reported as unsafe_path" + dump(r));
    for (const auto& [path, sha] : r.hashes)
        check(path.find("outside") == std::string::npos, "the escaped file was never hashed");

    // A link inside Concept/ that resolves outside is rejected too (skipped when links cannot be created).
    std::error_code ec;
    fs::create_directories(f.root / "elsewhere");
    write(f.root / "elsewhere/x.png", png(4, 4, {8, 8, 8}));
    fs::create_directory_symlink(f.root / "elsewhere", f.root / "Concept/link", ec);
    if (ec) { // Unprivileged Windows: a directory junction needs no symlink privilege.
        const std::string command = "cmd /c mklink /J \"" + (f.root / "Concept/link").string() + "\" \"" +
                                    (f.root / "elsewhere").string() + "\" >nul";
        ec.clear();
        if (std::system(command.c_str()) != 0 || !fs::exists(f.root / "Concept/link/x.png"))
            ec = std::make_error_code(std::errc::operation_not_permitted);
    }
    if (!ec)
        check(!resolve_inside(f.root, "Concept/link/x.png", why), "link escaping Concept/ rejected");
    else
        std::cout << "  note: directory symlink not permitted here; link escape case skipped\n";
}

void test_equipment_metadata() {
    Fixture f(temp_root("equipment"));
    const ojson original = f.package;
    f.package["pieces"]["Robe"].erase("side");
    auto r = f.run();
    check(!r.ready && has(r, IssueKind::equipment_metadata, "piece:Robe"), "equipment without side flagged" + dump(r));
    check(r.issues.size() == 1, "only the side is reported");

    const std::pair<const char*, std::function<void(ojson&)>> variants[] = {
        {"blank side", [](ojson& p) { p["side"] = "  "; }},
        {"unknown side", [](ojson& p) { p["side"] = "sideways"; }},
        {"no slot", [](ojson& p) { p.erase("slot"); }},
        {"anatomy slot", [](ojson& p) { p["slot"] = "anatomy"; }},
        {"unknown slot", [](ojson& p) { p["slot"] = "belt_coupler"; }},
        {"no attachment", [](ojson& p) { p.erase("attachment"); }},
        {"string attachment", [](ojson& p) { p["attachment"] = "spine"; }},
        {"blank socket", [](ojson& p) { p["attachment"]["socket"] = ""; }},
        {"no placement", [](ojson& p) { p.erase("placement"); }},
        {"wrong pivot", [](ojson& p) { p["attachment"]["pivot"] = "hand_item_grip"; }},
    };
    for (const auto& [name, change] : variants) {
        f.package = original;
        change(f.package["pieces"]["Robe"]);
        r = f.run();
        check(!r.ready && (has(r, IssueKind::equipment_metadata, "piece:Robe") ||
                              has(r, IssueKind::equipment_metadata, "piece:Robe.attachment")),
              std::string("equipment variant flagged: ") + name + dump(r));
    }
    // A hand item with its grip pivot and centre side is valid.
    f.package = original;
    write(f.root / "Concept/staff.png", png(8, 30, {200, 180, 20}));
    f.package["pieces"]["Staff"] = {{"image", "Concept/staff.png"}, {"placement", "hand item: grip centre"},
                                    {"side", "centre"}, {"slot", "hand_item"},
                                    {"attachment", {{"socket", "hand_r"}, {"pivot", "hand_item_grip"}}}};
    r = f.run();
    check(r.ready, "hand item with grip pivot is ready" + dump(r));
    ReadinessOptions options;
    options.declared_pieces = runner_pieces();
    r = f.run(options);
    check(has(r, IssueKind::missing_piece, "piece:Staff"), "undeclared piece reported");
    options.declared_pieces->push_back({"Staff", "hard_part"});
    options.declared_pieces->push_back({"Boots", "garment"});
    r = f.run(options);
    check(has(r, IssueKind::missing_piece, "piece:Boots") && !has(r, IssueKind::missing_piece, "piece:Staff"),
          "declared garment without reference reported");
}

void test_hair_and_contract() {
    Fixture f(temp_root("hair"));
    const ojson original = f.contract;
    const std::pair<ojson, bool> cases[] = {
        {"hair cards (alpha strands) built at low/UV; groom deferred", true},
        {"groom for the cutscene", true},
        {"realistic mane generated by Meshy", false},
        {ojson{{"technique", "cards"}, {"generator", "Meshy"}}, false},
        {ojson{{"technique", "fixed_stylized"}, {"generator", "meshy"}}, true},
        {"fixed stylized helmet crest from Meshy", true},
        {ojson{{"technique", "strands"}}, false},
        {"long flowing hair", false},
    };
    for (const auto& [hair, ready] : cases) {
        f.contract = original;
        f.contract["hair"] = hair;
        const auto r = f.run();
        check(r.ready == ready, "hair " + hair.dump() + dump(r));
        if (hair.dump().find("generated by Meshy") != std::string::npos || hair.dump().find("\"Meshy\"") != std::string::npos)
            check(has(r, IssueKind::hair_forbidden, "contract.hair"), "Meshy hair is hair_forbidden");
    }
    const std::pair<const char*, std::function<void(ojson&)>> contract_cases[] = {
        {"no hair", [](ojson& c) { c.erase("hair"); }},
        {"no texture sets", [](ojson& c) { c.erase("texture_sets"); }},
        {"empty set list", [](ojson& c) { c["texture_sets"]["Robe"] = ojson::array(); }},
        {"no delivery", [](ojson& c) { c.erase("delivery"); }},
        {"no materials", [](ojson& c) { c["delivery"]["materials"] = ojson::array(); }},
        {"zero height", [](ojson& c) { c["height_m"] = 0; }},
        {"bool height", [](ojson& c) { c["height_m"] = true; }},
        {"blank construction", [](ojson& c) { c["construction"] = " "; }},
        {"bad mode", [](ojson& c) { c["anatomy_scope"] = {{"mode", "partial"}}; }},
    };
    for (const auto& [name, change] : contract_cases) {
        f.contract = original;
        change(f.contract);
        const auto r = f.run();
        check(!r.ready, std::string("contract case rejected: ") + name);
    }
}

void test_image_checks() {
    Fixture f(temp_root("images"));
    write(f.root / "Concept/anatomy-back.jpg", jpeg(640, 480));
    f.package["anatomy"]["back"] = "Concept/anatomy-back.jpg";
    auto r = f.run();
    check(r.ready && r.images.at("anatomy:back").format == "jpeg" && r.images.at("anatomy:back").width == 640 &&
              r.images.at("anatomy:back").height == 480,
          "JPEG frame dimensions read" + dump(r));
    std::string why;
    const std::string good = png(5, 7, {1, 1, 1});
    std::string bad_crc = good;
    bad_crc[40] ^= 0x01; // inside the IDAT data
    const std::pair<std::string, std::string> bad[] = {
        {"text", "not image data"},
        {"truncated png", good.substr(0, good.size() - 12)},
        {"bad crc", bad_crc},
        {"jpeg without eoi", jpeg(10, 10, false)},
        {"zero-height jpeg", jpeg(10, 0)},
        {"empty", ""},
    };
    for (const auto& [name, bytes] : bad) check(!inspect_image(bytes, why), "image rejected: " + name);
    const auto info = inspect_image(good, why);
    check(info && info->width == 5 && info->height == 7, "PNG dimensions 5x7");
    write(f.root / "Concept/bad.png", "not image data");
    f.package["anatomy"]["back"] = "Concept/bad.png";
    r = f.run();
    check(has(r, IssueKind::image_invalid, "anatomy:back"), "undecodable image flagged" + dump(r));
}

// Side errors, slot pivots and attachment parents (phase19 1.1/1.5).
void test_sides_pivots_attachments() {
    Fixture f(temp_root("sides"));
    for (const char* name : {"boot-l.png", "boot-r.png", "helm.png", "staff.png"})
        write(f.root / "Concept" / name, png(9, 9, {static_cast<unsigned char>(name[0]), static_cast<unsigned char>(name[5]), 7}));
    const ojson original = f.package;
    const auto piece = [](const char* image, const char* side, const char* slot, ojson attachment) {
        return ojson{{"image", image}, {"placement", "equipped"}, {"side", side}, {"slot", slot},
                     {"attachment", std::move(attachment)}};
    };
    // A lone left boot (mirrored fallback without its counterpart) is a side error.
    f.package["pieces"]["Boot_L"] = piece("Concept/boot-l.png", "left", "footwear", {{"socket", "foot_l"}});
    auto r = f.run();
    check(has(r, IssueKind::side_error, "piece:Boot_L") && r.issues.size() == 1, "lone left footwear" + dump(r));
    // Its right counterpart on a left socket: the counterpart rule passes, the socket side fails.
    f.package["pieces"]["Boot_R"] = piece("Concept/boot-r.png", "right", "footwear", {{"socket", "foot_l"}});
    r = f.run();
    check(has(r, IssueKind::side_error, "piece:Boot_R") && !has(r, IssueKind::side_error, "piece:Boot_L") &&
              r.issues.size() == 1,
          "right footwear on a left socket" + dump(r));
    f.package["pieces"]["Boot_R"]["attachment"]["socket"] = "Foot.R"; // Blender suffix, case-insensitive
    r = f.run();
    check(r.ready, "left/right footwear counterparts on their sockets" + dump(r));
    f.package["pieces"]["Boot_L"]["side"] = "centre";
    r = f.run();
    check(has(r, IssueKind::side_error, "piece:Boot_L") && has(r, IssueKind::side_error, "piece:Boot_R"),
          "centre footwear and its orphaned counterpart" + dump(r));

    // Helm: midline side and its required headband pivot.
    f.package = original;
    f.package["pieces"]["Hood"] = piece("Concept/helm.png", "left", "helm", {{"socket", "head"}});
    r = f.run();
    check(has(r, IssueKind::side_error, "piece:Hood"), "helm off the midline" + dump(r));
    check(has(r, IssueKind::equipment_metadata, "piece:Hood"), "helm without its headband pivot" + dump(r));
    f.package["pieces"]["Hood"]["side"] = "center";
    f.package["pieces"]["Hood"]["attachment"]["pivot"] = "head_item_headband";
    r = f.run();
    check(r.ready, "centred helm with headband pivot" + dump(r));

    // Hand item: the grip pivot is required; a left-held item on a right socket is a side error.
    f.package["pieces"]["Staff"] = piece("Concept/staff.png", "left", "hand_item", {{"socket", "hand_r"}});
    r = f.run();
    check(has(r, IssueKind::equipment_metadata, "piece:Staff") && has(r, IssueKind::side_error, "piece:Staff"),
          "hand item without pivot on the other side's socket" + dump(r));
    f.package["pieces"]["Staff"]["side"] = "right";
    f.package["pieces"]["Staff"]["attachment"]["pivot"] = "hand_item_grip";
    r = f.run();
    check(r.ready, "right-held staff with its grip pivot" + dump(r));

    // Attachment parents name another known piece (package or declared runner piece).
    f.package["pieces"]["Hood"]["attachment"]["parent_part"] = "Cape";
    r = f.run();
    check(has(r, IssueKind::equipment_metadata, "piece:Hood"), "unknown parent part" + dump(r));
    f.package["pieces"]["Hood"]["attachment"]["parent_part"] = "Hood";
    r = f.run();
    check(has(r, IssueKind::equipment_metadata, "piece:Hood"), "a piece cannot be its own parent" + dump(r));
    f.package["pieces"]["Hood"]["attachment"]["parent_part"] = "Robe";
    r = f.run();
    check(r.ready, "parent part is another package piece" + dump(r));
    f.package["pieces"]["Hood"]["attachment"]["parent_part"] = "00-Body";
    check(!f.run().ready, "a runner body is not known without declared pieces");
    ReadinessOptions options;
    options.declared_pieces = runner_pieces();
    options.declared_pieces->push_back({"Hood", "garment"});
    options.declared_pieces->push_back({"Staff", "hard_part"});
    r = f.run(options);
    check(r.ready, "parent part is a declared runner piece" + dump(r));
}

// Metre scale: plausible height_m and unit conversions (phase19 1.1/1.5).
void test_metre_scale() {
    const auto near = [](std::optional<double> v, double want) { return v && std::abs(*v - want) < 1e-12; };
    check(near(to_metres(180, "cm"), 1.8) && near(to_metres(1800, "mm"), 1.8) && near(to_metres(1.8, "m"), 1.8),
          "cm, mm and m convert to metres");
    check(!to_metres(70, "in") && !to_metres(1, "M") && !to_metres(1, ""), "other units are refused");
    Fixture f(temp_root("scale"));
    f.contract["height_m"] = 180; // centimetres written as metres
    auto r = f.run();
    check(has(r, IssueKind::scale_invalid, "contract.height_m") && r.issues.size() == 1, "180 m flagged" + dump(r));
    f.contract["height_m"] = 0.018;
    check(has(f.run(), IssueKind::scale_invalid, "contract.height_m"), "1.8 cm flagged");
    f.contract["height_m"] = 1.8;
    const std::pair<ojson, bool> heights[] = {
        {{{"value", 180}, {"unit", "cm"}}, true},  {{{"value", 1800}, {"unit", "mm"}}, true},
        {{{"value", 1.8}, {"unit", "m"}}, true},   {{{"value", 170}, {"unit", "cm"}}, false},
        {{{"value", 180}, {"unit", "in"}}, false}, {{{"value", -180}, {"unit", "cm"}}, false},
        {{{"value", "180"}, {"unit", "cm"}}, false}, {ojson("180 cm"), false}};
    for (const auto& [height, ok] : heights) {
        f.contract["height"] = height;
        r = f.run();
        check(r.ready == ok && (ok || has(r, IssueKind::scale_invalid, "contract.height")),
              "height " + height.dump() + dump(r));
    }
    f.contract["height"] = {{"value", 180}, {"unit", "cm"}};
    const auto loaded = load_contract(f.contract.dump());
    check(loaded.issues.empty() && loaded.value.height_value == 180.0 && loaded.value.height_unit == "cm",
          "contract loader keeps the declared unit");
}

// Image provenance: every image named, records and inputs inside Concept/ and hashed (phase19 1.1/1.5).
void test_provenance() {
    Fixture f(temp_root("provenance"));
    auto r = f.run();
    check(r.ready, "baseline ready" + dump(r));
    const ojson original = f.package;
    f.auto_provenance = false;

    f.package["provenance"].erase("Concept/anatomy-back.png");
    r = f.run();
    check(has(r, IssueKind::provenance_missing, "anatomy:back") && r.issues.size() == 1,
          "image without provenance named by its label" + dump(r));
    f.package["provenance"] = ojson::object();
    r = f.run();
    std::size_t missing = 0;
    for (const auto& i : r.issues) missing += i.kind == IssueKind::provenance_missing;
    check(missing == 9, "every distinct image is named (9)" + dump(r));

    const std::string key = "Concept/anatomy-front.png";
    const std::string item = "provenance:" + key;
    const std::pair<const char*, ojson> invalid[] = {
        {"unknown origin", {{"origin", "found"}}},
        {"generated without tool", {{"origin", "generated"}, {"record", "Concept/process.md"}}},
        {"generated without record", {{"origin", "generated"}, {"tool", "image_gen"}}},
        {"edited without inputs", {{"origin", "edited"}, {"tool", "gimp"}, {"record", "Concept/process.md"}}},
        {"edited from itself", {{"origin", "edited"}, {"tool", "gimp"}, {"record", "Concept/process.md"},
                                {"inputs", {key}}}},
        {"inputs not strings", {{"origin", "owner_supplied"}, {"inputs", {1}}}},
        {"not an object", ojson("generated")}};
    for (const auto& [name, entry] : invalid) {
        f.package = original;
        f.package["provenance"][key] = entry;
        r = f.run();
        bool found = false;
        for (const auto& i : r.issues) found |= i.kind == IssueKind::provenance_invalid && i.item.rfind(item, 0) == 0;
        check(!r.ready && found, std::string("provenance variant: ") + name + dump(r));
    }
    // Records and inputs must exist inside Concept/.
    f.package = original;
    f.package["provenance"][key] = {{"origin", "edited"}, {"tool", "gimp"}, {"record", "Concept/missing.md"},
                                    {"inputs", {"Concept/../outside.png"}}};
    r = f.run();
    check(has(r, IssueKind::missing_file, item + ":record") && has(r, IssueKind::unsafe_path, item + ":input1"),
          "missing record and escaping input" + dump(r));
    // An entry for an image the package does not name, and the same image twice.
    f.package = original;
    f.package["provenance"]["Concept/robe-front.png"] = {{"origin", "owner_supplied"}};
    f.package["provenance"]["Concept\\anatomy-front.png"] = {{"origin", "owner_supplied"}};
    r = f.run();
    check(has(r, IssueKind::provenance_invalid, "provenance:Concept/robe-front.png") &&
              has(r, IssueKind::provenance_invalid, item),
          "stray and duplicate provenance entries" + dump(r));
    // Valid edited provenance: its input is hashed; a changed record is stale against the registration.
    f.package = original;
    write(f.root / "Concept/front-attempt1.png", png(16, 12, {9, 9, 9}));
    f.package["provenance"][key] = {{"origin", "edited"}, {"tool", "image_gen edit"}, {"record", "Concept/process.md"},
                                    {"inputs", {"Concept/front.png", "Concept/front-attempt1.png"}}};
    f.package["provenance"]["Concept/robe.png"] = {{"origin", "owner_supplied"}};
    r = f.run();
    check(r.ready && r.hashes.count("Concept/front-attempt1.png") == 1, "edited provenance with hashed inputs" + dump(r));
    ReadinessOptions options;
    options.recorded_hashes = r.hashes;
    write(f.root / "Concept/process.md", "# edited after registration\n");
    r = f.run(options);
    check(has(r, IssueKind::hash_mismatch, "Concept/process.md") && r.issues.size() == 1,
          "a changed process record is stale" + dump(r));
}

// Ports of Pipeline/production/tests/test_reference_gate.py cases.
void test_python_parity() {
    // test_manifest_rejects_duplicate_pixels_invalid_images_missing_details_and_escape
    {
        Fixture f(temp_root("parity_manifest"));
        const ojson original = f.package;
        write(f.root / "outside.png", png(4, 4, {0, 0, 0}));
        write(f.root / "Concept/bad.png", "not image data");
        write(f.root / "Concept/bad-contract.json", R"({"height_m":NaN,"construction":"test"})");
        const std::pair<const char*, IssueKind> variants[] = {{"duplicate", IssueKind::duplicate_image},
                                                              {"invalid_image", IssueKind::image_invalid},
                                                              {"details", IssueKind::missing_view},
                                                              {"escape", IssueKind::unsafe_path},
                                                              {"contract", IssueKind::invalid_json}};
        for (const auto& [variant, kind] : variants) {
            f.package = original;
            const std::string v = variant;
            if (v == "duplicate") f.package["anatomy"]["back"] = f.package["anatomy"]["front"];
            if (v == "invalid_image") f.package["anatomy"]["back"] = "Concept/bad.png";
            if (v == "details") f.package["details"].erase("hand_back");
            if (v == "escape") {
                const auto u8 = (f.root / "outside.png").generic_u8string();
                f.package["anatomy"]["back"] = std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
            }
            if (v == "contract") f.package["contract"] = "Concept/bad-contract.json";
            const auto r = f.run();
            bool found = false;
            for (const auto& issue : r.issues) found = found || issue.kind == kind;
            check(!r.ready && found, std::string("parity manifest variant: ") + variant + dump(r));
        }
    }
    // test_visible_regions_allows_exact_head_face_aliases
    {
        Fixture f(temp_root("parity_alias"));
        f.make_visible();
        ReadinessOptions options;
        options.declared_pieces = runner_pieces();
        auto r = f.run(options);
        check(r.ready, "visible_regions allows exact head/face aliases" + dump(r));
        check(std::find(r.labels.begin(), r.labels.end(), "details:face_profile") != r.labels.end(),
              "face_profile label present");
        f.contract["anatomy_scope"] = {{"mode", "full_body"}};
        r = f.run(options);
        check(has(r, IssueKind::duplicate_image, "details:face"), "full_body refuses the alias" + dump(r));
    }
    // test_visible_regions_cannot_omit_coverage_or_reference_unknown_parts
    {
        Fixture f(temp_root("parity_coverage"));
        f.make_visible();
        const ojson original = f.contract;
        for (const std::string variant :
             {"missing_region", "empty", "unknown", "hard_part", "missing_hands", "duplicate_garment"}) {
            f.contract = original;
            auto& scope = f.contract["anatomy_scope"];
            ReadinessOptions options;
            options.declared_pieces = runner_pieces();
            if (variant == "missing_region") scope["covered_regions"].erase("feet");
            if (variant == "empty") scope["covered_regions"]["feet"] = ojson::array();
            if (variant == "unknown") scope["covered_regions"]["feet"] = {"Unknown"};
            if (variant == "hard_part") (*options.declared_pieces)[2].kind = "hard_part";
            if (variant == "missing_hands") scope["visible_regions"] = {"head_neck"};
            if (variant == "duplicate_garment") scope["covered_regions"]["feet"] = {"Robe", "Robe"};
            const auto r = f.run(options);
            check(!r.ready, "coverage variant rejected: " + variant + dump(r));
        }
    }
    // test_visible_regions_does_not_allow_duplicate_hands_or_copied_head_alias
    {
        Fixture f(temp_root("parity_copies"));
        f.make_visible();
        const ojson original = f.package;
        f.package["details"]["hand_back"] = f.package["details"]["hand_front"];
        auto r = f.run();
        check(has(r, IssueKind::duplicate_image, "details:hand_back"), "duplicate hands refused" + dump(r));
        f.package = original;
        fs::copy_file(f.root / "Concept/anatomy-front.png", f.root / "Concept/copied-face.png");
        f.package["details"]["face"] = "Concept/copied-face.png";
        r = f.run();
        check(has(r, IssueKind::duplicate_image, "details:face"), "copied head alias refused" + dump(r));
    }
    // test_visible_hands_can_include_explicit_distal_forearm_coverage + rejections
    {
        Fixture f(temp_root("parity_forearm"));
        f.make_visible();
        auto& scope = f.contract["anatomy_scope"];
        scope["hand_extent"] = {{"includes", "exposed_distal_forearms"}, {"ends_at", "sleeve_cuffs"},
                                {"concealed_overlap", "Continue under both cuffs; verify supported poses."}};
        scope["arm_coverage_exception"] = {{"exposed_region", "distal_forearms"}, {"included_in", "hands"},
                                           {"cuff_garments", {"Robe"}}};
        auto r = f.run();
        check(r.ready, "distal forearm extension accepted" + dump(r));
        const auto loaded = load_contract(f.contract.dump());
        check(loaded.value.anatomy_scope.arm_coverage_exception &&
                  loaded.value.anatomy_scope.arm_coverage_exception->cuff_garments ==
                      std::vector<std::string>{"Robe"},
              "cuff garments loaded");
        const ojson original = f.contract;
        const std::function<void(ojson&)> changes[] = {
            [](ojson& s) { s.erase("hand_extent"); },
            [](ojson& s) { s["arm_coverage_exception"] = nullptr; },
            [](ojson& s) { s["hand_extent"]["ends_at"] = "elbows"; },
            [](ojson& s) { s["hand_extent"]["concealed_overlap"] = 1; },
            [](ojson& s) { s["arm_coverage_exception"]["cuff_garments"] = {"Unknown"}; },
            [](ojson& s) { s["arm_coverage_exception"]["cuff_garments"] = {"Robe", "Robe"}; },
            [](ojson& s) { s["arm_coverage_exception"]["cuff_garments"] = "Robe"; },
        };
        int index = 0;
        for (const auto& change : changes) {
            f.contract = original;
            change(f.contract["anatomy_scope"]);
            check(!f.run().ready, "forearm extension variant rejected #" + std::to_string(index++));
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "--write-fixture") {
        Fixture f(argv[2]);
        const auto r = f.run();
        f.keep = true; // leave the written fixture for the Python gate
        std::cout << (r.ready ? "fixture ready" : "fixture NOT ready") << dump(r) << '\n';
        return r.ready ? 0 : 1;
    }
    const std::pair<const char*, void (*)()> tests[] = {
        {"complete_package_ready", test_complete_package_ready},
        {"each_missing_view_named", test_each_missing_view_named},
        {"changed_image_detected_by_hash", test_changed_image_detected_by_hash},
        {"traversal_rejected_before_reading", test_traversal_rejected_before_reading},
        {"equipment_metadata", test_equipment_metadata},
        {"hair_and_contract", test_hair_and_contract},
        {"image_checks", test_image_checks},
        {"sides_pivots_attachments", test_sides_pivots_attachments},
        {"metre_scale", test_metre_scale},
        {"provenance", test_provenance},
        {"python_parity", test_python_parity}};
    for (const auto& [name, test] : tests) {
        const int before = failures;
        test();
        std::cout << (failures == before ? "PASS " : "FAIL ") << name << '\n';
    }
    std::cout << (failures == 0 ? "all references tests passed" : "references tests FAILED") << '\n';
    return failures == 0 ? 0 : 1;
}
