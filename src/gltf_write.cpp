#include "uzasset/gltf_write.hpp"

#include <windows.h>

#include <mikktspace.h>
#include <spng.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <stdexcept>
#include <unordered_map>

namespace uzasset {
namespace {

using Json = nlohmann::json;
using Mat4 = rig::Mat4;  // row-major, column vectors (rig.hpp)

constexpr std::uint32_t kMaxDomains = 65536;
constexpr std::uint32_t kMaxJoints = 65536;
constexpr std::size_t kMaxInfluences = 8;
constexpr std::uint32_t kFloat = 5126, kUnsignedInt = 5125, kUnsignedShort = 5123, kUnsignedByte = 5121;
constexpr std::uint32_t kArrayBuffer = 34962, kElementArrayBuffer = 34963;
constexpr double kSkinTolerance = 1e-5;

[[noreturn]] void reject(const std::string& what) { throw std::invalid_argument(what); }

Vec3 to_file_basis(const Vec3& p, SourceBasis basis) {
    // Blender-style +Z up, -Y forward -> glTF +Y up, +Z forward: a rotation of -90 degrees about X (det +1).
    return basis == SourceBasis::blender_z_up ? Vec3{p.x, p.z, -p.y} : p;
}

float to_f32(double value, const char* what) {
    if (!std::isfinite(value)) reject(std::string("Nonfinite ") + what);
    if (std::abs(value) > static_cast<double>(FLT_MAX)) reject(std::string(what) + " outside float32 range");
    return static_cast<float>(value);
}

std::array<float, 3> to_f32(const Vec3& v, const char* what) {
    return {to_f32(v.x, what), to_f32(v.y, what), to_f32(v.z, what)};
}

Vec3 unit(const Vec3& v, const char* what) {
    if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) reject(std::string("Nonfinite ") + what);
    const double length = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    if (!std::isfinite(length) || length <= 0.0) reject(std::string("Zero-length ") + what);
    return {v.x / length, v.y / length, v.z / length};
}

// ---- Matrices (row-major, column vectors) ----

Mat4 multiply(const Mat4& a, const Mat4& b) {
    Mat4 r{};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            for (int k = 0; k < 4; ++k) r[i * 4 + j] += a[i * 4 + k] * b[k * 4 + j];
    return r;
}

// Inverse of a rigid matrix: [R^T, -R^T t].
Mat4 rigid_inverse(const Mat4& m) {
    Mat4 r{};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) r[i * 4 + j] = m[j * 4 + i];
        r[i * 4 + 3] = -(m[0 * 4 + i] * m[3] + m[1 * 4 + i] * m[7] + m[2 * 4 + i] * m[11]);
    }
    r[15] = 1.0;
    return r;
}

// The bind in the file basis: B' = C B C^T with C the basis rotation (identity for glTF Y-up sources).
Mat4 convert_bind(const Mat4& b, SourceBasis basis) {
    if (basis == SourceBasis::gltf_y_up) return b;
    const Mat4 c{1, 0, 0, 0, 0, 0, 1, 0, 0, -1, 0, 0, 0, 0, 0, 1};
    Mat4 ct{};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) ct[i * 4 + j] = c[j * 4 + i];
    return multiply(multiply(c, b), ct);
}

std::array<double, 4> quaternion_from(const Mat4& m) {  // (x, y, z, w) of the rotation part, Shepperd's method
    const double m00 = m[0], m11 = m[5], m22 = m[10], trace = m00 + m11 + m22;
    std::array<double, 4> q{};
    if (trace > 0) {
        const double s = std::sqrt(trace + 1.0) * 2;
        q = {(m[9] - m[6]) / s, (m[2] - m[8]) / s, (m[4] - m[1]) / s, 0.25 * s};
    } else if (m00 > m11 && m00 > m22) {
        const double s = std::sqrt(1.0 + m00 - m11 - m22) * 2;
        q = {0.25 * s, (m[1] + m[4]) / s, (m[2] + m[8]) / s, (m[9] - m[6]) / s};
    } else if (m11 > m22) {
        const double s = std::sqrt(1.0 + m11 - m00 - m22) * 2;
        q = {(m[1] + m[4]) / s, 0.25 * s, (m[6] + m[9]) / s, (m[2] - m[8]) / s};
    } else {
        const double s = std::sqrt(1.0 + m22 - m00 - m11) * 2;
        q = {(m[2] + m[8]) / s, (m[6] + m[9]) / s, 0.25 * s, (m[4] - m[1]) / s};
    }
    const double n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    for (double& v : q) v /= n;
    if (q[3] < 0)
        for (double& v : q) v = -v;
    return q;
}

Mat4 trs(const std::array<float, 3>& t, const std::array<float, 4>& qf) {  // q = (x, y, z, w), renormalised
    double x = qf[0], y = qf[1], z = qf[2], w = qf[3];
    const double n = std::sqrt(x * x + y * y + z * z + w * w);
    x /= n, y /= n, z /= n, w /= n;
    return {1 - 2 * (y * y + z * z), 2 * (x * y - z * w),     2 * (x * z + y * w),     t[0],
            2 * (x * y + z * w),     1 - 2 * (x * x + z * z), 2 * (y * z - x * w),     t[1],
            2 * (x * z - y * w),     2 * (y * z + x * w),     1 - 2 * (x * x + y * y), t[2],
            0,                       0,                       0,                       1};
}

// The joints as written: local TRS from the converted binds, the world matrices recomposed from those float32 values
// and the inverse binds as their rigid inverses, so the file is self-consistent to float precision.
struct JointData {
    std::vector<Mat4> bind;  // converted source binds (file basis)
    std::vector<std::array<float, 3>> translation;
    std::vector<std::array<float, 4>> rotation;  // x, y, z, w
    std::vector<Mat4> world;                     // recomposed from the float TRS chain
    std::vector<std::array<float, 16>> inverse_bind;  // column-major
};

JointData joint_data(const rig::Skeleton& skeleton, SourceBasis basis) {
    const std::size_t n = skeleton.bones.size();
    JointData d;
    d.bind.resize(n);
    d.translation.resize(n);
    d.rotation.resize(n);
    d.world.resize(n);
    d.inverse_bind.resize(n);
    for (std::size_t j = 0; j < n; ++j) d.bind[j] = convert_bind(skeleton.bones[j].bind, basis);
    std::vector<std::uint8_t> done(n, 0);
    // Parents first: validate_skeleton guarantees an acyclic hierarchy, so walking up always terminates.
    for (std::size_t start = 0; start < n; ++start) {
        std::vector<std::size_t> chain;
        for (int j = static_cast<int>(start); j >= 0 && !done[static_cast<std::size_t>(j)]; j = skeleton.bones[j].parent)
            chain.push_back(static_cast<std::size_t>(j));
        for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
            const std::size_t j = *it;
            const int parent = skeleton.bones[j].parent;
            const Mat4 local = parent < 0 ? d.bind[j] : multiply(rigid_inverse(d.bind[static_cast<std::size_t>(parent)]), d.bind[j]);
            d.translation[j] = {to_f32(local[3], "joint translation"), to_f32(local[7], "joint translation"),
                                to_f32(local[11], "joint translation")};
            const auto q = quaternion_from(local);
            d.rotation[j] = {static_cast<float>(q[0]), static_cast<float>(q[1]), static_cast<float>(q[2]),
                             static_cast<float>(q[3])};
            const Mat4 local_file = trs(d.translation[j], d.rotation[j]);
            d.world[j] = parent < 0 ? local_file : multiply(d.world[static_cast<std::size_t>(parent)], local_file);
            const Mat4 inverse = rigid_inverse(d.world[j]);
            for (int c = 0; c < 4; ++c)
                for (int r = 0; r < 4; ++r) d.inverse_bind[j][c * 4 + r] = to_f32(inverse[r * 4 + c], "inverse bind");
            done[j] = 1;
        }
    }
    return d;
}

