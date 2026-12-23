#include "uzasset/cook_preview.hpp"
#include "uzasset/gltf_import.hpp"
#include <windows.h>
#include <bcrypt.h>
#define SPNG_STATIC
#include "spng/spng.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

namespace uzasset {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;

static_assert(std::endian::native == std::endian::little, "UZMS fields are written little-endian");

// UZMS v2 static layout (UzEngine runtime/engine/asset/formats/uzmesh_format.h).
constexpr std::uint32_t kMagic = 0x534D5A55, kVersion = 2, kVertexStride = 48, kIndexStride = 4, kAlign = 64;
constexpr std::uint64_t kHeaderBytes = 64, kLodBytes = 16, kSubmeshBytes = 16;
constexpr double kDegenerateAreaM2 = 1e-14; // InspectionOptions::geometry_area_epsilon_m2 default.
constexpr std::size_t kDomainLimit = 1024;

[[noreturn]] void fail(const std::string& s) { throw std::runtime_error(s); }

std::string utf8(const fs::path& p) {
    auto s = p.u8string(); return {reinterpret_cast<const char*>(s.data()), s.size()};
}

std::string sha256(const std::vector<unsigned char>& bytes) {
    BCRYPT_ALG_HANDLE alg{}; BCRYPT_HASH_HANDLE hash{};
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) fail("BCrypt SHA256 unavailable");
    struct Cleanup { BCRYPT_ALG_HANDLE a; BCRYPT_HASH_HANDLE& h; ~Cleanup() { if (h) BCryptDestroyHash(h); BCryptCloseAlgorithmProvider(a, 0); } } cleanup{alg, hash};
    if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) < 0) fail("SHA256 failed");
    for (std::size_t done = 0; done < bytes.size();) {
        const auto chunk = static_cast<ULONG>(std::min<std::size_t>(bytes.size() - done, 1u << 30));
        if (BCryptHashData(hash, const_cast<PUCHAR>(bytes.data() + done), chunk, 0) < 0) fail("SHA256 failed");
        done += chunk;
    }
    unsigned char value[32];
    if (BCryptFinishHash(hash, value, sizeof(value), 0) < 0) fail("SHA256 failed");
    std::string out; const char* hex = "0123456789abcdef";
    for (auto b : value) { out += hex[b >> 4]; out += hex[b & 15]; }
    return out;
}

std::wstring random_hex() {
    unsigned char bytes[8];
    if (BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) fail("Random staging name unavailable");
    std::wstring out; const wchar_t* hex = L"0123456789abcdef";
    for (auto b : bytes) { out += hex[b >> 4]; out += hex[b & 15]; }
    return out;
}

void write_new(const fs::path& path, const std::vector<unsigned char>& bytes) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) fail("Cannot create output file: " + utf8(path));
    struct Close { HANDLE h; ~Close() { CloseHandle(h); } } close{file};
    for (std::size_t done = 0; done < bytes.size();) {
        const auto chunk = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - done, 1u << 30));
        DWORD written{};
        if (!WriteFile(file, bytes.data() + done, chunk, &written, nullptr) || !written) fail("Output write failed: " + utf8(path));
        done += written;
    }
    if (!FlushFileBuffers(file)) fail("Output flush failed: " + utf8(path));
}

// Rereads a source that must still have exactly `expected` bytes; never reads more.
std::vector<unsigned char> read_exact(const fs::path& path, std::uint64_t expected) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) fail("Cannot reopen source: " + utf8(path));
    const auto size = file.tellg();
    if (size < 0 || static_cast<std::uint64_t>(size) != expected) fail("Source changed during the cook: " + utf8(path));
    std::vector<unsigned char> bytes(static_cast<std::size_t>(expected));
    file.seekg(0);
    if (!bytes.empty() && !file.read(reinterpret_cast<char*>(bytes.data()), size)) fail("Source reread failed: " + utf8(path));
    return bytes;
}

std::vector<unsigned char> json_bytes(const Json& value) {
    const auto text = value.dump(2) + "\n";
    return {text.begin(), text.end()};
}

float to_float(double v, std::size_t triangle, const char* what) {
    if (!std::isfinite(v) || std::abs(v) > FLT_MAX)
        fail("Triangle " + std::to_string(triangle) + ": " + what + " is not representable as float32");
    return static_cast<float>(v);
}

struct CookedTriangle {
    std::array<std::array<float, 3>, 3> positions{};
    std::array<float, 3> normal{};              // flat face normal (engine basis)
    std::array<float, 4> tangent{};             // diagnostic tangent of the flat normal
    std::array<std::array<float, 3>, 3> corner_normal{};   // what the vertices carry (flat unless a frame was applied)
    std::array<std::array<float, 4>, 3> corner_tangent{};
    std::array<std::array<float, 2>, 3> uv{};
    bool has_uv{};
};

// Per-corner shading frame of the material views: the source NORMAL (and TANGENT) when the file has them, tangents
// from the UVs when a normal map needs them and the source has none.
struct ShadingFrame {
    const std::vector<std::array<Vec3, 3>>* normals{};                      // per source triangle, glTF basis
    const std::vector<std::array<std::array<double, 4>, 3>>* tangents{};     // per source triangle, glTF basis
    bool uv_tangents{};                                                      // derive tangents from UVs (normal map)
};
struct FrameCounts { std::size_t uv_tangent_fallbacks{}; };

// glTF 2.0 is right-handed, +Y up, +Z front. The runtime displays its coordinates left-handed (screen right =
// cross(up, forward) in right-handed arithmetic, measured). engine(x, y, z) = gltf(z, -x, y) (det -1: glTF front +Z
// -> engine +X, glTF +X -> engine -Y, up +Y -> engine +Z) keeps the visual handedness, so the preview reads like
// Blender and glTF viewers; the cyclic det +1 remap of the engine's FBX importer displayed glTF content mirrored
// (quadrant capture, both runtimes; panel 2026-11-02, unanimous). No scale or offset.
CookedTriangle cook_triangle(const Triangle& source, std::size_t index) {
    CookedTriangle out;
    for (int k = 0; k < 3; ++k) {
        const auto& p = source.positions[k];
        out.positions[k] = {to_float(p.z, index, "position"), to_float(-p.x, index, "position"), to_float(p.y, index, "position")};
        if (source.uv) out.uv[k] = {to_float((*source.uv)[k].x, index, "UV"), to_float((*source.uv)[k].y, index, "UV")};
    }
    out.has_uv = source.uv.has_value();
    // Flat normal from the stored float positions in source corner order. Under the det -1 mapping the cross
    // product of the mapped edges is the negated image of the glTF counter-clockwise front normal, so it is negated.
    const auto& a = out.positions[0]; const auto& b = out.positions[1]; const auto& c = out.positions[2];
    const double ux = double(b[0]) - a[0], uy = double(b[1]) - a[1], uz = double(b[2]) - a[2];
    const double vx = double(c[0]) - a[0], vy = double(c[1]) - a[1], vz = double(c[2]) - a[2];
    const double nx = -(uy * vz - uz * vy), ny = -(uz * vx - ux * vz), nz = -(ux * vy - uy * vx);
    const double length = std::sqrt(nx * nx + ny * ny + nz * nz);
    if (!std::isfinite(length) || !(0.5 * length > kDegenerateAreaM2))
        fail("Triangle " + std::to_string(index) + " is degenerate or its float32 area is not finite");
    out.normal = {static_cast<float>(nx / length), static_cast<float>(ny / length), static_cast<float>(nz / length)};
    // Diagnostic tangent, not a source tangent: the engine axis least aligned with the normal,
    // orthogonalised against it (Gram-Schmidt), handedness +1.
    const double n[3]{out.normal[0], out.normal[1], out.normal[2]};
    const int axis = std::abs(n[0]) <= std::abs(n[1]) && std::abs(n[0]) <= std::abs(n[2]) ? 0 : std::abs(n[1]) <= std::abs(n[2]) ? 1 : 2;
    double t[3]{-n[axis] * n[0], -n[axis] * n[1], -n[axis] * n[2]};
    t[axis] += 1.0;
    const double t_length = std::sqrt(t[0] * t[0] + t[1] * t[1] + t[2] * t[2]);
    if (!std::isfinite(t_length) || !(t_length > 0.5))
        fail("Triangle " + std::to_string(index) + ": diagnostic tangent is not finite");
    out.tangent = {static_cast<float>(t[0] / t_length), static_cast<float>(t[1] / t_length), static_cast<float>(t[2] / t_length), 1.0f};
    for (int k = 0; k < 3; ++k) { out.corner_normal[k] = out.normal; out.corner_tangent[k] = out.tangent; }
    return out;
}

// glTF direction -> engine direction (the same det -1 matrix as positions).
std::array<double, 3> remap_direction(double x, double y, double z) { return {z, -x, y}; }

