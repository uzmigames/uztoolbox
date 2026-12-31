#include "uzasset/material_merge.hpp"

#include "uzasset/fbx_write.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <set>
#include <stdexcept>

namespace uzasset::material {
namespace {

using fbx::Double2;
using fbx::Double3;
using fbx::Mesh;
using fbx::Scene;

constexpr std::uint32_t kNone = std::numeric_limits<std::uint32_t>::max();
constexpr double kUvSlack = 1e-5;  // how far a UV may lie outside 0 to 1 and still count as rounding

[[noreturn]] void refuse(const std::string& what) { throw std::invalid_argument(what); }

const Scene& level_of(const Piece& piece, std::size_t level) { return piece.levels[std::min(level, piece.levels.size() - 1)]; }

std::uint32_t slot_of(const Mesh& m, std::size_t face) { return m.face_materials.empty() ? 0 : m.face_materials[face]; }

Slot named(const Piece& piece, const std::string& slot) {
    const auto it = piece.slots.find(slot);
    return it == piece.slots.end() ? Slot{slot, slot} : it->second;
}

Double3 normal_of(const Mesh& m, std::size_t corner) { return m.corner_normals.empty() ? m.vertex_normals[m.corners[corner]] : m.corner_normals[corner]; }

double uv_area(const std::array<Double2, 3>& t) {
    return 0.5 * ((t[1][0] - t[0][0]) * (t[2][1] - t[0][1]) - (t[2][0] - t[0][0]) * (t[1][1] - t[0][1]));
}

double surface_cm2(const Mesh& m, std::size_t face) {
    const Double3 &a = m.positions[m.corners[face * 3]], &b = m.positions[m.corners[face * 3 + 1]], &c = m.positions[m.corners[face * 3 + 2]];
    const Double3 u{b[0] - a[0], b[1] - a[1], b[2] - a[2]}, v{c[0] - a[0], c[1] - a[1], c[2] - a[2]};
    return 0.5 * std::hypot(u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]) * 1e4;
}

void check_mesh(const Mesh& m, const std::string& at) {
    if (!m.morphs.empty()) refuse(at + " has blend shapes, which would be lost");
    for (std::size_t f = 0; f < m.face_count(); ++f)
        if (m.face_offsets[f + 1] - m.face_offsets[f] != 3) refuse(at + " has polygons that are not triangles: cut them first, as the bake of its maps did");
    if (m.corner_normals.empty() && m.vertex_normals.empty()) refuse(at + " has no normals");
    if (m.uv_layers.empty()) refuse(at + " has no UV");
    if (m.materials.empty()) refuse(at + " has no material");
}

// The bones of every piece and level, one for each name.
struct Skeleton {
    std::vector<fbx::Bone> bones;
    std::map<std::string, std::uint32_t> places;
    std::map<std::string, std::string> from;

    void add(const Scene& scene, const std::string& piece) {
        for (const fbx::Bone& bone : scene.bones) {
            const std::string parent = bone.parent < 0 ? std::string() : scene.bones[static_cast<std::size_t>(bone.parent)].name;
            const auto [it, fresh] = places.try_emplace(bone.name, static_cast<std::uint32_t>(bones.size()));
            if (fresh) {
                bones.push_back(bone);
                bones.back().parent = bone.parent < 0 ? -1 : static_cast<int>(places.at(parent));
                from[bone.name] = piece;
                continue;
            }
            fbx::Bone& known = bones[it->second];
            const std::string both = "Bone '" + bone.name + "' of '" + from[bone.name] + "' and '" + piece + "'";
            const std::string other = known.parent < 0 ? std::string() : bones[static_cast<std::size_t>(known.parent)].name;
            if (other != parent) refuse(both + " hangs on '" + other + "' and on '" + parent + "'");
            for (std::size_t k = 0; k < 12; ++k) {
                const double apart = std::abs(known.rest[k] - bone.rest[k]);
                if (k % 4 == 3 ? apart * 1000 > kRestPlaceMm : apart > kRestTurn) refuse(both + " stands at two places at rest");
            }
            known.deform = known.deform || bone.deform;
        }
    }
};

struct Face {
    std::uint32_t mesh{}, face{};
};

// The triangles of one level that come from one piece, material and region, in the order of the file.
struct Group {
    std::size_t piece{};
    Slot slot;
    std::vector<Face> faces;
};

std::vector<Group> groups_of(const std::vector<Piece>& pieces, std::size_t level) {
    std::vector<Group> out;
    for (std::size_t p = 0; p < pieces.size(); ++p) {
        const Scene& scene = level_of(pieces[p], level);
        std::map<std::pair<std::string, std::string>, std::size_t> places;
        for (std::uint32_t i = 0; i < scene.meshes.size(); ++i) {
            const Mesh& m = scene.meshes[i];
            std::vector<std::size_t> of_slot;
            for (const std::uint32_t material : m.materials) {
                const Slot slot = named(pieces[p], scene.materials[material].name);
                const auto [it, fresh] = places.try_emplace({slot.material, slot.region}, out.size());
                if (fresh) out.push_back({p, slot, {}});
                of_slot.push_back(it->second);
            }
            for (std::uint32_t f = 0; f < m.face_count(); ++f) out[of_slot[slot_of(m, f)]].faces.push_back({i, f});
        }
    }
    std::erase_if(out, [](const Group& g) { return g.faces.empty(); });
    return out;
}

// One mesh out of the triangles of several.
struct Builder {
    const std::vector<Piece>& pieces;
    std::size_t level;
    const Skeleton& skeleton;
    bool skinned;
    Mesh mesh;
    std::vector<std::vector<std::vector<std::uint32_t>>> places;  // piece, mesh, vertex