// Weights per position as written: positive influences by decreasing weight (ties by joint), normalised, the largest
// adjusted so the float32 sum is 1 to rounding. Unused slots hold joint 0 with weight 0.
struct PackedWeights {
    std::vector<std::array<std::uint16_t, kMaxInfluences>> joints;
    std::vector<std::array<float, kMaxInfluences>> weights;
    std::vector<std::uint8_t> count;
    std::uint32_t sets{};
};

PackedWeights pack_weights(const GlbSkin& skin, std::size_t positions) {
    if (skin.weights.size() != positions)
        reject("Skin weights list " + std::to_string(skin.weights.size()) + " vertices; the mesh has " +
               std::to_string(positions) + " positions");
    PackedWeights p;
    p.joints.assign(positions, {});
    p.weights.assign(positions, {});
    p.count.assign(positions, 0);
    std::size_t widest = 1;
    for (std::size_t v = 0; v < positions; ++v) {
        const auto& list = skin.weights[v];
        if (list.size() > kMaxInfluences)
            reject("Vertex " + std::to_string(v) + " has more than 8 influences");
        std::vector<rig::Influence> positive;
        double sum = 0;
        for (const auto& i : list) {
            if (i.bone < 0 || static_cast<std::size_t>(i.bone) >= skin.skeleton.bones.size())
                reject("Vertex " + std::to_string(v) + " names a joint outside the skeleton");
            if (!std::isfinite(i.weight) || i.weight < 0) reject("Vertex " + std::to_string(v) + " has a negative or nonfinite weight");
            if (i.weight > 0) positive.push_back(i), sum += i.weight;
        }
        if (positive.empty() || !(sum > 0) || !std::isfinite(sum)) reject("Vertex " + std::to_string(v) + " has no weight");
        std::stable_sort(positive.begin(), positive.end(), [](const rig::Influence& a, const rig::Influence& b) {
            return a.weight != b.weight ? a.weight > b.weight : a.bone < b.bone;
        });
        for (std::size_t a = 1; a < positive.size(); ++a)
            for (std::size_t b = 0; b < a; ++b)
                if (positive[a].bone == positive[b].bone) reject("Vertex " + std::to_string(v) + " names a joint twice");
        float rest = 0;
        for (std::size_t k = 1; k < positive.size(); ++k) {
            p.weights[v][k] = static_cast<float>(positive[k].weight / sum);
            rest += p.weights[v][k];
        }
        p.weights[v][0] = 1.0f - rest;
        for (std::size_t k = 0; k < positive.size(); ++k) p.joints[v][k] = static_cast<std::uint16_t>(positive[k].bone);
        p.count[v] = static_cast<std::uint8_t>(positive.size());
        widest = std::max(widest, positive.size());
    }
    p.sets = static_cast<std::uint32_t>((widest + 3) / 4);
    return p;
}

} // namespace

const char* alpha_mode_name(AlphaMode mode) {
    switch (mode) {
    case AlphaMode::mask: return "MASK";
    case AlphaMode::blend: return "BLEND";
    default: return "OPAQUE";
    }
}

const char* texture_role_name(TextureRole role) {
    switch (role) {
    case TextureRole::normal: return "normal";
    case TextureRole::orm: return "orm";
    default: return "base_color";
    }
}