// Applies a shading frame to a cooked triangle. Source normals/tangents are rotated into the engine basis; UV
// tangents follow the glTF normal-texture convention (+Y of the map toward image up, i.e. increasing 1 - v):
// T = dP/du, B = dP/d(1 - v) from the triangle's UV gradients, T made orthogonal to each corner normal, w = sign of
// dot(cross(N, T), B), so the runtime's B = cross(N, T) * w points toward image up.
void apply_frame(CookedTriangle& tri, std::size_t index, const ShadingFrame& frame, FrameCounts& counts) {
    if (frame.normals && index < frame.normals->size())
        for (int k = 0; k < 3; ++k) {
            const auto& n = (*frame.normals)[index][k];
            const auto e = remap_direction(n.x, n.y, n.z);
            const double length = std::sqrt(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
            if (!(length > 0.0) || !std::isfinite(length)) fail("Triangle " + std::to_string(index) + ": source normal is not usable");
            tri.corner_normal[k] = {static_cast<float>(e[0] / length), static_cast<float>(e[1] / length), static_cast<float>(e[2] / length)};
        }
    if (frame.tangents && index < frame.tangents->size()) {
        for (int k = 0; k < 3; ++k) {
            const auto& t = (*frame.tangents)[index][k];
            const auto e = remap_direction(t[0], t[1], t[2]);
            const auto& n = tri.corner_normal[k];
            const double d = e[0] * n[0] + e[1] * n[1] + e[2] * n[2];
            double o[3]{e[0] - d * n[0], e[1] - d * n[1], e[2] - d * n[2]};
            const double length = std::sqrt(o[0] * o[0] + o[1] * o[1] + o[2] * o[2]);
            if (!(length > 1e-12) || !std::isfinite(length)) { ++counts.uv_tangent_fallbacks; continue; }
            // A reflection maps cross(N, T) to minus the image of the source bitangent, so w changes sign.
            tri.corner_tangent[k] = {static_cast<float>(o[0] / length), static_cast<float>(o[1] / length), static_cast<float>(o[2] / length),
                                     t[3] < 0 ? 1.0f : -1.0f};
        }
        return;
    }
    if (!frame.uv_tangents) {
        // Without a normal map the tangent only needs to be orthogonal to the corner normal.
        if (frame.normals)
            for (int k = 0; k < 3; ++k) {
                const auto& n = tri.corner_normal[k];
                const int axis = std::abs(n[0]) <= std::abs(n[1]) && std::abs(n[0]) <= std::abs(n[2]) ? 0 : std::abs(n[1]) <= std::abs(n[2]) ? 1 : 2;
                double t[3]{-n[axis] * double(n[0]), -n[axis] * double(n[1]), -n[axis] * double(n[2])};
                t[axis] += 1.0;
                const double length = std::sqrt(t[0] * t[0] + t[1] * t[1] + t[2] * t[2]);
                tri.corner_tangent[k] = {static_cast<float>(t[0] / length), static_cast<float>(t[1] / length), static_cast<float>(t[2] / length), 1.0f};
            }
        return;
    }
    if (!tri.has_uv) { ++counts.uv_tangent_fallbacks; return; }
    double e1[3], e2[3];
    for (int a = 0; a < 3; ++a) { e1[a] = double(tri.positions[1][a]) - tri.positions[0][a]; e2[a] = double(tri.positions[2][a]) - tri.positions[0][a]; }
    const double du1 = double(tri.uv[1][0]) - tri.uv[0][0], du2 = double(tri.uv[2][0]) - tri.uv[0][0];
    const double dv1 = -(double(tri.uv[1][1]) - tri.uv[0][1]), dv2 = -(double(tri.uv[2][1]) - tri.uv[0][1]); // 1 - v
    const double det = du1 * dv2 - du2 * dv1;
    if (!(std::abs(det) > 1e-20) || !std::isfinite(det)) { ++counts.uv_tangent_fallbacks; return; }
    double T[3], B[3];
    for (int a = 0; a < 3; ++a) { T[a] = (e1[a] * dv2 - e2[a] * dv1) / det; B[a] = (e2[a] * du1 - e1[a] * du2) / det; }
    for (int k = 0; k < 3; ++k) {
        const auto& n = tri.corner_normal[k];
        const double d = T[0] * n[0] + T[1] * n[1] + T[2] * n[2];
        double o[3]{T[0] - d * n[0], T[1] - d * n[1], T[2] - d * n[2]};
        const double length = std::sqrt(o[0] * o[0] + o[1] * o[1] + o[2] * o[2]);
        if (!(length > 1e-12) || !std::isfinite(length)) { ++counts.uv_tangent_fallbacks; continue; }
        for (double& c : o) c /= length;
        const double c0 = n[1] * o[2] - n[2] * o[1], c1 = n[2] * o[0] - n[0] * o[2], c2 = n[0] * o[1] - n[1] * o[0];
        const float w = c0 * B[0] + c1 * B[1] + c2 * B[2] < 0 ? -1.0f : 1.0f;
        tri.corner_tangent[k] = {static_cast<float>(o[0]), static_cast<float>(o[1]), static_cast<float>(o[2]), w};
    }
}

std::uint64_t align_up(std::uint64_t v) { return (v + kAlign - 1) / kAlign * kAlign; }

struct DomainBlob {
    std::vector<unsigned char> bytes;
    std::uint32_t vertex_count{}, index_count{}, vertex_offset{}, index_offset{};
    std::size_t without_uv{};
};

// offset_m > 0 displaces every corner along the triangle's flat normal (the selection entity draws over the model).
DomainBlob build_uzmesh(const Mesh& mesh, const std::vector<std::size_t>& triangles, double offset_m = 0.0,
                        const ShadingFrame* frame = nullptr, FrameCounts* counts = nullptr) {
    const std::uint64_t vertices = std::uint64_t(triangles.size()) * 3;
    const std::uint64_t vertex_offset = align_up(kHeaderBytes + kLodBytes + kSubmeshBytes);
    const std::uint64_t index_offset = align_up(vertex_offset + vertices * kVertexStride);
    const std::uint64_t total = index_offset + vertices * kIndexStride;
    constexpr std::uint64_t u32 = std::numeric_limits<std::uint32_t>::max();
    if (vertices > u32 || index_offset > u32 || total > u32) fail("Material domain exceeds UZMS 32-bit counts or offsets");
    DomainBlob blob;
    blob.vertex_count = blob.index_count = static_cast<std::uint32_t>(vertices);
    blob.vertex_offset = static_cast<std::uint32_t>(vertex_offset);
    blob.index_offset = static_cast<std::uint32_t>(index_offset);
    blob.bytes.assign(static_cast<std::size_t>(total), 0);
    auto put = [&](std::uint64_t offset, const void* value, std::size_t size) { std::memcpy(blob.bytes.data() + offset, value, size); };
    // UzMeshHeader: magic, version, flags, lodCount, totalSubmeshCount, vertexCount, indexCount,
    // vertexStride, indexStride, vertexDataOffset, indexDataOffset, reserved[5] = 0.
    const std::uint32_t header[11]{kMagic, kVersion, 0, 1, 1, blob.vertex_count, blob.index_count,
                                   kVertexStride, kIndexStride, blob.vertex_offset, blob.index_offset};
    put(0, header, sizeof(header));
    // UzMeshLOD {lodLevel 0, submeshOffset 0, submeshCount 1, screenHeightThreshold 0.0f}.
    const std::uint32_t lod[3]{0, 0, 1}; const float threshold = 0.0f;
    put(kHeaderBytes, lod, sizeof(lod)); put(kHeaderBytes + 12, &threshold, sizeof(threshold));
    // UzMeshSubmesh {vertexOffset 0, indexOffset 0, indexCount, materialIndex 0}.
    const std::uint32_t submesh[4]{0, 0, blob.index_count, 0};
    put(kHeaderBytes + kLodBytes, submesh, sizeof(submesh));
    for (std::size_t i = 0; i < triangles.size(); ++i) {
        auto tri = cook_triangle(mesh.triangles[triangles[i]], triangles[i]);
        if (!tri.has_uv) ++blob.without_uv;
        if (frame && counts) apply_frame(tri, triangles[i], *frame, *counts);
        if (offset_m > 0.0)
            for (auto& p : tri.positions)
                for (int a = 0; a < 3; ++a)
                    p[a] = to_float(double(p[a]) + offset_m * tri.normal[a], triangles[i], "offset position");
        for (int k = 0; k < 3; ++k) {
            // UzEngine Vertex (renderer/mesh/vertex.h): position[3], normal[3], texcoord[2],
            // tangent[4]; source corner order is kept.
            const auto& n = tri.corner_normal[k];
            const auto& t = tri.corner_tangent[k];
            float vertex[12]{tri.positions[k][0], tri.positions[k][1], tri.positions[k][2],
                             n[0], n[1], n[2], tri.uv[k][0], tri.uv[k][1], t[0], t[1], t[2], t[3]};
            put(vertex_offset + (i * 3 + k) * std::uint64_t(kVertexStride), vertex, sizeof(vertex));
        }
        // Source corner order: under the det -1 mapping a glTF front face stays counter-clockwise on screen, the
        // runtime's front winding (frontCounterClockwise = true).
        const auto base = static_cast<std::uint32_t>(i * 3);
        const std::uint32_t indices[3]{base, base + 1, base + 2};
        put(index_offset + i * 3 * std::uint64_t(kIndexStride), indices, sizeof(indices));
    }
    return blob;
}

Json vec3(double x, double y, double z) { return Json::array({x, y, z}); }
Json vec3(const std::array<double, 3>& v) { return Json::array({v[0], v[1], v[2]}); }


// engine(x, y, z) = gltf(z, -x, y) and its inverse gltf(x, y, z) = engine(-y, z, x).
std::array<double, 3> to_engine(const std::array<double, 3>& g) { return {g[2], -g[0], g[1]}; }
std::array<double, 3> to_gltf(const std::array<double, 3>& e) { return {-e[1], e[2], e[0]}; }

// Unit view direction (from the bounds centre toward the camera) of a preset, in the engine basis.
std::array<double, 3> preset_direction(const std::string& preset) {
    constexpr double tilt_sin = 0.05233595624294383, tilt_cos = 0.9986295347545738; // 3 degrees toward the front
    // Front-right-upper three-quarter: glTF (3, 2, 3), the same side of the model as before the det -1 mapping.
    if (preset == "three-quarter") { const double n = std::sqrt(3.0 * 3 + 3.0 * 3 + 2.0 * 2); return {3 / n, -3 / n, 2 / n}; }
    if (preset == "front") return {1, 0, 0};    // glTF +Z
    if (preset == "back") return {-1, 0, 0};    // glTF -Z
    if (preset == "right") return {0, -1, 0};   // glTF +X
    if (preset == "left") return {0, 1, 0};     // glTF -X
    if (preset == "top") return {tilt_sin, 0, tilt_cos};      // glTF +Y
    if (preset == "bottom") return {tilt_sin, 0, -tilt_cos};  // glTF -Y
    fail("Unknown camera preset: " + preset + " (three-quarter, front, back, left, right, top, bottom, custom)");
}

void validate_options(const CookOptions& options, std::size_t triangle_count, std::vector<std::size_t>& selection) {
    const auto& camera = options.camera;
    bool known = false;
    for (const char* name : kCookCameraPresets) known = known || camera.preset == name;
    if (!known) preset_direction(camera.preset); // throws with the list
    if (camera.preset == "custom") {
        if (!camera.eye || !camera.look_at) fail("Camera preset custom requires an eye and a look-at point");
        for (int a = 0; a < 3; ++a)
            if (!std::isfinite((*camera.eye)[a]) || !std::isfinite((*camera.look_at)[a])) fail("Custom camera coordinates must be finite");
        if (*camera.eye == *camera.look_at) fail("Custom camera eye and look-at must differ");
    } else if (camera.eye || camera.look_at) {
        fail("An explicit eye or look-at requires the custom camera preset");
    }
    if (!std::isfinite(camera.fov_deg) || camera.fov_deg < 1.0 || camera.fov_deg > 170.0) fail("Camera field of view must be 1..170 degrees");
    if (!std::isfinite(camera.distance_factor) || camera.distance_factor < 0.1 || camera.distance_factor > 100.0)
        fail("Camera distance factor must be 0.1..100");
    if (!std::isfinite(camera.yaw_deg) || camera.yaw_deg < -360.0 || camera.yaw_deg > 360.0) fail("Camera yaw must be -360..360 degrees");
    if (!std::isfinite(camera.pitch_deg) || camera.pitch_deg < -180.0 || camera.pitch_deg > 180.0) fail("Camera pitch must be -180..180 degrees");
    if (camera.preset == "custom" && (camera.yaw_deg != 0.0 || camera.pitch_deg != 0.0))
        fail("Camera yaw and pitch orbit a preset; the custom camera takes its eye and look-at instead");
    for (double c : options.highlight_color) if (!std::isfinite(c) || c < 0.0 || c > 1.0) fail("Highlight colour components must be 0..1");
    if (!std::isfinite(options.highlight_intensity) || options.highlight_intensity < 0.0 || options.highlight_intensity > 100.0)
        fail("Highlight intensity must be 0..100");
    selection = options.selected_faces;
    std::sort(selection.begin(), selection.end());
    selection.erase(std::unique(selection.begin(), selection.end()), selection.end());
    for (const auto face : selection)
        if (face >= triangle_count) fail("Selected face " + std::to_string(face) + " is outside the source's " + std::to_string(triangle_count) + " triangles");
}

void validate_channel(const std::string& channel) {
    for (const char* name : kCookChannels)
        if (channel == name) return;
    fail("Unknown channel: " + channel + " (none, material, base_color, normal, occlusion, roughness, metallic, emissive)");
}

// A preset direction turned by yaw about the engine up axis (from engine +X toward -Y: front toward right) and
// raised by pitch, the elevation clamped to +-89 degrees.
std::array<double, 3> orbit(const std::array<double, 3>& d, double yaw_deg, double pitch_deg) {
    constexpr double pi = 3.14159265358979323846, limit = 89.0 * pi / 180.0;
    const double azimuth = std::atan2(d[1], d[0]) - yaw_deg * pi / 180.0;
    const double elevation = std::clamp(std::asin(std::clamp(d[2], -1.0, 1.0)) + pitch_deg * pi / 180.0, -limit, limit);
    return {std::cos(elevation) * std::cos(azimuth), std::cos(elevation) * std::sin(azimuth), std::sin(elevation)};
}

std::uint32_t read_u32(const std::vector<std::uint8_t>& bytes, std::size_t at) {
    std::uint32_t value; std::memcpy(&value, bytes.data() + at, 4); return value;
}

// glTF sampler enums by name; other values are shown as numbers.
std::string sampler_enum(std::uint64_t value) {
    switch (value) {
    case 9728: return "NEAREST";
    case 9729: return "LINEAR";
    case 9984: return "NEAREST_MIPMAP_NEAREST";
    case 9985: return "LINEAR_MIPMAP_NEAREST";
    case 9986: return "NEAREST_MIPMAP_LINEAR";
    case 9987: return "LINEAR_MIPMAP_LINEAR";
    case 10497: return "REPEAT";
    case 33071: return "CLAMP_TO_EDGE";
    case 33648: return "MIRRORED_REPEAT";
    default: return std::to_string(value);
    }
}

// Per-artifact notices (PreviewMaterialNotice): every source feature the material views do not render. The runtime
// facts behind them (UzEngine 0.7): one static anisotropic repeat sampler for material textures
// (dx12_pso_creation.cpp s0), back-face culling for opaque materials with no inline two-sided flag
// (pipeline_geometry.cpp, scene_loader.cpp), and the cook draws every material opaque from TEXCOORD_0.
void collect_notices(const Json& json, PreviewGlbMaterials& out) {
    const auto array_of = [&](const char* key) { return json.contains(key) && json.at(key).is_array() ? json.at(key) : Json::array(); };
    const Json materials = array_of("materials"), textures = array_of("textures"), samplers = array_of("samplers"), meshes = array_of("meshes");
    std::vector<std::string> reported; // extension names already reported on an artifact
    const auto notice = [&](const char* kind, std::optional<std::size_t> material, std::string artifact, std::string detail) {
        if (out.notices.size() >= kPreviewMaxNotices) { ++out.notices_omitted; return; }
        out.notices.push_back({kind, material, std::move(artifact), std::move(detail)});
    };
    const auto extension_reported = [&](const std::string& name) {
        if (std::find(reported.begin(), reported.end(), name) == reported.end()) reported.push_back(name);
    };
    for (std::size_t mi = 0; mi < materials.size(); ++mi) {
        const auto& material = materials[mi];
        if (!material.is_object()) continue;
        const std::string name = material.contains("name") && material.at("name").is_string() ? material.at("name").get<std::string>() : std::string();
        const std::string label = "material " + std::to_string(mi) + (name.empty() ? std::string() : " '" + name + "'");
        const std::string mode = material.contains("alphaMode") && material.at("alphaMode").is_string() ? material.at("alphaMode").get<std::string>() : "OPAQUE";
        if (mode == "MASK") {
            double cutoff = 0.5;
            if (material.contains("alphaCutoff") && material.at("alphaCutoff").is_number()) cutoff = material.at("alphaCutoff").get<double>();
            char text[32]; std::snprintf(text, sizeof(text), "%g", cutoff);
            notice("alpha_mode", mi, label, std::string("alphaMode MASK (alphaCutoff ") + text + ") is not rendered: the preview draws the material opaque");
        } else if (mode != "OPAQUE") {
            notice("alpha_mode", mi, label, "alphaMode " + mode + " is not rendered: the preview draws the material opaque");
        }
        if (material.contains("doubleSided") && material.at("doubleSided").is_boolean() && material.at("doubleSided").get<bool>())
            notice("double_sided", mi, label, "doubleSided is not rendered: the runtime culls back faces of opaque materials and inline scene materials carry no two-sided flag");
        if (material.contains("extensions") && material.at("extensions").is_object())
            for (const auto& entry : material.at("extensions").items()) {
                extension_reported(entry.key());
                notice("material_extension", mi, label, entry.key() + " is not rendered");
            }
        const auto slot = [&](const Json& holder, const char* key) {
            if (!holder.contains(key) || !holder.at(key).is_object()) return;
            const auto& info = holder.at(key);
            std::string where = label + " " + key;
            std::optional<std::size_t> texture_index, sampler_index;
            if (info.contains("index") && info.at("index").is_number_unsigned()) texture_index = info.at("index").get<std::size_t>();
            const Json* texture = texture_index && *texture_index < textures.size() && textures[*texture_index].is_object() ? &textures[*texture_index] : nullptr;
            if (texture && texture->contains("sampler") && texture->at("sampler").is_number_unsigned()) sampler_index = texture->at("sampler").get<std::size_t>();
            if (texture_index)
                where += " (texture " + std::to_string(*texture_index) + (sampler_index ? ", sampler " + std::to_string(*sampler_index) : std::string()) + ")";
            if (info.contains("texCoord") && info.at("texCoord").is_number_unsigned() && info.at("texCoord").get<std::uint64_t>() != 0)
                notice("uv_set", mi, where, "texCoord " + std::to_string(info.at("texCoord").get<std::uint64_t>()) +
                                                " is not carried: the preview samples TEXCOORD_0 only, so this texture is not shown");
            if (info.contains("extensions") && info.at("extensions").is_object())
                for (const auto& entry : info.at("extensions").items()) {
                    extension_reported(entry.key());
                    if (entry.key() == "KHR_texture_transform")
                        notice("texture_transform", mi, where, "KHR_texture_transform (offset, rotation, scale, texCoord) is not applied: the texture is sampled untransformed");
                    else
                        notice("texture_extension", mi, where, entry.key() + " on the texture reference is not applied");
                }
            if (texture && texture->contains("extensions") && texture->at("extensions").is_object())
                for (const auto& entry : texture->at("extensions").items()) {
                    extension_reported(entry.key());
                    notice("texture_extension", mi, where, entry.key() + " image source is not used (only the texture's GLB-embedded PNG/JPEG source)");
                }
            if (!sampler_index) return;
            if (*sampler_index >= samplers.size() || !samplers[*sampler_index].is_object()) {
                notice("sampler", mi, where, "sampler index out of range: the runtime's own sampler is used");
                return;
            }
            const auto& sampler = samplers[*sampler_index];
            std::string differences;
            const auto check = [&](const char* field, std::uint64_t matching) {
                if (!sampler.contains(field)) return;
                const auto& value = sampler.at(field);
                const std::string shown = value.is_number_unsigned() ? sampler_enum(value.get<std::uint64_t>()) : value.dump();
                if (value.is_number_unsigned() && value.get<std::uint64_t>() == matching) return;
                differences += (differences.empty() ? "" : ", ") + std::string(field) + " " + shown;
            };
            check("magFilter", 9729);
            check("minFilter", 9987);
            check("wrapS", 10497);
            check("wrapT", 10497);
            if (!differences.empty())
                notice("sampler", mi, where, differences + " not applied: the runtime samples every material texture with 16x anisotropic filtering and repeat wrapping");
        };
        if (material.contains("pbrMetallicRoughness") && material.at("pbrMetallicRoughness").is_object()) {
            slot(material.at("pbrMetallicRoughness"), "baseColorTexture");
            slot(material.at("pbrMetallicRoughness"), "metallicRoughnessTexture");
        }
        slot(material, "normalTexture");
        slot(material, "occlusionTexture");
        slot(material, "emissiveTexture");
    }
    for (std::size_t m = 0; m < meshes.size(); ++m) {
        if (!meshes[m].is_object() || !meshes[m].contains("primitives") || !meshes[m].at("primitives").is_array()) continue;
        const auto& primitives = meshes[m].at("primitives");
        for (std::size_t p = 0; p < primitives.size(); ++p) {
            const auto& primitive = primitives[p];
            if (!primitive.is_object() || !primitive.contains("attributes") || !primitive.at("attributes").is_object() ||
                !primitive.at("attributes").contains("COLOR_0"))
                continue;
            std::optional<std::size_t> material;
            if (primitive.contains("material") && primitive.at("material").is_number_unsigned()) material = primitive.at("material").get<std::size_t>();
            notice("vertex_color", material, "mesh " + std::to_string(m) + " primitive " + std::to_string(p) +
                                                 (material ? " (material " + std::to_string(*material) + ")" : std::string()),
                   "COLOR_0 vertex colours are not applied (glTF multiplies the base colour by them)");
        }
    }
    for (const auto& name : array_of("extensionsUsed")) {
        if (!name.is_string()) continue;
        const auto text = name.get<std::string>();
        if (std::find(reported.begin(), reported.end(), text) != reported.end()) continue;
        notice("extension", std::nullopt, "asset extensionsUsed", text + " is used by the asset and is not rendered or checked by the preview");
    }
}

} // namespace

