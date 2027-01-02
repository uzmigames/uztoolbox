#include "uzasset/delivery.hpp"

#include <mikktspace.h>

#include <cstring>
#include <map>
#include <set>
#include <thread>

#include "uzasset/assembly.hpp"

#include <spng.h>

#ifdef _WIN32
#include <windows.h>
#else
#include "uzasset/posix.hpp"

#include <cstdlib>
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <unordered_map>

namespace uzasset::delivery {
namespace {

using Json = nlohmann::json;

[[noreturn]] void reject(const std::string& what) { throw std::invalid_argument(what); }

bool valid_name(const std::string& s) {
    if (s.empty() || s.size() > 128) return false;
    return std::all_of(s.begin(), s.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' ||
               c == '-';
    });
}

bool valid_sha256(const std::string& s) {
    return s.size() == 64 && std::all_of(s.begin(), s.end(), [](char c) {
               return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
           });
}

bool finite(const Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

// ---- Matrices (row-major, column vectors) ----

using rig::Mat4;

Mat4 multiply(const Mat4& a, const Mat4& b) {
    Mat4 r{};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) {
            double s = 0.0;
            for (int k = 0; k < 4; ++k) s += a[static_cast<std::size_t>(i * 4 + k)] * b[static_cast<std::size_t>(k * 4 + j)];
            r[static_cast<std::size_t>(i * 4 + j)] = s;
        }
    return r;
}

Vec3 apply_point(const Mat4& m, const Vec3& p) {
    return {m[0] * p.x + m[1] * p.y + m[2] * p.z + m[3], m[4] * p.x + m[5] * p.y + m[6] * p.z + m[7],
            m[8] * p.x + m[9] * p.y + m[10] * p.z + m[11]};
}

Vec3 apply_direction(const Mat4& m, const Vec3& d) {
    return {m[0] * d.x + m[1] * d.y + m[2] * d.z, m[4] * d.x + m[5] * d.y + m[6] * d.z,
            m[8] * d.x + m[9] * d.y + m[10] * d.z};
}

// A rigid transform inverts as [R^T, -R^T t].
Mat4 rigid_inverse(const Mat4& m) {
    Mat4 r = rig::kIdentity;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) r[static_cast<std::size_t>(i * 4 + j)] = m[static_cast<std::size_t>(j * 4 + i)];
    for (int i = 0; i < 3; ++i)
        r[static_cast<std::size_t>(i * 4 + 3)] = -(r[static_cast<std::size_t>(i * 4)] * m[3] +
                                                  r[static_cast<std::size_t>(i * 4 + 1)] * m[7] +
                                                  r[static_cast<std::size_t>(i * 4 + 2)] * m[11]);
    return r;
}

void check_rigid(const Mat4& m, const std::string& what) {
    for (double v : m)
        if (!std::isfinite(v)) reject(what + " is not finite");
    if (m[12] != 0.0 || m[13] != 0.0 || m[14] != 0.0 || m[15] != 1.0) reject(what + " is not affine");
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            double dot = 0.0;
            for (int k = 0; k < 3; ++k) dot += m[static_cast<std::size_t>(i * 4 + k)] * m[static_cast<std::size_t>(j * 4 + k)];
            if (std::abs(dot - (i == j ? 1.0 : 0.0)) > 1e-9) reject(what + " is not rigid (rotation and translation only)");
        }
    const double det = m[0] * (m[5] * m[10] - m[6] * m[9]) - m[1] * (m[4] * m[10] - m[6] * m[8]) +
                       m[2] * (m[4] * m[9] - m[5] * m[8]);
    if (det <= 0.0) reject(what + " is mirrored");
}

// The basis change the writer applies to positions: blender_z_up maps (x, y, z) to (x, z, -y).
Mat4 basis_matrix(SourceBasis basis) {
    if (basis == SourceBasis::gltf_y_up) return rig::kIdentity;
    return {1, 0, 0, 0, 0, 0, 1, 0, 0, -1, 0, 0, 0, 0, 0, 1};
}

Mat4 to_file_basis(const Mat4& m, SourceBasis basis) {
    const Mat4 c = basis_matrix(basis);
    return multiply(multiply(c, m), rigid_inverse(c));
}

// glTF column-major from row-major.
std::array<double, 16> column_major(const Mat4& m) {
    std::array<double, 16> r{};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) r[static_cast<std::size_t>(j * 4 + i)] = m[static_cast<std::size_t>(i * 4 + j)];
    return r;
}

std::array<double, 4> quaternion_xyzw(const Mat4& m) {
    const double trace = m[0] + m[5] + m[10];
    double w, x, y, z;
    if (trace > 0.0) {
        const double s = std::sqrt(trace + 1.0) * 2.0;
        w = 0.25 * s;
        x = (m[9] - m[6]) / s;
        y = (m[2] - m[8]) / s;
        z = (m[4] - m[1]) / s;
    } else if (m[0] > m[5] && m[0] > m[10]) {
        const double s = std::sqrt(1.0 + m[0] - m[5] - m[10]) * 2.0;
        w = (m[9] - m[6]) / s;
        x = 0.25 * s;
        y = (m[1] + m[4]) / s;
        z = (m[2] + m[8]) / s;
    } else if (m[5] > m[10]) {
        const double s = std::sqrt(1.0 + m[5] - m[0] - m[10]) * 2.0;
        w = (m[2] - m[8]) / s;
        x = (m[1] + m[4]) / s;
        y = 0.25 * s;
        z = (m[6] + m[9]) / s;
    } else {
        const double s = std::sqrt(1.0 + m[10] - m[0] - m[5]) * 2.0;
        w = (m[4] - m[1]) / s;
        x = (m[2] + m[8]) / s;
        y = (m[6] + m[9]) / s;
        z = 0.25 * s;
    }
    const double n = std::sqrt(w * w + x * x + y * y + z * z);
    return {x / n, y / n, z / n, w / n};
}

// Column-major TRS of a glTF node (translation, rotation xyzw, scale), composed in double.
std::array<double, 16> node_matrix(const Json& node) {
    if (node.contains("matrix")) {
        std::array<double, 16> r{};
        for (std::size_t i = 0; i < 16; ++i) r[i] = node["matrix"].at(i).get<double>();
        return r;
    }
    std::array<double, 3> t{0, 0, 0}, s{1, 1, 1};
    std::array<double, 4> q{0, 0, 0, 1};
    if (node.contains("translation"))
        for (std::size_t i = 0; i < 3; ++i) t[i] = node["translation"].at(i).get<double>();
    if (node.contains("rotation"))
        for (std::size_t i = 0; i < 4; ++i) q[i] = node["rotation"].at(i).get<double>();
    if (node.contains("scale"))
        for (std::size_t i = 0; i < 3; ++i) s[i] = node["scale"].at(i).get<double>();
    const double x = q[0], y = q[1], z = q[2], w = q[3];
    const Mat4 rot{1 - 2 * (y * y + z * z), 2 * (x * y - z * w),     2 * (x * z + y * w),     0,
                   2 * (x * y + z * w),     1 - 2 * (x * x + z * z), 2 * (y * z - x * w),     0,
                   2 * (x * z - y * w),     2 * (y * z + x * w),     1 - 2 * (x * x + y * y), 0,
                   0,                       0,                       0,                       1};
    Mat4 m = rot;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) m[static_cast<std::size_t>(i * 4 + j)] *= s[static_cast<std::size_t>(j)];
    m[3] = t[0];
    m[7] = t[1];
    m[11] = t[2];
    return column_major(m);
}

std::array<double, 16> multiply_column_major(const std::array<double, 16>& a, const std::array<double, 16>& b) {
    std::array<double, 16> r{};
    for (int col = 0; col < 4; ++col)
        for (int row = 0; row < 4; ++row) {
            double s = 0.0;
            for (int k = 0; k < 4; ++k)
                s += a[static_cast<std::size_t>(k * 4 + row)] * b[static_cast<std::size_t>(col * 4 + k)];
            r[static_cast<std::size_t>(col * 4 + row)] = s;
        }
    return r;
}

// ---- Canonical serialisation for hashes ----

struct Canon {
    std::string bytes;
    template <class T>
    void raw(const T& v) {
        const auto* p = reinterpret_cast<const char*>(&v);
        bytes.append(p, sizeof(T));
    }
    void u32(std::uint32_t v) { raw(v); }
    void u64(std::uint64_t v) { raw(v); }
    void f64(double v) { raw(v); }  // exact IEEE-754 bit pattern
    void str(const std::string& s) {
        u64(s.size());
        bytes += s;
    }
    void vec(const Vec3& v) {
        f64(v.x);
        f64(v.y);
        f64(v.z);
    }
};

std::string hex_float(double v) {
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%a", v);
    return buffer;
}

std::string png_hash(const std::string& png) { return png.empty() ? std::string("-") : assembly::sha256_hex(png); }

std::uint32_t domain_count(const IndexedMesh& mesh) {
    std::uint32_t count = 0;
    for (auto d : mesh.material_domain) count = std::max(count, d + 1);
    return count;
}

void check_piece_mesh(const Piece& piece) {
    const auto& m = piece.mesh;
    const std::string what = "piece " + piece.name;
    if (m.triangles.empty()) reject(what + " has no triangles");
    if (m.material_domain.size() != m.triangles.size()) reject(what + ": one material domain per triangle");
    if (m.corner_uv && m.corner_uv->size() != m.triangles.size()) reject(what + ": one corner UV triple per triangle");
    if (piece.corner_normals && piece.corner_normals->size() != m.triangles.size())
        reject(what + ": one corner normal triple per triangle");
    for (const auto& p : m.positions)
        if (!finite(p)) reject(what + " has a nonfinite position");
    for (const auto& t : m.triangles)
        for (auto i : t)
            if (i >= m.positions.size()) reject(what + " has a triangle index out of range");
    if (m.corner_uv)
        for (const auto& c : *m.corner_uv)
            for (const auto& uv : c)
                if (!std::isfinite(uv.x) || !std::isfinite(uv.y)) reject(what + " has a nonfinite UV");
    if (piece.corner_normals)
        for (const auto& c : *piece.corner_normals)
            for (const auto& n : c)
                if (!finite(n) || (n.x == 0.0 && n.y == 0.0 && n.z == 0.0)) reject(what + " has a zero or nonfinite normal");
    if (piece.materials.size() != domain_count(m))
        reject(what + ": " + std::to_string(piece.materials.size()) + " materials for " +
               std::to_string(domain_count(m)) + " material domains");
}

const rig::Bone* find_bone(const rig::Skeleton& skeleton, const std::string& name, int* index = nullptr) {
    for (std::size_t i = 0; i < skeleton.bones.size(); ++i)
        if (skeleton.bones[i].name == name) {
            if (index) *index = static_cast<int>(i);
            return &skeleton.bones[i];
        }
    return nullptr;
}

void check_delivery_skeleton(const rig::Skeleton& skeleton) {
    rig::SkeletonValidationOptions options;
    options.check_mirror = false;
    const auto issues = rig::validate_skeleton(skeleton, options);
    if (!issues.empty()) reject("delivery skeleton is invalid: " + issues.front().code + " " + issues.front().detail);
    if (std::none_of(skeleton.bones.begin(), skeleton.bones.end(), [](const rig::Bone& b) { return b.deform; }))
        reject("delivery skeleton has no deform bone");
}

// Piece bone index -> delivery bone index, after checking name, parent name and bind.
std::vector<int> bone_map(const Piece& piece, const rig::Skeleton& skeleton, double tolerance) {
    std::vector<int> map(piece.skeleton.bones.size(), -1);
    std::set<std::string> seen;
    for (std::size_t i = 0; i < piece.skeleton.bones.size(); ++i) {
        const auto& bone = piece.skeleton.bones[i];
        if (!seen.insert(bone.name).second) reject("piece " + piece.name + " names bone " + bone.name + " twice");
        int target = -1;
        const auto* other = find_bone(skeleton, bone.name, &target);
        if (!other) reject("piece " + piece.name + " bone " + bone.name + " is not in the delivery skeleton");
        const std::string parent =
            bone.parent < 0 || bone.parent >= static_cast<int>(piece.skeleton.bones.size())
                ? std::string()
                : piece.skeleton.bones[static_cast<std::size_t>(bone.parent)].name;
        if (bone.parent >= static_cast<int>(piece.skeleton.bones.size()))
            reject("piece " + piece.name + " bone " + bone.name + " has a bad parent");
        const std::string other_parent =
            other->parent < 0 ? std::string() : skeleton.bones[static_cast<std::size_t>(other->parent)].name;
        // A piece skeleton may omit ancestors; a stated parent must be the delivery parent.
        if (bone.parent >= 0 && parent != other_parent)
            reject("piece " + piece.name + " bone " + bone.name + " has parent " + parent + ", delivery has " +
                   other_parent);
        for (std::size_t k = 0; k < 16; ++k)
            if (!(std::abs(bone.bind[k] - other->bind[k]) <= tolerance))
                reject("piece " + piece.name + " bone " + bone.name + " bind differs from the delivery skeleton");
        map[i] = target;
    }
    return map;
}

rig::VertexWeights remap_weights(const Piece& piece, const rig::Skeleton& skeleton, const std::vector<int>& map) {
    if (piece.weights.size() != piece.mesh.positions.size())
        reject("piece " + piece.name + ": " + std::to_string(piece.weights.size()) + " weight lists for " +
               std::to_string(piece.mesh.positions.size()) + " positions");
    rig::VertexWeights out(piece.weights.size());
    for (std::size_t v = 0; v < piece.weights.size(); ++v) {
        const auto& list = piece.weights[v];
        if (list.empty() || list.size() > 8)
            reject("piece " + piece.name + " vertex " + std::to_string(v) + " has " + std::to_string(list.size()) +
                   " influences (1 to 8)");
        double sum = 0.0;
        for (const auto& inf : list) {
            if (inf.bone < 0 || inf.bone >= static_cast<int>(map.size()))
                reject("piece " + piece.name + " vertex " + std::to_string(v) + " names a missing bone");
            if (!std::isfinite(inf.weight) || inf.weight < 0.0)
                reject("piece " + piece.name + " vertex " + std::to_string(v) + " has a negative or nonfinite weight");
            const int target = map[static_cast<std::size_t>(inf.bone)];
            if (!skeleton.bones[static_cast<std::size_t>(target)].deform)
                reject("piece " + piece.name + " vertex " + std::to_string(v) + " is weighted to non-deform bone " +
                       skeleton.bones[static_cast<std::size_t>(target)].name);
            sum += inf.weight;
            out[v].push_back({target, inf.weight});
        }
        if (std::abs(sum - 1.0) > 1e-6)
            reject("piece " + piece.name + " vertex " + std::to_string(v) + " weights do not sum to 1");
    }
    return out;
}

} // namespace

// ---- 1.1 Consolidation --------------------------------------------------------------------------------------------

std::string material_descriptor(const GlbMaterial& m) {
    std::string d = "alpha=";
    d += alpha_mode_name(m.alpha_mode);
    if (m.alpha_mode == AlphaMode::mask) d += ";cutoff=" + hex_float(m.alpha_cutoff);
    d += ";double_sided=" + std::string(m.double_sided ? "1" : "0");
    d += ";base_color_factor=";
    for (std::size_t i = 0; i < 4; ++i) d += (i ? "," : "") + hex_float(m.base_color_factor[i]);
    d += ";metallic=" + hex_float(m.metallic_factor) + ";roughness=" + hex_float(m.roughness_factor);
    d += ";base_color=" + png_hash(m.base_color_png) + ";normal=" + png_hash(m.normal_png) + ";orm=" + png_hash(m.orm_png);
    return d;
}

