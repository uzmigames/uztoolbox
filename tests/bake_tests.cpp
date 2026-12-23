#include "uzasset/bake.hpp"

#include <spng.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <limits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <numbers>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

using namespace uzasset;

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::cerr << "FAIL: " << what << '\n';
    }
}

double unq(std::uint16_t v) { return v / 65535.0; }

// Appends an n x n grid over [x0,x1] x [y0,y1] with height z(x, y), counter-clockwise seen from +Z,
// UVs mapped linearly to [u0,u1] x [v0,v1].
template <class Height>
void add_grid(IndexedMesh& m, int n, double x0, double x1, double y0, double y1, Height z, double u0 = 0, double u1 = 1,
              double v0 = 0, double v1 = 1) {
    const auto base = static_cast<std::uint32_t>(m.positions.size());
    for (int j = 0; j <= n; ++j)
        for (int i = 0; i <= n; ++i) {
            const double x = x0 + (x1 - x0) * i / n, y = y0 + (y1 - y0) * j / n;
            m.positions.push_back({x, y, z(x, y)});
        }
    auto id = [&](int i, int j) { return base + static_cast<std::uint32_t>(j * (n + 1) + i); };
    auto uv = [&](int i, int j) { return Vec2{u0 + (u1 - u0) * i / n, v0 + (v1 - v0) * j / n}; };
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i) {
            m.triangles.push_back({id(i, j), id(i + 1, j), id(i + 1, j + 1)});
            m.triangles.push_back({id(i, j), id(i + 1, j + 1), id(i, j + 1)});
            if (!m.corner_uv) m.corner_uv.emplace();
            m.corner_uv->push_back({uv(i, j), uv(i + 1, j), uv(i + 1, j + 1)});
            m.corner_uv->push_back({uv(i, j), uv(i + 1, j + 1), uv(i, j + 1)});
            for (int k = 0; k < 2; ++k) {
                m.material_domain.push_back(0);
                m.source_triangle.push_back(static_cast<std::uint32_t>(m.source_triangle.size()));
            }
        }
}

// Adds a quad from four corners (a, b, c, d counter-clockwise seen from its front), without UVs.
void add_quad(IndexedMesh& m, Vec3 a, Vec3 b, Vec3 c, Vec3 d) {
    const auto base = static_cast<std::uint32_t>(m.positions.size());
    m.positions.insert(m.positions.end(), {a, b, c, d});
    m.triangles.push_back({base, base + 1, base + 2});
    m.triangles.push_back({base, base + 2, base + 3});
    for (int k = 0; k < 2; ++k) {
        m.material_domain.push_back(0);
        m.source_triangle.push_back(static_cast<std::uint32_t>(m.source_triangle.size()));
    }
}

IndexedMesh plane(double z, double x1 = 1.0, double u0 = 0, double u1 = 1, double v0 = 0, double v1 = 1) {
    IndexedMesh m;
    add_grid(m, 1, 0, x1, 0, 1, [z](double, double) { return z; }, u0, u1, v0, v1);
    return m;
}

IndexedMesh without_uv(IndexedMesh m) {
    m.corner_uv.reset();
    return m;
}

BakeSettings small(std::uint32_t res = 64) {
    BakeSettings s;
    s.resolution = res;
    s.ao_samples = 16;
    s.padding_px = 2;
    s.threads = 4;
    return s;
}

template <class F>
bool throws_with(F f, const std::string& needle) {
    try {
        f();
    } catch (const std::invalid_argument& e) {
        return std::string(e.what()).find(needle) != std::string::npos;
    }
    return false;
}

void test_flat_offset_and_padding() {
    const IndexedMesh low = plane(0.0, 1.0, 0.1, 0.9, 0.1, 0.9);
    const IndexedMesh high = plane(0.002);
    const BakeReport r = bake_normal_ao(low, high, small());
    check(r.tiles.size() == 1 && r.tiles[0].udim == 1001, "flat: one tile 1001");
    const TileBake& t = r.tiles[0];
    check(t.inside == 52 * 52, "flat: 52 x 52 texel centres inside UV [0.1, 0.9] at 64 px, got " + std::to_string(t.inside));
    check(t.hits == t.inside && t.misses == 0 && t.coverage == 1.0 && t.passed && r.passed, "flat: coverage 1.0");
    check(t.padded == 56 * 56 - 52 * 52, "flat: 2 px padding ring = 416 texels, got " + std::to_string(t.padded));
    double worst = 0.0;
    bool ao_one = true;
    for (std::size_t i = 0; i < t.state.size(); ++i) {
        if (t.state[i] == kTexelOutside) continue;
        worst = std::max({worst, std::abs(unq(t.normal[i * 3]) - 0.5), std::abs(unq(t.normal[i * 3 + 1]) - 0.5),
                          std::abs(unq(t.normal[i * 3 + 2]) - 1.0)});
        ao_one = ao_one && t.ao[i] == 65535;
    }
    check(worst <= 1.0 / 1024, "flat: normal (0.5, 0.5, 1) within 1/1024, worst " + std::to_string(worst));
    check(ao_one, "flat: AO of an open plane is exactly 1");
    check(t.normal_deviation_max_deg < 1e-6, "flat: zero normal deviation");
    std::cout << "flat: inside " << t.inside << " hits " << t.hits << " padded " << t.padded << " worst normal error " << worst
              << " time " << r.seconds << " s\n";
}

void test_tilted_plane() {
    // High plane z = -a (x - 0.5) - b (y - 0.5): normal (a, b, 1) / |.|. Low UV u = x, v = y (tangent +X, bitangent +Y).
    const double a = std::tan(20.0 * std::numbers::pi / 180.0), b = std::tan(-12.0 * std::numbers::pi / 180.0);
    IndexedMesh high;
    add_grid(high, 4, 0, 1, 0, 1, [&](double x, double y) { return -a * (x - 0.5) - b * (y - 0.5); });
    const double len = std::sqrt(a * a + b * b + 1.0);
    const double ex = a / len * 0.5 + 0.5, ey = b / len * 0.5 + 0.5, ez = 1.0 / len * 0.5 + 0.5;
    BakeSettings s = small();
    s.cage_extrusion_m = 0.3;  // the tilt spans +-0.29 m over the plane
    s.ray_distance_m = 0.6;
    const BakeReport r = bake_normal_ao(plane(0.0), high, s);
    const TileBake& t = r.tiles.at(0);
    check(t.coverage == 1.0 && t.inside == 64 * 64, "tilted: coverage 1.0 over the whole tile");
    double worst = 0.0;
    for (std::size_t i = 0; i < t.state.size(); ++i)
        if (t.state[i] == kTexelHit)
            worst = std::max({worst, std::abs(unq(t.normal[i * 3]) - ex), std::abs(unq(t.normal[i * 3 + 1]) - ey),
                              std::abs(unq(t.normal[i * 3 + 2]) - ez)});
    check(worst <= 1.0 / 1024, "tilted: tangent normal matches the analytic vector within 1/1024, worst " + std::to_string(worst));
    const double expected_dev = std::acos(1.0 / len) * 180.0 / std::numbers::pi;
    check(std::abs(t.normal_deviation_mean_deg - expected_dev) < 1e-6, "tilted: mean deviation equals the analytic tilt");
    // Averaged high normals on a planar high equal the face normal.
    s.high_normals = HighNormalSource::averaged;
    const BakeReport avg = bake_normal_ao(plane(0.0), high, s);
    check(avg.tiles.at(0).normal == t.normal, "tilted: averaged high normals equal face normals on a plane");
    // Mirrored island (u = 1 - x): MikkTSpace tangent -X with sign -1, so red flips and green (+V) stays.
    s.high_normals = HighNormalSource::face;
    const BakeReport mirrored = bake_normal_ao(plane(0.0, 1.0, 1.0, 0.0, 0.0, 1.0), high, s);
    const TileBake& m = mirrored.tiles.at(0);
    double worst_m = 0.0;
    for (std::size_t i = 0; i < m.state.size(); ++i)
        if (m.state[i] == kTexelHit)
            worst_m = std::max({worst_m, std::abs(unq(m.normal[i * 3]) - (1.0 - ex)), std::abs(unq(m.normal[i * 3 + 1]) - ey),
                                std::abs(unq(m.normal[i * 3 + 2]) - ez)});
    check(m.coverage == 1.0 && worst_m <= 1.0 / 1024, "mirrored: red flips, green stays, worst " + std::to_string(worst_m));
    std::cout << "tilted: expected (" << ex << ", " << ey << ", " << ez << ") worst error " << worst << ", mirrored worst "
              << worst_m << ", deviation " << t.normal_deviation_mean_deg << " deg\n";
}

