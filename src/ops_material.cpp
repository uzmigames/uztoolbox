// material.merge: several pieces and materials as one mesh with one material, and the plan for UzPainter to paint its maps.
#include "uzasset/assembly.hpp"
#include "uzasset/cook_preview.hpp"
#include "uzasset/fbx_read.hpp"
#include "uzasset/fbx_write.hpp"
#include "uzasset/material_merge.hpp"
#include "uzasset/operation_families.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <fstream>
#include <set>

namespace uzasset::ops {
namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;

constexpr std::uint32_t kLargest = 4096, kLargestAllowed = 8192;  // UzPainter's reader of the plan has the same limits
constexpr std::uint32_t kLeastGutter = 4;                         // the side of a block of BC7
constexpr double kBindPlaceMm = 0.01, kBindTurnDeg = 0.01;        // as export.fbx takes a file: Blender's come to 0.002 mm
const std::set<std::string> kRoles{"BaseColor", "Normal", "ORM", "Emissive"};

// How far a written file may lie from what was meant, as in export.fbx.
const std::map<std::string, double> kLimits{{"position_mm", 1e-3}, {"normal_deg", 1e-3}, {"tangent_deg", 1e-3}, {"uv", 1e-9}, {"color", 1e-9},
                                            {"material", 1e-6}, {"weight", 1e-9}, {"bone_place_mm", 1e-3}, {"bone_turn_deg", 1e-4}};

std::string utf8(const fs::path& p) {
    const auto s = p.generic_u8string();
    return {s.begin(), s.end()};
}

fs::path utf8_path(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

struct ManifestMaterial {
    material::Material use;
    bool repeat{}, size_given{};
    std::optional<bool> two_sided;
    std::map<std::string, std::string> maps;  // role, file
    Json orm, factors;
};

struct ManifestPiece {
    material::Piece piece;  // without its levels
    std::vector<std::string> files;
};

struct Manifest {
    std::string name, allow_8192, green_in{"up"}, green_out{"up"};
    std::uint32_t size{kLargest}, far_size{}, gutter{16};
    std::size_t far_from_level{};
    std::map<std::string, ManifestMaterial> materials;
    std::vector<ManifestPiece> pieces;
    Json variants = Json::array(), dye, dye_areas = Json::array();
    std::string hue_strips;  // the table that the numbers of the hues mean
};

[[noreturn]] void refuse(const std::string& what) { throw std::invalid_argument(what); }

void known(const Json& object, const std::set<std::string>& keys, const std::string& what) {
    if (!object.is_object()) refuse(what + " has to be an object");
    for (const auto& [key, value] : object.items())
        if (!keys.count(key)) refuse(what + ": unknown key '" + key + "'");
}

std::string text_of(const Json& object, const char* key, const std::string& what) {
    if (!object.contains(key) || !object[key].is_string() || object[key].get<std::string>().empty()) refuse(what + ": '" + key + "' has to be a text");
    return object[key].get<std::string>();
}

bool flag_of(const Json& object, const char* key, const std::string& what) {
    if (!object.contains(key)) return false;
    if (!object[key].is_boolean()) refuse(what + ": '" + key + "' has to be true or false");
    return object[key].get<bool>();
}

std::uint32_t whole_of(const Json& value, std::uint32_t low, std::uint32_t high, const std::string& what) {
    if (!value.is_number_integer() || value.get<std::int64_t>() < low || value.get<std::int64_t>() > high) refuse(what + " has to be a whole number from " + std::to_string(low) + " to " + std::to_string(high));
    return value.get<std::uint32_t>();
}

std::string word_of(const Json& object, const char* key, const std::vector<std::string>& words, const std::string& what) {
    if (!object.contains(key)) return words.front();
    const std::string text = text_of(object, key, what);
    std::string all;
    for (const std::string& w : words) {
        if (w == text) return text;
        all += (all.empty() ? "" : ", ") + w;
    }
    refuse(what + ": '" + key + "' is '" + text + "' and can be " + all);
}

std::map<std::string, std::string> maps_of(const Json& object, const std::string& what) {
    known(object, kRoles, what);
    std::map<std::string, std::string> out;
    for (const auto& [role, file] : object.items()) out[role] = text_of(object, role.c_str(), what);
    return out;
}

void read_sheet(const Json& sheet, Manifest& m) {
    known(sheet, {"size", "far_size", "far_from_level", "gutter_texels", "allow_8192"}, "'sheet'");
    const auto side = [&](const char* key) {
        const std::uint32_t size = whole_of(sheet[key], 64, 65536, std::string("sheet.") + key);
        if (!std::has_single_bit(size)) refuse(std::string("sheet.") + key + " has to be a power of two");
        return size;
    };
    if (sheet.contains("size")) m.size = side("size");
    if (sheet.contains("allow_8192")) m.allow_8192 = text_of(sheet, "allow_8192", "'sheet'");
    if (m.size > kLargestAllowed) refuse("sheet.size is over 8192, the largest there is");
    if (m.size > kLargest && m.allow_8192.empty()) refuse("sheet.size is over 4096: 8192 is for a display model or a very large creature, and needs its reason in sheet.allow_8192");
    if (sheet.contains("gutter_texels")) m.gutter = whole_of(sheet["gutter_texels"], kLeastGutter, 256, "sheet.gutter_texels");
    if (sheet.contains("far_size") != sheet.contains("far_from_level")) refuse("sheet.far_size and sheet.far_from_level need each other");
    if (!sheet.contains("far_size")) return;
    m.far_size = side("far_size");
    if (m.far_size >= m.size) refuse("sheet.far_size has to be smaller than sheet.size");
    if (m.gutter / (m.size / m.far_size) < kLeastGutter) refuse("sheet.gutter_texels is " + std::to_string(m.gutter) + ", less than " + std::to_string(kLeastGutter) + " texels on the far sheet");
    m.far_from_level = whole_of(sheet["far_from_level"], 1, 64, "sheet.far_from_level");
}

Manifest parse_manifest(const std::string& text) {
    Json doc;
    try {
        doc = Json::parse(text);
    } catch (const Json::parse_error& e) {
        refuse(std::string("The manifest is not JSON: ") + e.what());
    }
    known(doc, {"schema", "name", "sheet", "normal_green", "materials", "pieces", "variants", "dye", "dye_areas", "hue_strips"}, "The manifest");
    if (doc.value("schema", Json()) != "uzasset.material-merge/1") refuse("The manifest has to say \"schema\": \"uzasset.material-merge/1\"");
    Manifest m;
    m.name = text_of(doc, "name", "The manifest");
    if (m.name.size() > 100 || !std::all_of(m.name.begin(), m.name.end(), [](unsigned char c) { return c < 128 && (std::isalnum(c) || c == '_' || c == '-'); }))
        refuse("The name becomes part of the names of files: letters without accents, digits, '_' and '-': '" + m.name + "'");
    if (doc.contains("sheet")) read_sheet(doc["sheet"], m);
    if (doc.contains("normal_green")) {
        known(doc["normal_green"], {"in", "out"}, "'normal_green'");
        m.green_in = word_of(doc["normal_green"], "in", {"up", "down"}, "'normal_green'");
        m.green_out = word_of(doc["normal_green"], "out", {"up", "down"}, "'normal_green'");
    }
    if (!doc.contains("materials") || !doc["materials"].is_object() || doc["materials"].empty()) refuse("The manifest names no materials");
    for (const auto& [name, j] : doc["materials"].items()) {
        const std::string at = "Material '" + name + "'";
        known(j, {"maps", "orm", "factors", "size", "address", "bake_repeat", "alpha", "two_sided", "leave_out", "drop"}, at);
        ManifestMaterial& material = m.materials[name];
        if (j.contains("maps")) material.maps = maps_of(j["maps"], at + ", maps");
        for (const char* key : {"orm", "factors"})
            if (j.contains(key)) {
                if (!j[key].is_object()) refuse(at + ": '" + key + "' has to be an object");
                (key == std::string("orm") ? material.orm : material.factors) = j[key];
            }
        if (j.contains("size")) {
            if (!j["size"].is_array() || j["size"].size() != 2) refuse(at + ": 'size' has to be [width, height]");
            material.use.width = whole_of(j["size"][0], 1, 65536, at + ", size");
            material.use.height = whole_of(j["size"][1], 1, 65536, at + ", size");
            material.size_given = true;
            if (!material.maps.empty()) refuse(at + ": 'size' is for a material without maps; here the largest map gives it");
        }
        material.repeat = word_of(j, "address", {"clamp", "repeat"}, at) == "repeat";
        material.use.bake_repeat = flag_of(j, "bake_repeat", at);
        if (material.use.bake_repeat && !material.repeat) refuse(at + ": 'bake_repeat' needs \"address\": \"repeat\"");
        const std::string alpha = word_of(j, "alpha", {"", "opaque", "masked", "translucent"}, at);
        material.use.opaque = alpha == "opaque";
        if (j.contains("two_sided")) material.two_sided = flag_of(j, "two_sided", at);
        if (j.contains("leave_out")) material.use.leave_out = text_of(j, "leave_out", at);
        else if (alpha == "masked" || alpha == "translucent") material.use.leave_out = alpha == "masked" ? "alpha mask" : "translucent";
        material.use.drop = flag_of(j, "drop", at);
    }
    if (!doc.contains("pieces") || !doc["pieces"].is_array() || doc["pieces"].empty()) refuse("The manifest names no pieces");
    std::set<std::string> ids;
    for (const Json& p : doc["pieces"]) {
        known(p, {"id", "levels", "weight", "slots"}, "A piece");
        ManifestPiece piece;
        piece.piece.id = text_of(p, "id", "A piece");
        const std::string at = "'" + piece.piece.id + "'";
        if (!ids.insert(piece.piece.id).second) refuse("Two pieces named " + at);
        if (!p.contains("levels") || !p["levels"].is_array() || p["levels"].empty()) refuse(at + " has no levels");
        for (const Json& file : p["levels"]) {
            if (!file.is_string() || file.get<std::string>().empty()) refuse(at + ": 'levels' has to be a list of files");
            piece.files.push_back(file.get<std::string>());
        }
        if (p.contains("weight")) {
            if (!p["weight"].is_number() || !(p["weight"].get<double>() >= 0.01 && p["weight"].get<double>() <= 100)) refuse(at + ": 'weight' has to be a number from 0.01 to 100");
            piece.piece.weight = p["weight"].get<double>();
        }
        if (p.contains("slots")) {
            if (!p["slots"].is_object()) refuse(at + ": 'slots' has to be an object");
            for (const auto& [slot, target] : p["slots"].items()) {
                known(target, {"material", "region"}, at + ", slot '" + slot + "'");
                piece.piece.slots[slot] = {target.contains("material") ? text_of(target, "material", at) : slot, target.contains("region") ? text_of(target, "region", at) : slot};
            }
        }
        m.pieces.push_back(std::move(piece));
    }
    if (doc.contains("variants")) {
        if (!doc["variants"].is_array()) refuse("'variants' has to be a list");
        for (const Json& v : doc["variants"]) {
            known(v, {"name", "maps", "hues"}, "A variant");
            const std::string at = "Variant '" + text_of(v, "name", "A variant") + "'";
            if (v.contains("maps")) {
                if (!v["maps"].is_object()) refuse(at + ": 'maps' has to be an object");
                for (const auto& [name, maps] : v["maps"].items()) {
                    if (!m.materials.count(name)) refuse(at + " names the material '" + name + "', and there is no entry for it");
                    (void)maps_of(maps, at + ", '" + name + "'");
                }
            }
            m.variants.push_back(v);
        }
    }
    if (doc.contains("dye")) m.dye = word_of(doc, "dye", {"applied", "mask"}, "The manifest");
    if (doc.contains("hue_strips")) m.hue_strips = text_of(doc, "hue_strips", "The manifest");
    if (doc.contains("dye_areas")) {
        if (!doc["dye_areas"].is_array()) refuse("'dye_areas' has to be a list");
        for (const Json& area : doc["dye_areas"]) {
            known(area, {"piece", "id", "source", "parts", "mask", "channel", "to", "middle"}, "A dye area");
            for (const char* key : {"piece", "id", "source", "mask", "channel"}) (void)text_of(area, key, "A dye area");
            if (!m.materials.count(area["source"].get<std::string>())) refuse("A dye area names the material '" + area["source"].get<std::string>() + "', and there is no entry for it");
            m.dye_areas.push_back(area);
        }
    }
    return m;
}

// The job service copies the files into the job, so there they have to lie beside or below the manifest.
std::optional<SourceTree> manifest_tree(const std::string&, const std::string& input, const std::string& text) {
    const auto slash = input.rfind('/');
    SourceTree tree{slash == std::string::npos ? std::string() : input.substr(0, slash), {}};
    const Manifest m = parse_manifest(text);
    const auto add = [&](const std::string& file) {
        bool leaves = file.find_first_of(":\\") != std::string::npos;
        for (std::size_t begin = 0; begin <= file.size();) {
            const std::size_t end = std::min(file.find('/', begin), file.size());
            const std::string part = file.substr(begin, end - begin);
            leaves = leaves || part.empty() || part == "." || part == "..";
            begin = end + 1;
        }
        if (leaves) throw SourceTreeEscape("A file leaves the folder of the manifest: " + file);
        if (std::find(tree.files.begin(), tree.files.end(), file) == tree.files.end()) tree.files.push_back(file);
    };
    for (const ManifestPiece& piece : m.pieces)
        for (const std::string& file : piece.files) add(file);
    for (const auto& [name, material] : m.materials)
        for (const auto& [role, file] : material.maps) add(file);
    for (const Json& v : m.variants)
        if (v.contains("maps"))
            for (const auto& [name, maps] : v["maps"].items())
                for (const auto& [role, file] : maps.items()) add(file.get<std::string>());
    for (const Json& area : m.dye_areas) add(area["mask"].get<std::string>());
    if (!m.hue_strips.empty()) add(m.hue_strips);
    return tree;
}

std::string bytes_of(const fs::path& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) throw std::runtime_error("Cannot open " + utf8(path));
    std::string bytes(static_cast<std::size_t>(in.tellg()), '\0');
    in.seekg(0);
    if (!in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) throw std::runtime_error("Cannot read " + utf8(path));
    return bytes;
}

void write_file(const fs::path& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.close();
    if (!out) throw std::runtime_error("Cannot write " + utf8(path.filename()));
}

fbx::Scene read_level(const fs::path& path, const std::string& bytes, const std::string& at, Json& warnings) {
    if (bytes.rfind("UZSOURCE", 0) == 0) return fbx::parse_scene(bytes);
    if (bytes.rfind("glTF", 0) == 0) refuse(at + " is a GLB: material.merge takes FBX and .uzsource, because the toolbox writes no GLB with two UV layers yet");
    fbx::File file = fbx::read_fbx(bytes);
    for (const std::string& what : file.facts.not_read) {
        if (what.find("blend shapes") != std::string::npos) refuse(at + " has blend shapes, which would be lost");
        warnings.push_back(at + ": not carried over: " + what);
    }
    if (file.facts.bind_place_mm > kBindPlaceMm || file.facts.bind_turn_deg > kBindTurnDeg) refuse(at + " (" + utf8(path.filename()) + ") was bound in another pose than its rest pose");
    return std::move(file.scene);
}

struct Png {
    std::uint32_t width{}, height{};
    bool alpha{};  // it has a channel or a colour for it
};

Png png_of(const std::string& bytes, const std::string& at) {
    const auto word = [&](std::size_t i) {
        std::uint32_t v = 0;
        for (std::size_t k = 0; k < 4; ++k) v = v << 8 | static_cast<unsigned char>(bytes[i + k]);
        return v;
    };
    if (bytes.size() < 33 || bytes.compare(0, 8, "\x89PNG\r\n\x1a\n") != 0 || bytes.compare(12, 4, "IHDR") != 0) refuse(at + " is not a PNG");
    Png png{word(16), word(20), (bytes[25] & 4) != 0};
    for (std::size_t i = 8; !png.alpha && i + 12 <= bytes.size() && bytes.compare(i + 4, 4, "IDAT") != 0; i += std::size_t(word(i)) + 12) png.alpha = bytes.compare(i + 4, 4, "tRNS") == 0;
    return png;
}

Result run_merge(const std::string&, const Json& p, const std::map<std::string, fs::path>& sources, const fs::path& out) {
    if (out.empty()) refuse("material.merge requires an output directory");
    if (fs::exists(out)) throw std::runtime_error("Output directory already exists; existing files are never overwritten");
    const auto began = std::chrono::steady_clock::now();
    auto seconds = [&, last = began]() mutable {
        const auto now = std::chrono::steady_clock::now();
        const double passed = std::chrono::duration<double>(now - last).count();
        last = now;
        return passed;
    };
    const fs::path& source = sources.at("manifest");
    const std::string text = bytes_of(source);
    Manifest m = parse_manifest(text);
    const fs::path folder = source.parent_path(), plan_folder = fs::absolute(out).lexically_normal();
    Json warnings = Json::array(), tree_files = Json::array();
    std::map<std::string, Json> hashed;
    const auto note = [&](const fs::path& path, const std::string& bytes) {
        Json& entry = hashed[utf8(path)];
        if (entry.is_null()) {
            entry = {{"path", utf8(path)}, {"bytes", bytes.size()}, {"sha256", assembly::sha256_hex(bytes)}};
            tree_files.push_back(entry);
        }
        return entry["sha256"].get<std::string>();
    };
    // A map as the plan names it: from the folder of the plan.
    const auto map_file = [&](const std::string& file, const std::string* bytes = nullptr) {
        const fs::path path = folder / utf8_path(file);
        const fs::path relative = fs::absolute(path).lexically_normal().lexically_relative(plan_folder);
        if (relative.empty()) refuse("The output folder has to lie on the same drive as the maps: " + file);
        return Json{{"file", utf8(relative)}, {"sha256", note(path, bytes ? *bytes : bytes_of(path))}};
    };

    // Pieces and maps.
    std::vector<material::Piece> pieces;
    std::size_t levels = 0;
    for (ManifestPiece& piece : m.pieces) {
        for (const std::string& file : piece.files) {
            const fs::path path = folder / utf8_path(file);
            const std::string bytes = bytes_of(path);
            note(path, bytes);
            piece.piece.levels.push_back(read_level(path, bytes, "'" + piece.piece.id + "', level " + std::to_string(piece.piece.levels.size()), warnings));
            for (fbx::Material& material : piece.piece.levels.back().materials) {
                const auto slot = piece.piece.slots.find(material.name);
                const auto it = m.materials.find(slot == piece.piece.slots.end() ? material.name : slot->second.material);
                if (it != m.materials.end() && it->second.two_sided) material.two_sided = *it->second.two_sided;
            }
        }
        levels = std::max(levels, piece.files.size());
        pieces.push_back(std::move(piece.piece));
    }
    if (m.far_size != 0 && m.far_from_level >= levels) refuse("sheet.far_from_level is " + std::to_string(m.far_from_level) + " and the last level is " + std::to_string(levels - 1) + ": nothing would show the far set");
    std::map<std::string, material::Material> materials;
    std::map<std::string, Json> map_entries;
    for (auto& [name, material] : m.materials) {
        for (const auto& [role, file] : material.maps) {
            if (!material.use.leave_out.empty() || material.use.drop) break;  // its maps are nobody's business here
            const std::string at = "Material '" + name + "', " + role + " (" + file + ")";
            const std::string bytes = bytes_of(folder / utf8_path(file));
            const Png png = png_of(bytes, at);
            material.use.width = std::max(material.use.width, png.width);
            material.use.height = std::max(material.use.height, png.height);
            if (role == "BaseColor" && png.alpha && !material.use.opaque) {
                const PreviewRgba8Image image = decode_preview_png_rgba8(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size(), 16384);
                std::size_t clear = 0;
                for (std::size_t i = 3; i < image.rgba.size(); i += 4) clear += image.rgba[i] != 255;
                if (clear != 0) {
                    material.use.leave_out = "alpha in its BaseColor, " + std::to_string(clear) + " texels that are not solid; \"alpha\": \"opaque\" takes it as solid";
                    break;
                }
            }
            map_entries[name][role] = map_file(file, &bytes);
        }
        if (material.maps.empty() && !material.size_given && material.use.leave_out.empty() && !material.use.drop) refuse("Material '" + name + "' has neither maps nor a size");
        if (material.maps.count("ORM") && material.orm.is_null()) material.orm = {{"r", "occlusion"}, {"g", "roughness"}, {"b", "metallic"}, {"a", nullptr}};
        materials[name] = material.use;
    }
    const double read_seconds = seconds();

    const material::Options options{m.name, m.size, m.gutter, p.at("threads").get<unsigned>()};
    const material::Merged merged = material::merge(pieces, materials, options);
    for (const std::string& w : merged.warnings) warnings.push_back(w);
    const double merge_seconds = seconds();

    // The plan.
    std::set<std::string> used, shown;  // materials; piece and material
    for (const material::Part& part : merged.parts) {
        used.insert(part.material);
        shown.insert(part.piece + '\n' + part.material);
    }
    const auto has = [&](const char* role) {
        for (const std::string& name : used)
            if (m.materials.at(name).maps.count(role)) return true;
        return false;
    };
    Json plan = {{"schema", "uz/merge-plan/1"}, {"name", m.name}};
    plan["sheet"] = {{"size", m.size}, {"gutter_texels", m.gutter}};
    if (m.far_size != 0) plan["sheet"]["far_size"] = m.far_size, plan["sheet"]["far_from_level"] = m.far_from_level;
    if (!m.allow_8192.empty()) plan["sheet"]["allow_8192"] = m.allow_8192;
    plan["tangents"] = {{"basis", "mikktspace"}, {"normal_green_in", m.green_in}, {"normal_green_out", m.green_out}};
    plan["uv"] = {{"new", material::kNewUv}, {"old", material::kOldUv}};
    for (const std::string& name : used) {
        const ManifestMaterial& material = m.materials.at(name);
        Json& entry = plan["sources"][name] = {{"material", name}, {"size", {material.use.width, material.use.height}}, {"address", material.repeat ? "repeat" : "clamp"}};
        if (material.use.bake_repeat) entry["bake_repeat"] = true;
        if (!material.factors.is_null()) entry["factors"] = material.factors;
        if (!material.orm.is_null()) entry["orm"] = material.orm;
        if (map_entries.count(name)) entry["maps"] = map_entries[name];
    }
    plan["variants"] = Json::array();
    for (const Json& given : m.variants) {
        Json variant = {{"name", given["name"]}, {"maps", Json::object()}};
        if (given.contains("hues")) variant["hues"] = given["hues"];
        if (given.contains("maps"))
            for (const auto& [name, maps] : given["maps"].items()) {
                if (!used.count(name)) {
                    warnings.push_back("Variant '" + given["name"].get<std::string>() + "': '" + name + "' is not merged, its maps stay with the part");
                    continue;
                }
                for (const auto& [role, file] : maps.items()) variant["maps"][name][role] = map_file(file.get<std::string>());
            }
        plan["variants"].push_back(std::move(variant));
    }
    if (!m.dye.is_null()) plan["dye"] = m.dye;
    if (!m.hue_strips.empty()) plan["hue_strips"] = map_file(m.hue_strips);
    for (Json area : m.dye_areas) {
        if (!shown.count(area["piece"].get<std::string>() + '\n' + area["source"].get<std::string>())) {
            warnings.push_back("Dye area '" + area["id"].get<std::string>() + "' of '" + area["piece"].get<std::string>() + "' is not merged and stays with the part");
            continue;
        }
        area["mask"] = map_file(area["mask"].get<std::string>());
        plan["dye_areas"].push_back(std::move(area));
    }
    plan["left_out"] = Json::array();
    for (const material::LeftOut& part : merged.left_out) plan["left_out"].push_back({{"piece", part.piece}, {"material", part.material}, {"reason", part.reason}});

    // The meshes: written, read again with ufbx and laid beside what was meant and beside the sources, before the first one goes to the disk.
    std::vector<std::pair<std::string, std::string>> files;
    Json checks = Json::array(), level_list = Json::array();
    bool pass = true;
    for (std::size_t l = 0; l < merged.levels.size(); ++l) {
        const material::Level& level = merged.levels[l];
        const std::string end = "_LOD" + std::to_string(l) + ".fbx";
        const auto write = [&](fbx::Scene scene, const std::string& name, bool for_plan) {
            const std::string set = m.name + (m.far_size != 0 && l >= m.far_from_level ? "_Far" : "");
            fbx::Material& one = scene.materials.front();
            if (has("BaseColor")) one.base_color_map = set + "_BaseColor.png", one.base_color = {1, 1, 1};
            if (has("Normal")) one.normal_map = set + "_Normal.png";
            if (has("Emissive")) one.emissive_map = set + "_Emissive.png", one.emissive_factor = 1;
            std::string bytes = fbx::write_mesh_file(scene);
            const fbx::File back = fbx::read_fbx(bytes);
            fbx::Difference d = fbx::compare_scenes(scene, back.scene);
            std::vector<std::string> wrong = d.unequal;
            for (const auto& [kind, value] : d.largest)
                if (!(value <= kLimits.at(kind))) wrong.push_back(kind + " " + std::to_string(value) + " is over the limit");
            for (const std::string& w : material::compare(pieces, materials, merged, options, l, back.scene, for_plan)) wrong.push_back(w);
            pass = pass && wrong.empty();
            std::string hash = assembly::sha256_hex(bytes);
            checks.push_back({{"file", name}, {"bytes", bytes.size()}, {"sha256", hash}, {"ok", wrong.empty()}, {"largest_difference", d.largest}, {"mismatches", wrong}});
            files.emplace_back(name, std::move(bytes));
            return hash;
        };
        const std::string plan_file = m.name + "_Plan" + end, file = m.name + (l == 0 ? std::string(".fbx") : end);
        Json ranges = Json::array(), rest = Json::array();
        for (const material::Range& r : level.ranges) ranges.push_back({{"first", r.first}, {"count", r.count}, {"source", r.material}, {"piece", r.piece}, {"region", r.region}});
        for (const material::Range& r : level.left_out) rest.push_back({{"first", r.first}, {"count", r.count}, {"material", r.material}, {"piece", r.piece}, {"region", r.region}});
        plan["levels"].push_back({{"mesh", plan_file}, {"sha256", write(level.plan, plan_file, true)}, {"ranges", ranges}});
        write(level.delivery, file, false);
        const fbx::Mesh& mesh = level.delivery.meshes[0];
        level_list.push_back({{"file", file}, {"plan_file", plan_file}, {"triangles", mesh.face_count()}, {"vertices", mesh.positions.size()}, {"material_slots", mesh.materials.size()},
                              {"bones", level.delivery.bones.size()}, {"ranges", std::move(ranges)}, {"left_out", std::move(rest)}});
    }
    files.emplace_back(m.name + ".merge-plan.json", plan.dump(1) + "\n");
    const double write_seconds = seconds();

    std::vector<fs::path> written;
    Json names = Json::array();
    if (pass) {
        fs::create_directories(out);
        for (const auto& [name, bytes] : files) {
            write_file(out / utf8_path(name), bytes);
            written.push_back(out / utf8_path(name));
            names.push_back(name);
        }
    }

    Json parts = Json::array();
    const auto rounded = [](double v) { return std::round(v * 1000) / 1000; };
    for (const material::Part& part : merged.parts) {
        Json j = {{"piece", part.piece}, {"material", part.material}, {"triangles", part.triangles}, {"surface_cm2", rounded(part.surface_cm2)}, {"clusters", part.clusters},
                  {"texels_per_cm_before", rounded(part.texels_per_cm)}, {"texels_per_cm_after", rounded(part.texels_per_cm_after)}};
        if (m.far_size != 0) j["texels_per_cm_far"] = rounded(part.texels_per_cm_after * m.far_size / m.size);
        for (const material::Piece& piece : pieces)
            if (piece.id == part.piece) j["weight"] = piece.weight;
        parts.push_back(std::move(j));
    }
    Json left = Json::array();
    for (const material::LeftOut& part : merged.left_out)
        left.push_back({{"piece", part.piece}, {"material", part.material}, {"reason", part.reason}, {"in_delivery", !part.dropped}});
    Json report = {{"schema_version", 1}, {"operation", "material.merge"}, {"operation_version", 1}, {"tool_version", "0.1.0"},
                   {"source_files", Json::array({{{"path", utf8(source)}, {"bytes", text.size()}, {"sha256", assembly::sha256_hex(text)}}})}, {"tree_files", std::move(tree_files)}};
    report["coordinate_contract"] = {{"units", "metres; the files hold centimetres"}, {"frame", "right-handed Z-up, front toward -Y; nothing is moved"}};
    report["options"] = p;
    report["name"] = m.name;
    report["sheet"] = plan["sheet"];
    report["sheet"]["covered"] = rounded(merged.covered);
    report["sheet"]["clusters"] = merged.clusters;
    report["parts"] = std::move(parts);
    report["left_out"] = std::move(left);
    report["levels"] = std::move(level_list);
    report["bones"] = merged.levels.front().plan.bones.size();
    report["two_sided"] = merged.two_sided;
    report["plan"] = m.name + ".merge-plan.json";
    report["seconds"] = {{"read", rounded(read_seconds)}, {"merge", rounded(merge_seconds)}, {"pack", rounded(merged.pack_seconds)}, {"write_and_check", rounded(write_seconds)}};
    report["warnings"] = std::move(warnings);
    report["verification"] = {{"ok", pass}, {"files", std::move(checks)},
                              {"what", "every FBX read again with ufbx: equal to what was meant, and each range equal to its source in points, normals, old UV, colours and weights by the name of the "
                                       "bone, its new UV the old one turned and scaled and never mirrored; no texel of the sheet belongs to two clusters"}};
    report["files"] = std::move(names);
    report["diagnostics_pass"] = pass;
    report["limitations"] = {
        "FBX and .uzsource in, FBX out. Refused: GLB, blend shapes, polygons that are not triangles, weights bound in another pose than the rest pose, pieces with weights beside pieces without.",
        "Clips, further UV layers and what an FBX holds beyond the scene are not carried over; the warnings name them.",
        "The maps are not here: UzPainter.exe merge paints them from the plan, whose paths lead from its folder to the maps of the sources. A plan made by the job service leads into the snapshot of the job.",
        "An FBX has no place for the ORM map and for drawing on both sides: two_sided says it here."};
    return {std::move(report), std::move(written), pass};
}

} // namespace

Family material_family() {
    return {{{"material.merge", 1, {"manifest"},
              {integer_parameter("threads", "--threads", 0, 1024, 0, "Worker threads of the packer; 0 uses every hardware thread")},
              {"material", "writes_outputs", "read_only_sources", "requires_tree_snapshot", "native_worker_process"}, true,
              "Several pieces and materials as one mesh with one material, from a uzasset.material-merge/1 document: the UV islands of all levels of detail "
              "packed into one sheet, one skeleton by the names of the bones, weights and points unchanged. Out: <name>.fbx and <name>_LOD<n>.fbx for the game, "
              "and <name>.merge-plan.json with its meshes, from which UzPainter paints the one set of maps; what cannot be merged stays a material of its own, with the reason",
              {"json"}, &manifest_tree}},
            &run_merge};
}

} // namespace uzasset::ops