std::string material_descriptor_sha256(const GlbMaterial& material) {
    return assembly::sha256_hex(material_descriptor(material));
}

std::string piece_content_sha256(const Piece& piece) {
    Canon c;
    c.str("uzasset.delivery-piece/1");
    c.str(piece.name);
    c.str(piece.source_sha256);
    for (double v : piece.placement) c.f64(v);
    const auto& m = piece.mesh;
    c.u64(m.positions.size());
    for (const auto& p : m.positions) c.vec(p);
    c.u64(m.triangles.size());
    for (std::size_t t = 0; t < m.triangles.size(); ++t) {
        for (auto i : m.triangles[t]) c.u32(i);
        c.u32(t < m.material_domain.size() ? m.material_domain[t] : 0xffffffffu);
    }
    c.u32(m.corner_uv ? 1u : 0u);
    if (m.corner_uv)
        for (const auto& tri : *m.corner_uv)
            for (const auto& uv : tri) {
                c.f64(uv.x);
                c.f64(uv.y);
            }
    c.u32(piece.corner_normals ? 1u : 0u);
    if (piece.corner_normals)
        for (const auto& tri : *piece.corner_normals)
            for (const auto& n : tri) c.vec(n);
    c.str(rig::skeleton_to_json(piece.skeleton));
    c.u64(piece.weights.size());
    for (const auto& list : piece.weights) {
        c.u64(list.size());
        for (const auto& inf : list) {
            c.u32(static_cast<std::uint32_t>(inf.bone));
            c.f64(inf.weight);
        }
    }
    c.u64(piece.materials.size());
    for (const auto& mat : piece.materials) {
        c.str(mat.name);
        c.str(material_descriptor(mat));
    }
    return assembly::sha256_hex(c.bytes);
}

Consolidated consolidate(const std::vector<Piece>& pieces, const rig::Skeleton& skeleton,
                         const ConsolidationOptions& options) {
    if (pieces.empty()) reject("consolidation needs at least one piece");
    if (!(options.bind_tolerance >= 0.0) || !std::isfinite(options.bind_tolerance)) reject("bad bind tolerance");
    check_delivery_skeleton(skeleton);
    std::set<std::string> names;
    const bool with_uv = pieces.front().mesh.corner_uv.has_value();
    const bool with_normals = pieces.front().corner_normals.has_value();
    for (const auto& piece : pieces) {
        if (!valid_name(piece.name)) reject("invalid piece name '" + piece.name + "'");
        if (!names.insert(piece.name).second) reject("duplicate piece name " + piece.name);
        if (!valid_sha256(piece.source_sha256)) reject("piece " + piece.name + " source_sha256 is not 64 lowercase hex");
        check_piece_mesh(piece);
        if (piece.mesh.corner_uv.has_value() != with_uv) reject("pieces mix meshes with and without UVs");
        if (piece.corner_normals.has_value() != with_normals) reject("pieces mix meshes with and without normals");
        check_rigid(piece.placement, "piece " + piece.name + " placement");
    }

    Consolidated out;
    if (with_uv) out.mesh.corner_uv.emplace();
    if (with_normals) out.corner_normals.emplace();
    std::map<std::string, std::uint32_t> by_descriptor;  // descriptor -> combined material
    std::map<std::string, std::string> descriptor_of_name;
    std::uint64_t positions = 0, triangles = 0;
    for (const auto& piece : pieces) {
        positions += piece.mesh.positions.size();
        triangles += piece.mesh.triangles.size();
    }
    if (positions >= 0xffffffffull || triangles >= 0xffffffffull) reject("combined mesh exceeds 2^32 - 1 elements");
    out.mesh.positions.reserve(positions);
    out.mesh.triangles.reserve(triangles);

    for (std::size_t pi = 0; pi < pieces.size(); ++pi) {
        const auto& piece = pieces[pi];
        const auto map = bone_map(piece, skeleton, options.bind_tolerance);
        auto weights = remap_weights(piece, skeleton, map);

        PieceLineage lineage;
        lineage.name = piece.name;
        lineage.source_sha256 = piece.source_sha256;
        lineage.content_sha256 = piece_content_sha256(piece);
        lineage.first_position = static_cast<std::uint32_t>(out.mesh.positions.size());
        lineage.positions = static_cast<std::uint32_t>(piece.mesh.positions.size());
        lineage.first_triangle = static_cast<std::uint32_t>(out.mesh.triangles.size());
        lineage.triangles = static_cast<std::uint32_t>(piece.mesh.triangles.size());

        for (std::size_t d = 0; d < piece.materials.size(); ++d) {
            const auto& material = piece.materials[d];
            const auto descriptor = material_descriptor(material);
            const auto named = descriptor_of_name.find(material.name);
            if (named != descriptor_of_name.end() && named->second != descriptor)
                reject("material name " + material.name + " is used by two distinct descriptors");
            descriptor_of_name.emplace(material.name, descriptor);
            auto [it, inserted] = by_descriptor.emplace(descriptor, static_cast<std::uint32_t>(out.materials.size()));
            if (inserted) {
                out.materials.push_back(material);
                out.material_lineage.push_back({material.name, assembly::sha256_hex(descriptor), {}});
            }
            out.material_lineage[it->second].sources.push_back(piece.name + "/" + std::to_string(d));
            lineage.material_map.push_back(it->second);
        }

        const auto base = lineage.first_position;
        for (const auto& p : piece.mesh.positions) out.mesh.positions.push_back(apply_point(piece.placement, p));
        for (auto& w : weights) out.weights.push_back(std::move(w));
        for (std::size_t t = 0; t < piece.mesh.triangles.size(); ++t) {
            const auto& tri = piece.mesh.triangles[t];
            out.mesh.triangles.push_back({tri[0] + base, tri[1] + base, tri[2] + base});
            out.mesh.material_domain.push_back(lineage.material_map[piece.mesh.material_domain[t]]);
            out.mesh.source_triangle.push_back(static_cast<std::uint32_t>(t));
            out.triangle_piece.push_back(static_cast<std::uint32_t>(pi));
            if (with_uv) out.mesh.corner_uv->push_back((*piece.mesh.corner_uv)[t]);
            if (with_normals) {
                std::array<Vec3, 3> n{};
                for (std::size_t k = 0; k < 3; ++k) n[k] = apply_direction(piece.placement, (*piece.corner_normals)[t][k]);
                out.corner_normals->push_back(n);
            }
        }
        out.pieces.push_back(std::move(lineage));
    }

    out.skeleton_sha256 = assembly::sha256_hex(rig::skeleton_to_json(skeleton));
    std::string chain = out.skeleton_sha256;
    for (const auto& p : out.pieces) chain += "\n" + p.name + " " + p.content_sha256;
    out.lineage_sha256 = assembly::sha256_hex(chain);
    return out;
}

nlohmann::json lineage_json(const Consolidated& combined) {
    Json pieces = Json::array();
    for (const auto& p : combined.pieces)
        pieces.push_back({{"name", p.name},
                          {"source_sha256", p.source_sha256},
                          {"content_sha256", p.content_sha256},
                          {"first_position", p.first_position},
                          {"positions", p.positions},
                          {"first_triangle", p.first_triangle},
                          {"triangles", p.triangles},
                          {"material_map", p.material_map}});
    Json materials = Json::array();
    for (const auto& m : combined.material_lineage)
        materials.push_back({{"name", m.name}, {"descriptor_sha256", m.descriptor_sha256}, {"sources", m.sources}});
    return {{"schema", "uzasset.delivery-lineage/1"},
            {"skeleton_sha256", combined.skeleton_sha256},
            {"lineage_sha256", combined.lineage_sha256},
            {"pieces", pieces},
            {"materials", materials}};
}

LineageCheck check_lineage(const nlohmann::json& lineage, const std::vector<Piece>& pieces,
                           const rig::Skeleton& skeleton) {
    std::vector<std::pair<std::string, std::string>> recorded;  // name, content hash
    std::string recorded_skeleton;
    try {
        if (lineage.at("schema").get<std::string>() != "uzasset.delivery-lineage/1") reject("unknown lineage schema");
        recorded_skeleton = lineage.at("skeleton_sha256").get<std::string>();
        for (const auto& p : lineage.at("pieces"))
            recorded.emplace_back(p.at("name").get<std::string>(), p.at("content_sha256").get<std::string>());
    } catch (const nlohmann::json::exception& e) {
        reject(std::string("malformed delivery lineage: ") + e.what());
    }
    LineageCheck check;
    check.skeleton_changed = recorded_skeleton != assembly::sha256_hex(rig::skeleton_to_json(skeleton));
    std::map<std::string, std::string> now;
    std::vector<std::string> now_order;
    for (const auto& piece : pieces) {
        now[piece.name] = piece_content_sha256(piece);
        now_order.push_back(piece.name);
    }
    std::vector<std::string> recorded_order;
    std::set<std::string> recorded_names;
    for (const auto& [name, hash] : recorded) {
        recorded_order.push_back(name);
        recorded_names.insert(name);
        const auto it = now.find(name);
        if (it == now.end()) check.missing.push_back(name);
        else if (it->second != hash) check.changed.push_back(name);
    }
    for (const auto& name : now_order)
        if (!recorded_names.count(name)) check.added.push_back(name);
    check.order_changed = check.missing.empty() && check.added.empty() && recorded_order != now_order;
    check.current = !check.skeleton_changed && check.changed.empty() && check.missing.empty() && check.added.empty() &&
                    !check.order_changed;
    return check;
}

// ---- 1.2 Delivery textures ----------------------------------------------------------------------------------------

namespace {

struct Pixels {
    std::uint32_t width{}, height{};
    int channels{};  // 3 or 4
    std::vector<double> values;  // normalised to [0, 1], row-major, interleaved
};

Pixels decode_png(std::string_view png) {
    const auto info = inspect_png(png);
    if (info.color_type != 2 && info.color_type != 6) reject("delivery textures are RGB or RGBA");
    if (info.bit_depth != 8 && info.bit_depth != 16) reject("delivery textures are 8- or 16-bit");
    std::unique_ptr<spng_ctx, decltype(&spng_ctx_free)> ctx(spng_ctx_new(0), spng_ctx_free);
    if (!ctx) throw std::runtime_error("spng: cannot create a decoder");
    std::size_t size = 0;
    int err = spng_set_png_buffer(ctx.get(), png.data(), png.size());
    if (!err) err = spng_decoded_image_size(ctx.get(), SPNG_FMT_PNG, &size);
    std::vector<unsigned char> buffer(size);
    // SPNG_FMT_PNG keeps the stored layout; 16-bit samples come out in host byte order.
    if (!err) err = spng_decode_image(ctx.get(), buffer.data(), buffer.size(), SPNG_FMT_PNG, 0);
    if (err) throw std::runtime_error(std::string("spng: ") + spng_strerror(err));
    Pixels px;
    px.width = info.width;
    px.height = info.height;
    px.channels = info.color_type == 6 ? 4 : 3;
    const std::size_t count = static_cast<std::size_t>(info.width) * info.height * static_cast<std::size_t>(px.channels);
    px.values.resize(count);
    if (info.bit_depth == 8) {
        for (std::size_t i = 0; i < count; ++i) px.values[i] = buffer[i] / 255.0;
    } else {
        for (std::size_t i = 0; i < count; ++i) {
            std::uint16_t v;
            std::memcpy(&v, buffer.data() + i * 2, 2);
            px.values[i] = v / 65535.0;
        }
    }
    return px;
}

std::string encode_png(const Pixels& px, std::uint8_t bit_depth) {
    const std::size_t count = px.values.size();
    const double max = bit_depth == 8 ? 255.0 : 65535.0;
    std::vector<unsigned char> buffer(count * (bit_depth / 8));
    for (std::size_t i = 0; i < count; ++i) {
        const double q = std::floor(std::clamp(px.values[i], 0.0, 1.0) * max + 0.5);
        if (bit_depth == 8) {
            buffer[i] = static_cast<unsigned char>(q);
        } else {
            const auto v = static_cast<std::uint16_t>(q);
            std::memcpy(buffer.data() + i * 2, &v, 2);
        }
    }
    std::unique_ptr<spng_ctx, decltype(&spng_ctx_free)> ctx(spng_ctx_new(SPNG_CTX_ENCODER), spng_ctx_free);
    if (!ctx) throw std::runtime_error("spng: cannot create an encoder");
    spng_ihdr ihdr{};
    ihdr.width = px.width;
    ihdr.height = px.height;
    ihdr.bit_depth = bit_depth;
    ihdr.color_type = static_cast<std::uint8_t>(px.channels == 4 ? SPNG_COLOR_TYPE_TRUECOLOR_ALPHA
                                                                 : SPNG_COLOR_TYPE_TRUECOLOR);
    int err = spng_set_option(ctx.get(), SPNG_ENCODE_TO_BUFFER, 1);
    if (!err) err = spng_set_ihdr(ctx.get(), &ihdr);
    if (!err) err = spng_encode_image(ctx.get(), buffer.data(), buffer.size(), SPNG_FMT_PNG, SPNG_ENCODE_FINALIZE);
    if (err) throw std::runtime_error(std::string("spng: ") + spng_strerror(err));
    std::size_t size = 0;
    std::unique_ptr<void, decltype(&std::free)> png(spng_get_png_buffer(ctx.get(), &size, &err), std::free);
    if (!png || err) throw std::runtime_error(std::string("spng: ") + spng_strerror(err));
    return {static_cast<const char*>(png.get()), size};
}

double srgb_to_linear(double c) { return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); }
double linear_to_srgb(double l) { return l <= 0.0031308 ? 12.92 * l : 1.055 * std::pow(l, 1.0 / 2.4) - 0.055; }

} // namespace

DownsampledPng downsample_png(std::string_view png, std::uint32_t width, std::uint32_t height,
                              TextureEncoding encoding, std::uint8_t bit_depth) {
    if (bit_depth != 8 && bit_depth != 16) reject("delivery bit depth must be 8 or 16");
    if (width == 0 || height == 0) reject("delivery texture size must be positive");
    const auto src = decode_png(png);
    if (src.width % width != 0 || src.height % height != 0)
        reject("delivery size " + std::to_string(width) + "x" + std::to_string(height) + " does not divide " +
               std::to_string(src.width) + "x" + std::to_string(src.height));
    if (encoding == TextureEncoding::normal && src.channels != 3) reject("a normal map is RGB");
    const std::uint32_t fx = src.width / width, fy = src.height / height;
    const int ch = src.channels;
    Pixels dst;
    dst.width = width;
    dst.height = height;
    dst.channels = ch;
    dst.values.resize(static_cast<std::size_t>(width) * height * static_cast<std::size_t>(ch));
    const double n = static_cast<double>(fx) * fy;
    for (std::uint32_t y = 0; y < height; ++y)
        for (std::uint32_t x = 0; x < width; ++x) {
            std::array<double, 4> sum{0, 0, 0, 0};
            for (std::uint32_t sy = y * fy; sy < (y + 1) * fy; ++sy)
                for (std::uint32_t sx = x * fx; sx < (x + 1) * fx; ++sx) {
                    const std::size_t i = (static_cast<std::size_t>(sy) * src.width + sx) * static_cast<std::size_t>(ch);
                    for (int c = 0; c < ch; ++c) {
                        double v = src.values[i + static_cast<std::size_t>(c)];
                        if (encoding == TextureEncoding::srgb_color && c < 3) v = srgb_to_linear(v);
                        else if (encoding == TextureEncoding::normal) v = v * 2.0 - 1.0;
                        sum[static_cast<std::size_t>(c)] += v;
                    }
                }
            const std::size_t o = (static_cast<std::size_t>(y) * width + x) * static_cast<std::size_t>(ch);
            if (encoding == TextureEncoding::normal) {
                Vec3 v{sum[0] / n, sum[1] / n, sum[2] / n};
                const double len = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
                v = len > 1e-12 ? Vec3{v.x / len, v.y / len, v.z / len} : Vec3{0, 0, 1};
                dst.values[o] = (v.x + 1.0) * 0.5;
                dst.values[o + 1] = (v.y + 1.0) * 0.5;
                dst.values[o + 2] = (v.z + 1.0) * 0.5;
            } else {
                for (int c = 0; c < ch; ++c) {
                    double v = sum[static_cast<std::size_t>(c)] / n;
                    if (encoding == TextureEncoding::srgb_color && c < 3) v = linear_to_srgb(v);
                    dst.values[o + static_cast<std::size_t>(c)] = v;
                }
            }
        }
    DownsampledPng out;
    out.png = encode_png(dst, bit_depth);
    out.info = inspect_png(out.png);
    out.factor_x = fx;
    out.factor_y = fy;
    out.sha256 = assembly::sha256_hex(out.png);
    return out;
}

