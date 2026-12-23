#include "uzasset/references.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iterator>
#include <set>
#include <sstream>
#include <tuple>
#include <stdexcept>
#include <system_error>

namespace uzasset::references {
namespace {

using ojson = nlohmann::ordered_json;
namespace fs = std::filesystem;

constexpr std::uintmax_t kMaxFileBytes = 512ull * 1024 * 1024;

void add(std::vector<Issue>& issues, IssueKind kind, std::string item, std::string message) {
    issues.push_back({kind, std::move(item), std::move(message)});
}

bool blank(std::string_view s) {
    return std::all_of(s.begin(), s.end(), [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; });
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
    return s;
}

ojson parse(std::string_view text) {
    return ojson::parse(text.begin(), text.end(), nullptr, false);
}

std::optional<std::string> opt_string(const ojson& obj, const char* key, const std::string& item,
                                      std::vector<Issue>& issues, IssueKind kind = IssueKind::invalid_field) {
    const auto it = obj.find(key);
    if (it == obj.end()) return std::nullopt;
    if (!it->is_string()) {
        add(issues, kind, item, item + " must be a string");
        return std::nullopt;
    }
    return it->get<std::string>();
}

NamedViews views_of(const ojson& obj, const char* key, const std::string& item, std::vector<Issue>& issues) {
    NamedViews views;
    const auto it = obj.find(key);
    if (it == obj.end()) return views;
    if (!it->is_object()) {
        add(issues, IssueKind::invalid_field, item, item + " must be an object of view name -> path");
        return views;
    }
    for (const auto& [name, value] : it->items()) {
        if (blank(name)) {
            add(issues, IssueKind::invalid_field, item, item + ": view names must be nonempty");
            continue;
        }
        if (!value.is_string()) {
            add(issues, IssueKind::invalid_field, item + ":" + name, item + ":" + name + " path must be a string");
            continue;
        }
        views.emplace_back(name, value.get<std::string>());
    }
    return views;
}

// A JSON list of strings; nullopt (with an issue) for any other shape.
std::optional<std::vector<std::string>> string_list(const ojson& v, const std::string& item,
                                                    std::vector<Issue>& issues, IssueKind kind) {
    if (!v.is_array()) {
        add(issues, kind, item, item + " must be a list of strings");
        return std::nullopt;
    }
    std::vector<std::string> out;
    for (const auto& e : v) {
        if (!e.is_string()) {
            add(issues, kind, item, item + " must contain only strings");
            return std::nullopt;
        }
        out.push_back(e.get<std::string>());
    }
    return out;
}

bool distinct(const std::vector<std::string>& v) {
    return std::set<std::string>(v.begin(), v.end()).size() == v.size();
}

std::set<std::string> keys_of(const ojson& obj) {
    std::set<std::string> keys;
    for (const auto& [k, value] : obj.items()) keys.insert(k);
    return keys;
}

std::string normalized_key(std::string_view value) {
    std::string s(value);
    std::replace(s.begin(), s.end(), '\\', '/');
    const fs::path p(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
    const auto u8 = p.lexically_normal().generic_u8string();
    return {reinterpret_cast<const char*>(u8.data()), u8.size()};
}

std::uint32_t be32(const unsigned char* p) {
    return (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) | (std::uint32_t(p[2]) << 8) | p[3];
}
std::uint32_t be16(const unsigned char* p) { return (std::uint32_t(p[0]) << 8) | p[1]; }

std::uint32_t crc32(const unsigned char* data, std::size_t size) {
    static const auto table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t n = 0; n < 256; ++n) {
            std::uint32_t c = n;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[n] = c;
        }
        return t;
    }();
    std::uint32_t c = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < size; ++i) c = table[(c ^ data[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

std::optional<ImageInfo> inspect_png(const unsigned char* b, std::size_t n, std::string& why) {
    std::size_t pos = 8;
    bool first = true, idat = false, plte = false, iend = false;
    ImageInfo info{"png", 0, 0};
    unsigned color_type = 0;
    while (pos < n) {
        if (n - pos < 12) { why = "PNG truncated inside a chunk header"; return std::nullopt; }
        const std::uint32_t len = be32(b + pos);
        if (len > 0x7FFFFFFFu || n - pos - 12 < len) { why = "PNG chunk length runs past the end of the file"; return std::nullopt; }
        const unsigned char* type = b + pos + 4;
        for (int k = 0; k < 4; ++k)
            if (!((type[k] >= 'A' && type[k] <= 'Z') || (type[k] >= 'a' && type[k] <= 'z'))) {
                why = "PNG chunk type is not four letters";
                return std::nullopt;
            }
        const std::string name(reinterpret_cast<const char*>(type), 4);
        if (crc32(type, std::size_t(len) + 4) != be32(type + 4 + len)) { why = "PNG " + name + " chunk CRC mismatch"; return std::nullopt; }
        const unsigned char* data = type + 4;
        if (first) {
            if (name != "IHDR" || len != 13) { why = "PNG does not start with a 13-byte IHDR"; return std::nullopt; }
            info.width = be32(data);
            info.height = be32(data + 4);
            const unsigned depth = data[8];
            color_type = data[9];
            if (info.width == 0 || info.height == 0 || info.width > 0x7FFFFFFFu || info.height > 0x7FFFFFFFu) {
                why = "PNG width/height must be positive";
                return std::nullopt;
            }
            const bool depth_ok = (color_type == 0 && (depth == 1 || depth == 2 || depth == 4 || depth == 8 || depth == 16)) ||
                                  (color_type == 3 && (depth == 1 || depth == 2 || depth == 4 || depth == 8)) ||
                                  ((color_type == 2 || color_type == 4 || color_type == 6) && (depth == 8 || depth == 16));
            if (!depth_ok || data[10] != 0 || data[11] != 0 || data[12] > 1) {
                why = "PNG IHDR has an invalid colour type, bit depth, compression, filter or interlace";
                return std::nullopt;
            }
            first = false;
        } else if (name == "IHDR") {
            why = "PNG has a second IHDR";
            return std::nullopt;
        } else if (name == "PLTE") {
            plte = true;
        } else if (name == "IDAT") {
            idat = true;
        } else if (name == "IEND") {
            iend = true;
            break;
        }
        pos += 12 + std::size_t(len);
    }
    if (first) { why = "PNG has no IHDR"; return std::nullopt; }
    if (!idat) { why = "PNG has no IDAT image data"; return std::nullopt; }
    if (color_type == 3 && !plte) { why = "palette PNG without PLTE"; return std::nullopt; }
    if (!iend) { why = "PNG truncated: no IEND"; return std::nullopt; }
    return info;
}

std::optional<ImageInfo> inspect_jpeg(const unsigned char* b, std::size_t n, std::string& why) {
    std::size_t i = 2;
    bool sof = false, sos = false;
    ImageInfo info{"jpeg", 0, 0};
    while (i < n) {
        if (b[i] != 0xFF) { why = "JPEG marker expected"; return std::nullopt; }
        while (i < n && b[i] == 0xFF) ++i;
        if (i >= n) break;
        const unsigned m = b[i++];
        if (m == 0xD9) {
            if (!sof || !sos) { why = "JPEG ends before a frame and scan"; return std::nullopt; }
            return info;
        }
        if ((m >= 0xD0 && m <= 0xD7) || m == 0x01) continue;
        if (m == 0x00 || m == 0xD8) { why = "JPEG has an unexpected marker"; return std::nullopt; }
        if (n - i < 2) break;
        const std::uint32_t len = be16(b + i);
        if (len < 2 || n - i < len) { why = "JPEG segment runs past the end of the file"; return std::nullopt; }
        const unsigned char* seg = b + i + 2;
        const std::size_t seg_len = len - 2;
        const bool is_sof = m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC;
        if (is_sof) {
            if (seg_len < 6 || seg[5] == 0 || seg_len < 6 + 3 * std::size_t(seg[5])) {
                why = "JPEG frame header is malformed";
                return std::nullopt;
            }
            info.height = be16(seg + 1);
            info.width = be16(seg + 3);
            if (info.width == 0 || info.height == 0) { why = "JPEG width/height must be positive"; return std::nullopt; }
            sof = true;
        }
        i += len;
        if (m == 0xDA) {
            if (!sof) { why = "JPEG scan before a frame header"; return std::nullopt; }
            sos = true;
            while (i + 1 < n && !(b[i] == 0xFF && b[i + 1] != 0x00 && !(b[i + 1] >= 0xD0 && b[i + 1] <= 0xD7))) ++i;
            if (i + 1 >= n) break;
        }
    }
    why = "JPEG truncated: no end-of-image marker";
    return std::nullopt;
}

std::optional<HairTechnique> parse_technique(std::string_view s) {
    if (s == "cards") return HairTechnique::cards;
    if (s == "groom") return HairTechnique::groom;
    if (s == "fixed_stylized") return HairTechnique::fixed_stylized;
    if (s == "not_applicable") return HairTechnique::not_applicable;
    return std::nullopt;
}

HairDeclaration hair_from_text(const std::string& text) {
    HairDeclaration h;
    h.text = text;
    const std::string t = lower(text);
    h.mentions_meshy = t.find("meshy") != std::string::npos;
    if (t.find("fixed stylized") != std::string::npos || t.find("fixed_stylized") != std::string::npos)
        h.technique = HairTechnique::fixed_stylized;
    else if (t.rfind("not applicable", 0) == 0 || t.rfind("none", 0) == 0)
        h.technique = HairTechnique::not_applicable;
    else if (t.find("card") != std::string::npos)
        h.technique = HairTechnique::cards;
    else if (t.find("groom") != std::string::npos)
        h.technique = HairTechnique::groom;
    return h;
}

AnatomyScope load_scope(const ojson& scope, std::vector<Issue>& issues) {
    const auto bad = [&](const std::string& item, const std::string& message) {
        add(issues, IssueKind::contract_invalid, item, message);
    };
    AnatomyScope out;
    if (!scope.is_object()) {
        bad("contract.anatomy_scope", "anatomy_scope must be an object");
        out.mode.clear();
        return out;
    }
    const auto mode = scope.find("mode");
    out.mode = mode != scope.end() && mode->is_string() ? mode->get<std::string>() : std::string{};
    if (out.mode == "full_body") return out;
    if (out.mode != "visible_regions") {
        bad("contract.anatomy_scope.mode", "anatomy_scope mode must be full_body or visible_regions");
        return out;
    }
    const auto visible = scope.find("visible_regions");
    if (visible == scope.end()) {
        bad("contract.anatomy_scope.visible_regions", "visible_regions requires exactly head_neck and hands");
    } else if (auto list = string_list(*visible, "contract.anatomy_scope.visible_regions", issues,
                                       IssueKind::contract_invalid)) {
        out.visible_regions = *list;
        if (list->size() != 2 || std::set<std::string>(list->begin(), list->end()) != std::set<std::string>{"head_neck", "hands"})
            bad("contract.anatomy_scope.visible_regions", "visible_regions requires exactly head_neck and hands");
    }
    const auto coverage = scope.find("covered_regions");
    const std::set<std::string> regions{"torso", "arms", "pelvis", "legs", "feet"};
    std::set<std::string> arms;
    if (coverage == scope.end() || !coverage->is_object() || keys_of(*coverage) != regions) {
        bad("contract.anatomy_scope.covered_regions", "covered_regions must declare torso, arms, pelvis, legs and feet");
    } else {
        for (const auto& [region, ids] : coverage->items()) {
            const std::string item = "contract.anatomy_scope.covered_regions." + region;
            auto list = string_list(ids, item, issues, IssueKind::contract_invalid);
            if (!list) continue;
            if (list->empty() || !distinct(*list)) {
                bad(item, region + ": coverage requires nonempty distinct declared garment IDs");
                continue;
            }
            if (region == "arms") arms.insert(list->begin(), list->end());
            out.covered_regions.emplace_back(region, *list);
        }
    }
    out.extension_declared = scope.contains("hand_extent") || scope.contains("arm_coverage_exception");
    if (!out.extension_declared) return out;
    const auto extent = scope.find("hand_extent");
    if (extent == scope.end() || !extent->is_object() ||
        keys_of(*extent) != std::set<std::string>{"includes", "ends_at", "concealed_overlap"} ||
        extent->at("includes") != "exposed_distal_forearms" || extent->at("ends_at") != "sleeve_cuffs" ||
        !extent->at("concealed_overlap").is_string() || blank(extent->at("concealed_overlap").get<std::string>())) {
        bad("contract.anatomy_scope.hand_extent",
            "hand_extent requires exposed_distal_forearms to sleeve_cuffs and concealed_overlap text");
    } else {
        out.hand_extent = HandExtent{"exposed_distal_forearms", "sleeve_cuffs",
                                     extent->at("concealed_overlap").get<std::string>()};
    }
    const auto exception = scope.find("arm_coverage_exception");
    if (exception == scope.end() || !exception->is_object() ||
        keys_of(*exception) != std::set<std::string>{"exposed_region", "included_in", "cuff_garments"} ||
        exception->at("exposed_region") != "distal_forearms" || exception->at("included_in") != "hands") {
        bad("contract.anatomy_scope.arm_coverage_exception",
            "arm_coverage_exception must match distal_forearms included in hands");
        return out;
    }
    const std::string item = "contract.anatomy_scope.arm_coverage_exception.cuff_garments";
    auto cuffs = string_list(exception->at("cuff_garments"), item, issues, IssueKind::contract_invalid);
    if (!cuffs) return out;
    if (cuffs->empty() || !distinct(*cuffs) ||
        !std::all_of(cuffs->begin(), cuffs->end(), [&](const std::string& c) { return arms.count(c) > 0; })) {
        bad(item, "cuff_garments requires distinct declared arm-covering garments");
        return out;
    }
    out.arm_coverage_exception = ArmCoverageException{"distal_forearms", "hands", *cuffs};
    return out;
}

struct FileRead {
    bool ok{false};
    std::string bytes;
};

FileRead read_file(const fs::path& path) {
    FileRead r;
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) return r;
    const auto size = fs::file_size(path, ec);
    if (ec || size > kMaxFileBytes) return r;
    std::ifstream in(path, std::ios::binary);
    if (!in) return r;
    r.bytes.resize(static_cast<std::size_t>(size));
    in.read(r.bytes.data(), static_cast<std::streamsize>(size));
    r.ok = static_cast<std::size_t>(in.gcount()) == r.bytes.size();
    return r;
}

bool is_wearable(assembly::Slot slot) {
    return slot == assembly::Slot::helm || slot == assembly::Slot::body_garment || slot == assembly::Slot::pants ||
           slot == assembly::Slot::chest || slot == assembly::Slot::footwear;
}

std::optional<assembly::Side> side_of(std::string s) {
    s = lower(s);
    if (s == "centre") s = "center";
    if (s == "both" || s == "bilateral") s = "pair";
    try {
        return assembly::parse_side(s);
    } catch (const std::invalid_argument&) {
        return std::nullopt;
    }
}

std::optional<assembly::Slot> slot_of(const std::string& s) {
    try {
        return assembly::parse_slot(s);
    } catch (const std::invalid_argument&) {
        return std::nullopt;
    }
}

// UE/Blender socket side suffixes: hand_l, foot_r, Hand.L, thigh_R. Anything else carries no side.
std::optional<assembly::Side> socket_side_of(const std::string& socket) {
    const std::string s = lower(socket);
    if (s.size() < 3) return std::nullopt;
    const char sep = s[s.size() - 2], last = s.back();
    if (sep != '_' && sep != '.') return std::nullopt;
    if (last == 'l') return assembly::Side::left;
    if (last == 'r') return assembly::Side::right;
    return std::nullopt;
}

std::string number_text(double v) {
    std::ostringstream out;
    out << v;
    return out.str();
}

struct FileEntry {
    std::string label;
    std::string path; // as written in the JSON
    bool image{true};
};

ReadinessReport run(const ReferencePackage& package, const ConstructionContract& contract, const fs::path& root,
                    const ReadinessOptions& options, std::vector<FileEntry> extra_files, std::vector<Issue> issues) {
    ReadinessReport report;
    const auto issue = [&](IssueKind kind, std::string item, std::string message) {
        add(issues, kind, std::move(item), std::move(message));
    };

    // ---- Package structure ----
    if (package.schema != "reference-package-v1")
        issue(IssueKind::invalid_field, "schema", "expected reference-package-v1");
    std::vector<FileEntry> files;
    if (!package.canonical) {
        issue(IssueKind::missing_view, "canonical", "the canonical concept is missing");
    } else {
        files.push_back({"canonical", *package.canonical});
        if (!options.expected_canonical.empty() &&
            normalized_key(*package.canonical) != normalized_key(options.expected_canonical))
            issue(IssueKind::invalid_field, "canonical", "package canonical differs from initialized canonical");
    }
    if (package.equipped.empty())
        issue(IssueKind::missing_view, "equipped", "equipped requires at least one named design view");
    for (const auto& [name, path] : package.equipped) files.push_back({"equipped:" + name, path});
    for (const char* view : {"front", "back", "side"}) {
        const bool present = std::any_of(package.anatomy.begin(), package.anatomy.end(),
                                         [&](const auto& v) { return v.first == view; });
        if (!present)
            issue(IssueKind::missing_view, std::string("anatomy:") + view,
                  std::string("anatomy ") + view + " design view is missing");
    }
    for (const auto& [name, path] : package.anatomy) {
        if (name == "front" || name == "back" || name == "side")
            files.push_back({"anatomy:" + name, path});
        else
            issue(IssueKind::invalid_field, "anatomy:" + name,
                  "anatomy requires exactly front, back and side; put other angles in equipped or details");
    }
    for (const auto& required : options.required_details) {
        const bool present = std::any_of(package.details.begin(), package.details.end(),
                                         [&](const auto& v) { return v.first == required; });
        if (!present)
            issue(IssueKind::missing_view, "details:" + required,
                  "detail view '" + required + "' required by the archetype is missing");
    }
    for (const auto& [name, path] : package.details) files.push_back({"details:" + name, path});

    // ---- Equipment ----
    std::set<std::string> package_ids;
    std::set<std::string> wearable;
    for (const auto& piece : package.pieces) package_ids.insert(piece.id);
    std::set<std::string> known_parents = package_ids;
    if (options.declared_pieces)
        for (const auto& p : *options.declared_pieces) known_parents.insert(p.id);
    std::vector<std::tuple<std::string, assembly::Side, assembly::Slot>> sided; // id, side, slot of valid pieces
    for (const auto& piece : package.pieces) {
        const std::string label = "piece:" + piece.id;
        if (!piece.image)
            issue(IssueKind::missing_view, label, "isolated equipment reference image is missing");
        else
            files.push_back({label, *piece.image});
        for (const auto& [name, path] : piece.views) files.push_back({label + ":" + name, path});
        if (!piece.placement || blank(*piece.placement))
            issue(IssueKind::equipment_metadata, label, "equipped placement text is required");
        std::optional<assembly::Side> side;
        if (!piece.side || blank(*piece.side))
            issue(IssueKind::equipment_metadata, label, "anatomical side is required");
        else if (!(side = side_of(*piece.side)))
            issue(IssueKind::equipment_metadata, label,
                  "side '" + *piece.side + "' is not left, right, center (centre) or pair (both, bilateral)");
        std::optional<assembly::Slot> slot;
        if (!piece.slot) {
            issue(IssueKind::equipment_metadata, label, "game slot is required");
        } else if (!(slot = slot_of(*piece.slot)) || *slot == assembly::Slot::anatomy) {
            issue(IssueKind::equipment_metadata, label,
                  "slot '" + *piece.slot + "' is not an equipment slot (helm, body_garment, pants, chest, footwear, "
                  "hand_item, tack)");
            slot.reset();
        } else if (is_wearable(*slot)) {
            wearable.insert(piece.id);
        }
        if (!piece.attachment || blank(piece.attachment->socket)) {
            issue(IssueKind::equipment_metadata, label, "attachment with a nonempty socket is required");
        } else {
            const auto& a = *piece.attachment;
            if (slot) {
                const auto required = assembly::required_pivot(*slot);
                if (!a.pivot.empty() && a.pivot != assembly::to_string(required))
                    issue(IssueKind::equipment_metadata, label,
                          "pivot '" + a.pivot + "' differs from the slot's required pivot '" +
                              std::string(assembly::to_string(required)) + "'");
                else if (a.pivot.empty() && required != assembly::PivotRule::none)
                    issue(IssueKind::equipment_metadata, label,
                          "slot " + std::string(assembly::to_string(*slot)) + " requires attachment.pivot '" +
                              std::string(assembly::to_string(required)) + "'");
            }
            if (!a.parent_part.empty() && (a.parent_part == piece.id || !known_parents.count(a.parent_part)))
                issue(IssueKind::equipment_metadata, label,
                      "attachment.parent_part '" + a.parent_part + "' is not another known piece");
            if (side) {
                const std::optional<assembly::Side> socket_side = socket_side_of(a.socket);
                if (socket_side && (*side == assembly::Side::left || *side == assembly::Side::right) &&
                    *socket_side != *side)
                    issue(IssueKind::side_error, label,
                          "side " + std::string(assembly::to_string(*side)) + " but socket '" + a.socket +
                              "' is on the " + std::string(assembly::to_string(*socket_side)));
            }
        }
        if (side && slot) sided.emplace_back(piece.id, *side, *slot);
    }
    // Slot side rules: a helm sits on the midline; footwear is generated as a pair, or (mirrored fallback) as a left
    // and a right piece that are each other's counterpart.
    std::size_t left_feet = 0, right_feet = 0;
    for (const auto& [id, side, slot] : sided) {
        if (slot != assembly::Slot::footwear) continue;
        left_feet += side == assembly::Side::left;
        right_feet += side == assembly::Side::right;
    }
    for (const auto& [id, side, slot] : sided) {
        const std::string label = "piece:" + id;
        if (slot == assembly::Slot::helm && side != assembly::Side::center)
            issue(IssueKind::side_error, label, "a helm sits on the head midline: side must be center");
        if (slot != assembly::Slot::footwear) continue;
        if (side == assembly::Side::center)
            issue(IssueKind::side_error, label, "footwear is a pair: side must be pair, or left/right with a counterpart");
        else if (side == assembly::Side::left && right_feet == 0)
            issue(IssueKind::side_error, label, "left footwear has no right counterpart");
        else if (side == assembly::Side::right && left_feet == 0)
            issue(IssueKind::side_error, label, "right footwear has no left counterpart");
    }
    std::set<std::string> garments = wearable;
    if (options.declared_pieces) {
        garments.clear();
        std::set<std::string> required;
        for (const auto& p : *options.declared_pieces) {
            if (p.kind == "garment") garments.insert(p.id);
            if (p.kind == "garment" || p.kind == "hard_part") required.insert(p.id);
        }
        for (const auto& id : required)
            if (!package_ids.count(id))
                issue(IssueKind::missing_piece, "piece:" + id, "declared garment/hard_part has no isolated reference");
        for (const auto& id : package_ids)
            if (!required.count(id))
                issue(IssueKind::missing_piece, "piece:" + id, "reference is not a declared garment/hard_part");
    }

    // ---- Contract ----
    if (!package.contract)
        issue(IssueKind::missing_file, "contract", "the package names no contract");
    else
        files.push_back({"contract", *package.contract, false});
    if (!contract.height_m || !std::isfinite(*contract.height_m) || *contract.height_m <= 0) {
        issue(IssueKind::contract_invalid, "contract.height_m", "contract requires positive finite height_m");
    } else if (*contract.height_m < kMinHeightM || *contract.height_m > kMaxHeightM) {
        issue(IssueKind::scale_invalid, "contract.height_m",
              "height_m " + number_text(*contract.height_m) + " is outside " + number_text(kMinHeightM) + ".." +
                  number_text(kMaxHeightM) + " m; the value is probably not in metres");
    }
    if (contract.height_value) {
        const auto metres = to_metres(*contract.height_value, contract.height_unit);
        if (!std::isfinite(*contract.height_value) || *contract.height_value <= 0 || !metres)
            issue(IssueKind::scale_invalid, "contract.height",
                  "height requires a positive value and a unit of m, cm or mm");
        else if (contract.height_m && std::isfinite(*contract.height_m) &&
                 std::abs(*metres - *contract.height_m) > 1e-9 * std::max(1.0, *contract.height_m))
            issue(IssueKind::scale_invalid, "contract.height",
                  "height " + number_text(*contract.height_value) + " " + contract.height_unit + " is " +
                      number_text(*metres) + " m, not height_m " + number_text(*contract.height_m));
    }
    if (!contract.construction || blank(*contract.construction))
        issue(IssueKind::contract_invalid, "contract.construction", "contract requires construction text");
    const bool visible_only = contract.anatomy_scope.mode == "visible_regions";
    if (visible_only) {
        for (const auto& [region, ids] : contract.anatomy_scope.covered_regions)
            for (const auto& id : ids)
                if (!garments.count(id))
                    issue(IssueKind::contract_invalid, "contract.anatomy_scope.covered_regions." + region,
                          region + ": '" + id + "' is not a declared garment");
    }
    if (!contract.hair) {
        issue(IssueKind::contract_invalid, "contract.hair",
              "declare the hair technique: cards, groom, fixed_stylized or not_applicable");
    } else {
        const auto& hair = *contract.hair;
        const bool meshy = hair.mentions_meshy || lower(hair.generator).find("meshy") != std::string::npos;
        if (meshy && hair.technique != HairTechnique::fixed_stylized)
            issue(IssueKind::hair_forbidden, "contract.hair",
                  "hair is never generated by Meshy unless it is fixed stylized; realistic hair is cards or groom");
        else if (!hair.technique)
            issue(IssueKind::contract_invalid, "contract.hair",
                  "hair text declares no technique (cards, groom, fixed stylized, not applicable)");
    }
    if (!contract.texture_sets || contract.texture_sets->empty())
        issue(IssueKind::contract_invalid, "contract.texture_sets", "contract requires texture sets per piece");
    if (!contract.delivery || blank(contract.delivery->mesh) || contract.delivery->materials.empty())
        issue(IssueKind::contract_invalid, "contract.delivery",
              "contract requires the delivery mesh target and its materials");

    // ---- Provenance: every image path the package names, keyed by its normalized path ----
    std::map<std::string, std::string> image_keys; // normalized path -> first label naming it
    for (const auto& entry : files)
        if (entry.image) image_keys.emplace(normalized_key(entry.path), entry.label);
    std::map<std::string, const ImageProvenance*> provenance;
    for (const auto& p : package.provenance) {
        const std::string key = normalized_key(p.path);
        const std::string item = "provenance:" + key;
        if (!provenance.emplace(key, &p).second) {
            issue(IssueKind::provenance_invalid, item, "two provenance entries name the same image");
            continue;
        }
        if (!image_keys.count(key)) issue(IssueKind::provenance_invalid, item, "names no image of the package");
        const bool known_origin = p.origin == "generated" || p.origin == "edited" || p.origin == "rendered" ||
                                  p.origin == "owner_supplied";
        if (!known_origin) {
            issue(IssueKind::provenance_invalid, item,
                  "origin '" + p.origin + "' is not generated, edited, rendered or owner_supplied");
        } else if (p.origin != "owner_supplied") {
            if (blank(p.tool)) issue(IssueKind::provenance_invalid, item, p.origin + " image requires its tool");
            if (!p.record) issue(IssueKind::provenance_invalid, item, p.origin + " image requires its process record");
            if (p.origin == "edited" && p.inputs.empty())
                issue(IssueKind::provenance_invalid, item, "edited image requires the inputs it was derived from");
        }
        if (p.record) files.push_back({item + ":record", *p.record, false});
        for (std::size_t i = 0; i < p.inputs.size(); ++i) {
            if (normalized_key(p.inputs[i]) == key)
                issue(IssueKind::provenance_invalid, item, "an image cannot be its own input");
            files.push_back({item + ":input" + std::to_string(i + 1), p.inputs[i], false});
        }
    }
    for (const auto& [key, label] : image_keys)
        if (!provenance.count(key))
            issue(IssueKind::provenance_missing, label, "'" + key + "' has no provenance entry (origin, tool, record)");

    // ---- Files: path safety, existence, hashes, image headers, duplicates ----
    files.insert(files.end(), extra_files.begin(), extra_files.end());
    std::map<std::string, std::string> sha_by_key;
    std::map<std::string, std::pair<std::string, std::string>> seen; // sha -> (label, key)
    const std::set<std::pair<std::string, std::string>> aliases{{"anatomy:front", "details:face"},
                                                                {"anatomy:side", "details:face_profile"}};
    for (const auto& entry : files) {
        if (entry.image) report.labels.push_back(entry.label);
        std::string why;
        const auto resolved = resolve_inside(root, entry.path, why);
        if (!resolved) {
            issue(IssueKind::unsafe_path, entry.label, "'" + entry.path + "': " + why);
            continue;
        }
        const std::string key = normalized_key(entry.path);
        auto known = sha_by_key.find(key);
        std::string sha;
        std::string bytes;
        if (known == sha_by_key.end() || entry.image) {
            FileRead file = read_file(*resolved);
            if (!file.ok) {
                issue(IssueKind::missing_file, entry.label, "'" + entry.path + "' does not exist or cannot be read");
                continue;
            }
            bytes = std::move(file.bytes);
            sha = assembly::sha256_hex(bytes);
            sha_by_key[key] = sha;
        } else {
            sha = known->second;
        }
        report.hashes[key] = sha;
        if (!entry.image) continue;
        const auto info = inspect_image(bytes, why);
        if (!info) {
            issue(IssueKind::image_invalid, entry.label, "'" + entry.path + "': " + why);
            continue;
        }
        report.images[entry.label] = *info;
        const auto previous = seen.find(sha);
        if (previous != seen.end()) {
            const auto& [previous_label, previous_key] = previous->second;
            const bool canonical_alias = previous_label == "canonical" && entry.label.rfind("equipped:", 0) == 0;
            const bool head_alias = visible_only && aliases.count({previous_label, entry.label}) > 0 &&
                                    previous_key == key;
            if (!canonical_alias && !head_alias)
                issue(IssueKind::duplicate_image, entry.label,
                      "duplicate image content: " + entry.label + " and " + previous_label);
        }
        seen[sha] = {entry.label, key};
    }

    // ---- Recorded hashes ----
    if (!options.recorded_hashes.empty()) {
        std::map<std::string, std::string> recorded;
        for (const auto& [path, sha] : options.recorded_hashes) recorded[normalized_key(path)] = sha;
        for (const auto& [key, sha] : recorded) {
            auto now = report.hashes.find(key);
            std::string current;
            if (now != report.hashes.end()) {
                current = now->second;
            } else {
                std::string why;
                const auto resolved = resolve_inside(root, key, why);
                if (!resolved) {
                    issue(IssueKind::unsafe_path, key, "recorded path: " + why);
                    continue;
                }
                FileRead file = read_file(*resolved);
                if (!file.ok) {
                    issue(IssueKind::missing_file, key, "recorded file '" + key + "' is missing");
                    continue;
                }
                current = assembly::sha256_hex(file.bytes);
            }
            if (current != sha)
                issue(IssueKind::hash_mismatch, key, "'" + key + "' changed since registration (SHA-256 differs)");
        }
        for (const auto& [key, sha] : report.hashes)
            if (!recorded.count(key))
                issue(IssueKind::not_registered, key, "'" + key + "' has no recorded hash");
    }

    report.issues = std::move(issues);
    report.ready = report.issues.empty();
    return report;
}

} // namespace

std::string_view to_string(IssueKind kind) {
    switch (kind) {
    case IssueKind::invalid_json: return "invalid_json";
    case IssueKind::invalid_field: return "invalid_field";
    case IssueKind::unsafe_path: return "unsafe_path";
    case IssueKind::missing_file: return "missing_file";
    case IssueKind::hash_mismatch: return "hash_mismatch";
    case IssueKind::not_registered: return "not_registered";
    case IssueKind::missing_view: return "missing_view";
    case IssueKind::missing_piece: return "missing_piece";
    case IssueKind::equipment_metadata: return "equipment_metadata";
    case IssueKind::image_invalid: return "image_invalid";
    case IssueKind::duplicate_image: return "duplicate_image";
    case IssueKind::contract_invalid: return "contract_invalid";
    case IssueKind::hair_forbidden: return "hair_forbidden";
    case IssueKind::side_error: return "side_error";
    case IssueKind::scale_invalid: return "scale_invalid";
    case IssueKind::provenance_missing: return "provenance_missing";
    case IssueKind::provenance_invalid: return "provenance_invalid";
    }
    return "unknown";
}

std::string_view to_string(HairTechnique technique) {
    switch (technique) {
    case HairTechnique::cards: return "cards";
    case HairTechnique::groom: return "groom";
    case HairTechnique::fixed_stylized: return "fixed_stylized";
    case HairTechnique::not_applicable: return "not_applicable";
    }
    return "unknown";
}

Loaded<ReferencePackage> load_package(std::string_view json_text) {
    Loaded<ReferencePackage> out;
    auto& issues = out.issues;
    const ojson j = parse(json_text);
    if (j.is_discarded() || !j.is_object()) {
        add(issues, IssueKind::invalid_json, "package", "the reference package is not a JSON object");
        return out;
    }
    auto& p = out.value;
    p.schema = opt_string(j, "schema", "schema", issues);
    p.canonical = opt_string(j, "canonical", "canonical", issues);
    p.contract = opt_string(j, "contract", "contract", issues);
    p.equipped = views_of(j, "equipped", "equipped", issues);
    p.anatomy = views_of(j, "anatomy", "anatomy", issues);
    p.details = views_of(j, "details", "details", issues);
    if (const auto prov = j.find("provenance"); prov != j.end()) {
        if (!prov->is_object()) {
            add(issues, IssueKind::provenance_invalid, "provenance", "provenance must be an object of image path -> entry");
        } else {
            for (const auto& [path, entry] : prov->items()) {
                const std::string item = "provenance:" + path;
                if (!entry.is_object()) {
                    add(issues, IssueKind::provenance_invalid, item, item + " must be an object {origin, tool, record, inputs}");
                    continue;
                }
                ImageProvenance ip;
                ip.path = path;
                ip.origin = opt_string(entry, "origin", item + ".origin", issues, IssueKind::provenance_invalid).value_or("");
                ip.tool = opt_string(entry, "tool", item + ".tool", issues, IssueKind::provenance_invalid).value_or("");
                ip.record = opt_string(entry, "record", item + ".record", issues, IssueKind::provenance_invalid);
                if (const auto in = entry.find("inputs"); in != entry.end())
                    if (auto list = string_list(*in, item + ".inputs", issues, IssueKind::provenance_invalid))
                        ip.inputs = *list;
                p.provenance.push_back(std::move(ip));
            }
        }
    }
    const auto pieces = j.find("pieces");
    if (pieces == j.end()) return out;
    if (!pieces->is_object()) {
        add(issues, IssueKind::invalid_field, "pieces", "pieces must be an object of piece id -> reference");
        return out;
    }
    for (const auto& [id, value] : pieces->items()) {
        EquipmentReference piece;
        piece.id = id;
        const std::string label = "piece:" + id;
        if (!value.is_object()) {
            add(issues, IssueKind::equipment_metadata, label, label + " must be an object");
            p.pieces.push_back(std::move(piece));
            continue;
        }
        piece.image = opt_string(value, "image", label + ".image", issues);
        piece.views = views_of(value, "views", label, issues);
        piece.placement = opt_string(value, "placement", label + ".placement", issues, IssueKind::equipment_metadata);
        piece.side = opt_string(value, "side", label + ".side", issues, IssueKind::equipment_metadata);
        piece.slot = opt_string(value, "slot", label + ".slot", issues, IssueKind::equipment_metadata);
        const auto attachment = value.find("attachment");
        if (attachment != value.end()) {
            if (!attachment->is_object()) {
                add(issues, IssueKind::equipment_metadata, label + ".attachment",
                    "attachment must be an object {socket, parent_part, pivot}");
            } else {
                EquipmentAttachment a;
                const std::string item = label + ".attachment";
                a.socket = opt_string(*attachment, "socket", item + ".socket", issues, IssueKind::equipment_metadata)
                               .value_or("");
                a.parent_part = opt_string(*attachment, "parent_part", item + ".parent_part", issues,
                                           IssueKind::equipment_metadata).value_or("");
                a.pivot = opt_string(*attachment, "pivot", item + ".pivot", issues, IssueKind::equipment_metadata)
                              .value_or("");
                piece.attachment = a;
            }
        }
        p.pieces.push_back(std::move(piece));
    }
    return out;
}

Loaded<ConstructionContract> load_contract(std::string_view json_text) {
    Loaded<ConstructionContract> out;
    auto& issues = out.issues;
    const ojson j = parse(json_text);
    if (j.is_discarded() || !j.is_object()) {
        add(issues, IssueKind::invalid_json, "contract", "the contract is not a JSON object");
        return out;
    }
    auto& c = out.value;
    if (const auto h = j.find("height_m"); h != j.end()) {
        if (h->is_number())
            c.height_m = h->get<double>();
        else
            add(issues, IssueKind::contract_invalid, "contract.height_m", "height_m must be a number of metres");
    }
    if (const auto h = j.find("height"); h != j.end()) {
        const auto value = h->is_object() ? h->find("value") : h->end();
        const auto unit = h->is_object() ? h->find("unit") : h->end();
        if (!h->is_object() || value == h->end() || !value->is_number() || unit == h->end() || !unit->is_string()) {
            add(issues, IssueKind::scale_invalid, "contract.height", "height must be {\"value\": number, \"unit\": m|cm|mm}");
        } else {
            c.height_value = value->get<double>();
            c.height_unit = unit->get<std::string>();
        }
    }
    c.construction = opt_string(j, "construction", "contract.construction", issues, IssueKind::contract_invalid);
    if (const auto s = j.find("anatomy_scope"); s != j.end()) c.anatomy_scope = load_scope(*s, issues);
    if (const auto hair = j.find("hair"); hair != j.end()) {
        if (hair->is_string()) {
            c.hair = hair_from_text(hair->get<std::string>());
        } else if (hair->is_object()) {
            HairDeclaration h;
            const auto technique = opt_string(*hair, "technique", "contract.hair.technique", issues,
                                              IssueKind::contract_invalid);
            if (technique) {
                h.technique = parse_technique(*technique);
                if (!h.technique)
                    add(issues, IssueKind::contract_invalid, "contract.hair.technique",
                        "technique must be cards, groom, fixed_stylized or not_applicable");
            }
            h.generator = opt_string(*hair, "generator", "contract.hair.generator", issues, IssueKind::contract_invalid)
                              .value_or("");
            h.text = opt_string(*hair, "note", "contract.hair.note", issues, IssueKind::contract_invalid).value_or("");
            c.hair = h;
        } else {
            add(issues, IssueKind::contract_invalid, "contract.hair", "hair must be a string or an object");
        }
    }
    if (const auto sets = j.find("texture_sets"); sets != j.end()) {
        if (!sets->is_object()) {
            add(issues, IssueKind::contract_invalid, "contract.texture_sets", "texture_sets must be an object");
        } else {
            std::vector<std::pair<std::string, std::vector<std::string>>> list;
            for (const auto& [piece, names] : sets->items()) {
                const std::string item = "contract.texture_sets." + piece;
                auto values = string_list(names, item, issues, IssueKind::contract_invalid);
                if (!values) continue;
                if (values->empty() || std::any_of(values->begin(), values->end(), [](const auto& v) { return blank(v); }))
                    add(issues, IssueKind::contract_invalid, item, item + " requires nonempty set names");
                else
                    list.emplace_back(piece, *values);
            }
            c.texture_sets = std::move(list);
        }
    }
    if (const auto d = j.find("delivery"); d != j.end()) {
        if (!d->is_object()) {
            add(issues, IssueKind::contract_invalid, "contract.delivery", "delivery must be an object");
        } else {
            DeliveryTarget target;
            target.mesh = opt_string(*d, "mesh", "contract.delivery.mesh", issues, IssueKind::contract_invalid).value_or("");
            if (const auto m = d->find("materials"); m != d->end())
                if (auto list = string_list(*m, "contract.delivery.materials", issues, IssueKind::contract_invalid))
                    target.materials = *list;
            target.reusable_sources = opt_string(*d, "reusable_sources", "contract.delivery.reusable_sources", issues,
                                                 IssueKind::contract_invalid).value_or("");
            c.delivery = target;
        }
    }
    return out;
}

std::optional<double> to_metres(double value, std::string_view unit) {
    if (unit == "m") return value;
    if (unit == "cm") return assembly::cm_to_m(value);
    if (unit == "mm") return value / 1000.0;
    return std::nullopt;
}

std::vector<std::string> humanoid_details() { return {"face", "hand_front", "hand_back"}; }

std::vector<std::string> required_details_from_recipe(std::string_view recipe_json) {
    const ojson j = parse(recipe_json);
    if (j.is_discarded() || !j.is_object()) throw std::invalid_argument("recipe is not a JSON object");
    const auto it = j.find("reference_details");
    if (it == j.end() || it->is_null()) return humanoid_details();
    if (!it->is_array()) throw std::invalid_argument("recipe reference_details must be a list of names");
    std::vector<std::string> names;
    for (const auto& v : *it) {
        if (!v.is_string() || blank(v.get<std::string>()))
            throw std::invalid_argument("recipe reference_details must contain nonempty names");
        names.push_back(v.get<std::string>());
    }
    return names.empty() ? humanoid_details() : names;
}

std::optional<fs::path> resolve_inside(const fs::path& root, std::string_view value, std::string& why) {
    if (blank(value)) { why = "path must be a nonempty string"; return std::nullopt; }
    std::string s(value);
    if (s.find('\0') != std::string::npos) { why = "path contains a NUL character"; return std::nullopt; }
    std::replace(s.begin(), s.end(), '\\', '/');
    if (s.front() == '/') { why = "absolute paths are rejected"; return std::nullopt; }
    if (s.find(':') != std::string::npos) { why = "drive letters and stream names (':') are rejected"; return std::nullopt; }
    std::size_t start = 0;
    while (start <= s.size()) {
        const std::size_t stop = std::min(s.find('/', start), s.size());
        if (s.compare(start, stop - start, "..") == 0 && stop - start == 2) {
            why = "'..' segments are rejected";
            return std::nullopt;
        }
        start = stop + 1;
    }
    const fs::path relative =
        fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size())).lexically_normal();
    if (relative.is_absolute() || relative.has_root_name() || relative.has_root_directory()) {
        why = "absolute paths are rejected";
        return std::nullopt;
    }
    auto first = relative.begin();
    if (first == relative.end() || *first != fs::path("Concept") || std::next(first) == relative.end()) {
        why = "references must be files inside Concept/";
        return std::nullopt;
    }
    std::error_code ec;
    const fs::path concept_dir = fs::weakly_canonical(root / "Concept", ec);
    if (ec) { why = "the Concept folder cannot be resolved"; return std::nullopt; }
    const fs::path target = fs::weakly_canonical(root / relative, ec);
    if (ec) { why = "the path cannot be resolved"; return std::nullopt; }
    const auto [c_end, t_end] = std::mismatch(concept_dir.begin(), concept_dir.end(), target.begin(), target.end());
    if (c_end != concept_dir.end() || t_end == target.end()) {
        why = "the path resolves outside Concept/";
        return std::nullopt;
    }
    return target;
}

