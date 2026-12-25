#include "uzasset/fbx_read.hpp"

#include <ufbx.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace uzasset::fbx {
namespace {

constexpr double kDegrees = 57.295779513082320876798154814105;

std::string text(const ufbx_string& s) { return {s.data, s.length}; }

Mat4 row_major(const ufbx_matrix& m) {
    return {m.m00, m.m01, m.m02, m.m03, m.m10, m.m11, m.m12, m.m13, m.m20, m.m21, m.m22, m.m23, 0, 0, 0, 1};
}

// The turn from the axes of the file to those of the scene: right becomes +X, up +Z, and the front looks toward -Y.
Mat4 turn_of(const ufbx_coordinate_axes& axes) {
    Mat4 out{};
    out[15] = 1;
    const auto row = [&](std::size_t r, ufbx_coordinate_axis axis, double sign) {
        if (axis < UFBX_COORDINATE_AXIS_POSITIVE_X || axis > UFBX_COORDINATE_AXIS_NEGATIVE_Z) throw std::invalid_argument("FBX: the file does not say its axes");
        out[r * 4 + static_cast<std::size_t>(axis) / 2] = axis % 2 ? -sign : sign;
    };
    row(0, axes.right, 1);
    row(1, axes.front, -1);
    row(2, axes.up, 1);
    const double size = out[0] * (out[5] * out[10] - out[6] * out[9]) - out[1] * (out[4] * out[10] - out[6] * out[8]) + out[2] * (out[4] * out[9] - out[5] * out[8]);
    if (size < 0.5) throw std::invalid_argument("FBX: a left-handed file is not read");
    return out;
}

// Splits a matrix into a rotation with a translation and its scale (the lengths of its columns).
Double3 take_scale(Mat4& m) {
    Double3 s{};
    for (std::size_t c = 0; c < 3; ++c) {
        s[c] = std::sqrt(m[c] * m[c] + m[4 + c] * m[4 + c] + m[8 + c] * m[8 + c]);
        for (std::size_t r = 0; r < 3; ++r) m[r * 4 + c] /= s[c];
    }
    return s;
}

Double4 quaternion(const Mat4& m) {
    // The largest of the four is found first: no division by a small number.
    const double trace = m[0] + m[5] + m[10];
    const double q[4] = {1 + m[0] - m[5] - m[10], 1 + m[5] - m[0] - m[10], 1 + m[10] - m[0] - m[5], 1 + trace};
    const std::size_t k = static_cast<std::size_t>(std::max_element(q, q + 4) - q);
    const double s = std::sqrt(q[k]) * 2;
    if (k == 3) return {(m[9] - m[6]) / s, (m[2] - m[8]) / s, (m[4] - m[1]) / s, s / 4};
    if (k == 0) return {s / 4, (m[1] + m[4]) / s, (m[2] + m[8]) / s, (m[9] - m[6]) / s};
    if (k == 1) return {(m[1] + m[4]) / s, s / 4, (m[6] + m[9]) / s, (m[2] - m[8]) / s};
    return {(m[2] + m[8]) / s, (m[6] + m[9]) / s, s / 4, (m[4] - m[1]) / s};
}

double place_mm(const Mat4& a, const Mat4& b) { return std::sqrt((a[3] - b[3]) * (a[3] - b[3]) + (a[7] - b[7]) * (a[7] - b[7]) + (a[11] - b[11]) * (a[11] - b[11])) * 1000; }

// The angle between two rotations from the size of their difference: exact for very small angles too.
double turn_deg(const Mat4& a, const Mat4& b) {
    double sum = 0;
    for (std::size_t r = 0; r < 3; ++r)
        for (std::size_t c = 0; c < 3; ++c) sum += (a[r * 4 + c] - b[r * 4 + c]) * (a[r * 4 + c] - b[r * 4 + c]);
    return 2 * std::asin(std::min(1.0, std::sqrt(sum / 8))) * kDegrees;
}

double angle_deg(const Double3& a, const Double3& b) {
    const Double3 c{a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
    return std::atan2(std::sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]), a[0] * b[0] + a[1] * b[1] + a[2] * b[2]) * kDegrees;
}