GlbMaterial deliver_material(const GlbMaterial& material, const TextureDelivery& delivery) {
    if (delivery.max_side == 0) reject("max_side must be positive");
    if ((delivery.normal_bit_depth != 8 && delivery.normal_bit_depth != 16) ||
        (delivery.orm_bit_depth != 8 && delivery.orm_bit_depth != 16))
        reject("normal and ORM delivery bit depths are 8 or 16");
    GlbMaterial out = material;
    auto convert = [&](std::string& png, TextureRole role, TextureEncoding encoding, std::uint8_t depth) {
        if (png.empty()) return;
        const auto info = inspect_png(png);
        check_png_role(info, role, material.alpha_mode, material.name + " " + texture_role_name(role));
        std::uint32_t factor = 1;
        while (info.width / factor > delivery.max_side || info.height / factor > delivery.max_side) factor *= 2;
        if (info.width % factor != 0 || info.height % factor != 0)
            reject(material.name + " " + texture_role_name(role) + " " + std::to_string(info.width) + "x" +
                   std::to_string(info.height) + " does not reach max_side by halving");
        if (factor == 1 && info.bit_depth == depth) return;
        png = downsample_png(png, info.width / factor, info.height / factor, encoding, depth).png;
    };
    convert(out.base_color_png, TextureRole::base_color, TextureEncoding::srgb_color, 8);
    convert(out.normal_png, TextureRole::normal, TextureEncoding::normal, delivery.normal_bit_depth);
    convert(out.orm_png, TextureRole::orm, TextureEncoding::linear, delivery.orm_bit_depth);
    return out;
}

// ---- 1.2 Atlas ----------------------------------------------------------------------------------------------------

namespace {

struct RawImage {
    PngInfo info;
    std::vector<unsigned char> bytes;  // SPNG_FMT_PNG layout: rows top-down, 16-bit samples in host byte order
    std::size_t pixel_bytes() const {
        return static_cast<std::size_t>(info.color_type == 6 ? 4 : 3) * (info.bit_depth / 8);
    }
};

RawImage decode_raw(const std::string& png) {
    RawImage image;
    image.info = inspect_png(png);
    if (image.info.color_type != 2 && image.info.color_type != 6) reject("atlas textures are RGB or RGBA");
    if (image.info.bit_depth != 8 && image.info.bit_depth != 16) reject("atlas textures are 8- or 16-bit");
    std::unique_ptr<spng_ctx, decltype(&spng_ctx_free)> ctx(spng_ctx_new(0), spng_ctx_free);
    if (!ctx) throw std::runtime_error("spng: cannot create a decoder");
    std::size_t size = 0;
    int err = spng_set_png_buffer(ctx.get(), png.data(), png.size());
    if (!err) err = spng_decoded_image_size(ctx.get(), SPNG_FMT_PNG, &size);
    image.bytes.resize(size);
    if (!err) err = spng_decode_image(ctx.get(), image.bytes.data(), image.bytes.size(), SPNG_FMT_PNG, 0);
    if (err) throw std::runtime_error(std::string("spng: ") + spng_strerror(err));
    return image;
}

std::string encode_raw(const RawImage& image) {
    std::unique_ptr<spng_ctx, decltype(&spng_ctx_free)> ctx(spng_ctx_new(SPNG_CTX_ENCODER), spng_ctx_free);
    if (!ctx) throw std::runtime_error("spng: cannot create an encoder");
    spng_ihdr ihdr{};
    ihdr.width = image.info.width;
    ihdr.height = image.info.height;
    ihdr.bit_depth = image.info.bit_depth;
    ihdr.color_type = image.info.color_type;
    int err = spng_set_option(ctx.get(), SPNG_ENCODE_TO_BUFFER, 1);
    if (!err) err = spng_set_ihdr(ctx.get(), &ihdr);
    if (!err)
        err = spng_encode_image(ctx.get(), image.bytes.data(), image.bytes.size(), SPNG_FMT_PNG, SPNG_ENCODE_FINALIZE);
    if (err) throw std::runtime_error(std::string("spng: ") + spng_strerror(err));
    std::size_t size = 0;
    std::unique_ptr<void, decltype(&std::free)> png(spng_get_png_buffer(ctx.get(), &size, &err), std::free);
    if (!png || err) throw std::runtime_error(std::string("spng: ") + spng_strerror(err));
    return {static_cast<const char*>(png.get()), size};
}

std::uint32_t next_power_of_two(std::uint32_t v) {
    std::uint32_t p = 1;
    while (p < v) p *= 2;
    return p;
}

} // namespace

AtlasResult atlas_sections(const IndexedMesh& mesh, const std::optional<std::vector<std::array<Vec3, 3>>>& corner_normals,
                           const std::vector<GlbMaterial>& materials, const std::vector<AtlasGroup>& groups,
                           const AtlasOptions& options) {
    if (!mesh.corner_uv || mesh.corner_uv->size() != mesh.triangles.size()) reject("an atlas needs corner UVs");
    if (mesh.material_domain.size() != mesh.triangles.size()) reject("one material domain per triangle");
    if (!(options.min_border_texels >= 0.0) || !std::isfinite(options.min_border_texels))
        reject("min_border_texels must be finite and nonnegative");
    for (auto d : mesh.material_domain)
        if (d >= materials.size()) reject("a triangle names a missing material");
    std::vector<int> group_of(materials.size(), -1);
    std::set<std::string> kept_names;
    for (std::size_t g = 0; g < groups.size(); ++g) {
        if (groups[g].name.empty()) reject("an atlas group needs a name");
        if (groups[g].members.size() < 2) reject("atlas group " + groups[g].name + " needs at least two members");
        for (auto m : groups[g].members) {
            if (m >= materials.size()) reject("atlas group " + groups[g].name + " names a missing material");
            if (group_of[m] >= 0) reject("material " + materials[m].name + " is in two atlas groups");
            group_of[m] = static_cast<int>(g);
        }
    }
    for (std::size_t m = 0; m < materials.size(); ++m)
        if (group_of[m] < 0) kept_names.insert(materials[m].name);
    std::set<std::string> group_names;
    for (const auto& g : groups)
        if (kept_names.count(g.name) || !group_names.insert(g.name).second)
            reject("atlas group name " + g.name + " collides with another material");

    AtlasResult out;
    out.mesh = mesh;
    out.corner_normals = corner_normals;
    out.material_map.assign(materials.size(), 0);
    std::vector<int> group_material(groups.size(), -1);
    for (std::size_t m = 0; m < materials.size(); ++m) {
        const int g = group_of[m];
        if (g < 0) {
            out.material_map[m] = static_cast<std::uint32_t>(out.materials.size());
            out.materials.push_back(materials[m]);
        } else {
            if (group_material[static_cast<std::size_t>(g)] < 0) {
                group_material[static_cast<std::size_t>(g)] = static_cast<int>(out.materials.size());
                out.materials.emplace_back();  // filled below
            }
            out.material_map[m] = static_cast<std::uint32_t>(group_material[static_cast<std::size_t>(g)]);
        }
    }

    for (std::size_t g = 0; g < groups.size(); ++g) {
        const auto& group = groups[g];
        const auto& first = materials[group.members.front()];
        GlbMaterial atlas = first;
        atlas.name = group.name;
        for (auto m : group.members) {
            const auto& other = materials[m];
            const bool same = other.alpha_mode == first.alpha_mode && other.double_sided == first.double_sided &&
                              (first.alpha_mode != AlphaMode::mask || other.alpha_cutoff == first.alpha_cutoff) &&
                              other.base_color_factor == first.base_color_factor &&
                              other.metallic_factor == first.metallic_factor &&
                              other.roughness_factor == first.roughness_factor &&
                              other.base_color_png.empty() == first.base_color_png.empty() &&
                              other.normal_png.empty() == first.normal_png.empty() &&
                              other.orm_png.empty() == first.orm_png.empty();
            if (!same)
                reject("atlas group " + group.name + ": " + other.name + " differs from " + first.name +
                       " in alpha, sidedness, factors or bound roles");
        }
        const std::uint32_t n = static_cast<std::uint32_t>(group.members.size());
        std::uint32_t columns = next_power_of_two(static_cast<std::uint32_t>(std::ceil(std::sqrt(static_cast<double>(n)))));
        std::uint32_t rows = next_power_of_two((n + columns - 1) / columns);

        // Texture side used for the border measure: the first bound role's width/height.
        std::uint32_t tile_w = 0, tile_h = 0;
        auto pack = [&](std::string GlbMaterial::*role, const char* role_name) {
            if ((first.*role).empty()) return;
            std::vector<RawImage> images;
            for (auto m : group.members) images.push_back(decode_raw(materials[m].*role));
            const auto& info = images.front().info;
            for (const auto& im : images)
                if (im.info.width != info.width || im.info.height != info.height || im.info.bit_depth != info.bit_depth ||
                    im.info.color_type != info.color_type)
                    reject(std::string("atlas group ") + group.name + ": " + role_name +
                           " textures differ in size, bit depth or channels");
            if (tile_w == 0) {
                tile_w = info.width;
                tile_h = info.height;
            }
            if (static_cast<std::uint64_t>(info.width) * columns > kMaxPngSide ||
                static_cast<std::uint64_t>(info.height) * rows > kMaxPngSide)
                reject(std::string("atlas group ") + group.name + ": " + role_name + " atlas exceeds the PNG side limit");
            RawImage atlas_image;
            atlas_image.info = info;
            atlas_image.info.width = info.width * columns;
            atlas_image.info.height = info.height * rows;
            const std::size_t px = images.front().pixel_bytes();
            const std::size_t row_bytes = static_cast<std::size_t>(atlas_image.info.width) * px;
            atlas_image.bytes.assign(row_bytes * atlas_image.info.height, 0);
            for (std::uint32_t i = 0; i < n; ++i) {
                const std::uint32_t tx = i % columns, ty = i / columns;
                const std::size_t src_row = static_cast<std::size_t>(info.width) * px;
                for (std::uint32_t y = 0; y < info.height; ++y)
                    std::memcpy(atlas_image.bytes.data() + (static_cast<std::size_t>(ty) * info.height + y) * row_bytes +
                                    static_cast<std::size_t>(tx) * src_row,
                                images[i].bytes.data() + static_cast<std::size_t>(y) * src_row, src_row);
            }
            atlas.*role = encode_raw(atlas_image);
        };
        pack(&GlbMaterial::base_color_png, "base_color");
        pack(&GlbMaterial::normal_png, "normal");
        pack(&GlbMaterial::orm_png, "orm");
        if (tile_w == 0) reject("atlas group " + group.name + " binds no texture");

        for (std::uint32_t i = 0; i < n; ++i) {
            const std::uint32_t m = group.members[i];
            AtlasPlacement placement{m, static_cast<std::uint32_t>(group_material[g]), i % columns, i / columns,
                                     columns, rows, std::numeric_limits<double>::infinity()};
            for (std::size_t t = 0; t < mesh.triangles.size(); ++t) {
                if (mesh.material_domain[t] != m) continue;
                for (auto& uv : (*out.mesh.corner_uv)[t]) {
                    if (!(uv.x >= 0.0 && uv.x <= 1.0 && uv.y >= 0.0 && uv.y <= 1.0))
                        reject("atlas group " + group.name + ": " + materials[m].name + " has a UV outside [0, 1]");
                    const double border = std::min({uv.x * tile_w, (1.0 - uv.x) * tile_w, uv.y * tile_h, (1.0 - uv.y) * tile_h});
                    placement.min_border_texels = std::min(placement.min_border_texels, border);
                    uv = {(uv.x + placement.tile_x) / columns, (uv.y + (rows - 1 - placement.tile_y)) / rows};
                }
            }
            if (placement.min_border_texels < options.min_border_texels)
                reject("atlas group " + group.name + ": " + materials[m].name + " UVs come within " +
                       std::to_string(placement.min_border_texels) + " texels of its tile edge");
            out.placements.push_back(placement);
        }
        out.materials[static_cast<std::size_t>(group_material[g])] = std::move(atlas);
    }
    for (auto& d : out.mesh.material_domain) d = out.material_map[d];
    return out;
}

// ---- 1.2 Collision ------------------------------------------------------------------------------------------------

std::vector<CollisionShape> collision_boxes(const Consolidated& combined, const rig::Skeleton& skeleton,
                                            const std::vector<CollisionPart>& parts, const std::string& base_name) {
    if (!valid_name(base_name)) reject("invalid collision base name '" + base_name + "'");
    if (parts.size() > 100) reject("at most 100 collision parts (UCX_<base>_00 to _99)");
    std::set<std::string> names;
    std::vector<CollisionShape> shapes;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const auto& part = parts[i];
        if (!valid_name(part.name)) reject("invalid collision part name '" + part.name + "'");
        if (!names.insert(part.name).second) reject("duplicate collision part " + part.name);
        if (part.pieces.empty()) reject("collision part " + part.name + " names no piece");
        if (!find_bone(skeleton, part.bone)) reject("collision part " + part.name + " bone " + part.bone + " is unknown");
        CollisionShape shape;
        shape.name = part.name;
        char suffix[8];
        std::snprintf(suffix, sizeof(suffix), "_%02zu", i);
        shape.mesh_name = "UCX_" + base_name + suffix;
        shape.bone = part.bone;
        bool any = false;
        for (const auto& piece_name : part.pieces) {
            const auto it = std::find_if(combined.pieces.begin(), combined.pieces.end(),
                                         [&](const PieceLineage& p) { return p.name == piece_name; });
            if (it == combined.pieces.end()) reject("collision part " + part.name + " piece " + piece_name + " is unknown");
            for (std::uint32_t v = it->first_position; v < it->first_position + it->positions; ++v) {
                const auto& p = combined.mesh.positions[v];
                if (!any) {
                    shape.box = {p, p};
                    any = true;
                }
                shape.box.min = {std::min(shape.box.min.x, p.x), std::min(shape.box.min.y, p.y), std::min(shape.box.min.z, p.z)};
                shape.box.max = {std::max(shape.box.max.x, p.x), std::max(shape.box.max.y, p.y), std::max(shape.box.max.z, p.z)};
            }
        }
        const auto& lo = shape.box.min;
        const auto& hi = shape.box.max;
        if (!(hi.x > lo.x && hi.y > lo.y && hi.z > lo.z)) reject("collision part " + part.name + " box has a zero extent");
        for (int k = 0; k < 8; ++k)
            shape.mesh.positions.push_back({(k & 1) ? hi.x : lo.x, (k & 2) ? hi.y : lo.y, (k & 4) ? hi.z : lo.z});
        // Corner index = x + 2y + 4z; each face wound counter-clockwise seen from outside.
        shape.mesh.triangles = {{0, 4, 6}, {0, 6, 2}, {1, 3, 7}, {1, 7, 5}, {0, 1, 5}, {0, 5, 4},
                                {2, 6, 7}, {2, 7, 3}, {0, 2, 3}, {0, 3, 1}, {4, 5, 7}, {4, 7, 6}};
        shape.mesh.material_domain.assign(12, 0);
        for (std::uint32_t t = 0; t < 12; ++t) shape.mesh.source_triangle.push_back(t);
        shapes.push_back(std::move(shape));
    }
    return shapes;
}