void test_rejections() {
    const IndexedMesh low = plane(0.0);
    IndexedMesh high = plane(0.002);
    for (Vec3& p : high.positions) p = {p.x * 100, p.y * 100, p.z * 100};
    check(throws_with([&] { bake_normal_ao(low, high, small()); }, "unit mismatch"), "high in centimetres (x100) rejected as unit mismatch");
    check(throws_with([&] { bake_normal_ao(without_uv(low), plane(0.002), small()); }, "no UVs"), "low without UVs rejected");
    IndexedMesh bad = plane(0.002);
    bad.positions[0].z = std::numeric_limits<double>::quiet_NaN();
    check(throws_with([&] { bake_normal_ao(low, bad, small()); }, "nonfinite"), "nonfinite high rejected");
    BakeSettings s = small();
    s.ray_distance_m = 0.0;
    check(throws_with([&] { bake_normal_ao(low, plane(0.002), s); }, "ray distance"), "zero ray distance rejected");
}

void test_misses() {
    // High covers only x in [0, 0.5]: the other half of the low's texels must be counted as misses.
    const BakeReport r = bake_normal_ao(plane(0.0), plane(0.002, 0.5), small());
    const TileBake& t = r.tiles.at(0);
    check(t.hits + t.misses == t.inside, "miss: hits + misses = inside");
    check(t.misses == 32 * 64 && t.hits == 32 * 64, "miss: half the tile misses, got " + std::to_string(t.misses));
    check(!t.passed && !r.passed, "miss: coverage 0.5 fails the floor");
    bool flat = true;
    for (std::size_t i = 0; i < t.state.size(); ++i)
        if (t.state[i] == kTexelMiss)
            flat = flat && t.normal[i * 3] == 32768 && t.normal[i * 3 + 1] == 32768 && t.normal[i * 3 + 2] == 65535 && t.ao[i] == 65535;
    check(flat, "miss: missed texels hold flat normal and AO 1");
    bool refused = false;
    try {
        write_bake_png16(r, std::filesystem::temp_directory_path() / "uzasset_bake_never_written");
    } catch (const std::runtime_error&) {
        refused = true;
    }
    check(refused, "miss: a failed bake is not written as finished maps");
    // A high 30 mm below is beyond cage 6 mm + ray 14 mm: everything misses.
    const BakeReport far = bake_normal_ao(plane(0.0), plane(-0.030), small());
    check(far.tiles.at(0).hits == 0 && far.coverage == 0.0 && !far.passed, "miss: high beyond the ray range is all misses");
    // A high whose faces point away from the cage (reversed winding) is ignored: back faces never count as hits.
    IndexedMesh reversed = plane(0.002);
    for (auto& tri : reversed.triangles) std::swap(tri[1], tri[2]);
    check(bake_normal_ao(plane(0.0), reversed, small()).hits == 0, "miss: back faces of the high are ignored");
    std::cout << "miss: half-covered coverage " << t.coverage << ", out-of-range coverage " << far.coverage << '\n';
}

std::vector<std::uint16_t> decode(const std::filesystem::path& path, int fmt, std::vector<unsigned char>* raw_bytes, spng_ihdr& ihdr) {
    std::ifstream in(path, std::ios::binary);
    std::vector<unsigned char> file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    spng_ctx* ctx = spng_ctx_new(0);
    spng_set_png_buffer(ctx, file.data(), file.size());
    spng_get_ihdr(ctx, &ihdr);
    std::size_t size = 0;
    spng_decoded_image_size(ctx, fmt, &size);
    std::vector<unsigned char> bytes(size);
    const int err = spng_decode_image(ctx, bytes.data(), size, fmt, 0);
    spng_ctx_free(ctx);
    if (err) throw std::runtime_error(std::string("decode ") + spng_strerror(err));
    if (raw_bytes) *raw_bytes = bytes;
    std::vector<std::uint16_t> out(size / 2);
    std::memcpy(out.data(), bytes.data(), size);
    return out;
}

void test_two_tiles_and_png() {
    IndexedMesh low;
    add_grid(low, 1, 0, 1, 0, 1, [](double, double) { return 0.0; }, 0, 1, 0, 1);
    add_grid(low, 1, 1, 2, 0, 1, [](double, double) { return 0.0; }, 1, 2, 0, 1);
    IndexedMesh high;
    add_grid(high, 2, 0, 2, 0, 1, [](double x, double) { return 0.002 + 0.001 * x; });
    const BakeReport r = bake_normal_ao(low, high, small(32));
    check(r.tiles.size() == 2 && r.tiles[0].udim == 1001 && r.tiles[1].udim == 1002, "udim: tiles 1001 and 1002");
    check(r.passed && r.coverage == 1.0, "udim: both tiles fully covered");
    const auto dir = std::filesystem::temp_directory_path() / ("uzasset_bake_tests_" + std::to_string(std::random_device{}()));
    std::filesystem::create_directories(dir);
    const auto files = write_bake_png16(r, dir / "Robe");
    check(files.size() == 4, "udim: four files written");
    for (const char* name : {"Robe_1001_Normal.png", "Robe_1001_AO.png", "Robe_1002_Normal.png", "Robe_1002_AO.png"})
        check(std::filesystem::exists(dir / name), std::string("udim: wrote ") + name);
    for (const TileBake& t : r.tiles) {
        spng_ihdr ihdr{};
        const auto n = decode(dir / ("Robe_" + std::to_string(t.udim) + "_Normal.png"), SPNG_FMT_PNG, nullptr, ihdr);
        check(ihdr.bit_depth == 16 && ihdr.color_type == SPNG_COLOR_TYPE_TRUECOLOR && ihdr.width == 32, "png: RGB 16-bit header");
        check(n == t.normal, "png: normal round trip is exact");
        std::vector<unsigned char> raw;
        const auto a = decode(dir / ("Robe_" + std::to_string(t.udim) + "_AO.png"), SPNG_FMT_RAW, &raw, ihdr);
        check(ihdr.bit_depth == 16 && ihdr.color_type == SPNG_COLOR_TYPE_GRAYSCALE, "png: Gray 16-bit header");
        bool big_endian = raw.size() == t.ao.size() * 2;
        for (std::size_t i = 0; big_endian && i < t.ao.size(); ++i)
            big_endian = raw[i * 2] == (t.ao[i] >> 8) && raw[i * 2 + 1] == (t.ao[i] & 0xFF);
        check(big_endian, "png: AO stored big-endian, exact");
    }
    std::filesystem::remove_all(dir);
    check(!std::filesystem::exists(dir), "udim: temp directory removed");
}

IndexedMesh box_corner() {
    IndexedMesh high = plane(0.002);
    high.corner_uv.reset();
    add_quad(high, {0, 0, 0}, {0, 1, 0}, {0, 1, 1}, {0, 0, 1}); // wall x = 0, facing +X
    add_quad(high, {0, 0, 0}, {0, 0, 1}, {1, 0, 1}, {1, 0, 0}); // wall y = 0, facing +Y
    return high;
}

void test_ao_corner_and_determinism() {
    BakeSettings s = small(32);
    s.ao_samples = 64;
    s.ao_distance_m = 0.2;
    const IndexedMesh low = plane(0.0), high = box_corner();
    const BakeReport r = bake_normal_ao(low, high, s);
    const TileBake& t = r.tiles.at(0);
    check(t.coverage == 1.0, "corner: coverage 1.0");
    const double corner = unq(t.ao[31 * 32 + 0]);  // bottom row = v near 0, left column = u near 0
    const double far = unq(t.ao[0 * 32 + 31]);     // top right = (0.98, 0.98), 0.98 m from both walls
    check(corner < 0.9, "corner: AO inside the box corner < 1, got " + std::to_string(corner));
    check(far == 1.0, "corner: AO far from the walls is 1, got " + std::to_string(far));
    s.threads = 4;
    const BakeReport again = bake_normal_ao(low, high, s);
    s.threads = 1;
    const BakeReport single = bake_normal_ao(low, high, s);
    check(again.tiles[0].ao == t.ao && again.tiles[0].normal == t.normal && again.tiles[0].state == t.state, "determinism: two runs identical");
    check(single.tiles[0].ao == t.ao && single.tiles[0].normal == t.normal, "determinism: 1 thread equals 4 threads");
    std::cout << "corner: AO at corner " << corner << ", far " << far << ", mean " << t.ao_mean << '\n';
}

void test_timing() {
    // 80,000-triangle bumpy high over a 1 m plane, 1024 px, 16 AO samples.
    IndexedMesh high;
    add_grid(high, 200, 0, 1, 0, 1, [](double x, double y) { return 0.002 + 0.003 * std::sin(40 * x) * std::cos(37 * y); });
    BakeSettings s = small(1024);
    s.threads = 0;
    const BakeReport r = bake_normal_ao(plane(0.0), high, s);
    check(r.passed && r.coverage == 1.0, "timing: bumpy high fully covered");
    std::cout << "timing: 80000 high tris, 1024^2 texels, 16 AO samples: " << r.seconds << " s, mean deviation "
              << r.tiles[0].normal_deviation_mean_deg << " deg, max " << r.tiles[0].normal_deviation_max_deg << " deg, AO mean "
              << r.tiles[0].ao_mean << '\n';
}

// ---- Optional mesh maps (phase22 1.3) ----------------------------------------------------------------------------

BakeSettings maps(std::uint32_t bits, std::uint32_t res = 64) {
    BakeSettings s = small(res);
    s.maps = bits;
    return s;
}

IndexedMesh rotated(IndexedMesh m) {
    // Cyclic axis permutation (x, y, z) -> (z, x, y): a proper rotation taking +Z to +X.
    for (Vec3& p : m.positions) p = {p.z, p.x, p.y};
    return m;
}