PngInfo inspect_png(std::string_view bytes) {
    static constexpr unsigned char kSignature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    if (bytes.size() < 8 + 25 || std::memcmp(bytes.data(), kSignature, 8) != 0) reject("Not a PNG (signature)");
    const auto* b = reinterpret_cast<const unsigned char*>(bytes.data());
    const auto be32 = [&](std::size_t at) {
        return (std::uint32_t(b[at]) << 24) | (std::uint32_t(b[at + 1]) << 16) | (std::uint32_t(b[at + 2]) << 8) | b[at + 3];
    };
    if (be32(8) != 13 || std::memcmp(b + 12, "IHDR", 4) != 0) reject("PNG must start with a 13-byte IHDR chunk");
    // Chunk walk: every chunk inside the buffer with its CRC; IEND last, empty, at the very end.
    bool idat = false, iend = false;
    for (std::size_t at = 8; at < bytes.size();) {
        if (iend) reject("PNG has bytes after IEND");
        if (bytes.size() - at < 12) reject("PNG chunk truncated");
        const std::uint64_t length = be32(at);
        if (length > 0x7FFFFFFFu || length > bytes.size() - at - 12) reject("PNG chunk truncated");
        std::uint32_t crc = 0xFFFFFFFFu;
        for (std::size_t i = at + 4; i < at + 8 + length; ++i) {
            crc ^= b[i];
            for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
        const std::string type(bytes.substr(at + 4, 4));
        if ((crc ^ 0xFFFFFFFFu) != be32(at + 8 + static_cast<std::size_t>(length))) reject("PNG " + type + " chunk CRC mismatch");
        if (type == "IDAT") idat = true;
        if (type == "IEND") {
            if (length != 0) reject("PNG IEND chunk is not empty");
            iend = true;
        }
        at += 12 + static_cast<std::size_t>(length);
    }
    if (!idat || !iend) reject("PNG needs IDAT and IEND chunks");
    PngInfo info{be32(16), be32(20), b[24], b[25]};
    if (info.width == 0 || info.height == 0 || info.width > 0x7FFFFFFFu || info.height > 0x7FFFFFFFu)
        reject("PNG size must be nonzero");
    const unsigned depth = info.bit_depth;
    bool valid = false;
    switch (info.color_type) {
    case 0: valid = depth == 1 || depth == 2 || depth == 4 || depth == 8 || depth == 16; break;
    case 3: valid = depth == 1 || depth == 2 || depth == 4 || depth == 8; break;
    case 2: case 4: case 6: valid = depth == 8 || depth == 16; break;
    default: break;
    }
    if (!valid) reject("PNG IHDR has an invalid bit depth/colour type pair");
    if (b[26] != 0 || b[27] != 0) reject("PNG IHDR has an unknown compression or filter method");
    if (b[28] != 0) reject("PNG uses Adam7 interlacing; delivery textures must not be interlaced");
    // Fixed limits from the IHDR, before any decoder state or buffer exists.
    if (info.width > kMaxPngSide || info.height > kMaxPngSide)
        reject("PNG is " + std::to_string(info.width) + " x " + std::to_string(info.height) + "; at most " +
               std::to_string(kMaxPngSide) + " pixels per side");
    const unsigned channels = info.color_type == 2 ? 3 : info.color_type == 6 ? 4 : info.color_type == 4 ? 2 : 1;
    const std::uint64_t row_bytes = (std::uint64_t(info.width) * channels * depth + 7) / 8;
    if (row_bytes * info.height > kMaxPngDecodedBytes) reject("PNG decoded data exceeds the 2 GiB limit");
    // Full decode, row by row (one row buffer of at most 128 KiB), in the file's own format; every call checked.
    std::unique_ptr<spng_ctx, decltype(&spng_ctx_free)> ctx(spng_ctx_new(0), spng_ctx_free);
    if (!ctx) throw std::runtime_error("spng: cannot create a decoder");
    const auto ok = [](int err, const char* step) {
        if (err) reject(std::string("PNG does not decode (") + step + "): " + spng_strerror(err));
    };
    ok(spng_set_crc_action(ctx.get(), SPNG_CRC_ERROR, SPNG_CRC_ERROR), "crc action");
    ok(spng_set_image_limits(ctx.get(), kMaxPngSide, kMaxPngSide), "image limits");
    ok(spng_set_chunk_limits(ctx.get(), bytes.size(), bytes.size()), "chunk limits");
    ok(spng_set_png_buffer(ctx.get(), bytes.data(), bytes.size()), "buffer");
    std::size_t image_size = 0;
    ok(spng_decoded_image_size(ctx.get(), SPNG_FMT_PNG, &image_size), "decoded size");
    if (image_size != row_bytes * info.height) reject("PNG decoded size differs from its IHDR");
    ok(spng_decode_image(ctx.get(), nullptr, 0, SPNG_FMT_PNG, SPNG_DECODE_PROGRESSIVE), "decode start");
    std::vector<unsigned char> row(static_cast<std::size_t>(row_bytes));
    std::uint64_t decoded = 0;
    for (int err = 0; err != SPNG_EOI;) {
        err = spng_decode_row(ctx.get(), row.data(), row.size());
        if (err && err != SPNG_EOI) ok(err, "row");
        decoded += row.size();
    }
    if (decoded != row_bytes * info.height) reject("PNG decoded rows differ from its IHDR");
    return info;
}

void check_png_role(const PngInfo& info, TextureRole role, AlphaMode alpha, const std::string& what) {
    const bool rgb = info.color_type == 2, rgba = info.color_type == 6;
    switch (role) {
    case TextureRole::base_color:
        if (!(rgb || rgba)) reject(what + " must be an RGB or RGBA PNG");
        if (info.bit_depth != 8) reject(what + " must be 8-bit (sRGB colour)");
        if (alpha != AlphaMode::opaque && !rgba) reject(what + " must be RGBA for a MASK or BLEND material");
        break;
    case TextureRole::normal:
    case TextureRole::orm:
        if (!rgb) reject(what + " must be an RGB PNG (no alpha, grey or palette)");
        break;
    }
}

namespace {

void validate(const IndexedMesh& mesh, const GlbWriteOptions& options) {
    if (mesh.triangles.empty()) reject("Mesh has no triangles");
    if (mesh.material_domain.size() != mesh.triangles.size()) reject("material_domain size differs from triangle count");
    if (mesh.corner_uv && mesh.corner_uv->size() != mesh.triangles.size()) reject("corner_uv size differs from triangle count");
    for (const auto& t : mesh.triangles)
        for (const auto index : t)
            if (index >= mesh.positions.size()) reject("Triangle index outside positions");
    for (const auto d : mesh.material_domain)
        if (d >= kMaxDomains) reject("Material domain exceeds 65535");
    if (options.normals == NormalMode::provided &&
        (!options.corner_normals || options.corner_normals->size() != mesh.triangles.size()))
        reject("Provided normals need one entry per triangle");
    if (options.tangents && (options.normals == NormalMode::none || !mesh.corner_uv))
        reject("Tangents need normals and corner UVs");
    if (!options.materials.empty()) {
        const std::uint32_t count = *std::max_element(mesh.material_domain.begin(), mesh.material_domain.end()) + 1;
        if (options.materials.size() != count)
            reject("Textured materials must list one material per domain (" + std::to_string(count) + ")");
        for (const auto& m : options.materials) {
            const std::string what = "Material '" + m.name + "'";
            if (m.name.empty()) reject("Textured material needs a name");
            for (const double f : m.base_color_factor)
                if (!std::isfinite(f) || f < 0.0 || f > 1.0) reject(what + " baseColorFactor must be within [0, 1]");
            for (const double f : {m.metallic_factor, m.roughness_factor})
                if (!std::isfinite(f) || f < 0.0 || f > 1.0) reject(what + " metallic/roughness factor must be within [0, 1]");
            if (m.alpha_mode == AlphaMode::mask && (!std::isfinite(m.alpha_cutoff) || m.alpha_cutoff < 0.0))
                reject(what + " alphaCutoff must be finite and nonnegative");
            const std::pair<const std::string*, TextureRole> roles[] = {
                {&m.base_color_png, TextureRole::base_color}, {&m.normal_png, TextureRole::normal}, {&m.orm_png, TextureRole::orm}};
            for (const auto& [png, role] : roles)
                if (!png->empty()) check_png_role(inspect_png(*png), role, m.alpha_mode, what + " " + texture_role_name(role));
            if ((!m.base_color_png.empty() || !m.normal_png.empty() || !m.orm_png.empty()) && !mesh.corner_uv)
                reject(what + " binds a texture; the mesh needs corner UVs (TEXCOORD_0)");
            if (!m.normal_png.empty() && !options.tangents)
                reject(what + " binds a normal map; write TANGENT (options.tangents) so consumers use the pinned MikkTSpace");
        }
    }
    if (options.skin) {
        const auto& bones = options.skin->skeleton.bones;
        if (bones.empty()) reject("Skin skeleton has no bones");
        if (bones.size() > kMaxJoints) reject("Skin skeleton exceeds 65536 joints");
        rig::SkeletonValidationOptions o;
        o.check_mirror = false;
        const auto issues = rig::validate_skeleton(options.skin->skeleton, o);
        if (!issues.empty())
            reject("Invalid skin skeleton: " + issues.front().code + " " + issues.front().detail + " (" +
                   std::to_string(issues.size()) + " issues)");
    }
}

// Stable grouping by ascending material domain.
std::vector<std::uint32_t> file_order(const IndexedMesh& mesh) {
    std::vector<std::uint32_t> order(mesh.triangles.size());
    for (std::uint32_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](std::uint32_t a, std::uint32_t b) {
        return mesh.material_domain[a] < mesh.material_domain[b];
    });
    return order;
}

using VertexKey = std::array<std::uint32_t, 10>;  // position, uv (2), normal (3), tangent (4)

struct KeyHash {
    std::size_t operator()(const VertexKey& key) const noexcept {
        std::uint64_t h = 1469598103934665603ull;  // FNV-1a over the words
        for (const auto word : key) { h ^= word; h *= 1099511628211ull; }
        return static_cast<std::size_t>(h);
    }
};

struct Primitive {
    std::uint32_t domain{};
    std::vector<float> position, texcoord, normal, tangent, weights;  // weights: sets * 4 per vertex
    std::vector<std::uint16_t> joints;                                 // sets * 4 per vertex
    std::vector<std::uint32_t> indices;
};

void append(std::string& bin, const void* data, std::size_t bytes) {
    bin.append(static_cast<const char*>(data), bytes);
    while (bin.size() % 4) bin.push_back('\0');
}

// ---- MikkTSpace over the written corners ----
struct MikkData {
    const IndexedMesh* mesh;
    const std::vector<std::array<float, 3>>* positions;              // file basis, per position
    const std::vector<std::array<std::array<float, 3>, 3>>* normals; // file basis, per corner
    std::vector<std::array<std::array<float, 4>, 3>>* tangents;
};
MikkData& mikk(const SMikkTSpaceContext* c) { return *static_cast<MikkData*>(c->m_pUserData); }
int mikk_faces(const SMikkTSpaceContext* c) { return static_cast<int>(mikk(c).mesh->triangles.size()); }
int mikk_verts(const SMikkTSpaceContext*, const int) { return 3; }
void mikk_position(const SMikkTSpaceContext* c, float out[], const int f, const int v) {
    const auto& p = (*mikk(c).positions)[mikk(c).mesh->triangles[static_cast<std::size_t>(f)][static_cast<std::size_t>(v)]];
    out[0] = p[0], out[1] = p[1], out[2] = p[2];
}
void mikk_normal(const SMikkTSpaceContext* c, float out[], const int f, const int v) {
    const auto& n = (*mikk(c).normals)[static_cast<std::size_t>(f)][static_cast<std::size_t>(v)];
    out[0] = n[0], out[1] = n[1], out[2] = n[2];
}
void mikk_uv(const SMikkTSpaceContext* c, float out[], const int f, const int v) {
    const Vec2& uv = (*mikk(c).mesh->corner_uv)[static_cast<std::size_t>(f)][static_cast<std::size_t>(v)];
    out[0] = static_cast<float>(uv.x), out[1] = static_cast<float>(uv.y);  // source (bottom-left) convention
}
void mikk_set(const SMikkTSpaceContext* c, const float t[], const float sign, const int f, const int v) {
    (*mikk(c).tangents)[static_cast<std::size_t>(f)][static_cast<std::size_t>(v)] = {t[0], t[1], t[2], sign};
}

std::vector<std::array<std::array<float, 4>, 3>> mikk_tangents(
    const IndexedMesh& mesh, const std::vector<std::array<float, 3>>& positions,
    const std::vector<std::array<std::array<float, 3>, 3>>& normals) {
    std::vector<std::array<std::array<float, 4>, 3>> tangents(mesh.triangles.size());
    MikkData data{&mesh, &positions, &normals, &tangents};
    SMikkTSpaceInterface iface{};
    iface.m_getNumFaces = mikk_faces;
    iface.m_getNumVerticesOfFace = mikk_verts;
    iface.m_getPosition = mikk_position;
    iface.m_getNormal = mikk_normal;
    iface.m_getTexCoord = mikk_uv;
    iface.m_setTSpaceBasic = mikk_set;
    SMikkTSpaceContext ctx{&iface, &data};
    if (!genTangSpaceDefault(&ctx)) throw std::runtime_error("MikkTSpace tangent generation failed");
    for (auto& tri : tangents)
        for (auto& t : tri) {
            const auto u = to_f32(unit({t[0], t[1], t[2]}, "tangent (degenerate UV or normal)"), "tangent");
            t = {u[0], u[1], u[2], t[3] < 0 ? -1.0f : 1.0f};
        }
    return tangents;
}

// Written attributes per source triangle, computed once for the encoder and the verifier.
struct FileCorners {
    std::vector<std::array<float, 3>> positions;                // file basis, per position
    std::vector<std::array<std::array<float, 3>, 3>> normals;  // file basis, per source triangle corner
    std::vector<std::array<std::array<float, 4>, 3>> tangents; // MikkTSpace, per source triangle corner
};

FileCorners file_corners(const IndexedMesh& mesh, const GlbWriteOptions& options) {
    FileCorners out;
    out.positions.resize(mesh.positions.size());
    std::vector<Vec3> converted(mesh.positions.size());
    for (std::size_t i = 0; i < mesh.positions.size(); ++i) {
        converted[i] = to_file_basis(mesh.positions[i], options.basis);
        out.positions[i] = to_f32(converted[i], "position");
    }
    if (options.normals != NormalMode::none) {
        out.normals.resize(mesh.triangles.size());
        for (std::size_t t = 0; t < mesh.triangles.size(); ++t) {
            const auto& tri = mesh.triangles[t];
            if (options.normals == NormalMode::flat) {
                const auto& a = converted[tri[0]]; const auto& b = converted[tri[1]]; const auto& c = converted[tri[2]];
                const Vec3 e1{b.x - a.x, b.y - a.y, b.z - a.z}, e2{c.x - a.x, c.y - a.y, c.z - a.z};
                const auto n = to_f32(unit({e1.y * e2.z - e1.z * e2.y, e1.z * e2.x - e1.x * e2.z, e1.x * e2.y - e1.y * e2.x},
                                           "flat normal (degenerate triangle)"), "normal");
                out.normals[t] = {n, n, n};
            } else {
                for (std::size_t k = 0; k < 3; ++k)
                    out.normals[t][k] =
                        to_f32(unit(to_file_basis((*options.corner_normals)[t][k], options.basis), "provided normal"), "normal");
            }
        }
    }
    if (options.tangents) out.tangents = mikk_tangents(mesh, out.positions, out.normals);
    return out;
}

} // namespace