const char* kind_of(const ufbx_node* n) {
    return n->mesh ? "mesh" : n->bone ? "bone" : n->camera ? "camera" : n->light ? "light" : n->attrib_type == UFBX_ELEMENT_EMPTY ? "null" : "plain";
}

struct Loaded {
    std::unique_ptr<ufbx_scene, decltype(&ufbx_free_scene)> scene{nullptr, &ufbx_free_scene};
    double unit{};
    Mat4 turn{};
    std::vector<const ufbx_node*> bones;
    std::unordered_map<const ufbx_node*, int> index;

    // From the world of the file (its axes, its unit) to the world of the scene (Z-up, metres).
    Mat4 to_scene(const Mat4& m) const {
        Mat4 out = multiply(turn, m);
        for (const std::size_t i : {3, 7, 11}) out[i] *= unit;
        return out;
    }
    Mat4 world(const ufbx_matrix& m) const { return to_scene(row_major(m)); }
};

Material read_material(const ufbx_material* m) {
    Material out;
    out.name = text(m->name);
    const auto rgb = [](const ufbx_material_map& map) { return Double3{map.value_vec3.x, map.value_vec3.y, map.value_vec3.z}; };
    out.base_color = rgb(m->fbx.diffuse_color);
    out.emissive_color = rgb(m->fbx.emission_color);
    out.emissive_factor = m->fbx.emission_factor.value_real;
    out.metallic = m->fbx.reflection_factor.value_real;
    out.roughness = std::clamp(1 - std::sqrt(std::max(0.0, m->fbx.specular_exponent.value_real) / 100), 0.0, 1.0);
    for (std::size_t i = 0; i < m->textures.count; ++i) {
        const ufbx_material_texture& t = m->textures.data[i];
        const std::string property = text(t.material_prop);
        std::string file = text(t.texture->relative_filename);
        file = file.substr(file.find_last_of("/\\") + 1);
        if (property == "DiffuseColor") out.base_color_map = file;
        if (property == "EmissiveColor") out.emissive_map = file;
        if (property == "NormalMap") out.normal_map = file;
    }
    return out;
}