void test_world_normal() {
    const double a = std::tan(20.0 * std::numbers::pi / 180.0), b = std::tan(-12.0 * std::numbers::pi / 180.0);
    IndexedMesh high;
    add_grid(high, 4, 0, 1, 0, 1, [&](double x, double y) { return -a * (x - 0.5) - b * (y - 0.5); });
    const double len = std::sqrt(a * a + b * b + 1.0);
    const double ex = a / len * 0.5 + 0.5, ey = b / len * 0.5 + 0.5, ez = 1.0 / len * 0.5 + 0.5;
    BakeSettings s = maps(kBakeMapNormal | kBakeMapWorldNormal);
    s.cage_extrusion_m = 0.3, s.ray_distance_m = 0.6;
    const TileBake t = bake_normal_ao(plane(0.0), high, s).tiles.at(0);
    check(t.ao.empty() && t.position.empty() && t.miss.empty(), "world normal: unselected maps stay empty");
    double worst = 0.0;
    for (std::size_t i = 0; i < t.state.size(); ++i)
        if (t.state[i] == kTexelHit)
            worst = std::max({worst, std::abs(unq(t.world_normal[i * 3]) - ex), std::abs(unq(t.world_normal[i * 3 + 1]) - ey),
                              std::abs(unq(t.world_normal[i * 3 + 2]) - ez)});
    check(t.coverage == 1.0 && worst <= 1e-5, "world normal: tilted plane equals the analytic (a, b, 1) / |.|, worst " + std::to_string(worst));
    // The same flat pair rotated to face +X: the tangent normal stays (0.5, 0.5, 1), the world normal reads +X.
    const TileBake r = bake_normal_ao(rotated(plane(0.0)), rotated(plane(0.002)), maps(kBakeMapNormal | kBakeMapWorldNormal)).tiles.at(0);
    double worst_world = 0.0, worst_tangent = 0.0;
    for (std::size_t i = 0; i < r.state.size(); ++i)
        if (r.state[i] == kTexelHit) {
            worst_world = std::max({worst_world, std::abs(unq(r.world_normal[i * 3]) - 1.0), std::abs(unq(r.world_normal[i * 3 + 1]) - 0.5),
                                    std::abs(unq(r.world_normal[i * 3 + 2]) - 0.5)});
            worst_tangent = std::max({worst_tangent, std::abs(unq(r.normal[i * 3]) - 0.5), std::abs(unq(r.normal[i * 3 + 1]) - 0.5),
                                      std::abs(unq(r.normal[i * 3 + 2]) - 1.0)});
        }
    check(r.coverage == 1.0 && worst_world <= 1e-5 && worst_tangent <= 1e-5,
          "world normal: plane facing +X reads world (1, 0.5, 0.5) and tangent (0.5, 0.5, 1)");
    std::cout << "world normal: tilted worst " << worst << ", rotated worst world " << worst_world << " tangent " << worst_tangent << '\n';
}

void test_position() {
    const BakeReport rep = bake_normal_ao(plane(0.0), plane(0.002), maps(kBakeMapPosition));
    const TileBake& t = rep.tiles.at(0);
    check(t.normal.empty() && t.ao.empty(), "position: normal and AO not baked when unselected");
    check(rep.low_min.x == 0 && rep.low_min.y == 0 && rep.low_min.z == 0 && rep.low_max.x == 1 && rep.low_max.y == 1 && rep.low_max.z == 0,
          "position: low bounding box (0,0,0)-(1,1,0)");
    const std::uint32_t res = t.resolution;
    double worst = 0.0;
    for (std::uint32_t y = 0; y < res; ++y)
        for (std::uint32_t x = 0; x < res; ++x) {
            const std::size_t i = static_cast<std::size_t>(y) * res + x;
            const double ex = (x + 0.5) / res, ey = 1.0 - (y + 0.5) / res;  // flat low: z axis of zero extent reads 0.5
            worst = std::max({worst, std::abs(unq(t.position[i * 3]) - ex), std::abs(unq(t.position[i * 3 + 1]) - ey),
                              std::abs(unq(t.position[i * 3 + 2]) - 0.5)});
        }
    check(t.coverage == 1.0 && worst <= 1.0 / 65535, "position: every texel equals its analytic box coordinate, worst " + std::to_string(worst));
    // Corner texels sit half a texel inside the box extremes.
    const double half = 0.5 / res + 1.0 / 65535;
    auto at = [&](std::uint32_t x, std::uint32_t y, int c) { return unq(t.position[(static_cast<std::size_t>(y) * res + x) * 3 + c]); };
    check(at(0, res - 1, 0) <= half && at(0, res - 1, 1) <= half, "position: corner (u0, v0) at the box minimum");
    check(at(res - 1, 0, 0) >= 1 - half && at(res - 1, 0, 1) >= 1 - half, "position: corner (u1, v1) at the box maximum");
    check(at(res - 1, res - 1, 0) >= 1 - half && at(res - 1, res - 1, 1) <= half, "position: corner (u1, v0) at (max x, min y)");
    check(at(0, 0, 0) <= half && at(0, 0, 1) >= 1 - half, "position: corner (u0, v1) at (min x, max y)");
    std::cout << "position: worst " << worst << ", corner min " << at(0, res - 1, 0) << ", corner max " << at(res - 1, 0, 0) << '\n';
}

void test_curvature() {
    const double R = 0.15, r = 0.02;
    IndexedMesh low;
    add_grid(low, 1, -0.05, 0.05, -0.05, 0.05, [](double, double) { return 0.0; });
    // Sphere of radius R: convex cap and concave bowl, 2 mm above the low at the centre.
    auto cap = [&](double x, double y) { return 0.002 + std::sqrt(R * R - x * x - y * y) - R; };
    auto bowl = [&](double x, double y) { return 0.002 - (std::sqrt(R * R - x * x - y * y) - R); };
    IndexedMesh convex, concave;
    add_grid(convex, 64, -0.08, 0.08, -0.08, 0.08, cap);
    add_grid(concave, 64, -0.08, 0.08, -0.08, 0.08, bowl);
    BakeSettings s = maps(kBakeMapCurvature, 32);
    s.cage_extrusion_m = 0.03, s.ray_distance_m = 0.08, s.curvature_radius_m = r;
    const double k = 2.0 * (R - std::sqrt(R * R - r * r)) / (r * r);  // sagitta estimate on a sphere, ~1/R
    const double expected_convex = 0.5 + 0.5 * k * r, expected_concave = 0.5 - 0.5 * k * r;
    auto stats = [&](const IndexedMesh& high, double expected, double& lo, double& hi, double& worst) {
        const TileBake t = bake_normal_ao(low, high, s).tiles.at(0);
        lo = 1.0, hi = 0.0, worst = 0.0;
        for (std::size_t i = 0; i < t.state.size(); ++i)
            if (t.state[i] == kTexelHit) {
                const double c = unq(t.curvature[i]);
                lo = std::min(lo, c), hi = std::max(hi, c), worst = std::max(worst, std::abs(c - expected));
            }
        return t.coverage;
    };
    double clo, chi, cworst, vlo, vhi, vworst;
    const double ccov = stats(convex, expected_convex, clo, chi, cworst);
    const double vcov = stats(concave, expected_concave, vlo, vhi, vworst);
    check(ccov == 1.0 && clo > 0.5, "curvature: convex cap above 0.5 everywhere, min " + std::to_string(clo));
    check(vcov == 1.0 && vhi < 0.5, "curvature: concave bowl below 0.5 everywhere, max " + std::to_string(vhi));
    check(cworst <= 0.003 && vworst <= 0.003, "curvature: sphere reads 0.5 +- 0.5 k r within 0.003, worst convex " +
                                                  std::to_string(cworst) + " concave " + std::to_string(vworst));
    // A plane reads flat.
    const TileBake flat = bake_normal_ao(plane(0.0), plane(0.002), s).tiles.at(0);
    double flat_worst = 0.0;
    for (std::size_t i = 0; i < flat.state.size(); ++i)
        if (flat.state[i] == kTexelHit) flat_worst = std::max(flat_worst, std::abs(unq(flat.curvature[i]) - 0.5));
    check(flat_worst <= 1.0 / 65535, "curvature: plane reads 0.5");
    std::cout << "curvature: expected convex " << expected_convex << " got [" << clo << ", " << chi << "], concave " << expected_concave
              << " got [" << vlo << ", " << vhi << "], flat worst " << flat_worst << '\n';
}

IndexedMesh slab(double top, double bottom) {
    IndexedMesh m;
    add_grid(m, 1, -0.2, 1.2, -0.2, 1.2, [top](double, double) { return top; });
    const std::size_t first = m.triangles.size();
    add_grid(m, 1, -0.2, 1.2, -0.2, 1.2, [bottom](double, double) { return bottom; });
    for (std::size_t t = first; t < m.triangles.size(); ++t) std::swap(m.triangles[t][1], m.triangles[t][2]); // faces -Z
    m.corner_uv.reset();
    return m;
}