    Builder(const std::vector<Piece>& all, std::size_t l, const Skeleton& bones, bool skin) : pieces(all), level(l), skeleton(bones), skinned(skin) {
        for (const Piece& piece : pieces) {
            auto& of_piece = places.emplace_back();
            for (const Mesh& m : level_of(piece, level).meshes) {
                of_piece.emplace_back(m.positions.size(), kNone);
                for (const auto& layer : m.color_layers)
                    if (std::none_of(mesh.color_layers.begin(), mesh.color_layers.end(), [&](const auto& x) { return x.name == layer.name; })) mesh.color_layers.push_back({layer.name, {}});
            }
        }
        mesh.face_offsets.push_back(0);
        mesh.uv_layers = {{kNewUv, {}}, {kOldUv, {}}};
        if (skinned) mesh.skin = fbx::Skin{{0}, {}};
    }

    void add_vertices(const Group& group) {
        const Scene& scene = level_of(pieces[group.piece], level);
        std::vector<std::vector<bool>> used(scene.meshes.size());
        for (const Face& f : group.faces) {
            const Mesh& m = scene.meshes[f.mesh];
            if (used[f.mesh].empty()) used[f.mesh].resize(m.positions.size());
            for (std::size_t c = 0; c < 3; ++c) used[f.mesh][m.corners[f.face * std::size_t(3) + c]] = true;
        }
        for (std::size_t i = 0; i < used.size(); ++i)
            for (std::size_t v = 0; v < used[i].size(); ++v) {
                std::uint32_t& place = places[group.piece][i][v];
                if (!used[i][v] || place != kNone) continue;
                const Mesh& m = scene.meshes[i];
                place = static_cast<std::uint32_t>(mesh.positions.size());
                mesh.positions.push_back(m.positions[v]);
                if (!skinned) continue;
                for (std::uint32_t k = m.skin->offsets[v]; k < m.skin->offsets[v + 1]; ++k)
                    mesh.skin->weights.push_back({skeleton.places.at(scene.bones[m.skin->weights[k].bone].name), m.skin->weights[k].weight});
                mesh.skin->offsets.push_back(static_cast<std::uint32_t>(mesh.skin->weights.size()));
            }
    }