Mesh read_mesh(const Loaded& in, const ufbx_node* node, Scene& scene, std::unordered_map<const ufbx_material*, std::uint32_t>& materials) {
    const ufbx_mesh* m = node->mesh;
    Mesh out;
    out.name = text(m->name);
    out.node = text(node->name);
    Mat4 world = in.world(node->geometry_to_world);
    for (std::size_t i = 0; i < 12; ++i)
        if (i % 4 != 3) world[i] *= in.unit;  // points are in the unit of the file too
    const auto point = [&](const ufbx_vec3& v) {
        return Double3{world[0] * v.x + world[1] * v.y + world[2] * v.z + world[3], world[4] * v.x + world[5] * v.y + world[6] * v.z + world[7],
                       world[8] * v.x + world[9] * v.y + world[10] * v.z + world[11]};
    };
    // Directions along the surface follow the matrix; normals follow its cofactors, which differ under an uneven scale.
    // Their length is of no matter: direction() makes it 1.
    const Mat4& along = world;
    Mat4 across{};
    for (std::size_t r = 0; r < 3; ++r)
        for (std::size_t c = 0; c < 3; ++c) {
            const std::size_t p = (r + 1) % 3, q = (r + 2) % 3, u = (c + 1) % 3, w = (c + 2) % 3;
            across[r * 4 + c] = world[p * 4 + u] * world[q * 4 + w] - world[p * 4 + w] * world[q * 4 + u];
        }
    if (world[0] * across[0] + world[1] * across[1] + world[2] * across[2] < 0) throw std::invalid_argument("FBX: object " + out.node + " is mirrored");
    const auto direction = [](const Mat4& turn, const ufbx_vec3& v) {
        const Double3 d{turn[0] * v.x + turn[1] * v.y + turn[2] * v.z, turn[4] * v.x + turn[5] * v.y + turn[6] * v.z, turn[8] * v.x + turn[9] * v.y + turn[10] * v.z};
        const double n = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        return n > 0 ? Double3{d[0] / n, d[1] / n, d[2] / n} : d;
    };
    for (std::size_t v = 0; v < m->num_vertices; ++v) out.positions.push_back(point(m->vertices.data[v]));
    out.face_offsets.push_back(0);
    for (std::size_t f = 0; f < m->num_faces; ++f) {
        const ufbx_face face = m->faces.data[f];
        if (face.index_begin != out.corners.size()) throw std::invalid_argument("FBX: the polygons of " + out.name + " are not stored one after the other");
        for (std::uint32_t c = 0; c < face.num_indices; ++c) out.corners.push_back(m->vertex_indices.data[face.index_begin + c]);
        out.face_offsets.push_back(static_cast<std::uint32_t>(out.corners.size()));
    }
    const std::size_t corners = out.corners.size();
    if (m->vertex_normal.exists)
        for (std::size_t c = 0; c < corners; ++c) out.corner_normals.push_back(direction(across, ufbx_get_vertex_vec3(&m->vertex_normal, c)));
    if (m->vertex_tangent.exists && m->vertex_bitangent.exists && m->vertex_normal.exists)
        for (std::size_t c = 0; c < corners; ++c) {
            const Double3 t = direction(along, ufbx_get_vertex_vec3(&m->vertex_tangent, c)), b = direction(along, ufbx_get_vertex_vec3(&m->vertex_bitangent, c));
            const Double3& n = out.corner_normals[c];
            const double side = (n[1] * t[2] - n[2] * t[1]) * b[0] + (n[2] * t[0] - n[0] * t[2]) * b[1] + (n[0] * t[1] - n[1] * t[0]) * b[2];
            out.corner_tangents.push_back({t[0], t[1], t[2], side < 0 ? -1.0 : 1.0});
        }
    for (std::size_t i = 0; i < m->uv_sets.count; ++i) {
        const ufbx_uv_set& set = m->uv_sets.data[i];
        UvLayer layer{set.name.length ? text(set.name) : "UVMap", {}};
        for (std::size_t c = 0; c < corners; ++c) {
            const ufbx_vec2 v = ufbx_get_vertex_vec2(&set.vertex_uv, c);
            layer.values.push_back({v.x, v.y});
        }
        out.uv_layers.push_back(std::move(layer));
    }
    for (std::size_t i = 0; i < m->color_sets.count; ++i) {
        const ufbx_color_set& set = m->color_sets.data[i];
        ColorLayer layer{set.name.length ? text(set.name) : "Color", {}};
        for (std::size_t c = 0; c < corners; ++c) {
            const ufbx_vec4 v = ufbx_get_vertex_vec4(&set.vertex_color, c);
            layer.values.push_back({v.x, v.y, v.z, v.w});
        }
        out.color_layers.push_back(std::move(layer));
    }
    std::vector<std::uint32_t> slots;  // of the file; two that hold one material become one
    for (std::size_t i = 0; i < node->materials.count; ++i) {
        const auto [it, fresh] = materials.try_emplace(node->materials.data[i], static_cast<std::uint32_t>(scene.materials.size()));
        if (fresh) scene.materials.push_back(read_material(node->materials.data[i]));
        const auto have = std::find(out.materials.begin(), out.materials.end(), it->second);
        slots.push_back(static_cast<std::uint32_t>(have - out.materials.begin()));
        if (have == out.materials.end()) out.materials.push_back(it->second);
    }
    if (!slots.empty())
        for (std::size_t f = 0; f < m->face_material.count; ++f) {
            const std::uint32_t slot = m->face_material.data[f];
            if (slot >= slots.size()) throw std::invalid_argument("FBX: a polygon of " + out.name + " names a slot that does not exist");
            out.face_materials.push_back(slots[slot]);
        }
    for (std::size_t f = 0; f < m->face_smoothing.count; ++f) out.face_smooth.push_back(m->face_smoothing.data[f] ? 1 : 0);
    if (m->skin_deformers.count) {
        std::vector<std::vector<SkinWeight>> held(m->num_vertices);
        const ufbx_skin_deformer* skin = m->skin_deformers.data[0];
        for (std::size_t k = 0; k < skin->clusters.count; ++k) {
            const ufbx_skin_cluster* cluster = skin->clusters.data[k];
            if (!cluster->bone_node) continue;
            const auto bone = static_cast<std::uint32_t>(in.index.at(cluster->bone_node));
            for (std::size_t w = 0; w < cluster->num_weights; ++w) {
                if (cluster->vertices.data[w] >= held.size()) throw std::invalid_argument("FBX: a weight of " + out.name + " names a vertex that does not exist");
                held[cluster->vertices.data[w]].push_back({bone, cluster->weights.data[w]});
            }
        }
        Skin s;
        s.offsets.push_back(0);
        for (const auto& row : held) {
            s.weights.insert(s.weights.end(), row.begin(), row.end());
            s.offsets.push_back(static_cast<std::uint32_t>(s.weights.size()));
        }
        out.skin = std::move(s);
    }
    return out;
}

} // namespace