void test_thickness() {
    // 1 cm slab (top z = 0.002 facing +Z, bottom z = -0.008 facing -Z), max distance 2 cm.
    BakeSettings s = maps(kBakeMapThickness);
    s.thickness_max_m = 0.02;
    s.thickness_cone_deg = 0.0;
    const TileBake straight = bake_normal_ao(plane(0.0), slab(0.002, -0.008), s).tiles.at(0);
    double worst = 0.0;
    for (std::size_t i = 0; i < straight.state.size(); ++i)
        if (straight.state[i] == kTexelHit) worst = std::max(worst, std::abs(unq(straight.thickness[i]) - 0.5));
    check(straight.coverage == 1.0 && worst <= 1e-4, "thickness: 1 cm slab, max 2 cm, straight rays read 0.5, worst " + std::to_string(worst));
    // 15 degree cone, uniform over solid angle: E[1 / cos] = ln(1 / cos a) / (1 - cos a).
    s.thickness_cone_deg = 15.0;
    s.thickness_samples = 64;
    const TileBake cone = bake_normal_ao(plane(0.0), slab(0.002, -0.008), s).tiles.at(0);
    const double ca = std::cos(15.0 * std::numbers::pi / 180.0);
    const double expected = 0.5 * std::log(1.0 / ca) / (1.0 - ca);
    double sum = 0.0, cone_worst = 0.0;
    for (std::size_t i = 0; i < cone.state.size(); ++i)
        if (cone.state[i] == kTexelHit) {
            sum += unq(cone.thickness[i]);
            cone_worst = std::max(cone_worst, std::abs(unq(cone.thickness[i]) - expected));
        }
    const double mean = sum / static_cast<double>(cone.hits);
    check(std::abs(mean - expected) <= 0.001 && cone_worst <= 0.01,
          "thickness: 15 degree cone mean " + std::to_string(mean) + " vs analytic " + std::to_string(expected));
    // No back wall within the max distance: thickness 1.
    bool open = true;
    const TileBake none = bake_normal_ao(plane(0.0), plane(0.002), s).tiles.at(0);
    for (std::size_t i = 0; i < none.state.size(); ++i)
        if (none.state[i] == kTexelHit) open = open && none.thickness[i] == 65535;
    check(open, "thickness: an open sheet reads 1");
    std::cout << "thickness: straight worst " << worst << ", cone mean " << mean << " (analytic " << expected << ", worst "
              << cone_worst << ")\n";
}

void test_material_id() {
    check(material_id_color(0) == std::array<std::uint8_t, 3>{255, 0, 0}, "id: palette domain 0 = (255, 0, 0)");
    check(material_id_color(1) == std::array<std::uint8_t, 3>{0, 73, 255}, "id: palette domain 1 = (0, 73, 255)");
    std::vector<std::uint32_t> packed;
    for (std::uint32_t d = 0; d < 1530; ++d) {
        const auto c = material_id_color(d);
        packed.push_back((static_cast<std::uint32_t>(c[0]) << 16) | (static_cast<std::uint32_t>(c[1]) << 8) | c[2]);
    }
    std::sort(packed.begin(), packed.end());
    check(std::adjacent_find(packed.begin(), packed.end()) == packed.end() && packed.front() != 0,
          "id: 1530 distinct palette colours, none black");

    IndexedMesh high;
    add_grid(high, 1, 0, 0.5, 0, 1, [](double, double) { return 0.002; });
    add_grid(high, 1, 0.5, 1, 0, 1, [](double, double) { return 0.002; });
    for (std::size_t t = 2; t < high.material_domain.size(); ++t) high.material_domain[t] = 1;
    high.corner_uv.reset();
    const TileBake t = bake_normal_ao(plane(0.0), high, maps(kBakeMapId)).tiles.at(0);
    const auto c0 = material_id_color(0), c1 = material_id_color(1);
    std::uint64_t n0 = 0, n1 = 0, wrong = 0, padding_foreign = 0;
    for (std::uint32_t y = 0; y < 64; ++y)
        for (std::uint32_t x = 0; x < 64; ++x) {
            const std::size_t i = static_cast<std::size_t>(y) * 64 + x;
            const auto& c = (x + 0.5) / 64 < 0.5 ? c0 : c1;
            const bool exact = t.id[i * 3] == c[0] * 257 && t.id[i * 3 + 1] == c[1] * 257 && t.id[i * 3 + 2] == c[2] * 257;
            if (t.state[i] != kTexelHit) continue;
            if (!exact) ++wrong;
            (&c == &c0 ? n0 : n1) += exact;
        }
    for (std::size_t i = 0; i < t.state.size(); ++i)
        if (t.state[i] == kTexelPadding) {
            const bool is0 = t.id[i * 3] == c0[0] * 257 && t.id[i * 3 + 1] == c0[1] * 257 && t.id[i * 3 + 2] == c0[2] * 257;
            const bool is1 = t.id[i * 3] == c1[0] * 257 && t.id[i * 3 + 1] == c1[1] * 257 && t.id[i * 3 + 2] == c1[2] * 257;
            if (!is0 && !is1) ++padding_foreign;
        }
    check(wrong == 0 && n0 == 32 * 64 && n1 == 32 * 64, "id: two domains give two exact colours, 2048 texels each, wrong " + std::to_string(wrong));
    IndexedMesh bad = high;
    bad.material_domain.pop_back();
    check(throws_with([&] { bake_normal_ao(plane(0.0), bad, maps(kBakeMapId)); }, "material_domain"), "id: missing material domains rejected");
    BakeSettings none = maps(0);
    check(throws_with([&] { bake_normal_ao(plane(0.0), high, none); }, "maps"), "maps: empty selection rejected");
    none.maps = 1u << 9;
    check(throws_with([&] { bake_normal_ao(plane(0.0), high, none); }, "maps"), "maps: unknown bit rejected");
    std::cout << "id: domain 0 texels " << n0 << ", domain 1 texels " << n1 << ", padding with foreign colours " << padding_foreign << '\n';
    check(padding_foreign == 0, "id: padding only repeats existing ID colours");
}

void test_miss_map_and_files() {
    // High covers only x in [0, 0.5]: half the texels miss.
    const BakeReport r = bake_normal_ao(plane(0.0), plane(0.002, 0.5), maps(kBakeMapAll));
    const TileBake& t = r.tiles.at(0);
    std::uint64_t marked = 0;
    bool exact = true, fixed = true;
    for (std::size_t i = 0; i < t.state.size(); ++i) {
        exact = exact && (t.miss[i] == 255) == (t.state[i] == kTexelMiss) && (t.miss[i] == 0 || t.miss[i] == 255);
        marked += t.miss[i] == 255;
        if (t.state[i] == kTexelMiss)
            fixed = fixed && t.world_normal[i * 3] == 32768 && t.world_normal[i * 3 + 1] == 32768 && t.world_normal[i * 3 + 2] == 65535 &&
                    t.curvature[i] == 32768 && t.thickness[i] == 0 && t.id[i * 3] == 0 && t.id[i * 3 + 1] == 0 && t.id[i * 3 + 2] == 0;
    }
    check(exact && marked == t.misses && marked == 32 * 64, "miss map: 255 exactly on the " + std::to_string(t.misses) + " missed texels");
    check(fixed, "miss map: missed texels hold the documented fixed values");
    const auto dir = std::filesystem::temp_directory_path() / ("uzasset_bake_maps_" + std::to_string(std::random_device{}()));
    std::filesystem::create_directories(dir);
    const auto files = write_bake_png16(r, dir / "Robe", true);
    const char* names[] = {"Normal", "AO", "WorldNormal", "Position", "Curvature", "Thickness", "ID", "Miss", "Noise"};
    check(files.size() == 9, "files: nine maps written for one tile");
    for (std::size_t k = 0; k < 9 && k < files.size(); ++k)
        check(files[k].filename() == "Robe_1001_" + std::string(names[k]) + ".png", "files: " + files[k].filename().string());
    spng_ihdr ihdr{};
    std::vector<unsigned char> raw;
    decode(dir / "Robe_1001_Miss.png", SPNG_FMT_RAW, &raw, ihdr);
    check(ihdr.bit_depth == 8 && ihdr.color_type == SPNG_COLOR_TYPE_GRAYSCALE && raw == t.miss, "files: miss map is Gray8 and exact");
    check(decode(dir / "Robe_1001_ID.png", SPNG_FMT_PNG, nullptr, ihdr) == t.id && ihdr.bit_depth == 16, "files: ID round trip exact");
    check(decode(dir / "Robe_1001_Position.png", SPNG_FMT_PNG, nullptr, ihdr) == t.position, "files: position round trip exact");
    check(decode(dir / "Robe_1001_Curvature.png", SPNG_FMT_PNG, nullptr, ihdr) == t.curvature, "files: curvature round trip exact");
    check(decode(dir / "Robe_1001_Thickness.png", SPNG_FMT_PNG, nullptr, ihdr) == t.thickness, "files: thickness round trip exact");
    check(decode(dir / "Robe_1001_WorldNormal.png", SPNG_FMT_PNG, nullptr, ihdr) == t.world_normal, "files: world normal round trip exact");
    check(decode(dir / "Robe_1001_Noise.png", SPNG_FMT_PNG, nullptr, ihdr) == t.noise && ihdr.bit_depth == 16 &&
              ihdr.color_type == SPNG_COLOR_TYPE_GRAYSCALE, "files: noise round trip exact, Gray16");
    std::filesystem::remove_all(dir);
    std::cout << "miss map: " << marked << " marked of " << t.inside << " inside\n";
}