PreviewRgba8Image decode_preview_png_rgba8(const std::uint8_t* bytes, std::size_t size, std::uint32_t max_side) {
    std::unique_ptr<spng_ctx, decltype(&spng_ctx_free)> ctx(spng_ctx_new(0), spng_ctx_free);
    if (!ctx) fail("PNG decoder unavailable");
    int err = spng_set_png_buffer(ctx.get(), bytes, size);
    spng_ihdr ihdr{};
    if (!err) err = spng_get_ihdr(ctx.get(), &ihdr);
    if (err) fail(std::string("not a readable PNG: ") + spng_strerror(err));
    if (ihdr.width == 0 || ihdr.height == 0 || ihdr.width > max_side || ihdr.height > max_side)
        fail("PNG size " + std::to_string(ihdr.width) + "x" + std::to_string(ihdr.height) + " is outside 1.." + std::to_string(max_side) + " pixels per side");
    std::size_t decoded = 0;
    err = spng_decoded_image_size(ctx.get(), SPNG_FMT_RGBA8, &decoded);
    PreviewRgba8Image image{ihdr.width, ihdr.height, {}};
    if (!err) {
        image.rgba.resize(decoded);
        err = spng_decode_image(ctx.get(), image.rgba.data(), decoded, SPNG_FMT_RGBA8, SPNG_DECODE_TRNS);
    }
    if (err) fail(std::string("PNG decode failed: ") + spng_strerror(err));
    if (decoded != std::size_t(ihdr.width) * ihdr.height * 4) fail("PNG decode size mismatch");
    return image;
}