File read_fbx(std::string_view bytes, int samples_per_frame) {
    Loaded in;
    ufbx_load_opts options{};
    options.ignore_missing_external_files = true;
    ufbx_error error{};
    in.scene.reset(ufbx_load_memory(bytes.data(), bytes.size(), &options, &error));
    if (!in.scene) {
        char why[1024];
        ufbx_format_error(why, sizeof(why), &error);
        throw std::invalid_argument(std::string("FBX refused by ufbx: ") + why);
    }
    const ufbx_scene& s = *in.scene;
    in.turn = turn_of(s.settings.axes);
    in.unit = s.settings.unit_meters;
    if (!(in.unit > 0)) throw std::invalid_argument("FBX: the file does not say its unit");

    File out;
    FileFacts& facts = out.facts;
    facts.creator = text(s.metadata.creator);
    facts.version = s.metadata.version;
    facts.unit_metres = in.unit;
    facts.fps = s.settings.frames_per_second;
    for (std::size_t i = 0; i < s.root_node->children.count; ++i) facts.top_nodes.push_back(text(s.root_node->children.data[i]->name) + " (" + kind_of(s.root_node->children.data[i]) + ")");
    for (std::size_t i = 0; i < s.metadata.warnings.count; ++i) facts.warnings.push_back(text(s.metadata.warnings.data[i].description));

    // A bone is what the file calls one, and whatever else holds vertices.
    std::unordered_set<const ufbx_node*> holds;
    for (std::size_t i = 0; i < s.skin_clusters.count; ++i)
        if (s.skin_clusters.data[i]->bone_node) holds.insert(s.skin_clusters.data[i]->bone_node);
    const auto is_bone = [&](const ufbx_node* n) { return n->bone || holds.count(n); };
    const std::function<void(const ufbx_node*)> walk = [&](const ufbx_node* n) {
        if (is_bone(n)) {
            in.index[n] = static_cast<int>(in.bones.size());
            in.bones.push_back(n);
        }
        for (std::size_t i = 0; i < n->children.count; ++i) walk(n->children.data[i]);
    };
    walk(s.root_node);
    for (const ufbx_node* n : in.bones) {
        Mat4 rest = in.world(n->node_to_world);
        const Double3 scale = take_scale(rest);
        rest = nearest_rotation(rest);  // the axes of a stored bone may lean toward each other by a rounding
        for (const double v : scale) facts.rest_scale = std::max(facts.rest_scale, std::abs(v - 1));
        const ufbx_node* above = n->parent;  // nodes that are no bones may lie in between
        while (above && !in.index.count(above)) above = above->parent;
        out.scene.bones.push_back({text(n->name), above ? in.index.at(above) : -1, rest});
    }
    for (std::size_t i = 0; i < s.skin_clusters.count; ++i) {
        const ufbx_skin_cluster* c = s.skin_clusters.data[i];
        if (!c->bone_node) continue;
        Mat4 bind = in.world(c->bind_to_world);
        take_scale(bind);
        bind = nearest_rotation(bind);
        const Mat4& rest = out.scene.bones[static_cast<std::size_t>(in.index.at(c->bone_node))].rest;
        facts.bind_place_mm = std::max(facts.bind_place_mm, place_mm(bind, rest));
        facts.bind_turn_deg = std::max(facts.bind_turn_deg, turn_deg(bind, rest));
    }
    std::unordered_map<const ufbx_material*, std::uint32_t> materials;
    for (std::size_t i = 0; i < s.nodes.count; ++i) {
        const ufbx_node* n = s.nodes.data[i];
        if (!n->mesh) continue;
        if (!n->mesh->num_vertices || !n->mesh->num_faces) {
            facts.not_read.push_back("mesh without polygons: " + text(n->name));
            continue;
        }
        if (n->mesh->skin_deformers.count > 1) facts.not_read.push_back("a second set of weights: " + text(n->name));
        for (std::size_t k = 0; k < n->mesh->blend_deformers.count; ++k)
            facts.not_read.push_back(std::to_string(n->mesh->blend_deformers.data[k]->channels.count) + " blend shapes: " + text(n->name));
        out.scene.meshes.push_back(read_mesh(in, n, out.scene, materials));
        facts.edges[text(n->name)] = n->mesh->num_edges;
    }
    for (const Mesh& m : out.scene.meshes)
        if (out.scene.name.empty()) out.scene.name = m.node;

    for (const auto& [count, what] : {std::pair{s.cameras.count, "cameras"}, {s.lights.count, "lights"}, {s.lod_groups.count, "groups of levels of detail (their meshes are read)"},
                                      {s.nurbs_curves.count + s.nurbs_surfaces.count + s.line_curves.count, "curves and curved surfaces"}, {s.cache_deformers.count, "vertex caches"}})
        if (count) facts.not_read.push_back(std::to_string(count) + " " + what);

    for (std::size_t i = 0; i < s.anim_curves.count; ++i) {
        const ufbx_keyframe_list& keys = s.anim_curves.data[i]->keyframes;
        std::vector<double> times;
        for (std::size_t k = 0; k < keys.count; ++k) {
            times.push_back(keys.data[k].time);
            const double frame = keys.data[k].time * facts.fps;
            facts.keys_off_frames += std::abs(frame - std::round(frame)) > 1e-3;
        }
        if (i == 0) facts.key_times = times;
        else if (times != facts.key_times) facts.keys_differ = true;
    }
    facts.curves = s.anim_curves.count;
    if (facts.keys_differ) facts.key_times.clear();
    for (std::size_t i = 0; i < s.anim_stacks.count; ++i) {
        const ufbx_anim_stack* stack = s.anim_stacks.data[i];
        for (std::size_t l = 0; l < stack->layers.count; ++l) {
            const ufbx_anim_layer* layer = stack->layers.data[l];
            const ufbx_element* before = nullptr;
            for (std::size_t p = 0; p < layer->anim_props.count; ++p) {
                if (layer->anim_props.data[p].element != before) ++facts.animated_nodes;
                before = layer->anim_props.data[p].element;
            }
        }
        if (in.bones.empty()) continue;
        Clip clip;
        clip.name = text(stack->name);
        facts.clip_starts.push_back(stack->time_begin);
        clip.fps = facts.fps * samples_per_frame;
        clip.frames = static_cast<std::uint32_t>(std::llround((stack->time_end - stack->time_begin) * clip.fps));
        for (std::uint32_t k = 0; k <= clip.frames; ++k) {
            const double t = stack->time_begin + k / clip.fps;
            for (const ufbx_node* bone : in.bones) {
                // Up to the next bone, or to the world: a skeleton may hang on nodes that are no bones.
                Mat4 local = compose({}, {0, 0, 0, 1}, {1, 1, 1});
                const ufbx_node* n = bone;
                do {
                    const ufbx_transform part = ufbx_evaluate_transform(stack->anim, n, t);
                    local = multiply(row_major(ufbx_transform_to_matrix(&part)), local);
                    n = n->parent;
                } while (n && !in.index.count(n));
                if (!n) local = in.to_scene(local);
                else
                    for (const std::size_t i : {3, 7, 11}) local[i] *= in.unit;
                clip.scale.push_back(take_scale(local));
                clip.translation.push_back({local[3], local[7], local[11]});
                clip.rotation.push_back(quaternion(local));
            }
        }
        out.scene.clips.push_back(std::move(clip));
    }
    return out;
}