void test_maps_determinism() {
    IndexedMesh high = box_corner();
    for (std::size_t t = 2; t < high.material_domain.size(); ++t) high.material_domain[t] = static_cast<std::uint32_t>(t);
    BakeSettings s = maps(kBakeMapAll, 32);
    s.ao_samples = 32, s.ao_distance_m = 0.2, s.thickness_max_m = 0.5, s.curvature_radius_m = 0.05;
    const TileBake a = bake_normal_ao(plane(0.0), high, s).tiles.at(0);
    s.threads = 1;
    const TileBake b = bake_normal_ao(plane(0.0), high, s).tiles.at(0);
    s.threads = 7;
    const TileBake c = bake_normal_ao(plane(0.0), high, s).tiles.at(0);
    auto same = [](const TileBake& x, const TileBake& y) {
        return x.normal == y.normal && x.ao == y.ao && x.world_normal == y.world_normal && x.position == y.position &&
               x.curvature == y.curvature && x.thickness == y.thickness && x.id == y.id && x.miss == y.miss && x.noise == y.noise &&
               x.state == y.state;
    };
    check(same(a, b) && same(a, c), "determinism: every map identical for 4, 1 and 7 threads");
    // AO does not depend on which other maps are baked.
    s.maps = kBakeMapNormal | kBakeMapAO;
    const TileBake d = bake_normal_ao(plane(0.0), high, s).tiles.at(0);
    check(d.ao == a.ao && d.normal == a.normal, "determinism: AO and normal unchanged by the optional maps");
}

void test_maps_timing() {
    IndexedMesh high;
    add_grid(high, 200, 0, 1, 0, 1, [](double x, double y) { return 0.002 + 0.003 * std::sin(40 * x) * std::cos(37 * y); });
    BakeSettings s = maps(kBakeMapAll, 1024);
    s.threads = 0;
    const BakeReport r = bake_normal_ao(plane(0.0), high, s);
    check(r.passed, "timing: all maps fully covered");
    double lo = 1.0, hi = 0.0;
    for (std::size_t i = 0; i < r.tiles[0].curvature.size(); ++i)
        if (r.tiles[0].state[i] == kTexelHit) lo = std::min(lo, unq(r.tiles[0].curvature[i])), hi = std::max(hi, unq(r.tiles[0].curvature[i]));
    check(lo < 0.5 && hi > 0.5, "timing: bumpy high has convex and concave curvature");
    std::cout << "timing: all 9 maps, 80000 high tris, 1024^2 texels, 16 AO + 16 thickness samples, 8 curvature probes: " << r.seconds
              << " s, curvature range [" << lo << ", " << hi << "]\n";
}

// Smooth normals are corner-angle weighted (Blender's, exported to FBX/glTF and used by Painter and the engines),
// not area weighted. A vertex shared by a large +Z triangle and a small +Y triangle, both with a 90 degree corner
// there: angle weighting gives (0, 1, 1)/sqrt(2); area weighting would lean almost fully to +Z (0, 0.5, 50).
void test_vertex_normals_corner_angle() {
    IndexedMesh m;
    m.positions = {{0, 0, 0}, {10, 0, 0}, {0, 10, 0}, {0, 0, 1}, {1, 0, 0}};
    m.triangles = {{0, 1, 2}, {0, 3, 4}};
    const std::vector<Vec3> n = bake_vertex_normals(m);
    const double h = std::sqrt(0.5);
    check(std::abs(n[0].x) < 1e-12 && std::abs(n[0].y - h) < 1e-12 && std::abs(n[0].z - h) < 1e-12,
          "shared vertex normal is the corner-angle-weighted (0, 0.707, 0.707)");
    check(std::abs(n[2].z - 1.0) < 1e-12 && std::abs(n[3].y - 1.0) < 1e-12, "single-triangle vertices keep their face normal");
}

// Explicit cage: the low's positions moved, topology unchanged.
IndexedMesh cage_of(const IndexedMesh& low, double dz) {
    IndexedMesh c = low;
    for (Vec3& p : c.positions) p.z += dz;
    return c;
}

bool ids_all(const TileBake& t, std::uint32_t domain) {
    const auto c = material_id_color(domain);
    bool ok = t.hits > 0;
    for (std::size_t i = 0; i < t.state.size(); ++i)
        if (t.state[i] == kTexelHit)
            for (int k = 0; k < 3; ++k) ok = ok && t.id[i * 3 + k] == c[k] * 257u;
    return ok;
}

// Two-layer thin sheet: the right layer at z = 1 mm (domain 0) under a second layer at z = 4 mm (domain 1). The
// averaged-normal cage (6 mm) starts above both and hits the outer layer; an explicit cage at 2 mm hits the right one.
IndexedMesh two_layer_high() {
    IndexedMesh high;
    add_grid(high, 2, 0, 1, 0, 1, [](double, double) { return 0.001; });
    const std::size_t inner = high.triangles.size();
    add_grid(high, 2, 0, 1, 0, 1, [](double, double) { return 0.004; });
    for (std::size_t t = inner; t < high.triangles.size(); ++t) high.material_domain[t] = 1;
    return high;
}

void test_explicit_cage_thin_layers() {
    const IndexedMesh low = plane(0.0), high = two_layer_high();
    BakeSettings s = small();
    s.maps = kBakeMapNormal | kBakeMapId | kBakeMapMiss;
    const BakeReport averaged = bake_normal_ao(low, high, s);
    const IndexedMesh cage = cage_of(low, 0.002);
    const BakeReport explicit_cage = bake_normal_ao(low, high, s, &cage);
    const TileBake& a = averaged.tiles.at(0);
    const TileBake& e = explicit_cage.tiles.at(0);
    check(!averaged.explicit_cage && explicit_cage.explicit_cage, "cage: report records the cage mode");
    check(a.coverage == 1.0 && e.coverage == 1.0 && e.inside == 64 * 64, "cage: both bakes fully covered");
    check(ids_all(a, 1), "cage: the averaged 6 mm cage hits the wrong (outer, domain 1) layer on every texel");
    check(ids_all(e, 0), "cage: the explicit 2 mm cage hits the right (inner, domain 0) layer on every texel");
    check(e.cage_reversed == 0 && explicit_cage.cage_reversed == 0, "cage: no reversed texel with the cage outside the low");
    std::cout << "cage thin layers: averaged hits domain 1 on " << a.hits << " texels, explicit hits domain 0 on " << e.hits << "\n";
}