std::vector<std::uint8_t> encode_preview_png_rgba8(const PreviewRgba8Image& image, int channels) {
    if (channels != 1 && channels != 3 && channels != 4) fail("PNG channels must be 1, 3 or 4");
    const std::size_t pixels = std::size_t(image.width) * image.height;
    if (!pixels || image.rgba.size() != pixels * 4) fail("PNG encode: image size mismatch");
    std::vector<std::uint8_t> packed(pixels * static_cast<std::size_t>(channels));
    for (std::size_t i = 0; i < pixels; ++i)
        for (int c = 0; c < channels; ++c) packed[i * channels + c] = image.rgba[i * 4 + c];
    std::unique_ptr<spng_ctx, decltype(&spng_ctx_free)> ctx(spng_ctx_new(SPNG_CTX_ENCODER), spng_ctx_free);
    if (!ctx) fail("PNG encoder unavailable");
    spng_ihdr ihdr{}; ihdr.width = image.width; ihdr.height = image.height; ihdr.bit_depth = 8;
    ihdr.color_type = static_cast<std::uint8_t>(channels == 1 ? SPNG_COLOR_TYPE_GRAYSCALE : channels == 3 ? SPNG_COLOR_TYPE_TRUECOLOR : SPNG_COLOR_TYPE_TRUECOLOR_ALPHA);
    int err = spng_set_option(ctx.get(), SPNG_ENCODE_TO_BUFFER, 1);
    if (!err) err = spng_set_ihdr(ctx.get(), &ihdr);
    if (!err) err = spng_encode_image(ctx.get(), packed.data(), packed.size(), SPNG_FMT_PNG, SPNG_ENCODE_FINALIZE);
    if (err) fail(std::string("PNG encode failed: ") + spng_strerror(err));
    std::size_t length = 0;
    std::unique_ptr<void, decltype(&std::free)> png(spng_get_png_buffer(ctx.get(), &length, &err), std::free);
    if (!png || err) fail(std::string("PNG encode failed: ") + spng_strerror(err));
    return {static_cast<const std::uint8_t*>(png.get()), static_cast<const std::uint8_t*>(png.get()) + length};
}