    // `slot`: of the new mesh. The first layer gets the old UV too, until the new one is known.
    void add_faces(const Group& group, std::uint32_t slot) {
        const Scene& scene = level_of(pieces[group.piece], level);
        for (const Face& f : group.faces) {
            const Mesh& m = scene.meshes[f.mesh];
            for (std::size_t c = f.face * std::size_t(3); c < f.face * std::size_t(3) + 3; ++c) {
                mesh.corners.push_back(places[group.piece][f.mesh][m.corners[c]]);
                mesh.corner_normals.push_back(normal_of(m, c));
                for (auto& layer : mesh.uv_layers) layer.values.push_back(m.uv_layers.front().values[c]);
                for (auto& layer : mesh.color_layers) {
                    const auto it = std::find_if(m.color_layers.begin(), m.color_layers.end(), [&](const auto& x) { return x.name == layer.name; });
                    layer.values.push_back(it == m.color_layers.end() ? fbx::Double4{1, 1, 1, 1} : it->values[c]);
                }
            }
            mesh.face_offsets.push_back(static_cast<std::uint32_t>(mesh.corners.size()));
            mesh.face_materials.push_back(slot);
            mesh.face_smooth.push_back(m.face_smooth.empty() ? std::uint8_t(1) : m.face_smooth[f.face]);
        }
    }
};

void cut(Mesh& m, std::size_t faces, std::size_t vertices) {
    const std::size_t corners = faces * 3;
    m.positions.resize(vertices);
    m.face_offsets.resize(faces + 1);
    m.corners.resize(corners);
    m.corner_normals.resize(corners);
    for (auto& layer : m.uv_layers) layer.values.resize(corners);
    for (auto& layer : m.color_layers) layer.values.resize(corners);
    m.face_materials.resize(faces);
    m.face_smooth.resize(faces);
    if (m.skin) {
        m.skin->offsets.resize(vertices + 1);
        m.skin->weights.resize(m.skin->offsets.back());
    }
}

std::string file_name(const std::string& path) { return path.substr(path.find_last_of("/\\") + 1); }

// The share of the sheet that a triangle touches; refuses two clusters on one texel. Shares nothing with the packer.
double raster(const std::vector<std::array<Double2, 3>>& triangles, const std::vector<std::uint32_t>& cluster, std::uint32_t sheet) {
    std::vector<std::uint32_t> owner(std::size_t(sheet) * sheet, kNone);
    std::size_t covered = 0;
    for (std::size_t t = 0; t < triangles.size(); ++t) {
        std::array<Double2, 3> p = triangles[t];
        if (uv_area(p) < 0) std::swap(p[1], p[2]);
        std::array<double, 4> box{p[0][0], p[0][1], p[0][0], p[0][1]};
        for (const Double2& q : p) box = {std::min(box[0], q[0]), std::min(box[1], q[1]), std::max(box[2], q[0]), std::max(box[3], q[1])};
        if (!(box[0] >= 0 && box[1] >= 0 && box[2] <= sheet && box[3] <= sheet)) throw std::runtime_error("The packer laid a triangle outside the sheet");
        const auto texel_at = [&](double v) { return std::min(sheet - 1, static_cast<std::uint32_t>(v)); };
        for (std::uint32_t y = texel_at(box[1]); y <= texel_at(box[3]); ++y)
            for (std::uint32_t x = texel_at(box[0]); x <= texel_at(box[2]); ++x) {
                bool touches = true;
                for (std::size_t e = 0; e < 3 && touches; ++e) {
                    const Double2 &a = p[e], &b = p[(e + 1) % 3];
                    const double nx = a[1] - b[1], ny = b[0] - a[0];  // inward
                    touches = nx * (x + (nx > 0 ? 1.0 : 0.0) - a[0]) + ny * (y + (ny > 0 ? 1.0 : 0.0) - a[1]) >= 0;
                }
                if (!touches) continue;
                std::uint32_t& texel = owner[std::size_t(y) * sheet + x];
                if (texel == kNone) ++covered;
                else if (texel != cluster[t]) throw std::runtime_error("The packer laid two islands on texel " + std::to_string(x) + ", " + std::to_string(y));
                texel = cluster[t];
            }
    }
    return double(covered) / (double(sheet) * sheet);
}

Double2 placed(const Double2& old, const uv::PackPlacement& place) {
    const double x = old[0] * place.scale, y = old[1] * place.scale;
    switch (place.quarter_turns & 3) {
        case 1: return {-y + place.dx, x + place.dy};
        case 2: return {-x + place.dx, -y + place.dy};
        case 3: return {y + place.dx, -x + place.dy};
        default: return {x + place.dx, y + place.dy};
    }
}

} // namespace