void Difference::at_least(const char* kind, double value) {
    double& v = largest[kind];
    v = std::max(v, value);
}

namespace {

std::vector<Mat4> clip_worlds(const Scene& s, const Clip& c, std::size_t key) {
    std::vector<Mat4> out;
    for (std::size_t b = 0; b < s.bones.size(); ++b) {
        const std::size_t at = key * s.bones.size() + b;
        const Mat4 local = compose(c.translation[at], c.rotation[at], c.scale.empty() ? Double3{1, 1, 1} : c.scale[at]);
        out.push_back(s.bones[b].parent < 0 ? local : multiply(out[static_cast<std::size_t>(s.bones[b].parent)], local));
    }
    return out;
}

Double3 normal_at(const Mesh& m, std::size_t corner) {
    Double3 n = m.vertex_normals.empty() ? m.corner_normals[corner] : m.vertex_normals[m.corners[corner]];
    return n;
}

void compare_meshes(const Scene& sa, const Scene& sb, const Mesh& a, const Mesh& b, const std::vector<std::size_t>& bone_b, Difference& d) {
    const auto differ = [&](const std::string& what) { d.unequal.push_back(a.node + ": " + what); };
    if (a.name != b.name) differ("the mesh is called '" + a.name + "' and '" + b.name + "'");
    if (a.positions.size() != b.positions.size() || a.corners != b.corners || a.face_offsets != b.face_offsets) {
        differ("vertices, polygons or the order of the corners (" + std::to_string(a.positions.size()) + "/" + std::to_string(b.positions.size()) + " vertices, " + std::to_string(a.face_count()) + "/" +
               std::to_string(b.face_count()) + " polygons)");
        return;  // nothing after this could be laid side by side
    }
    d.at_least("position_mm", 0);
    for (std::size_t v = 0; v < a.positions.size(); ++v) {
        double sum = 0;
        for (std::size_t i = 0; i < 3; ++i) sum += (a.positions[v][i] - b.positions[v][i]) * (a.positions[v][i] - b.positions[v][i]);
        d.at_least("position_mm", std::sqrt(sum) * 1000);
    }
    const bool na = !a.corner_normals.empty() || !a.vertex_normals.empty(), nb = !b.corner_normals.empty() || !b.vertex_normals.empty();
    if (na != nb) differ("only one has normals");
    if (na && nb)
        for (std::size_t c = 0; c < a.corners.size(); ++c) d.at_least("normal_deg", angle_deg(normal_at(a, c), normal_at(b, c)));
    if (a.corner_tangents.empty() != b.corner_tangents.empty()) differ("only one has tangents");
    if (!a.corner_tangents.empty() && !b.corner_tangents.empty()) {
        std::size_t sides = 0;
        for (std::size_t c = 0; c < a.corners.size(); ++c) {
            const Double4 &p = a.corner_tangents[c], &q = b.corner_tangents[c];
            d.at_least("tangent_deg", angle_deg({p[0], p[1], p[2]}, {q[0], q[1], q[2]}));
            sides += (p[3] < 0) != (q[3] < 0);
        }
        if (sides) differ("the side of the tangent on " + std::to_string(sides) + " corners");
    }
    const auto layers = [&](const auto& x, const auto& y, const char* what, const char* kind) {
        if (x.size() != y.size()) {
            differ(std::to_string(x.size()) + " and " + std::to_string(y.size()) + " " + what);
            return;
        }
        for (std::size_t i = 0; i < x.size(); ++i) {
            if (x[i].name != y[i].name) differ(std::string(what) + ": '" + x[i].name + "' and '" + y[i].name + "'");
            for (std::size_t c = 0; c < x[i].values.size(); ++c)
                for (std::size_t k = 0; k < x[i].values[c].size(); ++k) d.at_least(kind, std::abs(x[i].values[c][k] - y[i].values[c][k]));
        }
    };
    layers(a.uv_layers, b.uv_layers, "UV layers", "uv");
    layers(a.color_layers, b.color_layers, "colour layers", "color");

    if (a.materials.size() != b.materials.size()) differ(std::to_string(a.materials.size()) + " and " + std::to_string(b.materials.size()) + " material slots");
    for (std::size_t i = 0; i < std::min(a.materials.size(), b.materials.size()); ++i) {
        const Material &p = sa.materials[a.materials[i]], &q = sb.materials[b.materials[i]];
        if (p.name != q.name) differ("slot " + std::to_string(i) + " is '" + p.name + "' and '" + q.name + "'");
        if (p.base_color_map != q.base_color_map || p.emissive_map != q.emissive_map || p.normal_map != q.normal_map) differ("the maps of " + p.name);
        for (std::size_t k = 0; k < 3; ++k) {
            d.at_least("material", std::abs(p.base_color[k] - q.base_color[k]));
            d.at_least("material", std::abs(p.emissive_color[k] - q.emissive_color[k]));
        }
        d.at_least("material", std::abs(p.emissive_factor - q.emissive_factor));
        d.at_least("material", std::abs(p.roughness - q.roughness));
        d.at_least("material", std::abs(p.metallic - q.metallic));
    }
    const auto slot = [](const Mesh& m, std::size_t f) { return m.face_materials.empty() ? 0u : m.face_materials[f]; };
    std::size_t slots = 0, smooth = 0;
    for (std::size_t f = 0; f < a.face_count(); ++f) {
        slots += slot(a, f) != slot(b, f);
        if (!a.face_smooth.empty() && !b.face_smooth.empty()) smooth += a.face_smooth[f] != b.face_smooth[f];
    }
    if (slots) differ("the material of " + std::to_string(slots) + " polygons");
    if (smooth) differ("the smooth flag of " + std::to_string(smooth) + " polygons");
    if (a.face_smooth.empty() != b.face_smooth.empty()) differ("only one says which polygons are smooth");

    if (a.skin.has_value() != b.skin.has_value()) differ("only one has weights");
    if (a.skin && b.skin) {
        d.at_least("weight", 0);
        std::size_t vertices = 0;
        for (std::size_t v = 0; v < a.positions.size(); ++v) {
            const auto row = [](const Skin& s, std::size_t i, const std::vector<std::size_t>* to) {
                std::map<std::size_t, double> out;
                for (std::uint32_t k = s.offsets[i]; k < s.offsets[i + 1]; ++k)
                    if (s.weights[k].weight > 0) out[to ? (*to)[s.weights[k].bone] : s.weights[k].bone] += s.weights[k].weight;
                return out;
            };
            const auto p = row(*a.skin, v, nullptr), q = row(*b.skin, v, &bone_b);
            bool same = p.size() == q.size();
            for (const auto& [bone, w] : p) {
                const auto it = q.find(bone);
                same = same && it != q.end();
                d.at_least("weight", std::abs(w - (it == q.end() ? 0 : it->second)));
            }
            vertices += !same;
        }
        if (vertices) differ("the bones that hold " + std::to_string(vertices) + " vertices");
    }
}

} // namespace