std::string encode_glb(const IndexedMesh& mesh, const GlbWriteOptions& options, GlbLayout* layout) {
    validate(mesh, options);
    auto corners = file_corners(mesh, options);
    const auto& position = corners.positions;
    const auto& corner_normal = corners.normals;
    const auto& corner_tangent = corners.tangents;
    std::optional<PackedWeights> packed;
    std::optional<JointData> joints;
    if (options.skin) {
        packed = pack_weights(*options.skin, mesh.positions.size());
        joints = joint_data(options.skin->skeleton, options.basis);
    }
    const std::uint32_t sets = packed ? packed->sets : 0;

    const auto order = file_order(mesh);
    std::vector<Primitive> primitives;
    std::unordered_map<VertexKey, std::uint32_t, KeyHash> vertices;
    std::uint64_t vertex_count = 0;
    for (const auto t : order) {
        const auto domain = mesh.material_domain[t];
        if (primitives.empty() || primitives.back().domain != domain) {
            vertex_count += vertices.size();
            vertices.clear();
            primitives.push_back({});
            primitives.back().domain = domain;
        }
        auto& prim = primitives.back();
        const auto& tri = mesh.triangles[t];
        for (std::size_t k = 0; k < 3; ++k) {
            std::array<float, 2> uv{};
            if (mesh.corner_uv) {
                const auto& source = (*mesh.corner_uv)[t][k];
                if (!std::isfinite(source.x) || !std::isfinite(source.y)) reject("Nonfinite UV");
                uv = {to_f32(source.x, "UV"), to_f32(1.0 - source.y, "UV")};  // glTF top-left origin
            }
            const std::array<float, 3> normal = corner_normal.empty() ? std::array<float, 3>{} : corner_normal[t][k];
            const std::array<float, 4> tangent = corner_tangent.empty() ? std::array<float, 4>{} : corner_tangent[t][k];
            const VertexKey key{tri[k], std::bit_cast<std::uint32_t>(uv[0]), std::bit_cast<std::uint32_t>(uv[1]),
                std::bit_cast<std::uint32_t>(normal[0]), std::bit_cast<std::uint32_t>(normal[1]),
                std::bit_cast<std::uint32_t>(normal[2]), std::bit_cast<std::uint32_t>(tangent[0]),
                std::bit_cast<std::uint32_t>(tangent[1]), std::bit_cast<std::uint32_t>(tangent[2]),
                std::bit_cast<std::uint32_t>(tangent[3])};
            const auto [it, inserted] = vertices.try_emplace(key, static_cast<std::uint32_t>(vertices.size()));
            if (inserted) {
                prim.position.insert(prim.position.end(), position[tri[k]].begin(), position[tri[k]].end());
                if (mesh.corner_uv) prim.texcoord.insert(prim.texcoord.end(), uv.begin(), uv.end());
                if (!corner_normal.empty()) prim.normal.insert(prim.normal.end(), normal.begin(), normal.end());
                if (!corner_tangent.empty()) prim.tangent.insert(prim.tangent.end(), tangent.begin(), tangent.end());
                if (packed) {  // a split corner carries the weights of its position
                    prim.joints.insert(prim.joints.end(), packed->joints[tri[k]].begin(), packed->joints[tri[k]].begin() + sets * 4);
                    prim.weights.insert(prim.weights.end(), packed->weights[tri[k]].begin(), packed->weights[tri[k]].begin() + sets * 4);
                }
            }
            prim.indices.push_back(it->second);
        }
    }
    vertex_count += vertices.size();

    const std::uint32_t material_count =
        *std::max_element(mesh.material_domain.begin(), mesh.material_domain.end()) + 1;
    Json materials = Json::array();
    if (options.materials.empty())
        for (std::uint32_t d = 0; d < material_count; ++d) {
            const bool named = d < options.material_names.size() && !options.material_names[d].empty();
            materials.push_back({{"name", named ? options.material_names[d] : "domain_" + std::to_string(d)}});
        }
    const std::size_t joint_count = options.skin ? options.skin->skeleton.bones.size() : 0;
    const bool wide_joints = joint_count > 256;
    std::string bin;
    Json views = Json::array(), accessors = Json::array(), gltf_primitives = Json::array();
    auto add = [&](const void* data, std::size_t bytes, std::size_t count, const char* type, std::uint32_t component,
                   std::uint32_t target) {
        Json view{{"buffer", 0}, {"byteOffset", bin.size()}, {"byteLength", bytes}};
        if (target) view["target"] = target;
        views.push_back(std::move(view));
        append(bin, data, bytes);
        accessors.push_back({{"bufferView", views.size() - 1}, {"componentType", component}, {"count", count}, {"type", type}});
        return accessors.size() - 1;
    };
    for (const auto& prim : primitives) {
        const auto count = prim.position.size() / 3;
        Json attributes;
        const auto pos = add(prim.position.data(), prim.position.size() * sizeof(float), count, "VEC3", kFloat, kArrayBuffer);
        std::array<float, 3> lo{FLT_MAX, FLT_MAX, FLT_MAX}, hi{-FLT_MAX, -FLT_MAX, -FLT_MAX};
        for (std::size_t v = 0; v < count; ++v)
            for (int c = 0; c < 3; ++c) {
                lo[c] = std::min(lo[c], prim.position[v * 3 + c]);
                hi[c] = std::max(hi[c], prim.position[v * 3 + c]);
            }
        accessors[pos]["min"] = {lo[0], lo[1], lo[2]};
        accessors[pos]["max"] = {hi[0], hi[1], hi[2]};
        attributes["POSITION"] = pos;
        if (!prim.normal.empty())
            attributes["NORMAL"] = add(prim.normal.data(), prim.normal.size() * sizeof(float), count, "VEC3", kFloat, kArrayBuffer);
        if (!prim.tangent.empty())
            attributes["TANGENT"] = add(prim.tangent.data(), prim.tangent.size() * sizeof(float), count, "VEC4", kFloat, kArrayBuffer);
        if (!prim.texcoord.empty())
            attributes["TEXCOORD_0"] = add(prim.texcoord.data(), prim.texcoord.size() * sizeof(float), count, "VEC2", kFloat, kArrayBuffer);
        for (std::uint32_t s = 0; s < sets; ++s) {
            std::vector<std::uint16_t> wide;
            std::vector<std::uint8_t> narrow;
            std::vector<float> weights;
            for (std::size_t v = 0; v < count; ++v)
                for (std::size_t c = 0; c < 4; ++c) {
                    const auto j = prim.joints[v * sets * 4 + s * 4 + c];
                    if (wide_joints) wide.push_back(j);
                    else narrow.push_back(static_cast<std::uint8_t>(j));
                    weights.push_back(prim.weights[v * sets * 4 + s * 4 + c]);
                }
            const auto suffix = std::to_string(s);
            attributes["JOINTS_" + suffix] =
                wide_joints ? add(wide.data(), wide.size() * sizeof(std::uint16_t), count, "VEC4", kUnsignedShort, kArrayBuffer)
                            : add(narrow.data(), narrow.size(), count, "VEC4", kUnsignedByte, kArrayBuffer);
            attributes["WEIGHTS_" + suffix] = add(weights.data(), weights.size() * sizeof(float), count, "VEC4", kFloat, kArrayBuffer);
        }
        const auto indices = add(prim.indices.data(), prim.indices.size() * sizeof(std::uint32_t), prim.indices.size(),
                                 "SCALAR", kUnsignedInt, kElementArrayBuffer);
        gltf_primitives.push_back({{"attributes", attributes}, {"indices", indices}, {"material", prim.domain}, {"mode", 4}});
    }
    // Images after the geometry: one bufferView (no target) per bound role, 4-byte aligned in BIN.
    Json images = Json::array(), textures = Json::array();
    auto add_texture = [&](const std::string& png) {
        while (bin.size() % 4) bin.push_back('\0');
        views.push_back({{"buffer", 0}, {"byteOffset", bin.size()}, {"byteLength", png.size()}});
        append(bin, png.data(), png.size());
        images.push_back({{"bufferView", views.size() - 1}, {"mimeType", "image/png"}});
        textures.push_back({{"sampler", 0}, {"source", images.size() - 1}});
        return textures.size() - 1;
    };
    for (const auto& m : options.materials) {
        Json pbr{{"baseColorFactor", m.base_color_factor}, {"metallicFactor", m.metallic_factor},
                 {"roughnessFactor", m.roughness_factor}};
        Json material{{"name", m.name}, {"alphaMode", alpha_mode_name(m.alpha_mode)}, {"doubleSided", m.double_sided}};
        if (m.alpha_mode == AlphaMode::mask) material["alphaCutoff"] = m.alpha_cutoff;
        if (!m.base_color_png.empty()) pbr["baseColorTexture"] = {{"index", add_texture(m.base_color_png)}};
        if (!m.orm_png.empty()) {
            const auto orm = add_texture(m.orm_png);
            pbr["metallicRoughnessTexture"] = {{"index", orm}};
            material["occlusionTexture"] = {{"index", orm}};
        }
        if (!m.normal_png.empty()) material["normalTexture"] = {{"index", add_texture(m.normal_png)}};
        material["pbrMetallicRoughness"] = std::move(pbr);
        materials.push_back(std::move(material));
    }
    Json mesh_node{{"name", options.mesh_name}, {"mesh", 0}};
    Json nodes = Json::array();
    Json scene_nodes = Json::array({0});
    Json skins;
    if (options.skin) {
        mesh_node["skin"] = 0;
        nodes.push_back(mesh_node);
        const auto& bones = options.skin->skeleton.bones;
        std::vector<std::vector<std::size_t>> children(bones.size());
        Json roots = Json::array();
        for (std::size_t j = 0; j < bones.size(); ++j) {
            if (bones[j].parent < 0) roots.push_back(1 + j);
            else children[static_cast<std::size_t>(bones[j].parent)].push_back(1 + j);
        }
        Json joint_nodes = Json::array();
        for (std::size_t j = 0; j < bones.size(); ++j) {
            const auto& t = joints->translation[j];
            const auto& q = joints->rotation[j];
            Json node{{"name", bones[j].name}, {"translation", {t[0], t[1], t[2]}}, {"rotation", {q[0], q[1], q[2], q[3]}}};
            if (!children[j].empty()) node["children"] = children[j];
            nodes.push_back(std::move(node));
            joint_nodes.push_back(1 + j);
        }
        for (const auto& r : roots) scene_nodes.push_back(r);
        const auto ibm = add(joints->inverse_bind.data(), joints->inverse_bind.size() * sizeof(std::array<float, 16>),
                             bones.size(), "MAT4", kFloat, 0);
        Json skin{{"name", options.skin->skin_name}, {"inverseBindMatrices", ibm}, {"joints", joint_nodes}};
        if (roots.size() == 1) skin["skeleton"] = roots[0];
        skins = Json::array({skin});
    } else {
        nodes.push_back(mesh_node);
    }
    Json document = {
        {"asset", {{"version", "2.0"}, {"generator", "UzAsset3D gltf_write"}}},
        {"scene", 0},
        {"scenes", Json::array({{{"nodes", scene_nodes}}})},
        {"nodes", nodes},
        {"meshes", Json::array({{{"name", options.mesh_name}, {"primitives", gltf_primitives}}})},
        {"materials", materials},
        {"buffers", Json::array({{{"byteLength", (bin.size() + 3) / 4 * 4}}})},
        {"bufferViews", views},
        {"accessors", accessors},
    };
    if (options.skin) document["skins"] = skins;
    if (!images.empty()) {
        document["images"] = images;
        document["textures"] = textures;
        document["samplers"] = Json::array({{{"magFilter", 9729}, {"minFilter", 9987}, {"wrapS", 10497}, {"wrapT", 10497}}});
    }
    std::string json;
    try {
        json = document.dump();
    } catch (const Json::exception&) {
        reject("Mesh, material, skin or joint name is not valid UTF-8");
    }
    while (json.size() % 4) json.push_back(' ');
    while (bin.size() % 4) bin.push_back('\0');
    const std::uint64_t total = 12ull + 8 + json.size() + 8 + bin.size();
    if (total > 0xFFFFFFFFull) reject("GLB exceeds 4 GiB");
    std::string glb;
    glb.reserve(static_cast<std::size_t>(total));
    auto word = [&](std::uint32_t value) { glb.append(reinterpret_cast<const char*>(&value), 4); };
    word(0x46546C67u); word(2); word(static_cast<std::uint32_t>(total));       // "glTF", version 2, length
    word(static_cast<std::uint32_t>(json.size())); word(0x4E4F534Au); glb += json;  // JSON chunk
    word(static_cast<std::uint32_t>(bin.size())); word(0x004E4942u); glb += bin;    // BIN chunk
    if (layout) {
        layout->material_count = material_count;
        layout->primitive_domains.clear();
        for (const auto& prim : primitives) layout->primitive_domains.push_back(prim.domain);
        layout->triangle_order = order;
        layout->vertex_count = vertex_count;
        layout->joint_count = static_cast<std::uint32_t>(joint_count);
        layout->influence_sets = sets;
    }
    return glb;
}

