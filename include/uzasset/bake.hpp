#pragma once
// High-to-low bake contract and CPU kernel: tangent-space normal and ambient occlusion over UDIM tiles.
//
// Conventions (fixed, not options):
// - Units: both meshes in metres (IndexedMesh contract). Distances below are metres.
// - UV: V up (Blender/UDIM convention, as uv.cpp and uv_view.cpp); tile = 1001 + floor(u) + 10 * floor(v).
//   Image row 0 is the top of the tile (v = tile_v + 1); texel centres sit at (i + 0.5) / resolution.
// - Low shading normals: per welded position, the corner-angle-weighted average of the adjacent unit face normals
//   (bake_vertex_normals), the smooth normals Blender computes and exports to FBX/glTF, which Painter and the engines
//   then use. The same averaged normal extrudes the cage ("averaged-normal cage"). Area weighting differed from the
//   exported normals by p50 8.5 / p95 31 degrees on the Undead Horse low (parity record bake-horse-2026-10-20.md).
// - Tangent basis: MikkTSpace on the low (default 180 degree threshold), bitangent = sign * cross(N, T); the
//   sampler is the exact inverse documented in mikktspace.h. OpenGL convention: green = +V (Y+).
// - Projection ray: from P + N * cage_extrusion along -N, up to cage_extrusion + ray_distance; nearest
//   front-facing hit on the high (back faces ignored). No hit inside that range is a miss: flat normal
//   (0.5, 0.5, 1) and AO 1, counted, never hidden.
// - Explicit cage (optional `cage` argument of bake_normal_ao): a mesh with the low's topology whose positions may
//   differ. Per texel the cage point C is interpolated with the low's barycentrics on the same triangle; the ray
//   leaves C toward the low surface point P (direction (P - C) / |P - C|) up to |P - C| + ray_distance, nearest
//   front-facing hit as above; cage_extrusion_m is unused. Topology check (std::invalid_argument "cage topology
//   mismatch"): the same triangle count, and every cage position index used by a corner maps to one low position
//   index over all corners, and every low position index to cage positions at exactly the same coordinates (the cage
//   may split welded low vertices only without moving the copies apart, never merge distinct ones; a corner rotation
//   breaks one of the two maps on any triangle with a neighbour or a split corner). A texel whose C does not lie strictly outside the low along
//   its interpolated normal (dot(C - P, N) <= 0: the cage inside or on the low, a reversed ray) is a miss, counted
//   in cage_reversed and flagged in the Miss map; no ray is cast for it.
// - AO: cosine-weighted hemisphere at the hit point around the high's shading normal, any-hit against the high
//   (both faces) within ao_distance; AO = unoccluded / samples. Seeded per texel: identical output for any
//   thread count.
// - Colour space: every map is non-colour (linear) data, written as 16-bit PNG without sRGB/gAMA chunks; the
//   miss map is 8-bit.
//
// Optional maps (BakeSettings::maps; the default is normal + AO, so existing callers are unchanged). Every map is
// produced by the same projection ray: one hit point h on the high per texel, with its shading normal ns (face or
// averaged, as for the tangent normal) and geometric normal ng.
// - WorldNormal: ns in the meshes' own coordinate axes (no axis swap; low and high share one space), n * 0.5 + 0.5.
// - Position: h normalised per axis to the low's bounding box (BakeReport::low_min/low_max): (h - min) / (max - min),
//   clamped to 0..1; an axis of zero extent (a flat low) reads 0.5.
// - Curvature: the mean normal curvature k of the high around h, sampled by 8 probe rays at the documented radius
//   r = curvature_radius_m: each probe starts at h + ns * 2r + d_k * r (d_k: 8 directions 45 degrees apart in the
//   tangent plane) and casts along -ns up to 4r against front faces; with s_k = dot(q_k - h, ns) the height of the
//   probe hit above the tangent plane, k = -2 * mean(s_k) / r^2 (1/m, the sagitta relation; on a sphere of radius
//   R it reads (2 / r^2) * (R - sqrt(R^2 - r^2)), 1/R as r -> 0). Encoded 0.5 + 0.5 * clamp(k * r, -1, 1):
//   0.5 = flat, above 0.5 convex, below concave; a radius of curvature equal to r saturates. Probes without a hit
//   are left out; no probe hit reads 0.5.
// - Thickness: thickness_samples rays from h (offset 1 um inward along -ng) into the high, uniform over a cone of
//   half-angle thickness_cone_deg around -ns, nearest hit on either face up to thickness_max_m. Value = mean of
//   min(distance, max) / max; a ray without a hit counts as max. Seeded per texel (stream independent of AO).
// - ID: the hit high triangle's material_domain through material_id_color(), an exact 8-bit palette stored as
//   16-bit (value * 257).
// - Miss: 8-bit, 255 on missed texels, 0 everywhere else (hits, padding and texels outside the UVs).
// - Noise: a seeded 3D mask at a physical scale, a pure function of the hit point h in metres, so it is continuous
//   across UV seams and UDIM borders and identical for any UV layout. Value noise on the integer lattice of
//   h / noise_scale_m: each lattice point holds splitmix64(seed, octave, cell) mapped to [0, 1), blended by quintic
//   fades (6t^5 - 15t^4 + 10t^3) over the 8 surrounding points; noise_octaves octaves, each at twice the frequency and
//   half the amplitude of the one before, summed and divided by the summed amplitudes, so the value stays in 0..1
//   (mean 0.5). Scaling the meshes and noise_scale_m together by a power of two leaves the bytes unchanged.
// Values on missed texels are fixed and flagged, never estimated: WorldNormal = the low's interpolated normal,
// Position = the low's surface point, Curvature 0.5, Thickness 0, ID black (0, 0, 0; the palette never yields it),
// Noise = the noise at the low's surface point.
// Padding dilates every map like the normal: unit-vector average for WorldNormal, mean for Position, Curvature,
// Thickness and Noise, the most frequent neighbour colour for ID (ties: the lowest 0xRRGGBB), so padding adds no new IDs.
#include "uzasset/indexed_mesh.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <vector>