// ---- 1.2 Skinned LODs ---------------------------------------------------------------------------------------------

std::vector<SkinnedLod> skinned_lods(const Consolidated& combined, const LodOptions& options) {
    if (combined.weights.size() != combined.mesh.positions.size()) reject("combined weights do not match positions");
    struct Key {
        std::uint64_t x, y, z;
        bool operator==(const Key&) const = default;
    };
    struct KeyHash {
        std::size_t operator()(const Key& k) const {
            return static_cast<std::size_t>((k.x * 0x9e3779b97f4a7c15ull) ^ (k.y * 0xbf58476d1ce4e5b9ull) ^ k.z);
        }
    };
    auto key = [](const Vec3& p) {
        Key k{};
        std::memcpy(&k.x, &p.x, 8);
        std::memcpy(&k.y, &p.y, 8);
        std::memcpy(&k.z, &p.z, 8);
        return k;
    };
    auto same = [](const std::vector<rig::Influence>& a, const std::vector<rig::Influence>& b) {
        if (a.size() != b.size()) return false;
        for (std::size_t i = 0; i < a.size(); ++i)
            if (a[i].bone != b[i].bone || a[i].weight != b[i].weight) return false;
        return true;
    };
    constexpr std::uint32_t kAmbiguous = 0xffffffffu;
    std::unordered_map<Key, std::uint32_t, KeyHash> index;
    index.reserve(combined.mesh.positions.size());
    for (std::uint32_t v = 0; v < combined.mesh.positions.size(); ++v) {
        auto [it, inserted] = index.emplace(key(combined.mesh.positions[v]), v);
        if (!inserted && it->second != kAmbiguous && !same(combined.weights[it->second], combined.weights[v]))
            it->second = kAmbiguous;
    }
    const auto chain = build_lod_chain(combined.mesh, options);
    std::vector<SkinnedLod> lods;
    for (const auto& level : chain.levels) {
        SkinnedLod lod;
        lod.ratio = level.ratio;
        lod.mesh = level.result.mesh;
        lod.error = level.error;
        lod.target_met = level.result.target_met;
        for (const auto& p : lod.mesh.positions) {
            const auto it = index.find(key(p));
            if (it == index.end()) throw std::logic_error("LOD position is not a combined position");
            if (it->second == kAmbiguous)
                reject("a LOD vertex matches coincident combined vertices with different weights");
            lod.weights.push_back(combined.weights[it->second]);
        }
        lods.push_back(std::move(lod));
    }
    return lods;
}

// ---- Delivery files -----------------------------------------------------------------------------------------------

namespace {

constexpr std::uint32_t kGlbMagic = 0x46546C67u, kJsonChunk = 0x4E4F534Au, kBinChunk = 0x004E4942u;

struct GlbParts {
    Json json;
    std::string bin;
};

std::uint32_t read_u32(const std::string& s, std::size_t at) {
    std::uint32_t v;
    std::memcpy(&v, s.data() + at, 4);
    return v;
}

GlbParts split_glb(const std::string& glb) {
    if (glb.size() < 20 || read_u32(glb, 0) != kGlbMagic || read_u32(glb, 4) != 2 || read_u32(glb, 8) != glb.size())
        throw std::runtime_error("not a GLB 2.0 file");
    const std::uint32_t json_length = read_u32(glb, 12);
    if (read_u32(glb, 16) != kJsonChunk || 20ull + json_length > glb.size()) throw std::runtime_error("bad GLB JSON chunk");
    GlbParts parts;
    parts.json = Json::parse(glb.substr(20, json_length));
    std::size_t at = 20 + json_length;
    if (at + 8 <= glb.size()) {
        const std::uint32_t bin_length = read_u32(glb, at);
        if (read_u32(glb, at + 4) != kBinChunk || at + 8 + bin_length > glb.size())
            throw std::runtime_error("bad GLB BIN chunk");
        parts.bin = glb.substr(at + 8, bin_length);
    }
    return parts;
}

void put_u32(std::string& s, std::uint32_t v) { s.append(reinterpret_cast<const char*>(&v), 4); }

std::string join_glb(const GlbParts& parts) {
    std::string json = parts.json.dump();
    while (json.size() % 4) json += ' ';
    const std::size_t total = 12 + 8 + json.size() + (parts.bin.empty() ? 0 : 8 + parts.bin.size());
    std::string out;
    out.reserve(total);
    put_u32(out, kGlbMagic);
    put_u32(out, 2);
    put_u32(out, static_cast<std::uint32_t>(total));
    put_u32(out, static_cast<std::uint32_t>(json.size()));
    put_u32(out, kJsonChunk);
    out += json;
    if (!parts.bin.empty()) {
        put_u32(out, static_cast<std::uint32_t>(parts.bin.size()));
        put_u32(out, kBinChunk);
        out += parts.bin;
    }
    return out;
}

std::string read_file(const std::filesystem::path& path) {
#ifdef _WIN32
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                              nullptr);
    if (file == INVALID_HANDLE_VALUE) throw std::runtime_error("cannot read " + path.string());
    LARGE_INTEGER size{};
    std::string bytes;
    bool ok = GetFileSizeEx(file, &size) != 0 && size.QuadPart < (1ll << 31);
    if (ok) {
        bytes.resize(static_cast<std::size_t>(size.QuadPart));
        std::size_t offset = 0;
        while (ok && offset < bytes.size()) {
            DWORD got{};
            const auto count = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - offset, 1u << 20));
            ok = ReadFile(file, bytes.data() + offset, count, &got, nullptr) != 0 && got > 0;
            offset += got;
        }
    }
    CloseHandle(file);
    if (!ok) throw std::runtime_error("cannot read " + path.string());
    return bytes;
#else
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto size = file ? static_cast<long long>(file.tellg()) : -1;
    if (size < 0 || size >= (1ll << 31)) throw std::runtime_error("cannot read " + path.string());
    std::string bytes(static_cast<std::size_t>(size), '\0');
    file.seekg(0);
    if (size > 0 && !file.read(bytes.data(), size)) throw std::runtime_error("cannot read " + path.string());
    return bytes;
#endif
}

void write_new_file(const std::filesystem::path& path, const std::string& bytes) {
#ifdef _WIN32
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) throw std::runtime_error("cannot create staging file " + path.string());
    std::size_t offset = 0;
    bool ok = true;
    while (ok && offset < bytes.size()) {
        DWORD written{};
        const auto count = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - offset, 1u << 20));
        ok = WriteFile(file, bytes.data() + offset, count, &written, nullptr) != 0 && written > 0;
        offset += written;
    }
    ok = ok && FlushFileBuffers(file) != 0;
    CloseHandle(file);
    if (!ok) throw std::runtime_error("cannot write staging file " + path.string());
#else
    posix::write_new_file(path, bytes.data(), bytes.size(), "staging file " + path.string());
#endif
}

[[noreturn]] void mismatch(const std::string& what, const std::vector<std::string>& mismatches) {
    std::string text = what;
    for (const auto& m : mismatches) text += " " + m + ";";
    throw std::runtime_error(text);
}

} // namespace

DeliveryWriteResult write_skinned_delivery(const IndexedMesh& mesh, const rig::Skeleton& skeleton,
                                           const rig::VertexWeights& weights,
                                           const std::optional<std::vector<std::array<Vec3, 3>>>& corner_normals,
                                           const std::vector<GlbMaterial>& materials,
                                           const std::filesystem::path& output, const DeliveryWriteOptions& options) {
    if (!options.reload_skinned || !options.verify_materials)
        reject("a delivery is verified by reload_skinned and verify_materials; both readers are required");
    if (materials.empty()) reject("a delivery needs its materials");
    check_delivery_skeleton(skeleton);
    if (options.tangents && !mesh.corner_uv) reject("tangents need corner UVs");

    // Sockets: name, parent joint, local TRS in the file basis.
    std::set<std::string> socket_names;
    for (const auto& b : skeleton.bones) socket_names.insert(b.name);
    struct Planned {
        int bone{};
        Mat4 local_file{};
        Mat4 world_file{};
    };
    std::vector<Planned> planned;
    for (const auto& s : options.sockets) {
        if (!valid_name(s.name)) reject("invalid socket name '" + s.name + "'");
        if (s.name == options.mesh_name || !socket_names.insert(s.name).second)
            reject("socket " + s.name + " collides with a bone, the mesh or another socket");
        Planned p;
        if (!find_bone(skeleton, s.bone, &p.bone)) reject("socket " + s.name + " bone " + s.bone + " is unknown");
        check_rigid(s.transform, "socket " + s.name + " transform");
        const auto& bind = skeleton.bones[static_cast<std::size_t>(p.bone)].bind;
        p.local_file = to_file_basis(multiply(rigid_inverse(bind), s.transform), options.basis);
        p.world_file = to_file_basis(s.transform, options.basis);
        planned.push_back(p);
    }

    GlbWriteOptions glb;
    glb.basis = options.basis;
    if (options.preserve_normals && corner_normals) {
        glb.normals = NormalMode::provided;
        glb.corner_normals = corner_normals;
    } else {
        glb.normals = NormalMode::flat;
    }
    glb.tangents = options.tangents;
    glb.mesh_name = options.mesh_name;
    // The skin is named like the engine convention: SK_<name> for SKM_<name> (the explicit name wins when given).
    std::string skin_name = options.skin_name;
    if (skin_name.empty())
        skin_name = options.mesh_name.rfind("SKM_", 0) == 0 && options.mesh_name.size() > 4 ? "SK_" + options.mesh_name.substr(4) : "SK_" + options.mesh_name;
    glb.skin = GlbSkin{skeleton, weights, skin_name};
    glb.materials = materials;

    DeliveryWriteResult result;
    auto parts = split_glb(encode_glb(mesh, glb, &result.layout));
    auto& nodes = parts.json.at("nodes");
    const auto& joints = parts.json.at("skins").at(0).at("joints");
    for (std::size_t i = 0; i < planned.size(); ++i) {
        const auto& p = planned[i];
        const auto parent = joints.at(static_cast<std::size_t>(p.bone)).get<std::size_t>();
        const auto q = quaternion_xyzw(p.local_file);
        Json node{{"name", options.sockets[i].name},
                  {"translation", {p.local_file[3], p.local_file[7], p.local_file[11]}},
                  {"rotation", {q[0], q[1], q[2], q[3]}}};
        auto& parent_node = nodes.at(parent);
        if (!parent_node.contains("children")) parent_node["children"] = Json::array();
        parent_node["children"].push_back(nodes.size());
        nodes.push_back(std::move(node));
    }
    const std::string bytes = join_glb(parts);

    const auto absolute = std::filesystem::absolute(output);
    if (std::filesystem::exists(absolute)) throw std::runtime_error("Output already exists; existing files are never overwritten");
#ifdef _WIN32
    static std::atomic<std::uint64_t> sequence{0};
    const std::filesystem::path staging = absolute.wstring() + L".delivery-" + std::to_wstring(GetCurrentProcessId()) +
                                          L"-" + std::to_wstring(GetTickCount64()) + L"-" +
                                          std::to_wstring(sequence++) + L".tmp";
#else
    const std::filesystem::path staging = posix::staging_path(absolute);
#endif
    write_new_file(staging, bytes);
    try {
        const auto file = options.reload_skinned(staging);
        result.skin = compare_skinned_round_trip(mesh, file, glb);
        if (!result.skin.ok) mismatch("Delivery skin round trip mismatch:", result.skin.mismatches);
        result.materials = options.verify_materials(staging, materials);
        if (!result.materials.ok) mismatch("Delivery material verification mismatch:", result.materials.mismatches);

        // Sockets read back from the staged file: name, parent joint, world matrix.
        const auto staged = split_glb(read_file(staging));
        const auto& file_nodes = staged.json.at("nodes");
        const auto& file_joints = staged.json.at("skins").at(0).at("joints");
        std::vector<std::string> socket_errors;
        for (std::size_t i = 0; i < planned.size(); ++i) {
            const auto& socket = options.sockets[i];
            std::optional<std::size_t> node_index;
            for (std::size_t n = 0; n < file_nodes.size(); ++n)
                if (file_nodes[n].value("name", "") == socket.name) node_index = n;
            if (!node_index) {
                socket_errors.push_back("socket " + socket.name + " node missing");
                continue;
            }
            std::optional<std::size_t> parent_joint;
            for (std::size_t j = 0; j < file_joints.size(); ++j) {
                const auto& joint_node = file_nodes.at(file_joints[j].get<std::size_t>());
                if (joint_node.contains("children"))
                    for (const auto& c : joint_node["children"])
                        if (c.get<std::size_t>() == *node_index) parent_joint = j;
            }
            if (!parent_joint || *parent_joint != static_cast<std::size_t>(planned[i].bone) ||
                *parent_joint >= file.joints.size()) {
                socket_errors.push_back("socket " + socket.name + " is not a child of joint " + socket.bone);
                continue;
            }
            const auto world = multiply_column_major(file.joints[*parent_joint].world, node_matrix(file_nodes[*node_index]));
            const auto expected = column_major(planned[i].world_file);
            double error = 0.0;
            for (std::size_t k = 0; k < 16; ++k) error = std::max(error, std::abs(world[k] - expected[k]));
            if (!(error <= 1e-5)) socket_errors.push_back("socket " + socket.name + " world matrix differs by " + std::to_string(error));
            result.sockets.push_back({socket.name, socket.bone, static_cast<std::uint32_t>(*node_index), error});
        }
        if (!socket_errors.empty()) mismatch("Delivery socket mismatch:", socket_errors);
#ifdef _WIN32
        const bool published = MoveFileExW(staging.c_str(), absolute.c_str(), MOVEFILE_WRITE_THROUGH) != 0;
#else
        const bool published = posix::move_no_replace(staging, absolute);
#endif
        if (!published)
            throw std::runtime_error("Cannot publish the delivery GLB; output may already exist");
    } catch (...) {
#ifdef _WIN32
        DeleteFileW(staging.c_str());
#else
        std::error_code ec;
        std::filesystem::remove(staging, ec);
#endif
        throw;
    }
    result.output = absolute;
    result.bytes = bytes.size();
    return result;
}