RoundTripReport compare_round_trip(const IndexedMesh& source, const Mesh& reloaded, const GlbWriteOptions& options) {
    validate(source, options);
    RoundTripReport report;
    std::size_t counts[5]{};  // positions, connectivity, domains, uv, presence
    auto note = [&](int kind, const std::string& what) {
        if (counts[kind]++ < 4) report.mismatches.push_back(what);
    };
    if (reloaded.triangles.size() != source.triangles.size()) {
        report.mismatches.push_back("Triangle count " + std::to_string(reloaded.triangles.size()) + " != " +
                                    std::to_string(source.triangles.size()));
        return report;
    }
    IndexedMesh file;
    try {
        file = weld(reloaded);
    } catch (const std::exception& e) {
        report.mismatches.push_back(std::string("Reloaded mesh does not weld: ") + e.what());
        return report;
    }
    if (static_cast<bool>(file.corner_uv) != static_cast<bool>(source.corner_uv)) note(4, "TEXCOORD_0 presence differs");
    const auto order = file_order(source);
    std::vector<std::int64_t> map(source.positions.size(), -1);
    for (std::size_t i = 0; i < order.size(); ++i) {
        const auto s = order[i];
        const auto tag = "file triangle " + std::to_string(i) + " (source " + std::to_string(s) + ")";
        if (file.material_domain[i] != source.material_domain[s]) note(2, tag + ": material domain differs");
        for (int k = 0; k < 3; ++k) {
            const auto src = source.triangles[s][k], dst = file.triangles[i][k];
            if (map[src] < 0) map[src] = dst;
            else if (map[src] != static_cast<std::int64_t>(dst)) note(1, tag + ": welded connectivity differs");
            const auto expected = to_f32(to_file_basis(source.positions[src], options.basis), "position");
            const auto& got = file.positions[dst];
            if (got.x != expected[0] || got.y != expected[1] || got.z != expected[2])
                note(0, tag + ": position differs from float32 of the source");
            if (file.corner_uv && source.corner_uv) {
                const auto& su = (*source.corner_uv)[s][k];
                const auto& fu = (*file.corner_uv)[i][k];
                if (fu.x != to_f32(su.x, "UV") || fu.y != to_f32(1.0 - su.y, "UV")) note(3, tag + ": TEXCOORD_0 differs");
                report.max_uv_error = std::max({report.max_uv_error, std::abs(fu.x - su.x), std::abs((1.0 - fu.y) - su.y)});
            }
        }
    }
    const char* kinds[] = {"position", "connectivity", "material domain", "TEXCOORD_0", "attribute presence"};
    for (int kind = 0; kind < 5; ++kind)
        if (counts[kind] > 4)
            report.mismatches.push_back(std::to_string(counts[kind]) + " " + kinds[kind] + " mismatches in total");
    report.ok = report.mismatches.empty();
    return report;
}