namespace uzasset {

// Version of the bake contract above (image layout, tangent basis, ray/cage rules, colour space, map encodings and
// seeded sampling). Any change that alters the bytes of a map for the same inputs and settings is a new version; the
// golden fixtures of bake_tests (test_golden_fixtures) pin the version-1 bytes and must change together with it.
inline constexpr const char* kBakeContract = "uzasset.bake/1";

// BakeSettings::maps bits. File names: <prefix>_<udim>_<Map>.png with Map = Normal, AO, WorldNormal, Position,
// Curvature, Thickness, ID, Miss, Noise.
inline constexpr std::uint32_t kBakeMapNormal = 1u << 0;       // tangent-space normal, RGB16
inline constexpr std::uint32_t kBakeMapAO = 1u << 1;           // Gray16
inline constexpr std::uint32_t kBakeMapWorldNormal = 1u << 2;  // RGB16
inline constexpr std::uint32_t kBakeMapPosition = 1u << 3;     // RGB16
inline constexpr std::uint32_t kBakeMapCurvature = 1u << 4;    // Gray16
inline constexpr std::uint32_t kBakeMapThickness = 1u << 5;    // Gray16
inline constexpr std::uint32_t kBakeMapId = 1u << 6;           // RGB16 (exact 8-bit palette)
inline constexpr std::uint32_t kBakeMapMiss = 1u << 7;         // Gray8
inline constexpr std::uint32_t kBakeMapNoise = 1u << 8;        // Gray16
inline constexpr std::uint32_t kBakeMapAll = (1u << 9) - 1;

enum class HighNormalSource : std::uint8_t {
    face,     // geometric normal of the hit high triangle
    averaged  // barycentric interpolation of corner-angle-weighted averaged normals per welded high position
};

// Smooth normal per welded position: sum over the adjacent triangles of the unit face normal times the triangle's
// corner angle at that position, normalised (zero where every adjacent corner is degenerate). Blender's smooth normals.
std::vector<Vec3> bake_vertex_normals(const IndexedMesh& mesh);

struct BakeSettings {
    std::uint32_t resolution{4096};        // per tile, square
    double cage_extrusion_m{0.006};        // project standard (tunic 18 / robe v7)
    double ray_distance_m{0.014};          // project standard (tunic 18 / robe v7)
    HighNormalSource high_normals{HighNormalSource::face};
    std::uint32_t ao_samples{64};
    double ao_distance_m{0.05};
    std::uint64_t seed{1};
    std::uint32_t padding_px{16};
    std::uint32_t threads{0};              // 0 = std::thread::hardware_concurrency()
    double min_coverage{0.995};            // per tile; below it the tile and the bake fail
    double min_scale_ratio{0.5};           // high/low bounding-box diagonal; outside = unit mismatch
    double max_scale_ratio{2.0};
    std::uint32_t maps{kBakeMapNormal | kBakeMapAO};  // kBakeMap* bits; nonzero, no unknown bits
    double curvature_radius_m{0.005};                // probe radius r of the curvature map
    std::uint32_t thickness_samples{16};
    double thickness_max_m{0.05};                    // thickness 1.0 = this distance or no wall within it
    double thickness_cone_deg{15.0};                 // 0..89; 0 = every ray straight along -ns (exact depth)
    double noise_scale_m{0.01};                      // Noise lattice cell of the first octave, in metres
    std::uint32_t noise_octaves{4};                  // 1..16
};

// Palette of the ID map: integer hue h = (domain * 947) mod 1530 at full saturation and value, six 255-step
// segments red -> yellow -> green -> cyan -> blue -> magenta (rising channel = h mod 255, falling = 255 - it).
// 947 and 1530 are coprime, so the first 1530 domains get distinct colours and consecutive domains sit about 0.62 of
// the hue circle apart. Domain 0 = (255, 0, 0), domain 1 = (0, 73, 255). Never black.
std::array<std::uint8_t, 3> material_id_color(std::uint32_t domain);

inline constexpr std::uint8_t kTexelOutside = 0;
inline constexpr std::uint8_t kTexelHit = 1;
inline constexpr std::uint8_t kTexelMiss = 2;
inline constexpr std::uint8_t kTexelPadding = 3;

struct TileBake {
    int udim{};
    std::uint32_t resolution{};
    std::vector<std::uint16_t> normal;  // RGB per texel when kBakeMapNormal, 0..65535 = 0..1 (n * 0.5 + 0.5), row 0 = top
    std::vector<std::uint16_t> ao;      // one value per texel when kBakeMapAO, 0..65535 encodes 0..1
    std::vector<std::uint16_t> world_normal;  // RGB per texel when kBakeMapWorldNormal, else empty
    std::vector<std::uint16_t> position;      // RGB per texel when kBakeMapPosition, else empty
    std::vector<std::uint16_t> curvature;     // one per texel when kBakeMapCurvature, else empty
    std::vector<std::uint16_t> thickness;     // one per texel when kBakeMapThickness, else empty
    std::vector<std::uint16_t> id;            // RGB per texel when kBakeMapId, else empty
    std::vector<std::uint8_t> miss;           // one per texel when kBakeMapMiss (255 = miss), else empty
    std::vector<std::uint16_t> noise;         // one per texel when kBakeMapNoise, else empty
    std::vector<std::uint8_t> state;  // kTexel* per texel
    std::uint64_t inside{};           // texel centres inside a low triangle's UVs
    std::uint64_t hits{};
    std::uint64_t misses{};
    std::uint64_t padded{};
    double coverage{};                // hits / inside (0 when inside == 0)
    double normal_deviation_mean_deg{};  // angle of the tangent-space normal from +Z over hit texels
    double normal_deviation_max_deg{};
    double ao_mean{};                 // over hit texels (when kBakeMapAO)
    std::uint64_t cage_reversed{};    // explicit cage only: texels whose cage point is not outside the low (misses)
    bool passed{};                    // inside > 0 and coverage >= min_coverage
};

struct BakeReport {
    BakeSettings settings;
    double scale_ratio{};             // high / low bounding-box diagonal
    double low_diagonal_m{}, high_diagonal_m{};
    Vec3 low_min{}, low_max{};        // the low's bounding box (Position map normalisation)
    std::vector<TileBake> tiles;      // ascending UDIM
    std::uint64_t inside{}, hits{}, misses{};
    std::uint64_t cage_reversed{};    // sum over tiles (explicit cage only)
    bool explicit_cage{};             // true when an explicit cage mesh drove the rays
    double coverage{};
    bool passed{};                    // every tile passed
    double seconds{};
};

// Throws std::invalid_argument for invalid settings, empty or nonfinite meshes, a low without UVs, low UVs
// outside UDIM tiles (u 0..10, v >= 0), a high/low diagonal ratio outside [min, max] ("unit mismatch") or, when the
// ID map is requested, a high whose material_domain does not have one entry per triangle; with a cage, also for a
// nonfinite or empty cage and a cage topology mismatch. cage == nullptr keeps the averaged-normal cage.
BakeReport bake_normal_ao(const IndexedMesh& low, const IndexedMesh& high, const BakeSettings& settings = {},
                          const IndexedMesh* cage = nullptr);

// Projection queries on the bake's own ray structure (the BVH every map uses), exposed for verification and
// diagnostics. Each ray returns the nearest triangle with t in [0, tmax] (watertight test of Woop, Benthin and
// Wald 2013, edges inclusive: a ray through a shared edge or vertex hits; equal distances resolve to the lowest
// triangle index); cull_back ignores triangles facing away from the ray, as the
// projection ray does. triangle == UINT32_MAX is a miss. Throws std::invalid_argument for an empty or nonfinite mesh.
struct BakeRay {
    Vec3 origin, direction;
    double tmax{};
};
struct BakeRayHit {
    std::uint32_t triangle{UINT32_MAX};
    double t{};
};
std::vector<BakeRayHit> bake_trace(const IndexedMesh& high, const std::vector<BakeRay>& rays, bool cull_back);

// Writes the selected maps per tile as <prefix>_<udim>_<Map>.png (order Normal, AO, WorldNormal, Position, Curvature,
// Thickness, ID, Miss, Noise) and returns the paths; with the default maps that is Normal (RGB16) and AO (Gray16).
// Throws std::runtime_error when the report failed (coverage under the floor) unless allow_failed is true, so a
// partial bake cannot leave as a finished map; I/O and encoder errors also throw std::runtime_error.
std::vector<std::filesystem::path> write_bake_png16(const BakeReport& report, const std::filesystem::path& prefix,
                                                    bool allow_failed = false);

} // namespace uzasset