GlbWriteResult write_collision(const CollisionShape& shape, const std::filesystem::path& output, SourceBasis basis,
                               const std::function<Mesh(const std::filesystem::path&)>& reload) {
    if (!reload) reject("a collision file is verified by reload");
    GlbWriteOptions options;
    options.basis = basis;
    options.normals = NormalMode::flat;
    options.mesh_name = shape.mesh_name;
    options.material_names = {"collision"};
    options.reload = reload;
    return write_glb(shape.mesh, output, options);
}

// ---- 1.3 UzEngine cook ---------------------------------------------------------------------------------------------

namespace {

// put_u32 (little-endian append) is the GLB helper above; the other widths follow it.
void put_u16(std::string& out, std::uint16_t v) { for (int i = 0; i < 2; ++i) out.push_back(static_cast<char>((v >> (8 * i)) & 0xff)); }
void put_u64(std::string& out, std::uint64_t v) { for (int i = 0; i < 8; ++i) out.push_back(static_cast<char>((v >> (8 * i)) & 0xff)); }
void put_f32(std::string& out, float v) {
    std::uint32_t bits;
    std::memcpy(&bits, &v, 4);
    put_u32(out, bits);
}
std::uint16_t get_u16(std::string_view b, std::size_t at) { return static_cast<std::uint16_t>(static_cast<unsigned char>(b[at]) | (static_cast<unsigned char>(b[at + 1]) << 8)); }
std::uint32_t get_u32(std::string_view b, std::size_t at) {
    std::uint32_t v = 0;
    for (int i = 3; i >= 0; --i) v = (v << 8) | static_cast<unsigned char>(b[at + static_cast<std::size_t>(i)]);
    return v;
}
std::uint64_t get_u64(std::string_view b, std::size_t at) {
    std::uint64_t v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | static_cast<unsigned char>(b[at + static_cast<std::size_t>(i)]);
    return v;
}
float get_f32(std::string_view b, std::size_t at) {
    const std::uint32_t bits = get_u32(b, at);
    float v;
    std::memcpy(&v, &bits, 4);
    return v;
}
std::uint64_t align_up_64(std::uint64_t v) { return (v + kUzMeshAlignment - 1) / kUzMeshAlignment * kUzMeshAlignment; }

[[noreturn]] void reject_format(const std::string& what) { throw std::invalid_argument(what); }

std::array<float, 3> engine_point(const Vec3& p) {
    return {static_cast<float>(p.z * 100.0), static_cast<float>(-p.x * 100.0), static_cast<float>(p.y * 100.0)};
}
std::array<float, 3> engine_direction(const Vec3& d) {
    return {static_cast<float>(d.z), static_cast<float>(-d.x), static_cast<float>(d.y)};
}
// The improper axis map A (x, y, z) -> (z, -x, y) as a row-major matrix.
const Mat4 kEngineAxes{0, 0, 1, 0, -1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1};

// Corner soup in engine space for the pinned MikkTSpace (faces = triangles, three corners each).
struct EngineCorners {
    std::vector<std::array<std::array<float, 3>, 3>> positions, normals;
    std::vector<std::array<std::array<float, 2>, 3>> uvs;
    std::vector<std::array<std::array<float, 4>, 3>> tangents;
};
EngineCorners& mikk_corners(const SMikkTSpaceContext* c) { return *static_cast<EngineCorners*>(c->m_pUserData); }
int mikk_corner_faces(const SMikkTSpaceContext* c) { return static_cast<int>(mikk_corners(c).positions.size()); }
int mikk_corner_verts(const SMikkTSpaceContext*, const int) { return 3; }
void mikk_corner_position(const SMikkTSpaceContext* c, float out[], const int f, const int v) {
    const auto& p = mikk_corners(c).positions[static_cast<std::size_t>(f)][static_cast<std::size_t>(v)];
    out[0] = p[0]; out[1] = p[1]; out[2] = p[2];
}
void mikk_corner_normal(const SMikkTSpaceContext* c, float out[], const int f, const int v) {
    const auto& n = mikk_corners(c).normals[static_cast<std::size_t>(f)][static_cast<std::size_t>(v)];
    out[0] = n[0]; out[1] = n[1]; out[2] = n[2];
}
void mikk_corner_uv(const SMikkTSpaceContext* c, float out[], const int f, const int v) {
    const auto& uv = mikk_corners(c).uvs[static_cast<std::size_t>(f)][static_cast<std::size_t>(v)];
    out[0] = uv[0]; out[1] = uv[1];
}
// The engine shades with B = cross(N, T) * w and wants B along +v, down the picture. MikkTSpace's own sign holds for
// corners in counter-clockwise order; these are mirrored (kEngineAxes) with the order kept, so w comes from the triangle.
void mikk_corner_set(const SMikkTSpaceContext* c, const float t[], const float sign, const int f, const int v) {
    EngineCorners& corners = mikk_corners(c);
    const auto face = static_cast<std::size_t>(f), corner = static_cast<std::size_t>(v);
    const auto& p = corners.positions[face];
    const auto& uv = corners.uvs[face];
    const auto& n = corners.normals[face][corner];
    const double du1 = double(uv[1][0]) - uv[0][0], du2 = double(uv[2][0]) - uv[0][0];
    const double dv1 = double(uv[1][1]) - uv[0][1], dv2 = double(uv[2][1]) - uv[0][1];
    const double det = du1 * dv2 - du2 * dv1;
    const double cross[3]{double(n[1]) * t[2] - double(n[2]) * t[1], double(n[2]) * t[0] - double(n[0]) * t[2],
                          double(n[0]) * t[1] - double(n[1]) * t[0]};
    double along = 0.0;  // cross(N, T) . dP/dv, times |det|
    for (std::size_t a = 0; a < 3; ++a) {
        const double e1 = double(p[1][a]) - p[0][a], e2 = double(p[2][a]) - p[0][a];
        along += cross[a] * (det < 0 ? e1 * du2 - e2 * du1 : e2 * du1 - e1 * du2);
    }
    const float w = det == 0.0 || along == 0.0 ? -sign : along < 0 ? -1.0f : 1.0f;
    corners.tangents[face][corner] = {t[0], t[1], t[2], w};
}
void generate_engine_tangents(EngineCorners& corners) {
    corners.tangents.assign(corners.positions.size(), {});
    SMikkTSpaceInterface iface{};
    iface.m_getNumFaces = mikk_corner_faces;
    iface.m_getNumVerticesOfFace = mikk_corner_verts;
    iface.m_getPosition = mikk_corner_position;
    iface.m_getNormal = mikk_corner_normal;
    iface.m_getTexCoord = mikk_corner_uv;
    iface.m_setTSpaceBasic = mikk_corner_set;
    SMikkTSpaceContext ctx{&iface, &corners};
    if (!genTangSpaceDefault(&ctx)) throw std::runtime_error("MikkTSpace tangent generation failed for the engine stream");
}

// Builds the indexed document from engine-space corners: one vertex per distinct record, submeshes by ascending
// material, index order kept (the axis map already turned the winding clockwise).
UzMeshDocument index_corners(const EngineCorners& corners, const std::vector<std::uint32_t>& materials,
                             const std::vector<std::array<std::array<std::uint8_t, 4>, 3>>* bones,
                             const std::vector<std::array<std::array<std::uint8_t, 4>, 3>>* weights, bool skinned,
                             const std::string& skeleton_path, UzMeshConversion* stats) {
    UzMeshDocument doc;
    doc.skinned = skinned;
    doc.skeleton_path = skeleton_path;
    std::map<std::string, std::uint32_t> seen;
    std::vector<std::vector<std::uint32_t>> by_material;
    std::uint32_t max_material = 0;
    for (std::uint32_t m : materials) max_material = std::max(max_material, m);
    if (max_material >= 65536) reject_format("more than 65536 material sections");
    by_material.resize(static_cast<std::size_t>(max_material) + 1);
    for (std::size_t t = 0; t < corners.positions.size(); ++t) {
        for (std::size_t k = 0; k < 3; ++k) {
            UzVertex v;
            v.position = corners.positions[t][k];
            v.normal = corners.normals[t][k];
            v.uv = corners.uvs[t][k];
            v.tangent = corners.tangents[t][k];
            if (skinned) {
                v.bone_indices = (*bones)[t][k];
                v.bone_weights = (*weights)[t][k];
            }
            std::string key(reinterpret_cast<const char*>(&v), sizeof(v));
            auto [it, inserted] = seen.emplace(std::move(key), static_cast<std::uint32_t>(doc.vertices.size()));
            if (inserted) {
                if (doc.vertices.size() >= 0xffffffffu) reject_format("more than 2^32 - 1 vertices");
                doc.vertices.push_back(v);
            }
            by_material[materials[t]].push_back(it->second);
        }
    }
    for (std::uint32_t m = 0; m < by_material.size(); ++m) {
        if (by_material[m].empty()) continue;
        UzSubmesh sub;
        sub.vertex_offset = 0;
        sub.index_offset = static_cast<std::uint32_t>(doc.indices.size());
        sub.index_count = static_cast<std::uint32_t>(by_material[m].size());
        sub.material_index = m;
        doc.indices.insert(doc.indices.end(), by_material[m].begin(), by_material[m].end());
        doc.submeshes.push_back(sub);
    }
    doc.lods.push_back({0, 0, static_cast<std::uint32_t>(doc.submeshes.size()), 0.0f});
    if (stats) {
        stats->corners = corners.positions.size() * 3;
        stats->vertices = doc.vertices.size();
        stats->triangles = corners.positions.size();
        stats->submeshes = static_cast<std::uint32_t>(doc.submeshes.size());
    }
    return doc;
}

// The engine's FBX importer rule (PackBoneWeights): the four largest influences, renormalised, uint8 with the sum
// adjusted to exactly 255 on the largest.
void pack_weights(std::vector<std::pair<std::uint32_t, float>> influences, std::array<std::uint8_t, 4>& indices,
                  std::array<std::uint8_t, 4>& weights, UzMeshConversion* stats) {
    indices = {0, 0, 0, 0};
    weights = {0, 0, 0, 0};
    influences.erase(std::remove_if(influences.begin(), influences.end(), [](const auto& i) { return !(i.second > 0.0f); }), influences.end());
    std::stable_sort(influences.begin(), influences.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    if (stats) stats->max_influences_seen = std::max<std::uint32_t>(stats->max_influences_seen, static_cast<std::uint32_t>(influences.size()));
    if (influences.size() > 4) {
        if (stats) {
            ++stats->corners_pruned;
            stats->max_dropped_weight = std::max<double>(stats->max_dropped_weight, influences[4].second);
        }
        influences.resize(4);
    }
    float sum = 0.0f;
    for (const auto& i : influences) sum += i.second;
    if (influences.empty() || !(sum > 1e-6f)) reject_format("a skinned corner has no positive influence");
    std::uint32_t total = 0, largest_at = 0, largest = 0;
    for (std::size_t i = 0; i < influences.size(); ++i) {
        if (influences[i].first > 255) reject_format("joint index above 255 cannot be stored in the skinned vertex");
        const float normalized = influences[i].second / sum;
        const std::uint32_t u8 = static_cast<std::uint32_t>(normalized * 255.0f + 0.5f);
        indices[i] = static_cast<std::uint8_t>(influences[i].first);
        weights[i] = static_cast<std::uint8_t>(u8);
        total += u8;
        if (u8 > largest) { largest = u8; largest_at = static_cast<std::uint32_t>(i); }
        if (stats) stats->max_quantisation_error = std::max(stats->max_quantisation_error, std::abs(static_cast<double>(u8) / 255.0 - normalized));
    }
    if (total != 255) {
        const int adjusted = static_cast<int>(weights[largest_at]) + (255 - static_cast<int>(total));
        if (adjusted <= 0 || adjusted > 255) reject_format("skinned weights cannot be normalised to 255");
        weights[largest_at] = static_cast<std::uint8_t>(adjusted);
    }
}

std::string sha256_of_file(const std::filesystem::path& path) { return uzasset::assembly::sha256_hex(read_file(path)); }

// A hidden, owned child: CREATE_NO_WINDOW, kill-on-close Job Object, stdout and stderr captured, bounded by `timeout`.
struct ChildRun {
    int exit_code{-1};
    bool timed_out{};
    std::string out, err;
    double seconds{};
};
#ifdef _WIN32
std::wstring quote_arg(const std::wstring& argument) {
    if (!argument.empty() && argument.find_first_of(L" \t\"") == std::wstring::npos) return argument;
    std::wstring out = L"\"";
    std::size_t backslashes = 0;
    for (wchar_t c : argument) {
        if (c == L'\\') { ++backslashes; continue; }
        if (c == L'"') out.append(backslashes * 2 + 1, L'\\');
        else out.append(backslashes, L'\\');
        backslashes = 0;
        out.push_back(c);
    }
    out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}
ChildRun run_hidden_child(const std::filesystem::path& exe, const std::vector<std::wstring>& arguments, std::chrono::milliseconds timeout) {
    ChildRun run;
    const auto started = std::chrono::steady_clock::now();
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    HANDLE out_read = nullptr, out_write = nullptr, err_read = nullptr, err_write = nullptr;
    if (!CreatePipe(&out_read, &out_write, &inherit, 0)) throw std::runtime_error("cannot create the child's stdout pipe");
    if (!CreatePipe(&err_read, &err_write, &inherit, 0)) {
        CloseHandle(out_read); CloseHandle(out_write);
        throw std::runtime_error("cannot create the child's stderr pipe");
    }
    SetHandleInformation(out_read, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(err_read, HANDLE_FLAG_INHERIT, 0);
    HANDLE null_in = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr);
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    struct Cleanup {
        HANDLE a, b, c, d, e, f;
        ~Cleanup() { for (HANDLE h : {a, b, c, d, e, f}) if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    } cleanup{out_read, out_write, err_read, err_write, null_in, job};
    if (!job || !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
        throw std::runtime_error("cannot create the child's kill-on-close job object");
    std::wstring command = quote_arg(exe.wstring());
    for (const auto& a : arguments) command += L" " + quote_arg(a);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = null_in;
    startup.hStdOutput = out_write;
    startup.hStdError = err_write;
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info))
        throw std::runtime_error("cannot start " + exe.string() + " (error " + std::to_string(GetLastError()) + ")");
    if (!AssignProcessToJobObject(job, info.hProcess)) {
        TerminateProcess(info.hProcess, 1);
        WaitForSingleObject(info.hProcess, INFINITE);
        CloseHandle(info.hThread); CloseHandle(info.hProcess);
        throw std::runtime_error("cannot assign the cook child to its job object");
    }
    ResumeThread(info.hThread);
    CloseHandle(info.hThread);
    // Our write ends close so the readers see EOF when the child exits.
    CloseHandle(out_write); cleanup.b = nullptr;
    CloseHandle(err_write); cleanup.d = nullptr;
    auto drain = [](HANDLE h, std::string& into) {
        std::array<char, 65536> buffer{};
        DWORD read = 0;
        while (ReadFile(h, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr) && read > 0) {
            if (into.size() < (64u << 20)) into.append(buffer.data(), read);
        }
    };
    std::thread out_thread([&] { drain(out_read, run.out); });
    std::thread err_thread([&] { drain(err_read, run.err); });
    const DWORD wait = WaitForSingleObject(info.hProcess, static_cast<DWORD>(std::min<long long>(timeout.count(), 0x7fffffff)));
    if (wait != WAIT_OBJECT_0) {
        run.timed_out = true;
        TerminateJobObject(job, 1);
        WaitForSingleObject(info.hProcess, 5000);
    }
    out_thread.join();
    err_thread.join();
    DWORD code = 0;
    GetExitCodeProcess(info.hProcess, &code);
    CloseHandle(info.hProcess);
    run.exit_code = static_cast<int>(code);
    run.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    return run;
}
#else
ChildRun run_hidden_child(const std::filesystem::path& exe, const std::vector<std::wstring>& arguments, std::chrono::milliseconds timeout) {
    posix::Command command;
    command.argv.push_back(std::filesystem::absolute(exe).string());
    for (const auto& a : arguments) command.argv.push_back(std::filesystem::path(a).string());
    command.input = "";
    command.split_stderr = true;
    command.timeout = timeout;
    posix::Outcome run = posix::run(command);
    return {run.exit_code, run.timed_out, std::move(run.out), std::move(run.err), run.seconds};
}
#endif

bool plain_relative_file(const std::string& path) {
    return !path.empty() && path.find("..") == std::string::npos && path.find(':') == std::string::npos && path.front() != '/' &&
           path.front() != '\\' && path.find('\0') == std::string::npos;
}

} // namespace

const std::vector<EngineHeaderPin>& uzengine_header_pins() {
    // SHA-256 of the UzEngine runtime headers at kUzEngineContractCommit (computed 2027-01-01 from the read-only tree; textures written here are version 1 without the "opaque" flag, which its readers still take).
    static const std::vector<EngineHeaderPin> pins{
        {"engine/asset/formats/uzmesh_format.h", "d2b54b02878fe5948c9edb760b2976d49ddebaac2c6e814501fe686bfacc1a47", 17230},
        {"engine/asset/formats/uztexture_format.h", "0b2d63fa1757a029fea8b9e88ab17d1cbd8b6bc4f977c684cd747cdf0afe36af", 18788},
        {"engine/animation/skeleton_io.h", "56eb9cfd8cb9ac3a92735428a2e8a177c1b3c75d35cb28ffeea7f71c2ad7afcf", 5331},
        {"engine/renderer/mesh/vertex.h", "abec04e077477ad4af1380dda189fc9b62a6ac9bf927501179e7573c2ff84a3d", 6592},
    };
    return pins;
}

namespace {

std::string first_line(const std::filesystem::path& path) {
    std::ifstream file(path);
    std::string line;
    std::getline(file, line);
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
    return line;
}

bool is_commit(const std::string& s) { return s.size() == 40 && s.find_first_not_of("0123456789abcdef") == std::string::npos; }

// The commit a source tree has checked out, read from its .git without running git; empty when there is none.
std::string checked_out_commit(std::filesystem::path dir) {
    std::error_code ec;
    dir = std::filesystem::absolute(dir, ec).lexically_normal();
    while (!std::filesystem::exists(dir / ".git", ec)) {
        if (dir == dir.parent_path()) return {};
        dir = dir.parent_path();
    }
    auto git = dir / ".git";
    if (std::filesystem::is_regular_file(git, ec)) {  // a worktree or a submodule: "gitdir: <path>"
        const auto line = first_line(git);
        if (!line.starts_with("gitdir: ")) return {};
        git = dir / std::filesystem::path(std::u8string(line.begin() + 8, line.end()));
    }
    const auto head = first_line(git / "HEAD");
    if (is_commit(head)) return head;
    if (!head.starts_with("ref: ")) return {};
    const auto ref = head.substr(5), shared = first_line(git / "commondir");
    const auto common = shared.empty() ? git : git / std::filesystem::path(std::u8string(shared.begin(), shared.end()));
    if (const auto loose = first_line(common / ref); is_commit(loose)) return loose;
    std::ifstream packed(common / "packed-refs");
    for (std::string line; std::getline(packed, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() == 41 + ref.size() && line[40] == ' ' && line.ends_with(ref) && is_commit(line.substr(0, 40))) return line.substr(0, 40);
    }
    return {};
}

} // namespace

std::string describe_engine_drift(const EngineContractCheck& check) {
    if (!check.drift) return {};
    std::string line = std::string("UzEngine headers differ from the pins: pinned commit ") + kUzEngineContractCommit + ", engine tree at commit " +
                       (check.engine_commit.empty() ? "unknown (no git checkout)" : check.engine_commit);
    for (const auto& h : check.headers)
        if (!h.matches) line += "; " + h.relative_path + " pinned " + h.pinned_sha256 + ", found " + (h.present ? h.actual_sha256 : "no file");
    return line;
}

EngineContractCheck check_engine_headers(const std::filesystem::path& engine_runtime_dir) {
    EngineContractCheck check;
    check.checked = true;
    check.engine_commit = checked_out_commit(engine_runtime_dir);
    for (const auto& pin : uzengine_header_pins()) {
        EngineHeaderCheck h;
        h.relative_path = pin.relative_path;
        h.pinned_sha256 = pin.sha256;
        const auto path = engine_runtime_dir / std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(pin.relative_path)));
        std::error_code ec;
        h.present = std::filesystem::is_regular_file(path, ec);
        if (h.present) {
            try {
                h.actual_sha256 = sha256_of_file(path);
            } catch (const std::exception&) {
                h.present = false;
            }
        }
        h.matches = h.present && h.actual_sha256 == h.pinned_sha256;
        check.drift = check.drift || !h.matches;
        check.headers.push_back(std::move(h));
    }
    return check;
}