PreviewGlbMaterials read_preview_glb_materials(const fs::path& path) {
    PreviewGlbMaterials out;
    try {
        std::error_code error;
        const auto size = fs::file_size(path, error);
        if (error) { out.note = "materials: the source is not readable"; return out; }
        if (size > (64ull << 20)) { out.note = "materials: the source is over 64 MiB"; return out; }
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
        std::ifstream file(path, std::ios::binary);
        if (!file || (size && !file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size)))) {
            out.note = "materials: the source is not readable";
            return out;
        }
        out.sha256 = sha256(bytes);
        if (bytes.size() < 20 || std::memcmp(bytes.data(), "glTF", 4) != 0) {
            out.note = "materials: only GLB sources carry materials and embedded images";
            return out;
        }
        const std::uint32_t json_length = read_u32(bytes, 12);
        if (read_u32(bytes, 16) != 0x4E4F534A || 20ull + json_length > bytes.size()) { out.note = "materials: GLB JSON chunk malformed"; return out; }
        require_bounded_gltf_json(bytes.data() + 20, json_length);
        const auto json = Json::parse(bytes.begin() + 20, bytes.begin() + 20 + json_length, nullptr, false);
        if (json.is_discarded() || !json.is_object()) { out.note = "materials: GLB JSON unreadable"; return out; }
        std::size_t bin_offset = 0, bin_length = 0;
        const std::size_t bin_header = 20ull + json_length;
        if (bin_header + 8 <= bytes.size() && read_u32(bytes, bin_header + 4) == 0x004E4942) {
            bin_length = read_u32(bytes, bin_header);
            bin_offset = bin_header + 8;
            if (bin_offset + bin_length > bytes.size()) { out.note = "materials: GLB BIN chunk malformed"; return out; }
        }
        const auto array_of = [&](const char* key) { return json.contains(key) && json.at(key).is_array() ? json.at(key) : Json::array(); };
        const Json images = array_of("images"), textures = array_of("textures"), materials = array_of("materials"), views = array_of("bufferViews");
        if (images.size() > kPreviewGlbMaxImages || materials.size() > kPreviewGlbMaxMaterials) { out.note = "materials: more than 64 images or 256 materials"; return out; }
        for (const auto& image : images) {
            PreviewGlbImage decoded;
            if (!image.is_object()) decoded.error = "image entry malformed";
            else if (image.contains("uri")) decoded.error = "external and data-URI images are not carried (GLB-embedded images only)";
            else if (!image.contains("bufferView") || !image.at("bufferView").is_number_unsigned()) decoded.error = "image without a bufferView";
            else {
                const auto view_index = image.at("bufferView").get<std::size_t>();
                const Json* view = view_index < views.size() && views[view_index].is_object() ? &views[view_index] : nullptr;
                const auto offset = view ? view->value("byteOffset", std::uint64_t{0}) : 0, length = view ? view->value("byteLength", std::uint64_t{0}) : 0;
                if (!view) decoded.error = "image bufferView out of range";
                else if (view->value("buffer", std::uint64_t{0}) != 0 || !bin_length || offset > bin_length || length > bin_length - offset || !length)
                    decoded.error = "image bytes outside the GLB BIN chunk";
                else {
                    const std::uint8_t* data = bytes.data() + bin_offset + offset;
                    static constexpr std::uint8_t png_signature[8]{137, 80, 78, 71, 13, 10, 26, 10};
                    const std::string mime = image.value("mimeType", "");
                    const bool png = length >= 8 && std::memcmp(data, png_signature, 8) == 0;
                    const bool jpeg = length >= 3 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF;
                    if (png && (mime.empty() || mime == "image/png")) decoded.mime = "image/png";
                    else if (jpeg && (mime.empty() || mime == "image/jpeg")) decoded.mime = "image/jpeg";
                    else decoded.error = "image is not the PNG or JPEG its mimeType declares";
                    if (decoded.error.empty()) decoded.bytes.assign(data, data + length);
                }
            }
            out.images.push_back(std::move(decoded));
        }
        for (const auto& material : materials) {
            PreviewGlbMaterial m;
            if (!material.is_object()) { m.notes.push_back("material entry malformed; glTF defaults used"); out.materials.push_back(std::move(m)); continue; }
            if (material.contains("name") && material.at("name").is_string()) m.name = material.at("name").get<std::string>();
            const auto number = [&](const Json& holder, const char* key, double fallback, double low, double high) {
                if (!holder.contains(key)) return fallback;
                const auto& value = holder.at(key);
                if (!value.is_number() || !std::isfinite(value.get<double>())) { m.notes.push_back(std::string(key) + " is not a finite number; default used"); return fallback; }
                return std::clamp(value.get<double>(), low, high);
            };
            const auto reference = [&](const Json& holder, const char* key) -> std::optional<PreviewTextureRef> {
                if (!holder.contains(key)) return std::nullopt;
                const auto& info = holder.at(key);
                if (!info.is_object() || !info.contains("index") || !info.at("index").is_number_unsigned()) { m.notes.push_back(std::string(key) + " malformed; ignored"); return std::nullopt; }
                const auto index = info.at("index").get<std::size_t>();
                if (index >= textures.size() || !textures[index].is_object() || !textures[index].contains("source") || !textures[index].at("source").is_number_unsigned()) {
                    m.notes.push_back(std::string(key) + " references a texture without an image source; ignored");
                    return std::nullopt;
                }
                const auto source = textures[index].at("source").get<std::size_t>();
                if (source >= out.images.size()) { m.notes.push_back(std::string(key) + " image index out of range; ignored"); return std::nullopt; }
                std::uint32_t texcoord = 0;
                if (info.contains("texCoord")) {
                    if (!info.at("texCoord").is_number_unsigned()) { m.notes.push_back(std::string(key) + " texCoord malformed; ignored"); return std::nullopt; }
                    texcoord = info.at("texCoord").get<std::uint32_t>();
                }
                return PreviewTextureRef{source, texcoord};
            };
            if (material.contains("pbrMetallicRoughness") && material.at("pbrMetallicRoughness").is_object()) {
                const auto& pbr = material.at("pbrMetallicRoughness");
                if (pbr.contains("baseColorFactor")) {
                    const auto& factor = pbr.at("baseColorFactor");
                    if (factor.is_array() && factor.size() == 4 && std::all_of(factor.begin(), factor.end(), [](const Json& v) { return v.is_number() && std::isfinite(v.get<double>()); }))
                        for (int c = 0; c < 4; ++c) m.base_color_factor[c] = std::clamp(factor[c].get<double>(), 0.0, 1.0);
                    else m.notes.push_back("baseColorFactor malformed; default used");
                }
                m.metallic_factor = number(pbr, "metallicFactor", 1.0, 0.0, 1.0);
                m.roughness_factor = number(pbr, "roughnessFactor", 1.0, 0.0, 1.0);
                m.base_color = reference(pbr, "baseColorTexture");
                m.metallic_roughness = reference(pbr, "metallicRoughnessTexture");
            }
            m.normal = reference(material, "normalTexture");
            if (m.normal) m.normal_scale = number(material.at("normalTexture"), "scale", 1.0, -10.0, 10.0);
            m.occlusion = reference(material, "occlusionTexture");
            if (m.occlusion) m.occlusion_strength = number(material.at("occlusionTexture"), "strength", 1.0, 0.0, 1.0);
            m.emissive = reference(material, "emissiveTexture");
            if (material.contains("emissiveFactor")) {
                const auto& factor = material.at("emissiveFactor");
                if (factor.is_array() && factor.size() == 3 && std::all_of(factor.begin(), factor.end(), [](const Json& v) { return v.is_number() && std::isfinite(v.get<double>()); }))
                    for (int c = 0; c < 3; ++c) m.emissive_factor[c] = std::clamp(factor[c].get<double>(), 0.0, 1.0);
                else m.notes.push_back("emissiveFactor malformed; default used");
            }
            out.materials.push_back(std::move(m));
        }
        collect_notices(json, out);
    } catch (const std::exception& failure) {
        out.images.clear();
        out.materials.clear();
        out.notices.clear();
        out.notices_omitted = 0;
        out.note = std::string("materials: ") + failure.what();
    }
    return out;
}

namespace {

// Carries one material domain into a scene "material" component (scene_loader.cpp inline fields), writing the
// texture files it needs into `files` (name -> bytes; one file per name).
struct CarriedMaterial {
    Json component;   // null: no material component
    Json record;
    bool normal_map{};
};

class MaterialCarrier {
public:
    MaterialCarrier(const PreviewGlbMaterials& data, std::map<std::string, std::vector<unsigned char>>& files) : data_(data), files_(files) {}

    CarriedMaterial carry(std::uint32_t domain, const std::string& channel) {
        static const PreviewGlbMaterial gltf_default{};
        const bool has_source = domain < data_.materials.size();
        const PreviewGlbMaterial& m = has_source ? data_.materials[domain] : gltf_default;
        Json notes = Json::array();
        for (const auto& note : m.notes) notes.push_back(note);
        if (!has_source) notes.push_back("no source material: the glTF default material (base colour 1, metallic 1, roughness 1)");
        Json component = Json::object();
        CarriedMaterial out;
        char prefix[32]; std::snprintf(prefix, sizeof(prefix), "material-%04u", domain);
        if (channel == "material") {
            component["baseColorR"] = m.base_color_factor[0]; component["baseColorG"] = m.base_color_factor[1]; component["baseColorB"] = m.base_color_factor[2];
            component["roughnessMultiplier"] = m.roughness_factor;
            component["metallicMultiplier"] = m.metallic_factor;
            std::string albedo, normal, orm, emissive;
            if (const auto why = usable(m.base_color); why.empty()) albedo = image_file(m.base_color->image, "");
            else if (m.base_color) notes.push_back("base colour texture not carried: " + why);
            if (const auto why = usable(m.normal); why.empty()) {
                normal = image_file(m.normal->image, "-normal");
                component["normalIntensity"] = m.normal_scale;
                out.normal_map = true;
            } else if (m.normal) notes.push_back("normal texture not carried: " + why);
            if (m.metallic_roughness || m.occlusion) {
                std::string why_mr = m.metallic_roughness ? usable(m.metallic_roughness) : "", why_occ = m.occlusion ? usable(m.occlusion) : "";
                const PreviewRgba8Image* mr = m.metallic_roughness && why_mr.empty() ? decoded(m.metallic_roughness->image, why_mr) : nullptr;
                const PreviewRgba8Image* occ = m.occlusion && why_occ.empty() ? decoded(m.occlusion->image, why_occ) : nullptr;
                if (m.metallic_roughness && !mr) notes.push_back("metallic-roughness texture not carried (factors applied): " + why_mr);
                if (m.occlusion && !occ) notes.push_back("occlusion texture not carried: " + why_occ);
                if (mr || occ) {
                    // ORM (R occlusion, G roughness, B metallic): the runtime reads it without the multipliers, so the
                    // glTF factors are baked in; occlusion and metallic-roughness of different sizes meet by nearest texel.
                    const PreviewRgba8Image& frame = mr ? *mr : *occ;
                    PreviewRgba8Image packed{frame.width, frame.height, std::vector<std::uint8_t>(std::size_t(frame.width) * frame.height * 4, 255)};
                    for (std::uint32_t y = 0; y < frame.height; ++y)
                        for (std::uint32_t x = 0; x < frame.width; ++x) {
                            auto* p = packed.rgba.data() + (std::size_t(y) * frame.width + x) * 4;
                            if (occ) p[0] = sample(*occ, x, y, frame.width, frame.height)[0];
                            p[1] = scaled(mr ? sample(*mr, x, y, frame.width, frame.height)[1] : 255, m.roughness_factor);
                            p[2] = scaled(mr ? sample(*mr, x, y, frame.width, frame.height)[2] : 255, m.metallic_factor);
                        }
                    orm = generated(std::string(prefix) + "-orm.png", packed, 3);
                    if (occ) component["aoIntensity"] = m.occlusion_strength;
                }
            }
            if (m.emissive_factor[0] > 0 || m.emissive_factor[1] > 0 || m.emissive_factor[2] > 0) {
                if (const auto why = usable(m.emissive); why.empty()) emissive = image_file(m.emissive->image, "");
                else {
                    if (m.emissive) notes.push_back("emissive texture not carried (factor over white): " + why);
                    emissive = white();
                }
                component["emissiveColorR"] = m.emissive_factor[0]; component["emissiveColorG"] = m.emissive_factor[1]; component["emissiveColorB"] = m.emissive_factor[2];
                component["emissiveIntensity"] = 1.0;
            } else if (m.emissive) {
                notes.push_back("emissive texture not carried: the emissive factor is 0");
            }
            if (albedo.empty() && (!normal.empty() || !orm.empty() || !emissive.empty())) {
                albedo = white();
                notes.push_back("white albedo generated: runtime 0.7 loads a material's maps only when it has an albedo path (scene_sync.cpp)");
            }
            if (!albedo.empty()) component["albedo"] = albedo;
            if (!normal.empty()) component["normal"] = normal;
            if (!orm.empty()) component["orm"] = orm;
            if (!emissive.empty()) component["emissive"] = emissive;
        } else {
            // One channel as the albedo of a rough dielectric.
            component["baseColorR"] = 1.0; component["baseColorG"] = 1.0; component["baseColorB"] = 1.0;
            component["roughnessMultiplier"] = 1.0;
            component["metallicMultiplier"] = 0.0;
            std::string albedo;
            if (channel == "base_color") {
                if (const auto why = usable(m.base_color); why.empty()) albedo = image_file(m.base_color->image, "");
                else { if (m.base_color) notes.push_back("base colour texture not carried: " + why); albedo = white(); }
                component["baseColorR"] = m.base_color_factor[0]; component["baseColorG"] = m.base_color_factor[1]; component["baseColorB"] = m.base_color_factor[2];
            } else if (channel == "normal") {
                if (const auto why = usable(m.normal); why.empty()) albedo = image_file(m.normal->image, "-normal");
                else { if (m.normal) notes.push_back("normal texture not carried: " + why); albedo = flat_normal(); }
            } else if (channel == "emissive") {
                if (const auto why = usable(m.emissive); why.empty()) albedo = image_file(m.emissive->image, "");
                else { if (m.emissive) notes.push_back("emissive texture not carried: " + why); albedo = white(); }
                component["baseColorR"] = m.emissive_factor[0]; component["baseColorG"] = m.emissive_factor[1]; component["baseColorB"] = m.emissive_factor[2];
            } else {
                const bool occlusion = channel == "occlusion";
                const auto& ref = occlusion ? m.occlusion : m.metallic_roughness;
                const int c = occlusion ? 0 : channel == "roughness" ? 1 : 2;
                const double factor = occlusion ? 1.0 : channel == "roughness" ? m.roughness_factor : m.metallic_factor;
                std::string why = ref ? usable(ref) : "";
                const PreviewRgba8Image* image = ref && why.empty() ? decoded(ref->image, why) : nullptr;
                PreviewRgba8Image grey;
                if (image) {
                    grey = {image->width, image->height, std::vector<std::uint8_t>(image->rgba.size(), 255)};
                    for (std::size_t i = 0; i < std::size_t(image->width) * image->height; ++i)
                        grey.rgba[i * 4] = grey.rgba[i * 4 + 1] = grey.rgba[i * 4 + 2] = scaled(image->rgba[i * 4 + c], factor);
                } else {
                    if (ref) notes.push_back(channel + " texture not used (" + why + "); the factor is shown");
                    const std::uint8_t value = scaled(255, factor);
                    grey = {4, 4, std::vector<std::uint8_t>(64, 255)};
                    for (std::size_t i = 0; i < 16; ++i) grey.rgba[i * 4] = grey.rgba[i * 4 + 1] = grey.rgba[i * 4 + 2] = value;
                }
                albedo = generated(std::string(prefix) + "-" + channel + ".png", grey, 1);
            }
            component["albedo"] = albedo;
        }
        out.component = component;
        out.record = {{"material_domain", domain}, {"source_material", has_source ? Json(domain) : Json(nullptr)}, {"name", m.name},
                      {"channel", channel}, {"component", component}, {"normal_map", out.normal_map}, {"notes", notes}};
        return out;
    }

private:
    const PreviewGlbMaterials& data_;
    std::map<std::string, std::vector<unsigned char>>& files_;
    std::map<std::size_t, std::optional<PreviewRgba8Image>> decoded_;
    std::map<std::size_t, std::string> decode_errors_;