AttributeRoundTripReport compare_corner_attributes(const IndexedMesh& source, const GlbCornerAttributes& file,
                                                   const GlbWriteOptions& options) {
    validate(source, options);
    AttributeRoundTripReport report;
    std::map<std::string, std::size_t> counts;
    auto note = [&](const std::string& kind, const std::string& what) {
        if (counts[kind]++ < 4) report.mismatches.push_back(what);
    };
    const auto expected = file_corners(source, options);
    const auto order = file_order(source);
    const bool want_normals = options.normals != NormalMode::none;
    const bool normals_ok = file.normals.size() == (want_normals ? order.size() : 0);
    const bool tangents_ok = file.tangents.size() == (options.tangents ? order.size() : 0);
    if (!normals_ok) note("presence", "NORMAL presence or corner count differs");
    if (!tangents_ok) note("presence", "TANGENT presence or corner count differs");
    for (std::size_t i = 0; i < order.size(); ++i) {
        const auto s = order[i];
        for (std::size_t k = 0; k < 3; ++k) {
            ++report.corners;
            const auto tag = "file triangle " + std::to_string(i) + " (source " + std::to_string(s) + ") corner " + std::to_string(k);
            if (want_normals && normals_ok) {
                double error = 0;
                for (int c = 0; c < 3; ++c)
                    error = std::max(error, std::abs(double(file.normals[i][k][c]) - expected.normals[s][k][c]));
                report.max_normal_error = std::max(report.max_normal_error, error);
                if (!(error <= kNormalTolerance))
                    note("normals", tag + ": NORMAL differs from the converted source normal by " + std::to_string(error));
            }
            if (options.tangents && tangents_ok) {
                double error = 0;
                for (int c = 0; c < 3; ++c)
                    error = std::max(error, std::abs(double(file.tangents[i][k][c]) - expected.tangents[s][k][c]));
                report.max_tangent_error = std::max(report.max_tangent_error, error);
                if (!(error <= kTangentTolerance) || file.tangents[i][k][3] != expected.tangents[s][k][3])
                    note("tangents", tag + ": TANGENT differs from the MikkTSpace basis by " + std::to_string(error));
            }
        }
    }
    for (const auto& [kind, count] : counts)
        if (count > 4) report.mismatches.push_back(std::to_string(count) + " " + kind + " mismatches in total");
    report.ok = report.mismatches.empty();
    return report;
}