std::string encode_uzmesh(const UzMeshDocument& doc) {
    if (doc.vertices.empty() || doc.indices.empty()) reject_format("an empty mesh cannot be cooked");
    if (doc.indices.size() % 3 != 0) reject_format("indices are not triangles");
    if (doc.vertices.size() >= 0xffffffffull || doc.indices.size() >= 0xffffffffull) reject_format("more than 2^32 - 1 vertices or indices");
    if (doc.skinned && doc.skeleton_path.empty()) reject_format("a skinned mesh needs its skeleton path");
    if (!doc.skinned && !doc.skeleton_path.empty()) reject_format("a static mesh carries no skeleton path");
    if (doc.skeleton_path.size() > 4095 || doc.skeleton_path.find('\0') != std::string::npos) reject_format("skeleton path too long or with NUL");
    for (std::uint32_t i : doc.indices)
        if (i >= doc.vertices.size()) reject_format("an index is out of range");
    if (doc.skinned)
        for (const auto& v : doc.vertices) {
            const unsigned sum = v.bone_weights[0] + v.bone_weights[1] + v.bone_weights[2] + v.bone_weights[3];
            if (sum != 255) reject_format("a skinned vertex's weights do not sum to 255");
        }
    if (doc.lods.empty() || doc.submeshes.empty()) reject_format("a mesh needs at least one LOD and one submesh");
    std::vector<bool> covered(doc.submeshes.size(), false);
    for (std::size_t l = 0; l < doc.lods.size(); ++l) {
        const auto& lod = doc.lods[l];
        if (lod.level != l) reject_format("LOD levels must be 0..n-1 in order");
        if (static_cast<std::uint64_t>(lod.submesh_offset) + lod.submesh_count > doc.submeshes.size()) reject_format("a LOD's submesh range exceeds the submesh table");
        for (std::uint32_t s = lod.submesh_offset; s < lod.submesh_offset + lod.submesh_count; ++s) {
            if (covered[s]) reject_format("a submesh belongs to two LODs");
            covered[s] = true;
        }
    }
    if (std::find(covered.begin(), covered.end(), false) != covered.end()) reject_format("a submesh belongs to no LOD");
    for (const auto& s : doc.submeshes) {
        if (s.vertex_offset >= doc.vertices.size()) reject_format("a submesh's vertex offset is out of range");
        if (static_cast<std::uint64_t>(s.index_offset) + s.index_count > doc.indices.size() || s.index_count == 0 || s.index_count % 3 != 0)
            reject_format("a submesh's index range is empty, not triangles or out of range");
    }
    const std::uint32_t stride = doc.skinned ? kUzSkinnedVertexStride : kUzVertexStride;
    const std::uint32_t index_stride = doc.vertices.size() <= 65535 ? 2 : 4;
    const std::uint64_t tables_end = 64 + doc.lods.size() * 16 + doc.submeshes.size() * 16;
    const std::uint64_t vertex_offset = align_up_64(tables_end);
    const std::uint64_t index_offset = align_up_64(vertex_offset + doc.vertices.size() * stride);
    const std::uint64_t index_end = index_offset + doc.indices.size() * index_stride;
    if (index_end + doc.skeleton_path.size() + 1 > 0xffffffffull) reject_format("the mesh exceeds the 32-bit offsets of UZMS");
    std::string out;
    out.reserve(static_cast<std::size_t>(index_end) + doc.skeleton_path.size() + 1);
    put_u32(out, kUzMeshMagic);
    put_u32(out, kUzMeshVersion);
    put_u32(out, doc.skinned ? kUzMeshFlagSkinned : 0u);
    put_u32(out, static_cast<std::uint32_t>(doc.lods.size()));
    put_u32(out, static_cast<std::uint32_t>(doc.submeshes.size()));
    put_u32(out, static_cast<std::uint32_t>(doc.vertices.size()));
    put_u32(out, static_cast<std::uint32_t>(doc.indices.size()));
    put_u32(out, stride);
    put_u32(out, index_stride);
    put_u32(out, static_cast<std::uint32_t>(vertex_offset));
    put_u32(out, static_cast<std::uint32_t>(index_offset));
    put_u32(out, doc.skinned ? static_cast<std::uint32_t>(doc.skeleton_path.size() + 1) : 0u);
    for (int i = 0; i < 4; ++i) put_u32(out, 0);
    for (const auto& lod : doc.lods) {
        put_u32(out, lod.level);
        put_u32(out, lod.submesh_offset);
        put_u32(out, lod.submesh_count);
        put_f32(out, lod.screen_height_threshold);
    }
    for (const auto& s : doc.submeshes) {
        put_u32(out, s.vertex_offset);
        put_u32(out, s.index_offset);
        put_u32(out, s.index_count);
        put_u32(out, s.material_index);
    }
    out.resize(static_cast<std::size_t>(vertex_offset), '\0');
    for (const auto& v : doc.vertices) {
        for (float f : v.position) put_f32(out, f);
        for (float f : v.normal) put_f32(out, f);
        for (float f : v.uv) put_f32(out, f);
        for (float f : v.tangent) put_f32(out, f);
        if (doc.skinned) {
            for (std::uint8_t b : v.bone_indices) out.push_back(static_cast<char>(b));
            for (std::uint8_t b : v.bone_weights) out.push_back(static_cast<char>(b));
        }
    }
    out.resize(static_cast<std::size_t>(index_offset), '\0');
    for (std::uint32_t i : doc.indices) {
        if (index_stride == 2) put_u16(out, static_cast<std::uint16_t>(i));
        else put_u32(out, i);
    }
    if (doc.skinned) {
        out += doc.skeleton_path;
        out.push_back('\0');
    }
    return out;
}

UzMeshDocument decode_uzmesh(std::string_view b) {
    if (b.size() < 64) reject_format("rule 1: file shorter than the 64-byte header");
    if (get_u32(b, 0) != kUzMeshMagic) reject_format("rule 2: magic is not UZMS");
    const std::uint32_t version = get_u32(b, 4);
    if (version == 0 || version > kUzMeshVersion) reject_format("rule 3: version " + std::to_string(version) + " is not 1..2");
    const std::uint32_t flags = get_u32(b, 8);
    if (flags & ~kUzMeshFlagSkinned) reject_format("rule 4: unknown flag bits");
    const std::uint32_t lod_count = get_u32(b, 12), submesh_count = get_u32(b, 16), vertex_count = get_u32(b, 20), index_count = get_u32(b, 24);
    const std::uint32_t stride = get_u32(b, 28), index_stride = get_u32(b, 32), vertex_offset = get_u32(b, 36), index_offset = get_u32(b, 40);
    const std::uint32_t skeleton_length = get_u32(b, 44);
    for (int i = 1; i < 5; ++i)
        if (get_u32(b, 44 + static_cast<std::size_t>(i) * 4) != 0) reject_format("reserved words are not zero");
    if (index_count > 0 && index_stride != 2 && index_stride != 4) reject_format("rule 5: index stride is not 2 or 4");
    if (vertex_count > 0 && stride == 0) reject_format("rule 6: vertex stride is zero");
    const bool skinned = (flags & kUzMeshFlagSkinned) != 0;
    if (skinned && version < 2) reject_format("a skinned mesh needs version 2");
    if (stride != (skinned ? kUzSkinnedVertexStride : kUzVertexStride))
        reject_format("vertex stride " + std::to_string(stride) + " is not the runtime layout (" + (skinned ? "56 skinned" : "48 static") + ")");
    if (vertex_count == 0 || index_count == 0 || index_count % 3 != 0) reject_format("the mesh has no triangles");
    const std::uint64_t tables_end = 64 + static_cast<std::uint64_t>(lod_count) * 16 + static_cast<std::uint64_t>(submesh_count) * 16;
    if (tables_end > b.size()) reject_format("LOD or submesh table exceeds the file");
    if (vertex_offset % kUzMeshAlignment != 0 || index_offset % kUzMeshAlignment != 0) reject_format("data regions are not 64-byte aligned");
    if (vertex_offset < tables_end) reject_format("vertex data overlaps the tables");
    const std::uint64_t vertex_bytes = static_cast<std::uint64_t>(vertex_count) * stride, index_bytes = static_cast<std::uint64_t>(index_count) * index_stride;
    if (vertex_offset > b.size() || index_offset > b.size()) reject_format("rule 7: a data offset is outside the file");
    if (vertex_offset + vertex_bytes > index_offset) reject_format("rule 8: vertex data overlaps the index data");
    if (index_offset + index_bytes > b.size()) reject_format("rule 9: index data exceeds the file");
    UzMeshDocument doc;
    doc.skinned = skinned;
    std::uint64_t submesh_sum = 0;
    for (std::uint32_t l = 0; l < lod_count; ++l) {
        const std::size_t at = 64 + static_cast<std::size_t>(l) * 16;
        UzLod lod{get_u32(b, at), get_u32(b, at + 4), get_u32(b, at + 8), get_f32(b, at + 12)};
        if (lod.level != l) reject_format("LOD level does not match its position");
        submesh_sum += lod.submesh_count;
        if (static_cast<std::uint64_t>(lod.submesh_offset) + lod.submesh_count > submesh_count) reject_format("a LOD's submesh range exceeds the table");
        doc.lods.push_back(lod);
    }
    if (submesh_sum != submesh_count) reject_format("rule 10: totalSubmeshCount differs from the sum of the LOD counts");
    for (std::uint32_t s = 0; s < submesh_count; ++s) {
        const std::size_t at = 64 + static_cast<std::size_t>(lod_count) * 16 + static_cast<std::size_t>(s) * 16;
        UzSubmesh sub{get_u32(b, at), get_u32(b, at + 4), get_u32(b, at + 8), get_u32(b, at + 12)};
        if (sub.vertex_offset >= vertex_count) reject_format("a submesh's vertex offset is out of range");
        if (static_cast<std::uint64_t>(sub.index_offset) + sub.index_count > index_count) reject_format("a submesh's index range is out of range");
        doc.submeshes.push_back(sub);
    }
    doc.vertices.resize(vertex_count);
    for (std::uint32_t v = 0; v < vertex_count; ++v) {
        std::size_t at = vertex_offset + static_cast<std::size_t>(v) * stride;
        UzVertex& out = doc.vertices[v];
        for (float& f : out.position) { f = get_f32(b, at); at += 4; }
        for (float& f : out.normal) { f = get_f32(b, at); at += 4; }
        for (float& f : out.uv) { f = get_f32(b, at); at += 4; }
        for (float& f : out.tangent) { f = get_f32(b, at); at += 4; }
        if (skinned) {
            for (std::uint8_t& x : out.bone_indices) x = static_cast<std::uint8_t>(b[at++]);
            unsigned sum = 0;
            for (std::uint8_t& x : out.bone_weights) { x = static_cast<std::uint8_t>(b[at++]); sum += x; }
            if (sum != 255) reject_format("a skinned vertex's weights do not sum to 255");
        }
    }
    doc.indices.resize(index_count);
    for (std::uint32_t i = 0; i < index_count; ++i) {
        const std::size_t at = index_offset + static_cast<std::size_t>(i) * index_stride;
        doc.indices[i] = index_stride == 2 ? get_u16(b, at) : get_u32(b, at);
        if (doc.indices[i] >= vertex_count) reject_format("an index is out of range");
    }
    if (skinned) {
        if (skeleton_length == 0) reject_format("a skinned mesh names no skeleton");
        const std::uint64_t at = index_offset + index_bytes;
        if (at + skeleton_length > b.size()) reject_format("skeleton path exceeds the file");
        std::string_view path = b.substr(static_cast<std::size_t>(at), skeleton_length);
        if (path.back() != '\0') reject_format("skeleton path is not NUL-terminated");
        doc.skeleton_path.assign(path.data(), path.size() - 1);
    } else if (skeleton_length != 0) {
        reject_format("a static mesh carries a skeleton path length");
    }
    return doc;
}