    static std::uint8_t scaled(std::uint8_t value, double factor) {
        return static_cast<std::uint8_t>(std::clamp(std::floor(double(value) * factor + 0.5), 0.0, 255.0));
    }
    static const std::uint8_t* sample(const PreviewRgba8Image& image, std::uint32_t x, std::uint32_t y, std::uint32_t width, std::uint32_t height) {
        const std::uint32_t sx = static_cast<std::uint32_t>(std::uint64_t(x) * image.width / width);
        const std::uint32_t sy = static_cast<std::uint32_t>(std::uint64_t(y) * image.height / height);
        return image.rgba.data() + (std::size_t(sy) * image.width + sx) * 4;
    }
    std::string usable(const std::optional<PreviewTextureRef>& ref) const {
        if (!ref) return "no texture";
        if (ref->texcoord != 0) return "uses TEXCOORD_" + std::to_string(ref->texcoord) + " (only TEXCOORD_0 is cooked)";
        if (ref->image >= data_.images.size()) return "image index out of range";
        const auto& image = data_.images[ref->image];
        if (!image.error.empty()) return image.error;
        if (image.bytes.empty()) return "image has no bytes";
        return "";
    }
    void put(const std::string& name, std::vector<unsigned char> bytes) {
        if (const auto it = files_.find(name); it != files_.end()) {
            if (it->second != bytes) fail("Cooked texture name collision: " + name);
            return;
        }
        files_.emplace(name, std::move(bytes));
    }
    std::string image_file(std::size_t image, const char* suffix) {
        char name[48];
        std::snprintf(name, sizeof(name), "image-%04zu%s%s", image, suffix, data_.images[image].mime == "image/png" ? ".png" : ".jpg");
        put(name, std::vector<unsigned char>(data_.images[image].bytes.begin(), data_.images[image].bytes.end()));
        return name;
    }
    const PreviewRgba8Image* decoded(std::size_t image, std::string& why) {
        if (!decoded_.contains(image)) {
            try {
                if (data_.images[image].mime != "image/png") throw std::runtime_error("JPEG is not decoded by the cook (PNG only for derived maps)");
                decoded_[image] = decode_preview_png_rgba8(data_.images[image].bytes.data(), data_.images[image].bytes.size());
            } catch (const std::exception& failure) {
                decoded_[image] = std::nullopt;
                decode_errors_[image] = failure.what();
            }
        }
        if (!decoded_[image]) { why = decode_errors_[image]; return nullptr; }
        return &*decoded_[image];
    }
    std::string generated(const std::string& name, const PreviewRgba8Image& image, int channels) {
        put(name, encode_preview_png_rgba8(image, channels));
        return name;
    }
    std::string uniform(const std::string& name, std::uint8_t r, std::uint8_t g, std::uint8_t b) {
        PreviewRgba8Image image{4, 4, std::vector<std::uint8_t>(64, 255)};
        for (std::size_t i = 0; i < 16; ++i) { image.rgba[i * 4] = r; image.rgba[i * 4 + 1] = g; image.rgba[i * 4 + 2] = b; }
        return generated(name, image, 3);
    }
    std::string white() { return uniform("white.png", 255, 255, 255); }
    std::string flat_normal() { return uniform("flat-normal.png", 128, 128, 255); }
};

} // namespace