std::optional<ImageInfo> inspect_image(std::string_view bytes, std::string& why) {
    const auto* b = reinterpret_cast<const unsigned char*>(bytes.data());
    const std::size_t n = bytes.size();
    static constexpr unsigned char png_sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    if (n >= 8 && std::equal(png_sig, png_sig + 8, b)) return inspect_png(b, n, why);
    if (n >= 3 && b[0] == 0xFF && b[1] == 0xD8 && b[2] == 0xFF) return inspect_jpeg(b, n, why);
    why = "not a PNG or JPEG file";
    return std::nullopt;
}

ReadinessReport readiness(const ReferencePackage& package, const ConstructionContract& contract, const fs::path& root,
                          const ReadinessOptions& options) {
    return run(package, contract, root, options, {}, {});
}

ReadinessReport check_manifest(const fs::path& root, std::string_view manifest, const ReadinessOptions& options) {
    std::vector<Issue> issues;
    ReadinessReport failed;
    std::string why;
    const auto manifest_path = resolve_inside(root, manifest, why);
    if (!manifest_path) {
        add(failed.issues, IssueKind::unsafe_path, "manifest", "'" + std::string(manifest) + "': " + why);
        return failed;
    }
    const FileRead manifest_file = read_file(*manifest_path);
    if (!manifest_file.ok) {
        add(failed.issues, IssueKind::missing_file, "manifest", "'" + std::string(manifest) + "' cannot be read");
        return failed;
    }
    auto package = load_package(manifest_file.bytes);
    issues = std::move(package.issues);
    Loaded<ConstructionContract> contract;
    if (package.value.contract) {
        if (const auto contract_path = resolve_inside(root, *package.value.contract, why)) {
            const FileRead contract_file = read_file(*contract_path);
            if (contract_file.ok) {
                contract = load_contract(contract_file.bytes);
                issues.insert(issues.end(), contract.issues.begin(), contract.issues.end());
            }
        }
    }
    return run(package.value, contract.value, root, options, {{"manifest", std::string(manifest), false}},
               std::move(issues));
}

} // namespace uzasset::references