std::string encode_uzskel(const std::vector<UzSkelBone>& bones) {
    if (bones.empty() || bones.size() > kUzSkelMaxBones) reject_format("a skeleton has 1 to 256 bones");
    std::string out;
    put_u32(out, kUzSkelMagic);
    put_u32(out, kUzSkelVersion);
    put_u32(out, static_cast<std::uint32_t>(bones.size()));
    put_u32(out, 0);
    for (std::size_t i = 0; i < bones.size(); ++i) {
        const auto& bone = bones[i];
        if (bone.name.empty() || bone.name.size() > 65535 || bone.name.find('\0') != std::string::npos) reject_format("bone name empty, too long or with NUL");
        if (bone.parent >= static_cast<int>(i) || bone.parent < -1) reject_format("bone " + bone.name + " must come after its parent");
        for (float f : bone.translation) if (!std::isfinite(f)) reject_format("bone " + bone.name + " translation not finite");
        const double norm = std::sqrt(static_cast<double>(bone.rotation[0]) * bone.rotation[0] + static_cast<double>(bone.rotation[1]) * bone.rotation[1] +
                                      static_cast<double>(bone.rotation[2]) * bone.rotation[2] + static_cast<double>(bone.rotation[3]) * bone.rotation[3]);
        if (!(std::abs(norm - 1.0) < 1e-4)) reject_format("bone " + bone.name + " rotation is not a unit quaternion");
        put_u16(out, static_cast<std::uint16_t>(bone.name.size()));
        out += bone.name;
        put_u16(out, static_cast<std::uint16_t>(static_cast<std::int16_t>(bone.parent)));
        for (float f : bone.translation) put_f32(out, f);
        for (float f : bone.rotation) put_f32(out, f);
        for (float f : bone.scale) put_f32(out, f);
    }
    return out;
}

std::vector<UzSkelBone> decode_uzskel(std::string_view b) {
    if (b.size() < 16) reject_format("skeleton shorter than its 16-byte header");
    if (get_u32(b, 0) != kUzSkelMagic) reject_format("magic is not UZSK");
    if (get_u32(b, 4) != kUzSkelVersion) reject_format("skeleton version is not 1");
    const std::uint32_t count = get_u32(b, 8);
    if (get_u32(b, 12) != 0) reject_format("skeleton reserved word is not zero");
    if (count == 0 || count > kUzSkelMaxBones) reject_format("bone count is not 1..256");
    std::vector<UzSkelBone> bones;
    std::size_t at = 16;
    for (std::uint32_t i = 0; i < count; ++i) {
        if (at + 2 > b.size()) reject_format("skeleton truncated");
        const std::uint16_t length = get_u16(b, at);
        at += 2;
        if (at + length + 2 + 40 > b.size()) reject_format("skeleton truncated in bone " + std::to_string(i));
        UzSkelBone bone;
        bone.name.assign(b.data() + at, length);
        at += length;
        bone.parent = static_cast<std::int16_t>(get_u16(b, at));
        at += 2;
        for (float& f : bone.translation) { f = get_f32(b, at); at += 4; }
        for (float& f : bone.rotation) { f = get_f32(b, at); at += 4; }
        for (float& f : bone.scale) { f = get_f32(b, at); at += 4; }
        if (bone.parent < -1 || bone.parent >= static_cast<int>(i)) reject_format("bone " + bone.name + " parent is not an earlier bone");
        bones.push_back(std::move(bone));
    }
    if (at != b.size()) reject_format("skeleton has trailing bytes");
    return bones;
}

const char* uztexture_format_name(std::uint32_t format) {
    switch (format) {
    case 0: return "RGBA8";
    case 1: return "BC1";
    case 2: return "BC3";
    case 3: return "BC5";
    case 4: return "BC7";
    case 5: return "BC4";
    default: return "unknown";
    }
}

UzTextureInfo inspect_uztexture(std::string_view b) {
    if (b.size() < 64) reject_format("rule 1: file shorter than the 64-byte header");
    if (get_u32(b, 0) != kUzTextureMagic) reject_format("rule 2: magic is not UZTX");
    if (get_u32(b, 4) != kUzTextureVersion) reject_format("rule 3: version is not 1");
    UzTextureInfo info;
    info.bytes = b.size();
    info.width = get_u32(b, 8);
    info.height = get_u32(b, 12);
    info.mip_count = get_u32(b, 16);
    info.format = get_u32(b, 20);
    info.flags = get_u32(b, 24);
    if (info.flags & ~kUzTextureFlagSrgb) reject_format("rule 4: flags other than sRGB are set");
    info.srgb = (info.flags & kUzTextureFlagSrgb) != 0;
    for (int i = 0; i < 9; ++i)
        if (get_u32(b, 28 + static_cast<std::size_t>(i) * 4) != 0) reject_format("reserved words are not zero");
    if (info.width == 0 || info.height == 0) reject_format("rule 5: empty size");
    std::uint32_t levels = 1;
    for (std::uint32_t m = std::max(info.width, info.height); m > 1; m >>= 1) ++levels;
    if (info.mip_count < 1 || info.mip_count > levels) reject_format("rule 6: mip count outside 1..floor(log2(max side)) + 1");
    if (info.format > 5) reject_format("rule 7: format " + std::to_string(info.format) + " is not 0..5");
    if (info.srgb && (info.format == 3 || info.format == 5)) reject_format("sRGB flag on BC4/BC5, which the engine treats as linear");
    const std::uint64_t table_end = 64 + static_cast<std::uint64_t>(info.mip_count) * 24;
    if (table_end > b.size()) reject_format("rule 8: mip descriptors exceed the file");
    std::uint64_t expected_offset = table_end;
    for (std::uint32_t m = 0; m < info.mip_count; ++m) {
        const std::size_t at = 64 + static_cast<std::size_t>(m) * 24;
        UzTextureMip mip{get_u64(b, at), get_u64(b, at + 8), get_u32(b, at + 16), get_u32(b, at + 20)};
        if (mip.width != std::max(1u, info.width >> m) || mip.height != std::max(1u, info.height >> m)) reject_format("mip " + std::to_string(m) + " size is not max(1, base >> level)");
        std::uint64_t size = 0;
        if (info.format == 0) size = static_cast<std::uint64_t>(mip.width) * mip.height * 4;
        else {
            const std::uint64_t blocks = static_cast<std::uint64_t>((mip.width + 3) / 4) * ((mip.height + 3) / 4);
            size = blocks * ((info.format == 1 || info.format == 5) ? 8 : 16);
        }
        if (mip.size != size) reject_format("mip " + std::to_string(m) + " byte size " + std::to_string(mip.size) + " differs from the format's " + std::to_string(size));
        if (mip.offset != expected_offset) reject_format("mip " + std::to_string(m) + " is not tightly packed after the previous one");
        if (mip.offset + mip.size > b.size()) reject_format("rule 9: mip " + std::to_string(m) + " exceeds the file");
        expected_offset = mip.offset + mip.size;
        info.mips.push_back(mip);
    }
    if (expected_offset != b.size()) reject_format("trailing bytes after the last mip");
    return info;
}

UzMeshDocument uzmesh_from_skinned_glb(const SkinnedGlbFile& file, const std::string& skeleton_path, UzMeshConversion* stats) {
    const std::size_t count = file.soup.triangles.size();
    if (count == 0) reject_format("the skinned file has no triangles");
    if (file.normals.size() != count || file.influences.size() != count) reject_format("the skinned file lacks normals or influences per corner");
    if (skeleton_path.empty()) reject_format("a skinned mesh needs its skeleton path");
    EngineCorners corners;
    corners.positions.resize(count);
    corners.normals.resize(count);
    corners.uvs.resize(count);
    std::vector<std::uint32_t> materials(count);
    std::vector<std::array<std::array<std::uint8_t, 4>, 3>> bones(count), weights(count);
    if (stats) *stats = {};
    for (std::size_t t = 0; t < count; ++t) {
        const auto& tri = file.soup.triangles[t];
        if (!tri.uv) reject_format("the delivery file has no TEXCOORD_0; the engine vertex carries a UV");
        materials[t] = tri.material_domain;
        for (std::size_t k = 0; k < 3; ++k) {
            corners.positions[t][k] = engine_point(tri.positions[k]);
            corners.normals[t][k] = engine_direction({file.normals[t][k][0], file.normals[t][k][1], file.normals[t][k][2]});
            corners.uvs[t][k] = {static_cast<float>((*tri.uv)[k].x), static_cast<float>((*tri.uv)[k].y)};
            pack_weights(file.influences[t][k], bones[t][k], weights[t][k], stats);
        }
    }
    generate_engine_tangents(corners);
    return index_corners(corners, materials, &bones, &weights, true, skeleton_path, stats);
}

UzMeshDocument uzmesh_from_static_glb(const Mesh& soup, const std::vector<std::array<Vec3, 3>>& corner_normals, UzMeshConversion* stats) {
    const std::size_t count = soup.triangles.size();
    if (count == 0) reject_format("the file has no triangles");
    if (corner_normals.size() != count) reject_format("the file lacks normals per corner");
    EngineCorners corners;
    corners.positions.resize(count);
    corners.normals.resize(count);
    corners.uvs.resize(count);
    std::vector<std::uint32_t> materials(count);
    if (stats) *stats = {};
    for (std::size_t t = 0; t < count; ++t) {
        const auto& tri = soup.triangles[t];
        if (!tri.uv) reject_format("the delivery file has no TEXCOORD_0; the engine vertex carries a UV");
        materials[t] = tri.material_domain;
        for (std::size_t k = 0; k < 3; ++k) {
            corners.positions[t][k] = engine_point(tri.positions[k]);
            corners.normals[t][k] = engine_direction(corner_normals[t][k]);
            corners.uvs[t][k] = {static_cast<float>((*tri.uv)[k].x), static_cast<float>((*tri.uv)[k].y)};
        }
    }
    generate_engine_tangents(corners);
    return index_corners(corners, materials, nullptr, nullptr, false, "", stats);
}

namespace {

Mat4 row_major(const std::array<double, 16>& column_major_matrix) {
    Mat4 m{};
    for (int row = 0; row < 4; ++row)
        for (int col = 0; col < 4; ++col) m[static_cast<std::size_t>(row * 4 + col)] = column_major_matrix[static_cast<std::size_t>(col * 4 + row)];
    return m;
}

bool rigid_rotation(const Mat4& m, double tolerance) {
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) {
            double dot = 0.0;
            for (int k = 0; k < 3; ++k) dot += m[static_cast<std::size_t>(r * 4 + k)] * m[static_cast<std::size_t>(c * 4 + k)];
            if (std::abs(dot - (r == c ? 1.0 : 0.0)) > tolerance) return false;
        }
    const double det = m[0] * (m[5] * m[10] - m[6] * m[9]) - m[1] * (m[4] * m[10] - m[6] * m[8]) + m[2] * (m[4] * m[9] - m[5] * m[8]);
    return det > 0.0 && m[12] == 0.0 && m[13] == 0.0 && m[14] == 0.0 && std::abs(m[15] - 1.0) < 1e-12;
}

// The row-major rigid matrix of a translation and a unit quaternion (x, y, z, w), in double from the stored floats.
Mat4 trs_matrix(const std::array<float, 3>& t, const std::array<float, 4>& q) {
    const double x = q[0], y = q[1], z = q[2], w = q[3];
    return {1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w), t[0],
            2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w), t[1],
            2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y), t[2],
            0, 0, 0, 1};
}

} // namespace

std::vector<UzSkelBone> uzskel_from_joints(const std::vector<SkinnedGlbJoint>& joints, UzSkelConversion* stats) {
    if (joints.empty() || joints.size() > kUzSkelMaxBones) reject_format("the skin has 1 to 256 joints");
    UzSkelConversion local_stats;
    UzSkelConversion& s = stats ? *stats : local_stats;
    s = {};
    s.joints = static_cast<std::uint32_t>(joints.size());
    std::vector<Mat4> engine_bind(joints.size());
    std::vector<UzSkelBone> bones;
    for (std::size_t j = 0; j < joints.size(); ++j) {
        const auto& joint = joints[j];
        if (joint.parent >= static_cast<int>(j) || joint.parent < -1) reject_format("joint " + joint.name + " must come after its parent");
        if (joint.parent_outside_skin) ++s.joints_under_non_joint_parent;
        // The bind is the skin's definition: inverse(inverseBindMatrices[j]), rigid. The node world is only compared.
        const Mat4 ibm = row_major(joint.inverse_bind);
        if (!rigid_rotation(ibm, 1e-4)) reject_format("joint " + joint.name + " inverse bind is not rigid (scale, shear or mirror)");
        const Mat4 bind = rigid_inverse(ibm);
        const Mat4 world = row_major(joint.world);
        double pose = 0.0;
        for (std::size_t k = 0; k < 16; ++k) pose = std::max(pose, std::abs(world[k] - bind[k]));
        s.max_pose_vs_bind = std::max(s.max_pose_vs_bind, pose);
        if (pose > 1e-5) ++s.posed_joints;
        Mat4 e = multiply(multiply(kEngineAxes, bind), rigid_inverse(kEngineAxes));
        e[3] *= 100.0; e[7] *= 100.0; e[11] *= 100.0;
        engine_bind[j] = e;
        const Mat4 local = joint.parent < 0 ? e : multiply(rigid_inverse(engine_bind[static_cast<std::size_t>(joint.parent)]), e);
        if (!rigid_rotation(local, 1e-4)) reject_format("joint " + joint.name + " local bind is not rigid (scale or shear)");
        const auto q = quaternion_xyzw(local);
        UzSkelBone bone;
        bone.name = joint.name;
        bone.parent = joint.parent;
        bone.translation = {static_cast<float>(local[3]), static_cast<float>(local[7]), static_cast<float>(local[11])};
        bone.rotation = {static_cast<float>(q[0]), static_cast<float>(q[1]), static_cast<float>(q[2]), static_cast<float>(q[3])};
        bones.push_back(std::move(bone));
    }
    // Preservation proof: the engine recomposes the bind from the stored float32 TRS chain (skeleton_io + ComputeInverse-
    // BindMatrices); recompose it here and require every engine-space bind back.
    std::vector<Mat4> recomposed(bones.size());
    for (std::size_t j = 0; j < bones.size(); ++j) {
        const Mat4 local = trs_matrix(bones[j].translation, bones[j].rotation);
        recomposed[j] = bones[j].parent < 0 ? local : multiply(recomposed[static_cast<std::size_t>(bones[j].parent)], local);
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c)
                s.max_recomposition_rotation_error = std::max(s.max_recomposition_rotation_error,
                                                              std::abs(recomposed[j][static_cast<std::size_t>(r * 4 + c)] - engine_bind[j][static_cast<std::size_t>(r * 4 + c)]));
            s.max_recomposition_translation_error_cm = std::max(s.max_recomposition_translation_error_cm,
                                                                std::abs(recomposed[j][static_cast<std::size_t>(r * 4 + 3)] - engine_bind[j][static_cast<std::size_t>(r * 4 + 3)]));
        }
    }
    if (s.max_recomposition_rotation_error > 1e-5 || s.max_recomposition_translation_error_cm > 1e-3)
        reject_format("the written bind does not reproduce the skin's bind (rotation " + std::to_string(s.max_recomposition_rotation_error) + ", translation " +
                      std::to_string(s.max_recomposition_translation_error_cm) + " cm)");
    return bones;
}