Difference compare_scenes(const Scene& a, const Scene& b, bool clips_only) {
    Difference d;
    std::vector<std::size_t> bone_b;  // the bone of `a` with the name of each bone of `b`
    std::unordered_map<std::string, std::size_t> by_name;
    for (std::size_t i = 0; i < a.bones.size(); ++i) by_name[a.bones[i].name] = i;
    for (const Bone& bone : b.bones) {
        const auto it = by_name.find(bone.name);
        if (it == by_name.end()) d.unequal.push_back("bone '" + bone.name + "' is only in the second");
        bone_b.push_back(it == by_name.end() ? a.bones.size() : it->second);
    }
    if (a.bones.size() != b.bones.size()) d.unequal.push_back(std::to_string(a.bones.size()) + " and " + std::to_string(b.bones.size()) + " bones");
    if (!d.unequal.empty()) return d;
    for (std::size_t i = 0; i < b.bones.size(); ++i) {
        const Bone &q = b.bones[i], &p = a.bones[bone_b[i]];
        d.bones_moved += bone_b[i] != i;
        const std::string pp = p.parent < 0 ? "" : a.bones[static_cast<std::size_t>(p.parent)].name, qp = q.parent < 0 ? "" : b.bones[static_cast<std::size_t>(q.parent)].name;
        if (pp != qp) d.unequal.push_back("bone '" + p.name + "' hangs on '" + pp + "' and '" + qp + "'");
        if (!clips_only) {
            d.at_least("bone_place_mm", place_mm(p.rest, q.rest));
            d.at_least("bone_turn_deg", turn_deg(p.rest, q.rest));
        }
    }
    if (!clips_only) {
        if (a.meshes.size() != b.meshes.size()) d.unequal.push_back(std::to_string(a.meshes.size()) + " and " + std::to_string(b.meshes.size()) + " meshes");
        for (const Mesh& m : a.meshes) {
            const auto it = std::find_if(b.meshes.begin(), b.meshes.end(), [&](const Mesh& x) { return x.node == m.node; });
            if (it == b.meshes.end()) d.unequal.push_back("object '" + m.node + "' is only in the first");
            else compare_meshes(a, b, m, *it, bone_b, d);
        }
    }
    if (a.clips.size() != b.clips.size()) d.unequal.push_back(std::to_string(a.clips.size()) + " and " + std::to_string(b.clips.size()) + " clips");
    for (std::size_t i = 0; i < std::min(a.clips.size(), b.clips.size()); ++i) {
        const Clip &p = a.clips[i], &q = b.clips[i];
        if (p.name != q.name) d.unequal.push_back("the clip is called '" + p.name + "' and '" + q.name + "'");
        if (p.frames != q.frames || std::abs(p.fps - q.fps) > 1e-6) {
            d.unequal.push_back("clip " + p.name + ": " + std::to_string(p.frames) + " frames at " + std::to_string(p.fps) + " and " + std::to_string(q.frames) + " at " + std::to_string(q.fps));
            continue;
        }
        for (std::size_t k = 0; k <= p.frames; ++k) {
            const auto x = clip_worlds(a, p, k), y = clip_worlds(b, q, k);
            for (std::size_t n = 0; n < y.size(); ++n) {
                Mat4 u = x[bone_b[n]], v = y[n];
                const Double3 su = take_scale(u), sv = take_scale(v);
                for (std::size_t c = 0; c < 3; ++c) d.at_least("clip_scale", std::abs(su[c] - sv[c]));
                d.at_least("clip_place_mm", place_mm(u, v));
                d.at_least("clip_turn_deg", turn_deg(u, v));
            }
        }
    }
    return d;
}