Merged merge(const std::vector<Piece>& pieces, const std::map<std::string, Material>& given, const Options& options, const Packer& packer) {
    if (pieces.empty()) refuse("There is no piece to merge");
    Merged out;
    std::map<std::string, Material> materials = given;
    std::size_t levels = 0;
    for (const Piece& piece : pieces) {
        if (piece.levels.empty()) refuse("'" + piece.id + "' has no levels");
        levels = std::max(levels, piece.levels.size());
    }

    // What can be merged, and what each material is.
    Skeleton skeleton;
    std::size_t skinned = 0, meshes = 0;
    std::set<std::string> one_side, two_sides;
    for (const Piece& piece : pieces) {
        if (piece.levels.size() < levels) out.warnings.push_back("'" + piece.id + "' has " + std::to_string(piece.levels.size()) + " of " + std::to_string(levels) + " levels; its last one is repeated");
        std::set<std::string> found;
        for (std::size_t l = 0; l < piece.levels.size(); ++l) {
            const Scene& scene = piece.levels[l];
            const std::string at = "'" + piece.id + "', level " + std::to_string(l);
            if (scene.meshes.empty()) refuse(at + " has no mesh");
            if (!scene.clips.empty()) out.warnings.push_back(at + ": the clips of the file are not carried over");
            bool weights = false;
            for (const Mesh& m : scene.meshes) {
                check_mesh(m, at + ", mesh '" + m.name + "'");
                if (m.uv_layers.size() > 1) out.warnings.push_back(at + ", mesh '" + m.name + "': only the first of " + std::to_string(m.uv_layers.size()) + " UV layers is carried over");
                ++meshes;
                skinned += m.skin.has_value();
                weights = weights || m.skin.has_value();
                for (const std::uint32_t slot : m.materials) {
                    const fbx::Material& material = scene.materials[slot];
                    found.insert(material.name);
                    const std::string name = named(piece, material.name).material;
                    const auto it = materials.find(name);
                    if (it == materials.end()) refuse(at + ": slot '" + material.name + "' has the material '" + name + "', and there is no entry for it");
                    if (it->second.leave_out.empty() && material.alpha_cutoff && !it->second.opaque) it->second.leave_out = "alpha mask in the file";
                    (material.two_sided ? two_sides : one_side).insert(name);
                }
            }
            if (weights) skeleton.add(scene, piece.id);
        }
        for (const auto& [slot, target] : piece.slots)
            if (!found.count(slot)) refuse("'" + piece.id + "' has no slot '" + slot + "'");
    }
    if (skinned != 0 && skinned != meshes) refuse("Some meshes have weights and some have none: bind the stiff ones to a bone first");
    std::vector<std::vector<Group>> groups;
    for (std::size_t l = 0; l < levels; ++l) groups.push_back(groups_of(pieces, l));
    for (auto& [name, material] : materials) {
        if (material.drop && material.leave_out.empty()) material.leave_out = "the caller drops it";
        if (!material.leave_out.empty() || material.bake_repeat) continue;
        double low = 0, high = 1;
        for (std::size_t l = 0; l < levels; ++l)
            for (const Group& g : groups[l]) {
                if (g.slot.material != name) continue;
                for (const Face& f : g.faces)
                    for (std::size_t c = 0; c < 3; ++c)
                        for (const double v : level_of(pieces[g.piece], l).meshes[f.mesh].uv_layers.front().values[f.face * std::size_t(3) + c]) low = std::min(low, v), high = std::max(high, v);
            }
        if (low < -kUvSlack || high > 1 + kUvSlack)
            material.leave_out = "its UV leaves the sheet, from " + std::to_string(low) + " to " + std::to_string(high) + "; \"address\": \"repeat\" with \"bake_repeat\": true writes the repeats out";
    }
    const auto merged = [&](const Group& g) { return materials.at(g.slot.material).leave_out.empty(); };
    std::set<std::pair<std::string, std::string>> told;
    for (const auto& level : groups)
        for (const Group& g : level) {
            const Material& material = materials.at(g.slot.material);
            if (merged(g)) {
                if (material.width == 0 || material.height == 0) refuse("Material '" + g.slot.material + "' has no size");
            } else if (told.insert({pieces[g.piece].id, g.slot.material}).second)
                out.left_out.push_back({pieces[g.piece].id, g.slot.material, material.leave_out, material.drop});
        }

    // What the packer sees: the old texels of all levels, one source for each material and weight.
    struct Sum {
        double texels{}, surface{};
        std::size_t level{}, triangles{};
        std::uint32_t source{};
    };
    std::vector<uv::PackTriangle> triangles;
    std::vector<uv::PackSource> sources;
    std::vector<Sum> source_sums;
    std::map<std::pair<std::string, double>, std::uint32_t> source_places;
    std::vector<std::pair<std::size_t, std::string>> part_order;
    std::map<std::pair<std::size_t, std::string>, Sum> part_sums;
    for (std::size_t l = 0; l < levels; ++l)
        for (const Group& g : groups[l]) {
            if (!merged(g)) continue;
            const Material& material = materials.at(g.slot.material);
            const auto [source, fresh_source] = source_places.try_emplace({g.slot.material, pieces[g.piece].weight}, static_cast<std::uint32_t>(sources.size()));
            if (fresh_source) {
                sources.push_back({0, pieces[g.piece].weight});
                source_sums.push_back({0, 0, l, 0, source->second});
            }
            const auto [part, fresh_part] = part_sums.try_emplace({g.piece, g.slot.material}, Sum{0, 0, l, 0, source->second});
            if (fresh_part) part_order.push_back(part->first);
            for (const Face& f : g.faces) {
                const Mesh& m = level_of(pieces[g.piece], l).meshes[f.mesh];
                uv::PackTriangle t{{}, source->second};
                for (std::size_t c = 0; c < 3; ++c) {
                    const Double2& at = m.uv_layers.front().values[f.face * std::size_t(3) + c];
                    t.uv[c] = {at[0] * material.width, at[1] * material.height};
                }
                const double texels = std::abs(uv_area(t.uv)), surface = surface_cm2(m, f.face);
                for (Sum* sum : {&source_sums[source->second], &part->second})
                    if (sum->level == l) sum->texels += texels, sum->surface += surface, ++sum->triangles;
                triangles.push_back(t);
            }
        }
    if (triangles.empty()) refuse("Every material is left out: nothing to merge");
    for (const auto& [key, at] : source_places) {
        const Sum& sum = source_sums[at];
        if (!(sum.texels > 0 && sum.surface > 0)) refuse("Material '" + key.first + "' has no surface or no area in its UV");
        sources[at].texels_per_cm = std::sqrt(sum.texels / sum.surface);
    }

    const auto began = std::chrono::steady_clock::now();
    const uv::PackResult pack = packer(triangles, sources, {options.sheet, options.gutter, options.threads});
    out.pack_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
    out.clusters = pack.placement.size();
    if (pack.cluster_of_triangle.size() != triangles.size() || pack.source_scale.size() != sources.size()) throw std::runtime_error("The packer gave another number of triangles or sources back");
    std::vector<std::array<Double2, 3>> laid(triangles.size());
    std::vector<std::uint32_t> cluster_source(pack.placement.size(), kNone);
    for (std::size_t t = 0; t < triangles.size(); ++t) {
        const std::uint32_t cluster = pack.cluster_of_triangle[t], source = triangles[t].source;
        const uv::PackPlacement& place = pack.placement.at(cluster);
        if (cluster_source[cluster] == kNone) cluster_source[cluster] = source;
        if (cluster_source[cluster] != source) throw std::runtime_error("The packer put two materials into one cluster");
        if (!(place.scale > 0 && place.scale <= 1 + 1e-9) || std::abs(place.scale - pack.source_scale[source]) > 1e-9)
            throw std::runtime_error("The packer gave a cluster another scale than its material, or a larger one than 1");
        for (std::size_t c = 0; c < 3; ++c) laid[t][c] = placed(triangles[t].uv[c], place);
    }
    out.covered = raster(laid, pack.cluster_of_triangle, options.sheet);
    std::set<std::string> merged_materials;
    for (const auto& key : part_order) {
        const Sum& sum = part_sums.at(key);
        Part part{pieces[key.first].id, key.second, sum.triangles, sum.surface, sum.surface > 0 ? std::sqrt(sum.texels / sum.surface) : 0, 0, 0};
        part.texels_per_cm_after = part.texels_per_cm * pack.source_scale[sum.source];
        part.clusters = static_cast<std::size_t>(std::count(cluster_source.begin(), cluster_source.end(), sum.source));
        out.parts.push_back(std::move(part));
        merged_materials.insert(key.second);
    }

    // The meshes.
    const auto among = [&](const std::set<std::string>& names) { return std::any_of(names.begin(), names.end(), [&](const std::string& n) { return merged_materials.count(n) != 0; }); };
    out.two_sided = among(two_sides);
    if (out.two_sided && among(one_side)) out.warnings.push_back("Some materials are drawn on both sides and some on one: the merged one is drawn on both");
    std::size_t next = 0;
    for (std::size_t l = 0; l < levels; ++l) {
        Level level;
        Builder b(pieces, l, skeleton, skinned != 0);
        for (const Group& g : groups[l])
            if (merged(g)) {
                b.add_vertices(g);
                level.ranges.push_back({b.mesh.face_count(), g.faces.size(), g.slot.material, pieces[g.piece].id, g.slot.region});
                b.add_faces(g, 0);
            }
        if (level.ranges.empty()) refuse("Level " + std::to_string(l) + " has nothing to merge");
        const std::size_t faces = b.mesh.face_count(), vertices = b.mesh.positions.size();
        for (std::size_t f = 0; f < faces; ++f, ++next)
            for (std::size_t c = 0; c < 3; ++c) b.mesh.uv_layers[0].values[f * 3 + c] = {laid[next][c][0] / options.sheet, laid[next][c][1] / options.sheet};
        b.mesh.name = b.mesh.node = options.name + (l == 0 ? std::string() : "_LOD" + std::to_string(l));
        b.mesh.materials = {0};
        fbx::Material one;
        one.name = options.name;
        one.two_sided = out.two_sided;
        level.plan.name = b.mesh.node;
        level.plan.materials = {one};
        level.plan.bones = skeleton.bones;
        level.delivery = level.plan;
        level.plan.meshes = {b.mesh};
        auto& slots = level.delivery.materials;
        for (const Group& g : groups[l]) {
            if (merged(g) || materials.at(g.slot.material).drop) continue;
            // A part that is left out keeps a slot for its material, whatever piece it comes from.
            auto known = std::find_if(slots.begin() + 1, slots.end(), [&](const fbx::Material& m) { return m.name == g.slot.material; });
            const auto slot = static_cast<std::uint32_t>(known - slots.begin());
            if (known == slots.end()) {
                if (g.slot.material == options.name) refuse("The merged material would have the name of one that is left out: '" + options.name + "'");
                const Scene& scene = level_of(pieces[g.piece], l);
                const Mesh& m = scene.meshes[g.faces.front().mesh];
                fbx::Material own = scene.materials[m.materials[slot_of(m, g.faces.front().face)]];
                own.name = g.slot.material;
                for (std::string* map : {&own.base_color_map, &own.emissive_map, &own.normal_map, &own.orm_map}) *map = file_name(*map);
                slots.push_back(std::move(own));
                b.mesh.materials.push_back(slot);
            }
            b.add_vertices(g);
            level.left_out.push_back({b.mesh.face_count(), g.faces.size(), g.slot.material, pieces[g.piece].id, g.slot.region});
            b.add_faces(g, slot);
        }
        b.mesh.uv_layers.pop_back();
        level.delivery.meshes = {std::move(b.mesh)};
        cut(level.plan.meshes[0], faces, vertices);
        fbx::add_tangents(level.plan);
        fbx::add_tangents(level.delivery);
        out.levels.push_back(std::move(level));
    }
    return out;
}