CookResult cook_uzengine_textures(const std::filesystem::path& uzpainter_exe, const std::string& set_name, const std::filesystem::path& out_dir,
                                  const CookTextures& textures, std::chrono::milliseconds timeout) {
    CookResult result;
    auto mismatch = [&](const std::string& m) { result.mismatches.push_back(m); };
    std::error_code ec;
    if (!std::filesystem::is_regular_file(uzpainter_exe, ec)) throw std::invalid_argument("UzPainter executable not found: " + uzpainter_exe.string());
    if (set_name.empty() || set_name.find_first_of("/\\:") != std::string::npos || set_name == "." || set_name == "..")
        throw std::invalid_argument("a texture set name is one file-name stem: '" + set_name + "'");
    std::vector<std::pair<const char*, const std::filesystem::path*>> inputs{{"albedo", &textures.albedo}, {"normal", &textures.normal}, {"orm", &textures.orm}};
    if (!textures.emissive.empty()) inputs.push_back({"emissive", &textures.emissive});
    if (!textures.height.empty()) {
        if (!(std::isfinite(textures.height_cm) && textures.height_cm > 0)) throw std::invalid_argument("a height needs its depth in centimetres");
        inputs.push_back({"height", &textures.height});
    }
    std::map<std::string, std::string> input_sha;
    for (const auto& [role, path] : inputs) {
        if (!std::filesystem::is_regular_file(*path, ec)) throw std::invalid_argument(std::string("missing ") + role + " PNG: " + path->string());
        input_sha[role] = sha256_of_file(*path);
    }
    std::filesystem::create_directories(out_dir);
    const std::wstring set_w(set_name.begin(), set_name.end());
    std::vector<std::wstring> arguments{L"cook-uzengine", L"--set", std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(set_name.data()), set_name.size())).wstring(),
                                        L"--out", std::filesystem::absolute(out_dir).wstring(), L"--normal-convention", L"opengl",
                                        L"--albedo", std::filesystem::absolute(textures.albedo).wstring(),
                                        L"--normal", std::filesystem::absolute(textures.normal).wstring(),
                                        L"--orm", std::filesystem::absolute(textures.orm).wstring()};
    if (!textures.emissive.empty()) {
        arguments.push_back(L"--emissive");
        arguments.push_back(std::filesystem::absolute(textures.emissive).wstring());
    }
    if (!textures.height.empty())
        for (const std::wstring& a : {std::wstring(L"--height"), std::filesystem::absolute(textures.height).wstring(), std::wstring(L"--height-cm"), std::to_wstring(textures.height_cm)}) arguments.push_back(a);
    (void)set_w;
#ifdef _WIN32
    SetEnvironmentVariableW(L"UZP_HEADLESS", L"1");
    SetEnvironmentVariableW(L"UZP_NO_CACHE", L"1");
#else
    ::setenv("UZP_HEADLESS", "1", 1);
    ::setenv("UZP_NO_CACHE", "1", 1);
#endif
    const ChildRun run = run_hidden_child(uzpainter_exe, arguments, timeout);
    result.exit_code = run.exit_code;
    result.timed_out = run.timed_out;
    result.stdout_text = run.out;
    result.stderr_text = run.err;
    result.seconds = run.seconds;
    if (run.timed_out) mismatch("the cook did not finish within the timeout and was terminated");
    if (run.exit_code != 0) mismatch("cook exit code " + std::to_string(run.exit_code) + ": " + run.err.substr(0, run.err.find('\n')));
    result.receipt = nlohmann::json::parse(run.out, nullptr, false);
    if (result.receipt.is_discarded() || !result.receipt.is_object()) {
        if (run.exit_code == 0) mismatch("the cook printed no JSON receipt");
        result.receipt = nullptr;
        return result;
    }
    if (result.receipt.value("verb", "") != "cook-uzengine" || result.receipt.value("set", "") != set_name) mismatch("receipt verb or set differs");
    // Inputs by hash.
    std::map<std::string, std::string> receipt_inputs;
    for (const auto& entry : result.receipt.value("inputs", nlohmann::json::array()))
        if (entry.is_object() && entry.value("sha256", nlohmann::json()).is_string()) receipt_inputs[entry.value("map", "")] = entry["sha256"].get<std::string>();
    for (const auto& [role, sha] : input_sha) {
        const auto it = receipt_inputs.find(role);
        if (it == receipt_inputs.end()) mismatch(std::string("receipt lists no input ") + role);
        else if (it->second != sha) mismatch(std::string("receipt input ") + role + " hash " + it->second + " differs from the given PNG " + sha);
    }
    for (const auto& entry : result.receipt.value("inputs", nlohmann::json::array()))
        if (entry.is_object() && entry.value("map", "") == "normal" && entry.value("convention", "") != "opengl") mismatch("receipt normal convention is not opengl");
    // Outputs: existence, bytes, hash, header rules, receipt agreement.
    std::set<std::string> cooked_textures;
    for (const auto& entry : result.receipt.value("files", nlohmann::json::array())) {
        CookedFile file;
        file.receipt_entry = entry;
        file.path = entry.value("path", "");
        file.format = entry.value("format", "");
        file.bytes = entry.value("bytes", 0ull);
        file.sha256 = entry.value("sha256", "");
        auto bad = [&](const std::string& m) { file.mismatches.push_back(m); };
        if (!plain_relative_file(file.path)) bad("receipt path is not a plain relative file name");
        else {
            const auto full = out_dir / std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(file.path.data()), file.path.size()));
            if (!std::filesystem::is_regular_file(full, ec)) bad("file missing on disk");
            else {
                const std::string bytes = read_file(full);
                if (bytes.size() != file.bytes) bad("byte count differs from the receipt");
                if (uzasset::assembly::sha256_hex(bytes) != file.sha256) bad("SHA-256 differs from the receipt");
                if (file.format == "uztexture") {
                    try {
                        const UzTextureInfo info = inspect_uztexture(bytes);
                        const nlohmann::json meta = entry.value("uztexture", nlohmann::json::object());
                        if (meta.value("format", "") != uztexture_format_name(info.format)) bad("header format " + std::string(uztexture_format_name(info.format)) + " differs from the receipt's " + meta.value("format", ""));
                        if (meta.value("srgb", !info.srgb) != info.srgb) bad("header sRGB flag differs from the receipt");
                        const nlohmann::json size = meta.value("size", nlohmann::json::array());
                        if (!size.is_array() || size.size() != 2 || size[0] != info.width || size[1] != info.height) bad("header size differs from the receipt");
                        if (meta.value("mips", 0u) != info.mip_count) bad("header mip count differs from the receipt");
                        cooked_textures.insert(file.path);
                    } catch (const std::invalid_argument& e) {
                        bad(std::string("uztexture rule: ") + e.what());
                    }
                } else if (file.format == "uzmat") {
                    nlohmann::json graph = nlohmann::json::parse(bytes, nullptr, false);
                    if (graph.is_discarded()) {  // the file may hold two documents (graph, then the inline scene block)
                        const auto brace = bytes.find("\n{");
                        graph = nlohmann::json::parse(bytes.substr(0, brace == std::string::npos ? bytes.size() : brace + 1), nullptr, false);
                    }
                    if (graph.is_discarded() || !graph.is_object()) bad("uzmat is not JSON");
                    else {
                        if (graph.value("version", 0) != 1) bad("uzmat version is not 1");
                        if (graph.value("name", "") != set_name) bad("uzmat name is not the set");
                        if (graph.value("domain", "") != "Surface" || graph.value("shadingModel", "") != "DefaultLit") bad("uzmat domain or shading model unexpected");
                        const std::string blend = graph.value("blendMode", "");
                        if (blend != "Opaque" && blend != "Masked") bad("uzmat blend mode " + blend + " unexpected");
                        bool output = false;
                        for (const auto& node : graph.value("expressions", nlohmann::json::array())) {
                            if (!node.is_object()) continue;
                            if (node.value("id", 0) == 1 && node.value("type", "") == "PBROutput") output = node.value("inputs", nlohmann::json::array()).size() == 7;
                            if (node.value("type", "") == "TextureSample") {
                                const std::string texture = node.value("stringParams", nlohmann::json::object()).value("texturePath", "");
                                if (!plain_relative_file(texture)) bad("TextureSample path is not a plain relative file name");
                                file.mismatches.push_back("texture:" + texture);  // resolved below against the cooked set
                            }
                        }
                        if (!output) bad("uzmat has no PBROutput (id 1) with 7 inputs");
                        if (const auto relief = graph.find("relief"); !textures.height.empty()) {
                            if (relief == graph.end() || !relief->is_object() || std::abs(relief->value("depth", 0.0) - textures.height_cm) > 1e-5) bad("uzmat has no relief of the given depth");
                            else file.mismatches.push_back("texture:" + relief->value("height", ""));
                        } else if (relief != graph.end()) bad("uzmat has a relief that nobody gave");
                    }
                }
            }
        }
        result.files.push_back(std::move(file));
    }
    // Every material texture path must be one of the cooked textures.
    for (auto& file : result.files) {
        std::vector<std::string> kept;
        for (const auto& m : file.mismatches) {
            if (m.rfind("texture:", 0) == 0) {
                const std::string texture = m.substr(8);
                if (!cooked_textures.count(texture)) kept.push_back("uzmat samples " + texture + ", which the cook did not write");
            } else {
                kept.push_back(m);
            }
        }
        file.mismatches = std::move(kept);
        file.verified = file.mismatches.empty();
        if (!file.verified) for (const auto& m : file.mismatches) mismatch(file.path + ": " + m);
    }
    std::size_t textures_written = 0, materials_written = 0;
    for (const auto& file : result.files) {
        if (file.format == "uztexture" && file.verified) ++textures_written;
        if (file.format == "uzmat" && file.verified) ++materials_written;
    }
    if (textures_written < 4) mismatch("fewer than the four textures of the uzengine preset were cooked and verified");
    if (materials_written != 1) mismatch("the cook did not write exactly one verified .uzmat");
    result.verified = run.exit_code == 0 && !run.timed_out && result.mismatches.empty();
    return result;
}

UzmatDerivation derive_uzmat(std::string_view uzpainter_uzmat, const std::string& alpha_mode, bool double_sided, double alpha_cutoff) {
    UzmatDerivation result;
    const Json original = Json::parse(uzpainter_uzmat.begin(), uzpainter_uzmat.end(), nullptr, false);
    if (original.is_discarded() || !original.is_object()) {
        result.mismatches.push_back("the UzPainter .uzmat is not a JSON object");
        return result;
    }
    const Json* output = nullptr;
    std::size_t output_index = 0, outputs = 0;
    const Json expressions = original.value("expressions", Json::array());
    for (std::size_t i = 0; expressions.is_array() && i < expressions.size(); ++i)
        if (expressions[i].is_object() && expressions[i].value("type", "") == "PBROutput") {
            output = &expressions[i];
            output_index = i;
            ++outputs;
        }
    const auto field = [](const Json& object, const char* key) { return object.is_object() && object.contains(key) ? object.at(key) : Json(); };
    result.uzpainter = {{"blendMode", field(original, "blendMode")}, {"twoSided", field(original, "twoSided")},
                        {"alphaClipThreshold", output ? field(field(*output, "floatParams"), "alphaClipThreshold") : Json()}};
    const bool mask = alpha_mode == "MASK";
    const std::string expected_blend = alpha_mode == "OPAQUE" ? "Opaque" : mask ? "Masked" : "";
    if (expected_blend.empty())
        result.mismatches.push_back("the delivery's alpha mode " + alpha_mode + " has no UzEngine blend this cook derives");
    else if (original.value("blendMode", "") != expected_blend)
        result.mismatches.push_back("UzPainter cooked blendMode " + original.value("blendMode", std::string("(none)")) + ", the delivery's " +
                                    alpha_mode + " is " + expected_blend);
    if (!original.contains("twoSided") || !original.at("twoSided").is_boolean())
        result.mismatches.push_back("the UzPainter .uzmat has no boolean twoSided");
    if (mask && outputs != 1)
        result.mismatches.push_back("a MASK material needs exactly one PBROutput; the graph has " + std::to_string(outputs));
    if (mask && !(std::isfinite(alpha_cutoff) && alpha_cutoff >= 0.0 && alpha_cutoff <= 1.0))
        result.mismatches.push_back("the delivery's alpha cutoff is not in [0, 1]");
    if (!result.mismatches.empty()) return result;

    Json derived = original;
    std::set<std::string> allowed{"/twoSided"};
    derived["twoSided"] = double_sided;
    if (mask) {
        const std::string params = "/expressions/" + std::to_string(output_index) + "/floatParams";
        Json& node = derived["expressions"][output_index];
        if (!node.contains("floatParams") || !node.at("floatParams").is_object()) {
            node["floatParams"] = Json::object();
            allowed.insert(params);  // the object holding the cutoff is created (or replaces a non-object)
        }
        node["floatParams"]["alphaClipThreshold"] = alpha_cutoff;
        allowed.insert(params + "/alphaClipThreshold");
    }
    // The JSON Patch from UzPainter's graph to the derived one: every operation must address one of the fields set above.
    for (const auto& op : Json::diff(original, derived)) {
        const std::string path = op.value("path", "");
        if (allowed.count(path)) result.changed.push_back(path);
        else result.mismatches.push_back("the derivation would change " + path);
    }
    if (!result.mismatches.empty()) {
        result.changed.clear();
        return result;
    }
    if (result.changed.empty()) {
        result.bytes.assign(uzpainter_uzmat.begin(), uzpainter_uzmat.end());  // nothing to derive: UzPainter's bytes
        return result;
    }
    const bool newline = !uzpainter_uzmat.empty() && uzpainter_uzmat.back() == '\n';
    result.bytes = derived.dump() + (newline ? "\n" : "");
    return result;
}

} // namespace uzasset::delivery