Json cook_preview(const fs::path& input, const fs::path& output_directory, const CookOptions& options) {
    if (output_directory.empty()) fail("Output directory is required");
    auto target = fs::absolute(output_directory).lexically_normal();
    if (!target.has_filename()) target = target.parent_path();
    const auto name = target.filename();
    if (name.empty() || name == "." || name == "..") fail("Output directory name is invalid");
    std::error_code ec;
    const auto existing = fs::symlink_status(target, ec);
    if (existing.type() != fs::file_type::not_found) {
        if (existing.type() == fs::file_type::none) fail("Cannot query output directory: " + utf8(target));
        fail("Output directory already exists: " + utf8(target));
    }
    const auto parent = target.parent_path();
    if (!fs::is_directory(parent, ec)) fail("Output parent directory does not exist: " + utf8(parent));
    validate_channel(options.channel);
    const bool material_view = options.channel != "none";

    // Material views shade with the source NORMAL/TANGENT when every primitive has them (the importer's normal-
    // preserving read); otherwise, and in the default view, flat face normals.
    LoadedMesh loaded;
    std::optional<RichStaticMesh> rich;
    std::string normals_note;
    if (material_view) {
        try {
            rich = load_gltf_with_normals(input);
            loaded = std::move(rich->loaded);
        } catch (const std::exception& failure) {
            rich.reset();
            normals_note = failure.what();
            loaded = load_gltf(input);
        }
    } else {
        loaded = load_gltf(input);
    }
    if (loaded.has_mirrored_transforms)
        fail("Mirrored (negative-determinant) node transforms are unsupported by the preview cook");
    const auto& mesh = loaded.mesh;
    PreviewGlbMaterials materials;
    if (material_view) {
        materials = read_preview_glb_materials(input);
        // The material data must come from the bytes the importer hashed.
        if (materials.note.empty() && (loaded.source_files.empty() || materials.sha256 != loaded.source_files.front().sha256))
            fail("Source changed during the cook: " + utf8(input));
    }

    // Validate every triangle and group by material domain before anything is written.
    std::map<std::uint32_t, std::vector<std::size_t>> domains;
    double lo[3]{DBL_MAX, DBL_MAX, DBL_MAX}, hi[3]{-DBL_MAX, -DBL_MAX, -DBL_MAX};
    std::size_t without_uv{};
    for (std::size_t i = 0; i < mesh.triangles.size(); ++i) {
        const auto tri = cook_triangle(mesh.triangles[i], i);
        if (!tri.has_uv) ++without_uv;
        for (const auto& p : tri.positions) for (int a = 0; a < 3; ++a) { lo[a] = std::min(lo[a], double(p[a])); hi[a] = std::max(hi[a], double(p[a])); }
        domains[mesh.triangles[i].material_domain].push_back(i);
        if (domains.size() > kDomainLimit) fail("More than 1024 material domains");
    }

    std::vector<std::size_t> selection;
    validate_options(options, mesh.triangles.size(), selection);

    const double center[3]{(lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2, (lo[2] + hi[2]) / 2};
    const double radius = std::sqrt((hi[0] - lo[0]) * (hi[0] - lo[0]) + (hi[1] - lo[1]) * (hi[1] - lo[1]) +
                                    (hi[2] - lo[2]) * (hi[2] - lo[2])) / 2;
    const double view_radius = std::max(radius, 1e-4);
    const auto& camera_options = options.camera;
    const double fov_deg = camera_options.fov_deg;
    // The preset direction (engine basis) and the distance that fits the bounding sphere in the vertical field of
    // view, times the distance factor; "custom" takes the explicit glTF-basis eye and look-at remapped to the engine.
    const bool custom = camera_options.preset == "custom";
    std::array<double, 3> direction{}, eye_d{}, look_d{};
    double distance{};
    if (custom) {
        eye_d = to_engine(*camera_options.eye);
        look_d = to_engine(*camera_options.look_at);
        const double dx = eye_d[0] - look_d[0], dy = eye_d[1] - look_d[1], dz = eye_d[2] - look_d[2];
        distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (!(distance > 0.0) || !std::isfinite(distance)) fail("Custom camera eye and look-at must differ");
        direction = {dx / distance, dy / distance, dz / distance};
    } else {
        direction = preset_direction(camera_options.preset);
        if (camera_options.yaw_deg != 0.0 || camera_options.pitch_deg != 0.0)
            direction = orbit(direction, camera_options.yaw_deg, camera_options.pitch_deg);
        distance = view_radius / std::sin(fov_deg / 2 * 3.14159265358979323846 / 180) * camera_options.distance_factor;
        for (int a = 0; a < 3; ++a) { look_d[a] = center[a]; eye_d[a] = center[a] + direction[a] * distance; }
    }
    float eye[3]{}, look[3]{};
    for (int a = 0; a < 3; ++a) {
        eye[a] = to_float(eye_d[a], 0, "camera position");
        look[a] = to_float(look_d[a], 0, "camera target");
    }
    // Clip planes from the camera's distance to the bounds centre; a custom camera inside the bounds keeps a near
    // plane of 1e-4 of its distance.
    const double centre_distance = custom ? std::sqrt((eye_d[0] - center[0]) * (eye_d[0] - center[0]) + (eye_d[1] - center[1]) * (eye_d[1] - center[1]) +
                                                      (eye_d[2] - center[2]) * (eye_d[2] - center[2])) : distance;
    const float near_clip = to_float(std::max((centre_distance - view_radius) * 0.5, centre_distance * 1e-4), 0, "camera near plane");
    const float far_clip = to_float((centre_distance + view_radius) * 2, 0, "camera far plane");
    if (eye[0] == look[0] && eye[1] == look[1] && eye[2] == look[2]) fail("Camera view vector collapses in float32");
    if (!(near_clip > 0.0f) || !(far_clip > near_clip)) fail("Camera clip planes are invalid in float32");
    // The selection entity sits this far above the surface: 0.2 % of the bounds radius, at least 0.5 mm.
    const double selection_offset_m = std::max(view_radius * 0.002, 5e-4);

    const auto staging = parent / (L"." + name.wstring() + L".cook-" + random_hex() + L".staging");
    if (!CreateDirectoryW(staging.c_str(), nullptr)) fail("Cannot create staging directory: " + utf8(staging));
    try {
        Json meshes = Json::array(), outputs = Json::array(), entities = Json::array(), material_records = Json::array();
        std::map<std::string, std::vector<unsigned char>> texture_files;
        MaterialCarrier carrier(materials, texture_files);
        std::size_t ordinal{}, uv_tangent_fallbacks{};
        bool any_normal_map{}, source_tangents_used{};
        for (const auto& [domain, triangles] : domains) {
            char file[32]; std::snprintf(file, sizeof(file), "mesh-%04zu.uzmesh", ordinal);
            char entity[32]; std::snprintf(entity, sizeof(entity), "PreviewMesh_%04zu", ordinal);
            ++ordinal;
            CarriedMaterial carried;
            if (material_view) carried = carrier.carry(domain, options.channel);
            ShadingFrame frame;
            if (rich) {
                frame.normals = &rich->corner_normals;
                if (!rich->corner_tangents.empty()) frame.tangents = &rich->corner_tangents;
            }
            frame.uv_tangents = carried.normal_map && !frame.tangents;
            any_normal_map = any_normal_map || carried.normal_map;
            source_tangents_used = source_tangents_used || (carried.normal_map && frame.tangents);
            FrameCounts counts;
            auto blob = material_view ? build_uzmesh(mesh, triangles, 0.0, &frame, &counts) : build_uzmesh(mesh, triangles);
            uv_tangent_fallbacks += counts.uv_tangent_fallbacks;
            write_new(staging / file, blob.bytes);
            const auto hash = sha256(blob.bytes);
            meshes.push_back({{"file", file}, {"material_domain", domain}, {"triangle_count", triangles.size()},
                              {"triangles_without_uv", blob.without_uv}, {"vertex_count", blob.vertex_count},
                              {"index_count", blob.index_count}, {"vertex_data_offset", blob.vertex_offset},
                              {"index_data_offset", blob.index_offset}, {"submesh_material_index", 0},
                              {"bytes", blob.bytes.size()}, {"sha256", hash}});
            outputs.push_back({{"file", file}, {"role", "mesh"}, {"bytes", blob.bytes.size()}, {"sha256", hash}});
            Json components{{"transform", {{"position", vec3(0, 0, 0)}, {"rotation", vec3(0, 0, 0)}, {"scale", vec3(1, 1, 1)}}},
                            {"mesh", {{"asset", file}}}};
            if (carried.component.is_object()) {
                components["material"] = carried.component;
                carried.record["mesh"] = file;
                material_records.push_back(carried.record);
            }
            entities.push_back({{"name", entity}, {"components", components}});
        }
        for (const auto& [texture, bytes] : texture_files) {
            write_new(staging / fs::path(std::u8string(texture.begin(), texture.end())), bytes);
            outputs.push_back({{"file", texture}, {"role", "texture"}, {"bytes", bytes.size()}, {"sha256", sha256(bytes)}});
        }
        Json selection_record = nullptr;
        if (!selection.empty()) {
            auto blob = build_uzmesh(mesh, selection, selection_offset_m);
            const char* file = "selection.uzmesh";
            write_new(staging / file, blob.bytes);
            const auto hash = sha256(blob.bytes);
            outputs.push_back({{"file", file}, {"role", "selection"}, {"bytes", blob.bytes.size()}, {"sha256", hash}});
            const auto& colour = options.highlight_color;
            // Translucent blend mode: the runtime's forward translucent pass emits emissiveColor * emissiveIntensity
            // without an emissive texture (translucent_ps.hlsl), while the opaque GBuffer path multiplies it by an
            // emissive texture, which runtime 0.7 loads only for a material that also has an albedo path
            // (scene_sync.cpp). Opacity stays at the loader's default 1.
            entities.push_back({{"name", "PreviewSelection"}, {"components", {
                {"transform", {{"position", vec3(0, 0, 0)}, {"rotation", vec3(0, 0, 0)}, {"scale", vec3(1, 1, 1)}}},
                {"mesh", {{"asset", file}}},
                {"material", {{"blendMode", "Translucent"}, {"baseColorR", colour[0]}, {"baseColorG", colour[1]}, {"baseColorB", colour[2]},
                              {"emissiveColorR", colour[0]}, {"emissiveColorG", colour[1]}, {"emissiveColorB", colour[2]},
                              {"emissiveIntensity", options.highlight_intensity}}}}}});
            selection_record = {{"source_faces", selection}, {"entity", "PreviewSelection"}, {"file", file}, {"bytes", blob.bytes.size()},
                                {"sha256", hash}, {"triangle_count", selection.size()}, {"offset_m", selection_offset_m},
                                {"blend_mode", "Translucent"}, {"base_color", vec3(colour)}, {"emissive_color", vec3(colour)},
                                {"emissive_intensity", options.highlight_intensity},
                                {"rule", "the selected source triangles as one extra entity, offset along their flat normals, drawn by the "
                                         "runtime's forward translucent pass (scene_loader.cpp material component: blendMode Translucent, "
                                         "opacity 1) tinted and emitting the UV view's highlight colour (baseColorR/G/B, emissiveColorR/G/B, "
                                         "emissiveIntensity); the same faces the UV view highlights"}};
        }
        const Json camera{{"position", vec3(eye[0], eye[1], eye[2])}, {"look_at", vec3(look[0], look[1], look[2])},
                          {"fov", fov_deg}, {"near", near_clip}, {"far", far_clip}, {"active", true},
                          {"preset", camera_options.preset}, {"direction_engine", vec3(direction)},
                          {"yaw_deg", camera_options.yaw_deg}, {"pitch_deg", camera_options.pitch_deg},
                          {"distance_m", distance}, {"distance_factor", custom ? Json(nullptr) : Json(camera_options.distance_factor)},
                          {"eye_gltf", vec3(to_gltf({eye[0], eye[1], eye[2]}))}, {"look_at_gltf", vec3(to_gltf({look[0], look[1], look[2]}))}};
        const Json light_rotation = vec3(-35, 45, 0);
        entities.push_back({{"name", "PreviewCamera"}, {"components", {
            {"transform", {{"position", camera.at("position")}}},
            {"camera", {{"fov", fov_deg}, {"near", near_clip}, {"far", far_clip}, {"active", true}, {"look_at", camera.at("look_at")}}}}}});
        entities.push_back({{"name", "PreviewLight"}, {"components", {
            {"transform", {{"rotation", light_rotation}}},
            {"light", {{"type", "directional"}, {"color", vec3(1, 1, 1)}, {"intensity", 3}}}}}});
        const auto scene_bytes = json_bytes(Json{{"entities", entities}});
        write_new(staging / "scene.uzscene", scene_bytes);
        const auto scene_hash = sha256(scene_bytes);
        outputs.push_back({{"file", "scene.uzscene"}, {"role", "scene"}, {"bytes", scene_bytes.size()}, {"sha256", scene_hash}});

        Json sources = Json::array();
        for (const auto& s : loaded.source_files) sources.push_back({{"path", s.path}, {"sha256", s.sha256}, {"bytes", s.bytes}});
        const std::string normals_text = !material_view
            ? "flat face normals from the stored float32 positions, written to every corner; source normals are not read"
            : rich ? "source NORMAL per corner (inverse-transpose of the node transform, normalised), rotated into the engine basis"
                   : "flat face normals (the source has no usable NORMAL: " + normals_note + ")";
        const std::string tangents_text = !material_view
            ? "diagnostic, not preserved: unit vector orthogonal to the flat normal from the least-aligned engine axis, w = +1; source tangents are not read"
            : !any_normal_map ? "no normal map carried: unit vectors orthogonal to each corner normal (diagnostic), w = +1"
            : source_tangents_used ? "source TANGENT per corner (rotated, made orthogonal to the corner normal, w kept) where a normal map is carried"
                                   : "per triangle from the UV gradients (T = dP/du, B = dP/d(1 - v): +Y of the normal map toward image up, the glTF convention), made orthogonal to each corner normal, w = sign(dot(cross(N, T), B)); not MikkTSpace-averaged";
        Json material_view_record = nullptr;
        Json notices = Json::array();
        for (const auto& n : materials.notices)
            notices.push_back({{"kind", n.kind}, {"material", n.material ? Json(*n.material) : Json(nullptr)}, {"artifact", n.artifact}, {"detail", n.detail}});
        // What a material view assumes about colour, sampling, faces, alpha, UVs, lighting and output (UzEngine 0.7
        // sources named in each entry); a capture receipt carries this with the notices.
        const Json rendering_assumptions{
            {"colour_spaces", "base colour and emissive textures are uploaded as sRGB and decoded to linear when sampled; normal and ORM textures as linear data "
                              "(runtime 0.7 MaterialInterface::DefaultSlotIsSRGB by scene_sync.cpp slot); colour and emissive factors are linear multipliers"},
            {"channel_views", "a single-channel view uploads its image as the albedo, so it is sRGB-decoded, lit and post-processed: displayed levels are not the linear data values"},
            {"sampling", "every material texture is sampled with the runtime's static sampler s0 (16x anisotropic, repeat wrapping; dx12_pso_creation.cpp); glTF sampler filters and wrap modes are not applied"},
            {"faces", "opaque materials are drawn with back-face culling (pipeline_geometry.cpp); glTF doubleSided is not applied (scene_loader.cpp reads twoSided only from .uzmat graphs)"},
            {"alpha", "every material is drawn opaque; alphaMode MASK and BLEND and base colour alpha are not applied"},
            {"uv", "TEXCOORD_0 only; KHR_texture_transform and COLOR_0 vertex colours are not applied"},
            {"lighting", "one directional light written by the cook (intensity 3, Euler rotation -35, 45, 0 degrees); environment, exposure, tonemapping and other "
                         "post-processing are the runtime's defaults and are not set by the cook"},
            {"output", "a capture PNG holds the runtime's 8-bit post-processed swapchain image (display-referred), not linear texel values"}};
        if (material_view)
            material_view_record = {{"channel", options.channel}, {"materials", material_records}, {"source_note", materials.note.empty() ? Json(nullptr) : Json(materials.note)},
                                    {"notices", notices}, {"notices_omitted", materials.notices_omitted}, {"rendering_assumptions", rendering_assumptions},
                                    {"normals", normals_text}, {"tangents", tangents_text}, {"uv_tangent_fallbacks", uv_tangent_fallbacks},
                                    {"runtime_contract", "scene_loader.cpp material component, inline paths relative to the scene directory (albedo, normal, orm, emissive; "
                                                         "baseColorR/G/B, roughnessMultiplier, metallicMultiplier, normalIntensity, aoIntensity, emissiveColorR/G/B, "
                                                         "emissiveIntensity); scene_sync.cpp lazy-loads every map of a material whose albedo path is set"},
                                    {"rule", options.channel == "material"
                                         ? "the source glTF material: base colour texture times baseColorFactor; normal map with normalTexture.scale; metallic-roughness and occlusion packed into one ORM texture (R occlusion, G roughness, B metallic) with the factors baked in; emissive texture or white times emissiveFactor; a white albedo when only other maps exist"
                                         : "one channel as the albedo of a rough dielectric (roughness 1, metallic 0); occlusion, roughness and metallic as grey (texture channel times factor, or the factor alone); shaded and tonemapped by the runtime, not exact texel values"}};
        Json manifest{
            {"schema", "uzasset.preview-cook-manifest@1"},
            {"operation", "preview.cook@1"},
            {"capability", material_view ? "material_preview" : "diagnostic_geometry_preview"},
            {"source", {{"files", sources}, {"triangle_count", mesh.triangles.size()},
                        {"triangles_without_uv", without_uv}, {"material_domain_count", domains.size()},
                        {"importer_limitations", loaded.limitations}}},
            {"coordinate_basis", {
                {"source", "glTF 2.0: right-handed, +Y up, +Z front, metres; evaluated scene transforms applied by the importer"},
                {"target", "UzEngine runtime 0.7: +Z up, displayed left-handed (screen right = cross(up, forward) in right-handed arithmetic), metres"},
                {"position_mapping", "engine(x, y, z) = gltf(z, -x, y)"},
                {"rotation_matrix_rows", Json::array({vec3(0, 0, 1), vec3(-1, 0, 0), vec3(0, 1, 0)})},
                {"determinant", -1},
                {"scale", 1}, {"translation", vec3(0, 0, 0)},
                {"basis_evidence", "measured 2026-11-02 on both runtimes (ca6b965b..., 947562c3...): a glTF quad textured red/green/blue/white by quadrant reads unmirrored from the front camera with this det -1 mapping; the engine FBX importer's cyclic det +1 remap (fbx_importer.cpp MayaYupRH), used here before, displayed it mirrored; panel decision 2026-11-02 (unanimous)"},
                {"winding", "vertex and index buffers keep the source corner order: a glTF front face stays counter-clockwise on screen (frontCounterClockwise = true); flat normals are the negated cross product of the mapped edges; source tangent w is negated"},
                {"uv", "copied unchanged per corner; glTF and UZMS both use a top-left origin"}}},
            {"geometry", {
                {"normals", normals_text},
                {"tangents", tangents_text},
                {"vertices", "unshared triangle soup: three vertices per source triangle, no welding, remesh or simplification"},
                {"degenerate_rejection", "a triangle whose float32 area is not above 1e-14 m2 or not finite fails the cook"},
                {"missing_uv", "corners of triangles without TEXCOORD_0 are written as (0, 0) and counted"},
                {"material_domain", "source glTF material index; the source material count stands for primitives without material"},
                {"grouping", "one .uzmesh per material domain in ascending domain order, source triangle order kept inside each"},
                {"bounds_min", vec3(lo[0], lo[1], lo[2])}, {"bounds_max", vec3(hi[0], hi[1], hi[2])},
                {"bounds_center", vec3(center[0], center[1], center[2])}, {"bounds_radius_m", radius}}},
            {"uzmesh", {{"magic", "UZMS"}, {"version", kVersion}, {"flags", 0}, {"lod_count", 1}, {"submeshes_per_lod", 1},
                        {"vertex_stride", kVertexStride}, {"vertex_layout", "UzEngine Vertex: position float3 @0, normal float3 @12, uv float2 @24, tangent float4 @32"},
                        {"index_stride", kIndexStride}, {"data_alignment", kAlign}}},
            {"meshes", meshes},
            {"material_view", material_view_record},
            {"selection", selection_record},
            {"scene", {{"file", "scene.uzscene"}, {"camera", camera},
                       {"camera_rule", custom ? "custom: the explicit glTF-basis eye and look-at remapped to the engine basis"
                                              : "looks at the bounds centre from the preset direction (named by the camera's side of the model in "
                                                "glTF axes, as Blender names its views; three-quarter = glTF (3, 2, 3), engine (3, -3, 2)) turned by yaw about the up "
                                                "axis (front + 90 = right) and raised by pitch (elevation clamped to 89 degrees), at distance_factor "
                                                "times the distance that fits the bounding sphere in the vertical field of view"},
                       {"light", {{"type", "directional"}, {"rotation_euler_deg", light_rotation}, {"intensity", 3},
                                  {"rule", "scene_loader.cpp parses transform rotation as Euler degrees; light_renderer.cpp derives the direction from it; a light direction key is ignored"}}},
                       {"mesh_asset_paths", "relative to the scene directory, which the preview adapter sets as the content root"}}},
            {"outputs", outputs},
            {"limitations", material_view
                ? Json::array({
                    "Preview only, not an engine production export.",
                    "Only GLB-embedded PNG/JPEG images on TEXCOORD_0 are carried; texture transforms, samplers, alpha modes, double-sided faces, other texCoord sets, vertex colours and extensions are not, and each one the source uses is listed per artifact in material_view.notices.",
                    "Derived maps (ORM, single channels) need PNG sources; a JPEG metallic-roughness or occlusion texture falls back to the factors.",
                    "Tangents from UV gradients are per triangle, not MikkTSpace-averaged; a normal map baked against MikkTSpace tangents can show seams.",
                    "Mirrored node transforms are rejected, not cooked.",
                    "Sources are rehashed just before publication: observed consistency, not an OS-level lock.",
                    "At most 1024 material domains, 64 images, 256 materials and the importer's 2 million triangles.",
                    "manifest.json does not hash itself."})
                : Json::array({
                    "Diagnostic geometry preview only, not an engine production export.",
                    "Source normals, tangents, PBR materials, textures and material appearance are not preserved; no source material is assigned (only the selection entity carries an emissive highlight material).",
                    "Every corner gets the flat face normal, so shading is faceted.",
                    "Tangents are diagnostic (orthogonal to the flat normal, w = +1), not preserved or UV-derived.",
                    "Mirrored node transforms are rejected, not cooked.",
                    "Sources are rehashed just before publication: observed consistency, not an OS-level lock.",
                    "At most 1024 material domains and the importer's 2 million triangles.",
                    "manifest.json does not hash itself."})}};
        write_new(staging / "manifest.json", json_bytes(manifest));
        // Observed consistency only: no OS lock is held between this check and the rename.
        for (const auto& s : loaded.source_files) {
            const auto bytes = read_exact(fs::path(std::u8string(s.path.begin(), s.path.end())), s.bytes);
            if (sha256(bytes) != s.sha256) fail("Source changed during the cook: " + s.path);
        }
        if (!MoveFileExW(staging.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH))
            fail("Cannot publish output directory (it may have been created meanwhile): " + utf8(target));
        return manifest;
    } catch (...) {
        std::error_code cleanup;
        fs::remove_all(staging, cleanup);
        throw;
    }
}

} // namespace uzasset