std::vector<std::string> compare(const std::vector<Piece>& pieces, const std::map<std::string, Material>& materials, const Merged& merged,
                                 const Options& options, std::size_t level, const Scene& written, bool plan) {
    const Level& of = merged.levels.at(level);
    if (written.meshes.size() != 1) return {"the file has " + std::to_string(written.meshes.size()) + " meshes instead of one"};
    const Mesh& w = written.meshes[0];
    if (w.uv_layers.size() != (plan ? 2u : 1u)) return {"the file has " + std::to_string(w.uv_layers.size()) + " UV layers"};
    std::vector<std::string> wrong;
    std::size_t total = 0;
    const auto check = [&](const Range& range, bool left_out) {
        const auto piece = std::find_if(pieces.begin(), pieces.end(), [&](const Piece& p) { return p.id == range.piece; });
        const auto part = std::find_if(merged.parts.begin(), merged.parts.end(), [&](const Part& p) { return p.piece == range.piece && p.material == range.material; });
        const double scale = left_out || part->texels_per_cm <= 0 ? 0 : part->texels_per_cm_after / part->texels_per_cm;
        const Scene& scene = level_of(*piece, level);
        const Material& material = materials.at(range.material);
        std::map<std::string, std::size_t> bad;
        std::size_t next = range.first;
        if (range.first != total) ++bad["does not begin where the last one ends"];
        for (const Mesh& m : scene.meshes)
            for (std::size_t f = 0; f < m.face_count(); ++f) {
                const Slot slot = named(*piece, scene.materials[m.materials[slot_of(m, f)]].name);
                if (slot.material != range.material || slot.region != range.region) continue;
                const std::size_t to = next++;
                if (to >= w.face_count() || to >= range.first + range.count) continue;
                if (written.materials[w.materials[slot_of(w, to)]].name != (left_out ? range.material : options.name)) ++bad["is on the wrong material"];
                std::array<Double2, 3> before{}, after{};
                for (std::size_t c = 0; c < 3; ++c) {
                    const std::size_t a = f * 3 + c, b = to * 3 + c;
                    const std::uint32_t va = m.corners[a], vb = w.corners[b];
                    const Double3 &p = m.positions[va], &q = w.positions[vb], n = normal_of(m, a), k = normal_of(w, b);
                    if (std::hypot(p[0] - q[0], p[1] - q[1], p[2] - q[2]) > 1e-6) ++bad["has a point that moved"];
                    const double ln = std::hypot(n[0], n[1], n[2]), lk = std::hypot(k[0], k[1], k[2]);
                    if (ln > 0 && !(std::hypot(n[0] / ln - k[0] / lk, n[1] / ln - k[1] / lk, n[2] / ln - k[2] / lk) < 2e-5)) ++bad["has a normal that turned"];
                    const Double2 &uv = m.uv_layers[0].values[a], &now = w.uv_layers[0].values[b];
                    if (left_out || plan) {
                        const Double2& kept = left_out ? now : w.uv_layers[1].values[b];
                        if (std::hypot(uv[0] - kept[0], uv[1] - kept[1]) > 1e-9) ++bad["has an old UV that changed"];
                    }
                    before[c] = {uv[0] * material.width, uv[1] * material.height};
                    after[c] = {now[0] * options.sheet, now[1] * options.sheet};
                    if (m.skin) {
                        std::map<std::string, double> weights;
                        for (std::uint32_t i = m.skin->offsets[va]; i < m.skin->offsets[va + 1]; ++i) weights[scene.bones[m.skin->weights[i].bone].name] += m.skin->weights[i].weight;
                        if (w.skin)
                            for (std::uint32_t i = w.skin->offsets[vb]; i < w.skin->offsets[vb + 1]; ++i) weights[written.bones[w.skin->weights[i].bone].name] -= w.skin->weights[i].weight;
                        if (std::any_of(weights.begin(), weights.end(), [](const auto& x) { return std::abs(x.second) > 1e-9; })) ++bad["has a weight that changed"];
                    }
                    for (const auto& layer : m.color_layers) {
                        const auto it = std::find_if(w.color_layers.begin(), w.color_layers.end(), [&](const auto& x) { return x.name == layer.name; });
                        bool same = it != w.color_layers.end();
                        for (std::size_t i = 0; same && i < 4; ++i) same = std::abs(it->values[b][i] - layer.values[a][i]) < 1e-9;
                        if (!same) ++bad["has a colour that changed"];
                    }
                }
                if (left_out) continue;
                for (std::size_t c = 0; c < 3; ++c) {
                    const Double2 &p = before[c], &q = before[(c + 1) % 3], &x = after[c], &y = after[(c + 1) % 3];
                    if (std::abs(std::hypot(p[0] - q[0], p[1] - q[1]) * scale - std::hypot(x[0] - y[0], x[1] - y[1])) > 1e-3) ++bad["has a new UV of another scale"];
                }
                if (std::abs(uv_area(before) * scale * scale - uv_area(after)) > 0.05) ++bad["has a new UV that is mirrored or bent"];
            }
        if (next != range.first + range.count) ++bad["has " + std::to_string(range.count) + " triangles, and the source " + std::to_string(next - range.first)];
        for (const auto& [what, count] : bad) wrong.push_back("'" + range.piece + "', '" + range.material + "', '" + range.region + "' " + what + " (" + std::to_string(count) + ")");
        total = range.first + range.count;
    };
    for (const Range& range : of.ranges) check(range, false);
    if (!plan)
        for (const Range& range : of.left_out) check(range, true);
    if (total != w.face_count()) wrong.push_back("the ranges cover " + std::to_string(total) + " of " + std::to_string(w.face_count()) + " triangles");
    return wrong;
}

} // namespace uzasset::material