SkinRoundTripReport compare_skinned_round_trip(const IndexedMesh& source, const SkinnedGlbFile& file,
                                               const GlbWriteOptions& options) {
    if (!options.skin) reject("compare_skinned_round_trip needs options.skin");
    validate(source, options);
    SkinRoundTripReport report;
    const auto geometry = compare_round_trip(source, file.soup, options);
    report.mismatches = geometry.mismatches;
    report.max_uv_error = geometry.max_uv_error;
    std::map<std::string, std::size_t> counts;
    auto note = [&](const std::string& kind, const std::string& what) {
        if (counts[kind]++ < 4) report.mismatches.push_back(what);
    };
    const auto& bones = options.skin->skeleton.bones;
    const auto packed = pack_weights(*options.skin, source.positions.size());
    report.joints = static_cast<std::uint32_t>(file.joints.size());
    report.influence_sets = file.influence_sets;
    report.joint_component = file.joint_component;
    if (file.joint_component != (bones.size() > 256 ? "uint16" : "uint8")) note("layout", "JOINTS component type is " + file.joint_component);
    if (file.influence_sets != packed.sets) note("layout", "influence sets " + std::to_string(file.influence_sets) + " != " + std::to_string(packed.sets));
    if (!file.mesh_node_identity) note("layout", "the skinned mesh node carries a transform");

    // Joints: order, names, parents, world vs converted bind, inverse binds.
    std::vector<Mat4> skinning;
    if (file.joints.size() != bones.size()) {
        note("joints", "joint count " + std::to_string(file.joints.size()) + " != " + std::to_string(bones.size()));
    } else {
        for (std::size_t j = 0; j < bones.size(); ++j) {
            const auto& fj = file.joints[j];
            if (fj.name != bones[j].name) note("joints", "joint " + std::to_string(j) + " is named " + fj.name);
            if (fj.parent != bones[j].parent || fj.parent_outside_skin)
                note("joints", "joint " + bones[j].name + " has another parent in the file");
            Mat4 world{}, inverse{};
            for (int r = 0; r < 4; ++r)
                for (int c = 0; c < 4; ++c) {
                    world[r * 4 + c] = fj.world[c * 4 + r];
                    inverse[r * 4 + c] = fj.inverse_bind[c * 4 + r];
                }
            const Mat4 expected = convert_bind(bones[j].bind, options.basis);
            const Mat4 product = multiply(inverse, world);
            double bind_error = 0, inverse_error = 0;
            for (int e = 0; e < 16; ++e) {
                bind_error = std::max(bind_error, std::abs(world[e] - expected[e]));
                inverse_error = std::max(inverse_error, std::abs(product[e] - rig::kIdentity[e]));
            }
            if (!(bind_error <= kSkinTolerance)) note("bind", "joint " + bones[j].name + " world differs from its bind by " + std::to_string(bind_error));
            if (!(inverse_error <= kSkinTolerance)) note("inverse", "joint " + bones[j].name + " inverse bind is off by " + std::to_string(inverse_error));
            report.max_bind_error = std::max(report.max_bind_error, bind_error);
            report.max_inverse_bind_error = std::max(report.max_inverse_bind_error, inverse_error);
            skinning.push_back(multiply(world, inverse));
        }
    }

    // Corners: weights, rest-pose skinning, normals and tangents.
    const auto order = file_order(source);
    const std::size_t triangles = std::min(order.size(), file.soup.triangles.size());
    const bool shapes_ok = file.influences.size() == file.soup.triangles.size();
    if (!shapes_ok) note("weights", "JOINTS/WEIGHTS do not cover every corner");
    const bool want_normals = options.normals != NormalMode::none;
    if (want_normals != (file.normals.size() == file.soup.triangles.size()) || (!want_normals && !file.normals.empty()))
        note("normals", "NORMAL presence differs");
    if (options.tangents != (file.tangents.size() == file.soup.triangles.size()) || (!options.tangents && !file.tangents.empty()))
        note("tangents", "TANGENT presence differs");
    for (std::size_t i = 0; shapes_ok && i < triangles; ++i) {
        const auto s = order[i];
        for (std::size_t k = 0; k < 3; ++k) {
            ++report.corners;
            const auto tag = "file triangle " + std::to_string(i) + " corner " + std::to_string(k);
            const auto src = source.triangles[s][k];
            std::vector<std::pair<std::uint32_t, float>> expected, got;
            for (std::size_t m = 0; m < packed.count[src]; ++m) expected.emplace_back(packed.joints[src][m], packed.weights[src][m]);
            double sum = 0;
            for (const auto& slot : file.influences[i][k]) {
                sum += slot.second;
                if (slot.second != 0.0f) got.push_back(slot);
            }
            if (got != expected) note("weights", tag + ": joints/weights differ from its position's weights");
            const double sum_error = std::abs(sum - 1.0);
            report.max_weight_sum_error = std::max(report.max_weight_sum_error, sum_error);
            if (!(sum_error <= 1e-6)) note("weight_sum", tag + ": weights sum to " + std::to_string(sum));
            if (!skinning.empty()) {
                const Vec3& p = file.soup.triangles[i].positions[k];
                Vec3 skinned{};
                bool valid = true;
                for (const auto& [joint, weight] : file.influences[i][k]) {
                    if (weight == 0.0f) continue;
                    if (joint >= skinning.size()) { valid = false; break; }
                    const Mat4& m = skinning[joint];
                    skinned.x += weight * (m[0] * p.x + m[1] * p.y + m[2] * p.z + m[3]);
                    skinned.y += weight * (m[4] * p.x + m[5] * p.y + m[6] * p.z + m[7]);
                    skinned.z += weight * (m[8] * p.x + m[9] * p.y + m[10] * p.z + m[11]);
                }
                if (!valid) {
                    note("weights", tag + ": joint index outside the skin");
                } else {
                    const double error = std::sqrt((skinned.x - p.x) * (skinned.x - p.x) + (skinned.y - p.y) * (skinned.y - p.y) +
                                                   (skinned.z - p.z) * (skinned.z - p.z));
                    report.max_rest_skin_error_m = std::max(report.max_rest_skin_error_m, error);
                    if (!(error <= kSkinTolerance)) note("rest_skin", tag + ": rest-pose skinning moves it by " + std::to_string(error) + " m");
                }
            }
            if (want_normals && file.normals.size() == file.soup.triangles.size()) {
                const auto& n = file.normals[i][k];
                const double length = std::sqrt(double(n[0]) * n[0] + double(n[1]) * n[1] + double(n[2]) * n[2]);
                if (!(std::abs(length - 1.0) <= kSkinTolerance)) note("normals", tag + ": normal is not unit length");
                if (options.tangents && file.tangents.size() == file.soup.triangles.size()) {
                    const auto& t = file.tangents[i][k];
                    const double tl = std::sqrt(double(t[0]) * t[0] + double(t[1]) * t[1] + double(t[2]) * t[2]);
                    const double dot = double(t[0]) * n[0] + double(t[1]) * n[1] + double(t[2]) * n[2];
                    if (!(std::abs(tl - 1.0) <= kSkinTolerance) || (t[3] != 1.0f && t[3] != -1.0f) || !(std::abs(dot) <= 1e-3))
                        note("tangents", tag + ": tangent is not unit, orthogonal to the normal with handedness +-1");
                }
            }
        }
    }
    for (const auto& [kind, count] : counts)
        if (count > 4) report.mismatches.push_back(std::to_string(count) + " " + kind + " mismatches in total");
    // Exact attribute values: NORMAL against the converted source normal, TANGENT against the MikkTSpace basis.
    if (counts["normals"] == 0 && counts["tangents"] == 0 && file.soup.triangles.size() == source.triangles.size()) {
        GlbCornerAttributes attributes;
        attributes.normals.reserve(file.normals.size());
        for (const auto& tri : file.normals)
            attributes.normals.push_back({std::array<double, 3>{tri[0][0], tri[0][1], tri[0][2]},
                                          std::array<double, 3>{tri[1][0], tri[1][1], tri[1][2]},
                                          std::array<double, 3>{tri[2][0], tri[2][1], tri[2][2]}});
        attributes.tangents.reserve(file.tangents.size());
        for (const auto& tri : file.tangents)
            attributes.tangents.push_back({std::array<double, 4>{tri[0][0], tri[0][1], tri[0][2], tri[0][3]},
                                           std::array<double, 4>{tri[1][0], tri[1][1], tri[1][2], tri[1][3]},
                                           std::array<double, 4>{tri[2][0], tri[2][1], tri[2][2], tri[2][3]}});
        const auto exact = compare_corner_attributes(source, attributes, options);
        report.mismatches.insert(report.mismatches.end(), exact.mismatches.begin(), exact.mismatches.end());
    }
    report.ok = report.mismatches.empty();
    return report;
}