double compare_motion(const Scene& body_a, const Scene& a, const Scene& body_b, const Scene& b, std::size_t clip) {
    const auto poses = [&](const Scene& body, const Scene& moving, std::size_t key) {
        std::unordered_map<std::string, std::size_t> by_name;
        for (std::size_t i = 0; i < moving.bones.size(); ++i) by_name[moving.bones[i].name] = i;
        const auto world = clip_worlds(moving, moving.clips.at(clip), key);
        std::vector<Mat4> out;
        for (const Bone& bone : body.bones) out.push_back(multiply(world.at(by_name.at(bone.name)), inverse_rigid(bone.rest)));
        return out;
    };
    const auto placed = [](const Mesh& m, const std::vector<Mat4>& pose, std::size_t v) {
        Double3 out{};
        const Double3& p = m.positions[v];
        double sum = 0;
        for (std::uint32_t k = m.skin->offsets[v]; k < m.skin->offsets[v + 1]; ++k) sum += m.skin->weights[k].weight;
        for (std::uint32_t k = m.skin->offsets[v]; k < m.skin->offsets[v + 1]; ++k) {
            const Mat4& t = pose[m.skin->weights[k].bone];
            for (std::size_t r = 0; r < 3; ++r) out[r] += m.skin->weights[k].weight / sum * (t[r * 4] * p[0] + t[r * 4 + 1] * p[1] + t[r * 4 + 2] * p[2] + t[r * 4 + 3]);
        }
        return out;
    };
    const std::uint32_t frames = a.clips.at(clip).frames;
    if (frames != b.clips.at(clip).frames || body_a.meshes.size() != body_b.meshes.size()) throw std::invalid_argument("The two clips or bodies do not match");
    double worst = 0;
    for (std::size_t k = 0; k <= frames; ++k) {
        const auto x = poses(body_a, a, k), y = poses(body_b, b, k);
        for (std::size_t i = 0; i < body_a.meshes.size(); ++i) {
            const Mesh &p = body_a.meshes[i], &q = body_b.meshes[i];
            if (!p.skin || !q.skin) continue;
            if (p.positions.size() != q.positions.size()) throw std::invalid_argument("The two bodies do not match");
            for (std::size_t v = 0; v < p.positions.size(); ++v) {
                const Double3 u = placed(p, x, v), w = placed(q, y, v);
                worst = std::max(worst, (u[0] - w[0]) * (u[0] - w[0]) + (u[1] - w[1]) * (u[1] - w[1]) + (u[2] - w[2]) * (u[2] - w[2]));
            }
        }
    }
    return std::sqrt(worst) * 1000;
}

} // namespace uzasset::fbx