void test_explicit_cage_reversed_and_topology() {
    const IndexedMesh low = plane(0.0), high = plane(0.002);
    BakeSettings s = small();
    s.maps = kBakeMapNormal | kBakeMapMiss;
    for (const double dz : {-0.002, 0.0}) {
        const IndexedMesh inside = cage_of(low, dz);
        const BakeReport r = bake_normal_ao(low, high, s, &inside);
        const TileBake& t = r.tiles.at(0);
        bool flagged = true;
        for (std::size_t i = 0; i < t.state.size(); ++i)
            if (t.state[i] == kTexelMiss) flagged = flagged && t.miss[i] == 255;
        check(t.hits == 0 && t.misses == t.inside && t.cage_reversed == t.inside && r.cage_reversed == r.inside && !r.passed && flagged,
              "cage: a cage at dz " + std::to_string(dz) + " (inside or on the low) reports every texel as a reversed miss");
    }
    // Partly reversed: the cage crosses the low along x (z = 0.01 * (x - 0.5)); the inside half is reversed, the rest hits.
    IndexedMesh crossing = low;
    for (Vec3& p : crossing.positions) p.z = 0.01 * (p.x - 0.5);
    const IndexedMesh below = plane(-0.001);  // reached through the low from every cage point above it
    const BakeReport mixed = bake_normal_ao(low, below, s, &crossing);
    const TileBake& m = mixed.tiles.at(0);
    check(m.cage_reversed == 32 * 64 && m.hits == 32 * 64 && m.misses == m.cage_reversed,
          "cage: a crossing cage reverses exactly the inside half, got " + std::to_string(m.cage_reversed));

    IndexedMesh fewer = low;
    fewer.triangles.pop_back();
    check(throws_with([&] { bake_normal_ao(low, high, s, &fewer); }, "cage topology mismatch"), "cage: fewer triangles refused");
    IndexedMesh rotated = cage_of(low, 0.006);
    const auto t0 = rotated.triangles[0];
    rotated.triangles[0] = {t0[1], t0[2], t0[0]};
    check(throws_with([&] { bake_normal_ao(low, high, s, &rotated); }, "cage topology mismatch"), "cage: rotated corner order refused");
    IndexedMesh merged = cage_of(low, 0.006);
    for (auto& tri : merged.triangles)
        for (auto& i : tri)
            if (i == 3) i = 0;  // two distinct low vertices welded into one cage vertex
    check(throws_with([&] { bake_normal_ao(low, high, s, &merged); }, "cage topology mismatch"), "cage: merged vertices refused");
    IndexedMesh bad = cage_of(low, 0.006);
    bad.positions[0].z = std::numeric_limits<double>::quiet_NaN();
    check(throws_with([&] { bake_normal_ao(low, high, s, &bad); }, "nonfinite"), "cage: nonfinite cage refused");
    IndexedMesh split = cage_of(low, 0.006);  // a split (unwelded) cage vertex is the same topology
    split.positions.push_back(split.positions[split.triangles[1][0]]);
    split.triangles[1][0] = static_cast<std::uint32_t>(split.positions.size() - 1);
    check(bake_normal_ao(low, high, s, &split).passed, "cage: a cage that splits a welded low vertex at the same position is accepted");
    IndexedMesh displaced = split;  // the same split with the duplicate moved: discontinuous rays across the shared edge
    displaced.positions.back().z += 0.001;
    check(throws_with([&] { bake_normal_ao(low, high, s, &displaced); }, "cage topology mismatch"),
          "cage: a split shared vertex displaced from its twin is refused");
    // Fully split cage (every corner its own vertex) with one triangle's corners scrambled: each cage index maps to one
    // low index, so only the reverse low -> cage position check refuses it.
    IndexedMesh scrambled = cage_of(low, 0.006);
    scrambled.positions.clear();
    for (std::size_t t = 0; t < low.triangles.size(); ++t)
        for (int k = 0; k < 3; ++k) {
            const int from = t == 0 ? (k + 1) % 3 : k;
            {
                Vec3 q = low.positions[low.triangles[t][from]];
                q.z += 0.006;
                scrambled.positions.push_back(q);
            }
            scrambled.triangles[t][k] = static_cast<std::uint32_t>(scrambled.positions.size() - 1);
        }
    check(throws_with([&] { bake_normal_ao(low, high, s, &scrambled); }, "cage topology mismatch"),
          "cage: a fully split cage with scrambled correspondence is refused");
    IndexedMesh fully_split = scrambled;  // the same fully split cage in the right correspondence is accepted
    fully_split.positions.clear();
    for (std::size_t t = 0; t < low.triangles.size(); ++t)
        for (int k = 0; k < 3; ++k) {
            Vec3 q = low.positions[low.triangles[t][k]];
            q.z += 0.006;
            fully_split.positions.push_back(q);
        }
    check(bake_normal_ao(low, high, s, &fully_split).passed, "cage: a fully split cage at matching positions is accepted");
}

void test_explicit_cage_tangent_split() {
    // Two islands across a UV seam at x = 0.5: left u = x, right mirrored (u = 1.5 - x). High: tilted plane with normal
    // (a, 0, 1) / |.|. An explicit cage at the averaged extrusion equals the averaged-cage bake on this plane.
    IndexedMesh low;
    add_grid(low, 4, 0, 0.5, 0, 1, [](double, double) { return 0.0; }, 0.0, 0.5, 0.0, 1.0);
    add_grid(low, 4, 0.5, 1, 0, 1, [](double, double) { return 0.0; }, 1.0, 0.5, 0.0, 1.0);
    const double a = std::tan(20.0 * std::numbers::pi / 180.0);
    IndexedMesh high;
    add_grid(high, 4, 0, 1, 0, 1, [&](double x, double) { return -a * (x - 0.5); });
    const double len = std::sqrt(a * a + 1.0), ex = a / len * 0.5 + 0.5, ez = 1.0 / len * 0.5 + 0.5;
    BakeSettings s = small();
    s.maps = kBakeMapNormal;
    s.cage_extrusion_m = 0.3;
    s.ray_distance_m = 0.6;
    const BakeReport averaged = bake_normal_ao(low, high, s);
    const IndexedMesh cage = cage_of(low, 0.3);
    const BakeReport explicit_cage = bake_normal_ao(low, high, s, &cage);
    const TileBake& av = averaged.tiles.at(0);
    const TileBake& t = explicit_cage.tiles.at(0);
    check(t.coverage == 1.0 && t.inside == 64 * 64 && t.state == av.state, "cage split: full coverage, same texel states");
    double worst = 0.0, worst_vs_avg = 0.0;
    for (std::size_t i = 0; i < t.state.size(); ++i) {
        if (t.state[i] != kTexelHit) continue;
        const bool left = (i % 64) < 32;  // u < 0.5: the unmirrored island
        worst = std::max({worst, std::abs(unq(t.normal[i * 3]) - (left ? ex : 1.0 - ex)), std::abs(unq(t.normal[i * 3 + 1]) - 0.5),
                          std::abs(unq(t.normal[i * 3 + 2]) - ez)});
        for (int k = 0; k < 3; ++k) worst_vs_avg = std::max(worst_vs_avg, std::abs(unq(t.normal[i * 3 + k]) - unq(av.normal[i * 3 + k])));
    }
    check(worst <= 1.0 / 1024, "cage split: red flips across the mirrored seam, green stays, worst " + std::to_string(worst));
    check(worst_vs_avg <= 2.0 / 65535, "cage split: explicit cage equals the averaged cage within 2/65535, worst " +
                                           std::to_string(worst_vs_avg * 65535) + " levels");
    std::cout << "cage tangent split: analytic worst " << worst << ", vs averaged cage " << worst_vs_avg * 65535 << " levels\n";
}

void test_explicit_cage_determinism() {
    const IndexedMesh low = plane(0.0), high = two_layer_high();
    const IndexedMesh cage = cage_of(low, 0.002);
    BakeSettings s = small();
    s.maps = kBakeMapAll;
    s.thickness_samples = 4;
    s.threads = 1;
    const BakeReport one = bake_normal_ao(low, high, s, &cage);
    s.threads = 7;
    const BakeReport seven = bake_normal_ao(low, high, s, &cage);
    const TileBake& x = one.tiles.at(0);
    const TileBake& y = seven.tiles.at(0);
    check(x.normal == y.normal && x.ao == y.ao && x.world_normal == y.world_normal && x.position == y.position &&
              x.curvature == y.curvature && x.thickness == y.thickness && x.id == y.id && x.miss == y.miss && x.state == y.state &&
              x.cage_reversed == y.cage_reversed,
          "cage determinism: 1 thread equals 7 threads on every map");
}

// ---- Projection structure, golden fixtures, seams, UDIM edges and precision (phase22 1.1, 1.2, 1.5) -----------------