GlbWriteResult write_glb(const IndexedMesh& mesh, const std::filesystem::path& output, const GlbWriteOptions& options) {
    if (options.skin && options.reload) reject("A skinned GLB is verified through reload_skinned; the static reader refuses skins");
    if (!options.skin && options.reload_skinned) reject("reload_skinned needs a skin");
    const auto absolute = std::filesystem::absolute(output);
    if (std::filesystem::exists(absolute))
        throw std::runtime_error("Output already exists; existing files are never overwritten");
    GlbWriteResult result;
    const auto bytes = encode_glb(mesh, options, &result.layout);
    static std::atomic<std::uint64_t> sequence{0};
    const std::filesystem::path staging = absolute.wstring() + L".uzasset-" + std::to_wstring(GetCurrentProcessId()) +
        L"-" + std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(sequence++) + L".tmp";
    HANDLE file = CreateFileW(staging.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) throw std::runtime_error("Cannot create GLB staging file");
    try {
        std::size_t offset = 0;
        while (offset < bytes.size()) {
            const auto count = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - offset, 1u << 20));
            DWORD written{};
            if (!WriteFile(file, bytes.data() + offset, count, &written, nullptr) || written == 0)
                throw std::runtime_error("Cannot write GLB staging file");
            offset += written;
        }
        if (!FlushFileBuffers(file)) throw std::runtime_error("Cannot flush GLB staging file");
        CloseHandle(file);
        file = INVALID_HANDLE_VALUE;
        if (options.reload) {
            auto report = compare_round_trip(mesh, options.reload(staging), options);
            if (!report.ok) {
                std::string what = "GLB round trip mismatch:";
                for (const auto& m : report.mismatches) what += " " + m + ";";
                throw std::runtime_error(what);
            }
            result.round_trip = std::move(report);
        }
        if (options.reload_attributes) {
            auto report = compare_corner_attributes(mesh, options.reload_attributes(staging), options);
            if (!report.ok) {
                std::string what = "GLB attribute round trip mismatch:";
                for (const auto& m : report.mismatches) what += " " + m + ";";
                throw std::runtime_error(what);
            }
            result.attribute_round_trip = std::move(report);
        }
        if (options.reload_skinned) {
            auto report = compare_skinned_round_trip(mesh, options.reload_skinned(staging), options);
            if (!report.ok) {
                std::string what = "Skinned GLB round trip mismatch:";
                for (const auto& m : report.mismatches) what += " " + m + ";";
                throw std::runtime_error(what);
            }
            result.skin_round_trip = std::move(report);
        }
        if (options.reload_materials) {
            auto report = options.reload_materials(staging);
            if (!report.ok) {
                std::string what = "Textured GLB material verification mismatch:";
                for (const auto& m : report.mismatches) what += " " + m + ";";
                throw std::runtime_error(what);
            }
            result.material_verification = std::move(report);
        }
        // No MOVEFILE_REPLACE_EXISTING: a file created concurrently at output is never overwritten.
        if (!MoveFileExW(staging.c_str(), absolute.c_str(), MOVEFILE_WRITE_THROUGH))
            throw std::runtime_error("Cannot publish GLB; output may already exist");
    } catch (...) {
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        DeleteFileW(staging.c_str());
        throw;
    }
    result.output = absolute;
    result.bytes = bytes.size();
    return result;
}

} // namespace uzasset