std::uint64_t test_rng(std::uint64_t& s) {  // splitmix64: portable, unlike the <random> distributions
    std::uint64_t z = (s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
double test_uniform(std::uint64_t& s) { return static_cast<double>(test_rng(s) >> 11) * (1.0 / 9007199254740992.0); }

double dot3(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

// Brute force: every triangle traced alone (no traversal), nearest kept, equal distances to the lowest index.
std::vector<BakeRayHit> brute_trace(const IndexedMesh& m, const std::vector<BakeRay>& rays, bool cull_back) {
    std::vector<BakeRayHit> best(rays.size());
    for (std::uint32_t i = 0; i < m.triangles.size(); ++i) {
        IndexedMesh one;
        for (int k = 0; k < 3; ++k) one.positions.push_back(m.positions[m.triangles[i][k]]);
        one.triangles.push_back({0, 1, 2});
        const auto hits = bake_trace(one, rays, cull_back);
        for (std::size_t r = 0; r < rays.size(); ++r)
            if (hits[r].triangle != UINT32_MAX && (best[r].triangle == UINT32_MAX || hits[r].t < best[r].t)) best[r] = {i, hits[r].t};
    }
    return best;
}

IndexedMesh bumpy_high(int n, std::uint32_t domains) {
    IndexedMesh high;
    add_grid(high, n, 0, 1, 0, 1, [](double x, double y) { return 0.002 + 0.003 * std::sin(17 * x) * std::cos(13 * y); });
    for (std::size_t t = 0; t < high.triangles.size(); ++t) high.material_domain[t] = static_cast<std::uint32_t>(t % domains);
    return high;
}

void test_bvh_matches_brute_force() {
    // A bumpy surface plus a soup of random (crossing, coincident-edge-free) triangles; random rays of random length.
    IndexedMesh high = bumpy_high(30, 1);
    std::uint64_t seed = 0x5EEDull;
    for (int k = 0; k < 400; ++k) {
        const auto base = static_cast<std::uint32_t>(high.positions.size());
        const Vec3 c{test_uniform(seed), test_uniform(seed), test_uniform(seed) * 0.2 - 0.1};
        for (int j = 0; j < 3; ++j)
            high.positions.push_back({c.x + test_uniform(seed) * 0.2 - 0.1, c.y + test_uniform(seed) * 0.2 - 0.1,
                                      c.z + test_uniform(seed) * 0.2 - 0.1});
        high.triangles.push_back({base, base + 1, base + 2});
    }
    std::vector<BakeRay> rays;
    for (int k = 0; k < 20000; ++k) {
        const Vec3 o{test_uniform(seed) * 1.4 - 0.2, test_uniform(seed) * 1.4 - 0.2, test_uniform(seed) * 0.6 - 0.3};
        Vec3 d{test_uniform(seed) * 2 - 1, test_uniform(seed) * 2 - 1, test_uniform(seed) * 2 - 1};
        const double l = std::sqrt(dot3(d, d));
        d = {d.x / l, d.y / l, d.z / l};
        rays.push_back({o, d, test_uniform(seed) * 2.0});
    }
    for (const bool cull : {true, false}) {
        const auto t0 = std::chrono::steady_clock::now();
        const auto bvh = bake_trace(high, rays, cull);
        const double bvh_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        std::size_t mismatched = 0, hits = 0;
        const auto t1 = std::chrono::steady_clock::now();
        const auto brute = brute_trace(high, rays, cull);
        for (std::size_t i = 0; i < rays.size(); ++i) {
            const BakeRayHit& b = brute[i];
            hits += b.triangle != UINT32_MAX;
            if (b.triangle != bvh[i].triangle || b.t != bvh[i].t) ++mismatched;
        }
        const double brute_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t1).count();
        check(mismatched == 0 && hits > 2000, "bvh: nearest hit equals brute force on every ray (cull " + std::to_string(cull) +
                                                  "), mismatches " + std::to_string(mismatched) + ", hits " + std::to_string(hits));
        std::cout << "bvh: " << rays.size() << " rays on " << high.triangles.size() << " tris, cull " << cull << ": hits " << hits
                  << ", mismatches " << mismatched << ", bvh " << rays.size() / bvh_s << " rays/s single thread, brute "
                  << rays.size() / brute_s << " rays/s\n";
    }
    // Watertightness on shared edges and vertices: rays aimed exactly at every interior vertex and edge midpoint of a
    // welded bumpy grid, straight down and oblique, must hit (a leak would turn into a counted miss, never a hidden one).
    const IndexedMesh grid = bumpy_high(30, 1);
    std::vector<BakeRay> aimed;
    for (const auto& t : grid.triangles)
        for (int k = 0; k < 3; ++k) {
            const Vec3 a = grid.positions[t[k]], b = grid.positions[t[(k + 1) % 3]];
            for (const Vec3 target : {a, Vec3{(a.x + b.x) * 0.5, (a.y + b.y) * 0.5, (a.z + b.z) * 0.5}}) {
                if (target.x <= 0.0 || target.x >= 1.0 || target.y <= 0.0 || target.y >= 1.0) continue;
                for (const Vec3 d : {Vec3{0, 0, -1}, Vec3{0.3, -0.2, -0.932737905308882}}) {
                    const Vec3 o{target.x - d.x * 0.5, target.y - d.y * 0.5, target.z - d.z * 0.5};
                    aimed.push_back({o, d, 1.0});
                }
            }
        }
    const auto aimed_hits = bake_trace(grid, aimed, true);
    std::size_t leaks = 0;
    for (const BakeRayHit& h : aimed_hits) leaks += h.triangle == UINT32_MAX;
    check(leaks == 0, "bvh: no leak through shared edges or vertices, leaks " + std::to_string(leaks) + " of " +
                          std::to_string(aimed.size()));
    std::cout << "bvh: " << aimed.size() << " rays aimed at shared edges/vertices, leaks " << leaks << '\n';
}

// FNV-1a 64 over a map's samples (host byte order; the PNG writer stores them big-endian, tested separately).
template <class Sample>
std::uint64_t digest(const std::vector<Sample>& v) {
    std::uint64_t h = 0xcbf29ce484222325ull;
    const auto* p = reinterpret_cast<const unsigned char*>(v.data());
    for (std::size_t i = 0; i < v.size() * sizeof(Sample); ++i) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

void test_golden_fixtures() {
    // Golden 1 (analytic AO): a point on a floor under an infinite parallel plate at height h, AO distance D > h.
    // A cosine-weighted direction at polar angle theta reaches the plate within D when cos(theta) > h / D, which has
    // probability 1 - (h / D)^2, so AO = (h / D)^2. h = 0.02 m (less the 1 um origin offset), D = 0.04 m: 0.25.
    IndexedMesh high;
    add_grid(high, 2, -0.3, 1.3, -0.3, 1.3, [](double, double) { return 0.002; });
    const std::size_t plate = high.triangles.size();
    add_grid(high, 2, -0.3, 1.3, -0.3, 1.3, [](double, double) { return 0.022; });
    for (std::size_t t = plate; t < high.triangles.size(); ++t) std::swap(high.triangles[t][1], high.triangles[t][2]);  // faces down
    BakeSettings s = small(32);
    s.ao_samples = 64;
    s.ao_distance_m = 0.04;
    const BakeReport r = bake_normal_ao(plane(0.0), high, s);
    const TileBake& t = r.tiles.at(0);
    const double h = 0.02 - 1e-6, expected = (h / 0.04) * (h / 0.04);
    const double sigma = std::sqrt(expected * (1 - expected) / (64.0 * static_cast<double>(t.hits)));
    check(t.coverage == 1.0 && std::abs(t.ao_mean - expected) <= 4 * sigma,
          "golden AO plate: mean " + std::to_string(t.ao_mean) + " vs analytic " + std::to_string(expected) + " (4 sigma " +
              std::to_string(4 * sigma) + ")");
    // AO is k / samples quantised: every hit texel holds one of the samples + 1 exact levels.
    bool levels = true;
    for (std::size_t i = 0; i < t.state.size(); ++i) {
        if (t.state[i] != kTexelHit) continue;
        const double k = std::round(unq(t.ao[i]) * 64.0);
        levels = levels && t.ao[i] == static_cast<std::uint16_t>(std::lround(k / 64.0 * 65535.0));
    }
    check(levels, "golden AO plate: every AO texel is exactly lround(k / samples * 65535)");
    std::cout << "golden AO plate: mean " << t.ao_mean << ", analytic " << expected << ", 4 sigma " << 4 * sigma << '\n';

    // Golden 2 (contract bytes): every map of a fixed fixture at contract uzasset.bake/1. Pinned on MSVC x64 Release
    // (/fp:precise). A change of any digest is a contract change: bump kBakeContract and re-pin, never re-pin silently.
    BakeSettings g = small(32);
    g.maps = kBakeMapAll;
    g.thickness_samples = 4;
    g.threads = 3;
    g.seed = 7;
    const BakeReport gr = bake_normal_ao(plane(0.0), bumpy_high(12, 3), g);
    const TileBake& gt = gr.tiles.at(0);
    const std::uint64_t got[] = {digest(gt.normal), digest(gt.ao), digest(gt.world_normal), digest(gt.position), digest(gt.curvature),
                                 digest(gt.thickness), digest(gt.id), digest(gt.miss), digest(gt.state), digest(gt.noise)};
    const std::uint64_t pinned[] = {0x81add77585b20073ull, 0x72e4e47018618e65ull, 0x81add77585b20073ull,
                                    0xcada950a03774525ull, 0x04e80e5b95622099ull, 0xf024277fb3c50b25ull,
                                    0x0141fce5325bcfa5ull, 0x51d88627df287325ull, 0xf2929686b07ef725ull,
                                    0x018d62415ca7901eull};
    const char* names[] = {"Normal", "AO", "WorldNormal", "Position", "Curvature", "Thickness", "ID", "Miss", "state", "Noise"};
    check(std::string(kBakeContract) == "uzasset.bake/1", "golden: contract id uzasset.bake/1");
    for (int k = 0; k < 10; ++k) {
        check(got[k] == pinned[k], std::string("golden ") + names[k] + " digest 0x" + [&] {
            char b[17];
            std::snprintf(b, sizeof b, "%016llx", static_cast<unsigned long long>(got[k]));
            return std::string(b);
        }() + " equals the pinned contract-1 bytes");
    }
}

void test_seams_and_udim_edges() {
    // The same 3D surface and texel centres reached through different UV layouts must bake the same values: a UV seam
    // exactly on the UDIM border (welded vertices), the same seam with split vertices, and one triangle pair straddling
    // the border. Texel centres line up: reference column i <-> tile 1001 column i + 32 (i < 32), tile 1002 column i - 32.
    const IndexedMesh high = bumpy_high(40, 4);
    BakeSettings s = small(64);
    s.maps = kBakeMapNormal | kBakeMapWorldNormal | kBakeMapPosition | kBakeMapCurvature | kBakeMapId | kBakeMapMiss | kBakeMapNoise;
    s.noise_scale_m = 0.1;
    s.padding_px = 0;
    IndexedMesh ref_low;
    add_grid(ref_low, 2, 0, 1, 0, 1, [](double, double) { return 0.0; }, 0.0, 1.0, 0.0, 1.0);
    const BakeReport ref = bake_normal_ao(ref_low, high, s);
    const TileBake& rt = ref.tiles.at(0);

    IndexedMesh welded;
    add_grid(welded, 2, 0, 1, 0, 1, [](double, double) { return 0.0; }, 0.5, 1.5, 0.0, 1.0);  // seam at u = 1 exactly
    IndexedMesh split;
    add_grid(split, 1, 0, 0.5, 0, 1, [](double, double) { return 0.0; }, 0.5, 1.0, 0.0, 1.0);
    add_grid(split, 1, 0.5, 1, 0, 1, [](double, double) { return 0.0; }, 1.0, 1.5, 0.0, 1.0);
    IndexedMesh straddle;
    add_grid(straddle, 1, 0, 1, 0, 1, [](double, double) { return 0.0; }, 0.5, 1.5, 0.0, 1.0);  // each triangle on both tiles
    const char* names[] = {"welded seam on the border", "split-vertex seam", "triangles straddling the border"};
    const IndexedMesh* lows[] = {&welded, &split, &straddle};
    for (int c = 0; c < 3; ++c) {
        const BakeReport r = bake_normal_ao(*lows[c], high, s);
        const bool two = r.tiles.size() == 2 && r.tiles[0].udim == 1001 && r.tiles[1].udim == 1002;
        check(two, std::string("udim edge: ") + names[c] + " bakes tiles 1001 and 1002");
        if (!two) continue;
        check(r.inside == rt.inside && r.tiles[0].inside == 32 * 64 && r.tiles[1].inside == 32 * 64 && r.coverage == 1.0,
              std::string("udim edge: ") + names[c] + ": 2 x 2048 texels, no gap or double claim at the border, full coverage");
        int worst = 0;
        bool ids = true, states = true;
        for (std::uint32_t y = 0; y < 64; ++y)
            for (std::uint32_t i = 0; i < 64; ++i) {
                const TileBake& tt = r.tiles[i < 32 ? 0 : 1];
                const std::size_t a = static_cast<std::size_t>(y) * 64 + i, b = static_cast<std::size_t>(y) * 64 + (i < 32 ? i + 32 : i - 32);
                states = states && rt.state[a] == kTexelHit && tt.state[b] == kTexelHit;
                for (int k = 0; k < 3; ++k) {
                    worst = std::max({worst, std::abs(rt.normal[a * 3 + k] - tt.normal[b * 3 + k]),
                                      std::abs(rt.world_normal[a * 3 + k] - tt.world_normal[b * 3 + k]),
                                      std::abs(rt.position[a * 3 + k] - tt.position[b * 3 + k])});
                    ids = ids && rt.id[a * 3 + k] == tt.id[b * 3 + k];
                }
                worst = std::max({worst, std::abs(rt.curvature[a] - tt.curvature[b]), std::abs(rt.noise[a] - tt.noise[b])});
            }
        check(states && ids && worst <= 2, std::string("udim edge: ") + names[c] +
                                               ": same values as the single-tile layout (IDs exact, others within 2 levels), worst " +
                                               std::to_string(worst));
        std::cout << "udim edge: " << names[c] << ": worst " << worst << " levels\n";
    }
}

void test_noise_mask() {
    // Seeded 3D noise at a physical scale: deterministic for any thread count, changed by the seed, in 0..1 around 0.5,
    // coherent below its scale (neighbour texels 1.6 cm apart vary far less than texels 50 cm apart at a 25 cm cell),
    // and scale-invariant: meshes and noise_scale_m doubled together give the same bytes.
    const IndexedMesh high = bumpy_high(20, 1);
    BakeSettings s = maps(kBakeMapNoise | kBakeMapMiss, 64);
    s.noise_scale_m = 0.25;
    s.noise_octaves = 3;
    const TileBake a = bake_normal_ao(plane(0.0), high, s).tiles.at(0);
    s.threads = 1;
    const TileBake one = bake_normal_ao(plane(0.0), high, s).tiles.at(0);
    s.seed = 2;
    const TileBake other = bake_normal_ao(plane(0.0), high, s).tiles.at(0);
    s.seed = 1;
    check(a.noise == one.noise && a.noise != other.noise, "noise: thread-independent, changed by the seed");
    double sum = 0.0, lo = 1.0, hi = 0.0, near = 0.0, far = 0.0;
    std::size_t n = 0;
    for (std::uint32_t y = 0; y < 64; ++y)
        for (std::uint32_t x = 0; x + 32 < 64; ++x) {
            const double v = unq(a.noise[y * 64 + x]);
            sum += v, lo = std::min(lo, v), hi = std::max(hi, v), ++n;
            near += std::abs(v - unq(a.noise[y * 64 + x + 1]));
            far += std::abs(v - unq(a.noise[y * 64 + x + 32]));
        }
    check(lo >= 0.0 && hi <= 1.0 && std::abs(sum / n - 0.5) < 0.1 && near * 4 < far,
          "noise: range [" + std::to_string(lo) + ", " + std::to_string(hi) + "], mean " + std::to_string(sum / n) +
              ", neighbour/far variation " + std::to_string(near / n) + " / " + std::to_string(far / n));
    auto doubled = [](IndexedMesh m) {
        for (Vec3& p : m.positions) p = {p.x * 2, p.y * 2, p.z * 2};
        return m;
    };
    BakeSettings big = s;
    big.noise_scale_m = 0.5;
    big.cage_extrusion_m *= 2, big.ray_distance_m *= 2;
    const TileBake b = bake_normal_ao(doubled(plane(0.0)), doubled(high), big).tiles.at(0);
    check(b.noise == one.noise && b.state == one.state, "noise: meshes and scale doubled together give the same bytes");
    BakeSettings bad = s;
    bad.noise_octaves = 0;
    check(throws_with([&] { bake_normal_ao(plane(0.0), high, bad); }, "noise octaves"), "noise: zero octaves refused");
    bad = s;
    bad.noise_scale_m = 0.0;
    check(throws_with([&] { bake_normal_ao(plane(0.0), high, bad); }, "noise scale"), "noise: zero scale refused");
    std::cout << "noise: range [" << lo << ", " << hi << "], mean " << sum / n << ", neighbour " << near / n << " far " << far / n << '\n';
}

void test_image_precision() {
    // 16-bit carries the precision: a position gradient at 1024 px holds 1024 distinct x levels (8-bit would hold 256),
    // each within half a level (plus 1e-9) of the analytic texel centre; the tilted normal sits within 0.55 level.
    BakeSettings s = maps(kBakeMapPosition | kBakeMapNormal, 1024);
    s.padding_px = 0;
    const BakeReport r = bake_normal_ao(plane(0.0), plane(0.002), s);
    const TileBake& t = r.tiles.at(0);
    std::vector<std::uint16_t> xs;
    double worst = 0.0;
    for (std::uint32_t i = 0; i < 1024; ++i) {
        const std::uint16_t v = t.position[(512ull * 1024 + i) * 3];
        xs.push_back(v);
        worst = std::max(worst, std::abs(v - (i + 0.5) / 1024.0 * 65535.0));
    }
    std::sort(xs.begin(), xs.end());
    const auto distinct = std::unique(xs.begin(), xs.end()) - xs.begin();
    check(distinct == 1024 && worst <= 0.5 + 1e-6, "precision: 1024 distinct position levels, worst " + std::to_string(worst) + " levels");
    const double a = std::tan(20.0 * std::numbers::pi / 180.0);
    IndexedMesh tilted;
    add_grid(tilted, 4, 0, 1, 0, 1, [&](double x, double) { return -a * (x - 0.5); });
    BakeSettings n = maps(kBakeMapNormal, 64);
    n.cage_extrusion_m = 0.3;
    n.ray_distance_m = 0.6;
    const TileBake& tn = bake_normal_ao(plane(0.0), tilted, n).tiles.at(0);
    const double len = std::sqrt(a * a + 1.0), ex = (a / len * 0.5 + 0.5) * 65535, ez = (1.0 / len * 0.5 + 0.5) * 65535;
    double worst_n = 0.0;
    for (std::size_t i = 0; i < tn.state.size(); ++i)
        if (tn.state[i] == kTexelHit)
            worst_n = std::max({worst_n, std::abs(tn.normal[i * 3] - ex), std::abs(tn.normal[i * 3 + 1] - 32767.5),
                                std::abs(tn.normal[i * 3 + 2] - ez)});
    check(worst_n <= 0.55, "precision: tilted normal within 0.55 level of the analytic value, worst " + std::to_string(worst_n));
    std::cout << "precision: position distinct " << distinct << " worst " << worst << " levels; normal worst " << worst_n << " levels\n";
}

} // namespace

int main() {
    try {
        test_vertex_normals_corner_angle();
        test_flat_offset_and_padding();
        test_tilted_plane();
        test_rejections();
        test_misses();
        test_two_tiles_and_png();
        test_ao_corner_and_determinism();
        test_timing();
        test_world_normal();
        test_position();
        test_curvature();
        test_thickness();
        test_material_id();
        test_miss_map_and_files();
        test_maps_determinism();
        test_maps_timing();
        test_explicit_cage_thin_layers();
        test_explicit_cage_reversed_and_topology();
        test_explicit_cage_tangent_split();
        test_explicit_cage_determinism();
        test_bvh_matches_brute_force();
        test_golden_fixtures();
        test_seams_and_udim_edges();
        test_noise_mask();
        test_image_precision();
    } catch (const std::exception& e) {
        std::cerr << "FAIL: unexpected exception: " << e.what() << '\n';
        ++failures;
    }
    if (failures) {
        std::cerr << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "bake_tests passed\n";
    return 0;
}
