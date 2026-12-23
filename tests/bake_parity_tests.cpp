// Parity check of the native bake against an approved reference bake on a real low/high pair (phase22 1.4), for every
// map the reference folder holds, plus a synthetic self-test of the comparison itself that runs in CTest.
//
// Real pair: runs only when UZ_BAKE_PARITY_LOW is set; otherwise the self-test runs and the program prints SKIP and
// exits 77 (CTest SKIP_RETURN_CODE), or exits 1 when the self-test fails.
//
// Environment (records: Toolbox/tests/parity/bake-tunic18-2026-10-21.md, bake-horse-2026-10-20.md):
//   UZ_BAKE_PARITY_LOW, UZ_BAKE_PARITY_HIGH  GLB files (the low's UVs read in the UDIM convention, v' = 1 - v)
//   UZ_BAKE_PARITY_PAINTER                   folder with the reference <prefix>_<udim>_Normal.png and, optionally,
//                                            _AO.png, _WorldNormal.png, _Position.png, _Curvature.png, _Thickness.png
//                                            and _ID.png (16-bit or 8-bit PNG; a map that is absent is not compared and
//                                            reported as such, never as a pass)
//   UZ_BAKE_PARITY_PREFIX                    reference file prefix (default UndeadHorse_Bone)
//   UZ_BAKE_PARITY_NATIVE                    optional: compare the PNGs of `UzAsset3D op bake.maps --padding 0 --miss`
//                                            in this folder (bake_<udim>_<Map>.png) instead of baking here
//   UZ_BAKE_PARITY_RES (256), _AO_SAMPLES (32), _CAGE (0.006), _RAY (0.014), _AO_DISTANCE (1.0: the Painter AO match),
//   _HIGH_NORMALS (averaged|face, default averaged), _TILES (comma list of UDIMs, default every reference tile),
//   _CURVATURE_RADIUS (0.005), _THICKNESS_MAX (0.05), _THICKNESS_SAMPLES (16), _THICKNESS_CONE (15)
//   UZ_BAKE_PARITY_TOL_P50 (1.5), _TOL_P95 (6.0) degrees, _TOL_AO (0.08), _TOL_COVERAGE (0.995): per-tile limits of the
//                                            normal and AO (enforced); _TOL_WORLD_P95 degrees, _TOL_POSITION (mean abs),
//                                            _TOL_CURVATURE_CORR, _TOL_THICKNESS_CORR (minimum correlation), _TOL_ID
//                                            (minimum exact fraction): enforced only when set, because no approved
//                                            reference of those maps exists yet (phase22 1.4)
//   UZ_BAKE_PARITY_OUT                       optional folder: per-tile heatmaps and parity.json
//   UZ_BAKE_PARITY_ENFORCE (1)               0 = measure and report only, never fail on the tolerances
//   UZ_BAKE_PARITY_SELFTEST (1)              0 = skip the synthetic self-test
//   UZ_BAKE_PARITY_TRACE (0)                 1 = print each comparison stage to stderr
//
// The approved tunic record (bake-tunic18-2026-10-21.md) is enforced only with its own command: UZ_BAKE_PARITY_RES=4096,
// UZ_BAKE_PARITY_TOL_P50=0.3 and UZ_BAKE_PARITY_TOL_P95=2.5; the defaults above are the horse record's 256 px limits.
//
// Compared texels: native hit texels whose 8 neighbours are also native hits (UV-border texels mix padding when a
// reference tile is box-filtered down). Painter exports with infinite padding, so its own misses are not observable
// in the tiles; native coverage is reported from the native state.
#include "uzasset/bake.hpp"
#include "uzasset/gltf_import.hpp"

#include <spng.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <numbers>
#include <optional>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace uzasset;
namespace fs = std::filesystem;

namespace {

std::string env(const char* name, const std::string& fallback = {}) {
    char* value = nullptr;
    std::size_t size = 0;
    if (_dupenv_s(&value, &size, name) || !value) return fallback;
    std::string out(value);
    std::free(value);
    return out.empty() ? fallback : out;
}
double env_number(const char* name, double fallback) {
    const std::string v = env(name);
    return v.empty() ? fallback : std::stod(v);
}
std::optional<double> env_optional(const char* name) {
    const std::string v = env(name);
    if (v.empty()) return std::nullopt;
    return std::stod(v);
}

struct Image {
    std::uint32_t width{}, height{};
    std::vector<std::uint16_t> rgba;  // RGBA16, host order
    bool empty() const { return rgba.empty(); }
};

Image read_png(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot read " + path.string());
    std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::unique_ptr<spng_ctx, decltype(&spng_ctx_free)> ctx(spng_ctx_new(0), spng_ctx_free);
    if (!ctx) throw std::runtime_error("spng: cannot create decoder");
    spng_ihdr ihdr{};
    std::size_t size = 0;
    int err = spng_set_png_buffer(ctx.get(), bytes.data(), bytes.size());
    if (!err) err = spng_get_ihdr(ctx.get(), &ihdr);
    if (!err) err = spng_decoded_image_size(ctx.get(), SPNG_FMT_RGBA16, &size);
    Image image;
    if (!err) {
        image.width = ihdr.width, image.height = ihdr.height;
        image.rgba.resize(size / sizeof(std::uint16_t));
        err = spng_decode_image(ctx.get(), image.rgba.data(), size, SPNG_FMT_RGBA16, 0);
    }
    if (err) throw std::runtime_error(std::string("spng: ") + spng_strerror(err) + " reading " + path.string());
    return image;
}

Image read_optional(const fs::path& path) { return fs::exists(path) ? read_png(path) : Image{}; }

void write_png8(const fs::path& path, const std::vector<std::uint8_t>& rgb, std::uint32_t w, std::uint32_t h) {
    std::unique_ptr<spng_ctx, decltype(&spng_ctx_free)> ctx(spng_ctx_new(SPNG_CTX_ENCODER), spng_ctx_free);
    spng_ihdr ihdr{};
    ihdr.width = w, ihdr.height = h, ihdr.bit_depth = 8, ihdr.color_type = SPNG_COLOR_TYPE_TRUECOLOR;
    int err = spng_set_option(ctx.get(), SPNG_ENCODE_TO_BUFFER, 1);
    if (!err) err = spng_set_ihdr(ctx.get(), &ihdr);
    if (!err) err = spng_encode_image(ctx.get(), rgb.data(), rgb.size(), SPNG_FMT_PNG, SPNG_ENCODE_FINALIZE);
    std::size_t size = 0;
    std::unique_ptr<void, decltype(&std::free)> buffer(err ? nullptr : spng_get_png_buffer(ctx.get(), &size, &err), std::free);
    if (!buffer || err) throw std::runtime_error("spng: cannot encode " + path.string());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(static_cast<const char*>(buffer.get()), static_cast<std::streamsize>(size));
    if (!out) throw std::runtime_error("cannot write " + path.string());
}

// Box filter of channel c of an RGBA16 image down to res x res (the source side must be a multiple of res).
std::vector<double> box(const Image& image, int c, std::uint32_t res) {
    if (image.width != image.height || image.width % res) throw std::runtime_error("reference tile size is not a multiple of the bake");
    const std::uint32_t f = image.width / res;
    std::vector<double> out(static_cast<std::size_t>(res) * res, 0.0);
    for (std::uint32_t y = 0; y < image.height; ++y)
        for (std::uint32_t x = 0; x < image.width; ++x)
            out[static_cast<std::size_t>(y / f) * res + x / f] += image.rgba[(static_cast<std::size_t>(y) * image.width + x) * 4 + c] / 65535.0;
    for (double& v : out) v /= static_cast<double>(f) * f;
    return out;
}

// The native maps of one tile, decoded to doubles: vectors in -1..1, scalars in 0..1, ID as 8-bit RGB.
struct NativeTile {
    std::uint32_t res{};
    std::vector<double> nx, ny, nz, ao;
    std::vector<double> wx, wy, wz;          // world normal
    std::vector<double> px, py, pz;          // position
    std::vector<double> curvature, thickness;
    std::vector<std::array<std::uint8_t, 3>> id;
    std::vector<std::uint8_t> state;         // kTexel*
    bool has_ao() const { return !ao.empty(); }
    bool has_world() const { return !wx.empty(); }
    bool has_position() const { return !px.empty(); }
    bool has_curvature() const { return !curvature.empty(); }
    bool has_thickness() const { return !thickness.empty(); }
    bool has_id() const { return !id.empty(); }
};

double signed_of(std::uint16_t v) { return v / 65535.0 * 2 - 1; }

NativeTile from_bake(const TileBake& t) {
    NativeTile n;
    n.res = t.resolution;
    const std::size_t texels = static_cast<std::size_t>(t.resolution) * t.resolution;
    n.nx.resize(texels), n.ny.resize(texels), n.nz.resize(texels);
    if (!t.ao.empty()) n.ao.resize(texels);
    if (!t.world_normal.empty()) n.wx.resize(texels), n.wy.resize(texels), n.wz.resize(texels);
    if (!t.position.empty()) n.px.resize(texels), n.py.resize(texels), n.pz.resize(texels);
    if (!t.curvature.empty()) n.curvature.resize(texels);
    if (!t.thickness.empty()) n.thickness.resize(texels);
    if (!t.id.empty()) n.id.resize(texels);
    for (std::size_t i = 0; i < texels; ++i) {
        n.nx[i] = signed_of(t.normal[i * 3]), n.ny[i] = signed_of(t.normal[i * 3 + 1]), n.nz[i] = signed_of(t.normal[i * 3 + 2]);
        if (!t.ao.empty()) n.ao[i] = t.ao[i] / 65535.0;
        if (!t.world_normal.empty())
            n.wx[i] = signed_of(t.world_normal[i * 3]), n.wy[i] = signed_of(t.world_normal[i * 3 + 1]), n.wz[i] = signed_of(t.world_normal[i * 3 + 2]);
        if (!t.position.empty()) n.px[i] = t.position[i * 3] / 65535.0, n.py[i] = t.position[i * 3 + 1] / 65535.0, n.pz[i] = t.position[i * 3 + 2] / 65535.0;
        if (!t.curvature.empty()) n.curvature[i] = t.curvature[i] / 65535.0;
        if (!t.thickness.empty()) n.thickness[i] = t.thickness[i] / 65535.0;
        if (!t.id.empty()) n.id[i] = {static_cast<std::uint8_t>(t.id[i * 3] >> 8), static_cast<std::uint8_t>(t.id[i * 3 + 1] >> 8), static_cast<std::uint8_t>(t.id[i * 3 + 2] >> 8)};
    }
    n.state = t.state;
    return n;
}

// CLI output with --padding 0 --miss: outside texels keep the zero normal, misses are flagged in the Miss map.
NativeTile from_files(const fs::path& dir, int udim) {
    const std::string base = "bake_" + std::to_string(udim) + "_";
    const Image normal = read_png(dir / (base + "Normal.png")), miss = read_png(dir / (base + "Miss.png"));
    const Image ao = read_optional(dir / (base + "AO.png")), world = read_optional(dir / (base + "WorldNormal.png"));
    const Image position = read_optional(dir / (base + "Position.png")), curvature = read_optional(dir / (base + "Curvature.png"));
    const Image thickness = read_optional(dir / (base + "Thickness.png")), id = read_optional(dir / (base + "ID.png"));
    NativeTile n;
    n.res = normal.width;
    const std::size_t texels = static_cast<std::size_t>(n.res) * n.res;
    n.nx.resize(texels), n.ny.resize(texels), n.nz.resize(texels), n.state.resize(texels);
    if (!ao.empty()) n.ao.resize(texels);
    if (!world.empty()) n.wx.resize(texels), n.wy.resize(texels), n.wz.resize(texels);
    if (!position.empty()) n.px.resize(texels), n.py.resize(texels), n.pz.resize(texels);
    if (!curvature.empty()) n.curvature.resize(texels);
    if (!thickness.empty()) n.thickness.resize(texels);
    if (!id.empty()) n.id.resize(texels);
    for (std::size_t i = 0; i < texels; ++i) {
        const std::uint16_t r = normal.rgba[i * 4], g = normal.rgba[i * 4 + 1], b = normal.rgba[i * 4 + 2];
        n.nx[i] = signed_of(r), n.ny[i] = signed_of(g), n.nz[i] = signed_of(b);
        n.state[i] = (r | g | b) == 0 ? kTexelOutside : (miss.rgba[i * 4] ? kTexelMiss : kTexelHit);
        if (!ao.empty()) n.ao[i] = ao.rgba[i * 4] / 65535.0;
        if (!world.empty()) n.wx[i] = signed_of(world.rgba[i * 4]), n.wy[i] = signed_of(world.rgba[i * 4 + 1]), n.wz[i] = signed_of(world.rgba[i * 4 + 2]);
        if (!position.empty()) n.px[i] = position.rgba[i * 4] / 65535.0, n.py[i] = position.rgba[i * 4 + 1] / 65535.0, n.pz[i] = position.rgba[i * 4 + 2] / 65535.0;
        if (!curvature.empty()) n.curvature[i] = curvature.rgba[i * 4] / 65535.0;
        if (!thickness.empty()) n.thickness[i] = thickness.rgba[i * 4] / 65535.0;
        if (!id.empty()) n.id[i] = {static_cast<std::uint8_t>(id.rgba[i * 4] >> 8), static_cast<std::uint8_t>(id.rgba[i * 4 + 1] >> 8), static_cast<std::uint8_t>(id.rgba[i * 4 + 2] >> 8)};
    }
    return n;
}

double percentile(std::vector<double> v, double p) {
    if (v.empty()) return 0.0;
    const std::size_t k = std::min(v.size() - 1, static_cast<std::size_t>(p * (v.size() - 1) + 0.5));
    std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(k), v.end());
    return v[k];
}

double angle_deg(double ax, double ay, double az, double bx, double by, double bz) {
    const double la = std::sqrt(ax * ax + ay * ay + az * az), lb = std::sqrt(bx * bx + by * by + bz * bz);
    const double c = (ax * bx + ay * by + az * bz) / std::max(1e-12, la * lb);
    return std::acos(std::clamp(c, -1.0, 1.0)) * 180.0 / std::numbers::pi;
}

// Statistics of a scalar map pair over the compared texels: mean absolute difference, bias (native - reference),
// Pearson correlation and the least-squares line reference = slope * native + intercept.
struct ScalarStats {
    double mad{}, bias{}, correlation{}, slope{}, intercept{}, native_mean{}, reference_mean{};
    std::uint64_t over{};  // |difference| above the map's threshold
};

ScalarStats scalar_stats(const std::vector<double>& native, const std::vector<double>& reference, const std::vector<std::size_t>& texels, double over_threshold) {
    ScalarStats s;
    if (texels.empty()) return s;
    double sn = 0, sr = 0, snn = 0, srr = 0, snr = 0, abs_sum = 0, diff_sum = 0;
    for (std::size_t i : texels) {
        const double a = native[i], b = reference[i], d = a - b;
        sn += a, sr += b, snn += a * a, srr += b * b, snr += a * b, abs_sum += std::abs(d), diff_sum += d;
        if (std::abs(d) > over_threshold) ++s.over;
    }
    const double k = static_cast<double>(texels.size());
    s.mad = abs_sum / k, s.bias = diff_sum / k, s.native_mean = sn / k, s.reference_mean = sr / k;
    const double cov = snr / k - s.native_mean * s.reference_mean;
    const double var_n = snn / k - s.native_mean * s.native_mean, var_r = srr / k - s.reference_mean * s.reference_mean;
    s.correlation = var_n > 1e-18 && var_r > 1e-18 ? cov / std::sqrt(var_n * var_r) : 0.0;
    s.slope = var_n > 1e-18 ? cov / var_n : 0.0;
    s.intercept = s.reference_mean - s.slope * s.native_mean;
    return s;
}

// The 48 signed axis permutations of a vector map: which one takes the native axes onto the reference's. Reported
// for world normal and position (Painter's world axes and polarity are the open question of the adoption record).
struct AxisMapping {
    std::array<int, 3> from{0, 1, 2};   // reference channel k = sign[k] * native[from[k]]
    std::array<int, 3> sign{1, 1, 1};
    std::string name() const {
        std::string s;
        for (int k = 0; k < 3; ++k) s += std::string(sign[k] > 0 ? "+" : "-") + "xyz"[from[k]];
        return s;
    }
    bool identity() const { return from == std::array<int, 3>{0, 1, 2} && sign == std::array<int, 3>{1, 1, 1}; }
};

std::vector<AxisMapping> all_axis_mappings() {
    std::vector<AxisMapping> out;
    std::array<int, 3> from{0, 1, 2};
    do {
        for (int bits = 0; bits < 8; ++bits) {
            AxisMapping m;
            m.from = from;
            m.sign = {(bits & 1) ? -1 : 1, (bits & 2) ? -1 : 1, (bits & 4) ? -1 : 1};
            out.push_back(m);
        }
    } while (std::next_permutation(from.begin(), from.end()));
    return out;
}

struct VectorStats {
    double p50{}, p95{}, p99{}, mean{};
    std::uint64_t over10{};
    double mean_dx{}, mean_dy{}, mean_dz{};
    AxisMapping best;       // mapping with the smallest mean angle (world normal) or mean absolute difference (position)
    double best_mean{};     // its mean
    bool best_is_identity{true};
};

// Angles of signed vector maps (components in -1..1).
VectorStats vector_stats(const std::vector<double>& ax, const std::vector<double>& ay, const std::vector<double>& az,
                         const std::vector<double>& bx, const std::vector<double>& by, const std::vector<double>& bz,
                         const std::vector<std::size_t>& texels, std::vector<double>* angles_out) {
    VectorStats s;
    if (texels.empty()) return s;
    std::vector<double> angles;
    angles.reserve(texels.size());
    double sum = 0, dx = 0, dy = 0, dz = 0;
    for (std::size_t i : texels) {
        const double deg = angle_deg(ax[i], ay[i], az[i], bx[i], by[i], bz[i]);
        angles.push_back(deg);
        sum += deg;
        if (deg > 10.0) ++s.over10;
        const double la = std::max(1e-12, std::sqrt(ax[i] * ax[i] + ay[i] * ay[i] + az[i] * az[i]));
        const double lb = std::max(1e-12, std::sqrt(bx[i] * bx[i] + by[i] * by[i] + bz[i] * bz[i]));
        dx += ax[i] / la - bx[i] / lb, dy += ay[i] / la - by[i] / lb, dz += az[i] / la - bz[i] / lb;
    }
    const double k = static_cast<double>(texels.size());
    s.p50 = percentile(angles, 0.5), s.p95 = percentile(angles, 0.95), s.p99 = percentile(angles, 0.99), s.mean = sum / k;
    s.mean_dx = dx / k, s.mean_dy = dy / k, s.mean_dz = dz / k;
    // Best signed permutation by mean angle over a subsample (every 7th compared texel keeps it cheap at 4096 px).
    s.best_mean = std::numeric_limits<double>::infinity();
    for (const AxisMapping& m : all_axis_mappings()) {
        double total = 0;
        std::size_t count = 0;
        for (std::size_t q = 0; q < texels.size(); q += 7) {
            const std::size_t i = texels[q];
            const double n[3] = {ax[i], ay[i], az[i]};
            total += angle_deg(m.sign[0] * n[m.from[0]], m.sign[1] * n[m.from[1]], m.sign[2] * n[m.from[2]], bx[i], by[i], bz[i]);
            ++count;
        }
        const double mean = count ? total / static_cast<double>(count) : 0.0;
        if (mean < s.best_mean - 1e-9) s.best_mean = mean, s.best = m;
    }
    s.best_is_identity = s.best.identity();
    if (angles_out) *angles_out = std::move(angles);
    return s;
}

// Position maps (0..1 box coordinates): mean absolute difference per channel and the best signed permutation of the
// centred coordinates (reference - 0.5 = sign * (native[from] - 0.5)).
struct PositionStats {
    double mad{}, mad_x{}, mad_y{}, mad_z{};
    AxisMapping best;
    double best_mad{};
    bool best_is_identity{true};
};

PositionStats position_stats(const NativeTile& n, const std::vector<double>& rx, const std::vector<double>& ry, const std::vector<double>& rz,
                             const std::vector<std::size_t>& texels) {
    PositionStats s;
    if (texels.empty()) return s;
    double sx = 0, sy = 0, sz = 0;
    for (std::size_t i : texels) sx += std::abs(n.px[i] - rx[i]), sy += std::abs(n.py[i] - ry[i]), sz += std::abs(n.pz[i] - rz[i]);
    const double k = static_cast<double>(texels.size());
    s.mad_x = sx / k, s.mad_y = sy / k, s.mad_z = sz / k, s.mad = (sx + sy + sz) / (3.0 * k);
    s.best_mad = std::numeric_limits<double>::infinity();
    for (const AxisMapping& m : all_axis_mappings()) {
        double total = 0;
        std::size_t count = 0;
        for (std::size_t q = 0; q < texels.size(); q += 7) {
            const std::size_t i = texels[q];
            const double p[3] = {n.px[i] - 0.5, n.py[i] - 0.5, n.pz[i] - 0.5};
            const double r[3] = {rx[i] - 0.5, ry[i] - 0.5, rz[i] - 0.5};
            for (int c = 0; c < 3; ++c) total += std::abs(m.sign[c] * p[m.from[c]] - r[c]);
            ++count;
        }
        const double mad = count ? total / (3.0 * static_cast<double>(count)) : 0.0;
        if (mad < s.best_mad - 1e-12) s.best_mad = mad, s.best = m;
    }
    s.best_is_identity = s.best.identity();
    return s;
}

struct IdStats {
    double exact_fraction{};
    std::size_t native_colours{}, reference_colours{};
};

struct TileResult {
    int udim{};
    std::uint64_t inside{}, hits{}, compared{};
    double coverage{};
    VectorStats normal;
    double p50_green_flipped{};
    bool ao_compared{}, world_compared{}, position_compared{}, curvature_compared{}, thickness_compared{}, id_compared{};
    ScalarStats ao, curvature, thickness;
    VectorStats world;
    PositionStats position;
    IdStats id;
};

// Heat colour for t in 0..1: black -> red -> yellow -> white.
void heat(double t, std::uint8_t* out) {
    t = std::clamp(t, 0.0, 1.0);
    out[0] = static_cast<std::uint8_t>(std::lround(std::min(1.0, t * 3.0) * 255));
    out[1] = static_cast<std::uint8_t>(std::lround(std::clamp(t * 3.0 - 1.0, 0.0, 1.0) * 255));
    out[2] = static_cast<std::uint8_t>(std::lround(std::clamp(t * 3.0 - 2.0, 0.0, 1.0) * 255));
}

struct Reference {
    Image normal, ao, world, position, curvature, thickness, id;
};

Reference read_reference(const fs::path& folder, const std::string& prefix, int udim) {
    const std::string base = prefix + "_" + std::to_string(udim) + "_";
    Reference r;
    r.normal = read_png(folder / (base + "Normal.png"));
    r.ao = read_optional(folder / (base + "AO.png"));
    r.world = read_optional(folder / (base + "WorldNormal.png"));
    r.position = read_optional(folder / (base + "Position.png"));
    r.curvature = read_optional(folder / (base + "Curvature.png"));
    r.thickness = read_optional(folder / (base + "Thickness.png"));
    r.id = read_optional(folder / (base + "ID.png"));
    return r;
}

TileResult compare(int udim, const NativeTile& n, const Reference& ref, const fs::path& heatmap) {
    const std::uint32_t res = n.res;
    const std::size_t count = static_cast<std::size_t>(res) * res;
    if (env("UZ_BAKE_PARITY_TRACE") == "1")
        std::cerr << "compare " << udim << ": enter, res " << res << ", state " << n.state.size() << ", normal " << n.nx.size() << ", reference "
                  << ref.normal.width << "x" << ref.normal.height << " (" << ref.normal.rgba.size() << " values)" << std::endl;
    TileResult r;
    r.udim = udim;
    const bool trace = env("UZ_BAKE_PARITY_TRACE") == "1";
    auto stage = [&](const char* what) {
        if (trace) std::cerr << "compare " << udim << ": " << what << std::endl;
    };
    if (n.state.size() != count || n.nx.size() != count) throw std::runtime_error("native tile arrays do not match its resolution");
    std::vector<std::size_t> texels;
    std::vector<std::uint8_t> rgb(count * 2 * 3, 0);
    stage("buffers allocated");
    for (std::size_t y = 0; y < res; ++y)
        for (std::size_t x = 0; x < res; ++x) {
            const std::size_t i = y * res + x;
            std::uint8_t* left = &rgb[(y * res * 2 + x) * 3];
            std::uint8_t* right = &rgb[(y * res * 2 + res + x) * 3];
            if (n.state[i] == kTexelOutside) continue;
            ++r.inside;
            if (n.state[i] != kTexelHit) {
                left[2] = right[2] = 255;  // native miss: blue
                continue;
            }
            ++r.hits;
            bool interior = x > 0 && y > 0 && x + 1 < res && y + 1 < res;
            for (std::size_t ny = y - 1; interior && ny <= y + 1; ++ny)
                for (std::size_t nx = x - 1; nx <= x + 1; ++nx)
                    if (n.state[ny * res + nx] != kTexelHit) interior = false;
            if (!interior) {
                left[0] = left[1] = left[2] = right[0] = right[1] = right[2] = 40;  // border, not compared
                continue;
            }
            texels.push_back(i);
        }
    r.compared = texels.size();
    r.coverage = r.inside ? static_cast<double>(r.hits) / r.inside : 0.0;
    if (texels.empty()) {
        if (!heatmap.empty()) write_png8(heatmap, rgb, res * 2, res);
        return r;
    }
    stage("texels selected");
    // Normal (required): angles, and the same with the native green flipped (the OpenGL/DirectX check).
    auto to_signed = [&](const std::vector<double>& channel) {
        std::vector<double> out(channel.size());
        for (std::size_t i = 0; i < channel.size(); ++i) out[i] = channel[i] * 2 - 1;
        return out;
    };
    const std::vector<double> rnx = to_signed(box(ref.normal, 0, res)), rny = to_signed(box(ref.normal, 1, res)), rnz = to_signed(box(ref.normal, 2, res));
    std::vector<double> angles;
    r.normal = vector_stats(n.nx, n.ny, n.nz, rnx, rny, rnz, texels, &angles);
    {
        std::vector<double> flipped_y(n.ny.size());
        for (std::size_t i = 0; i < n.ny.size(); ++i) flipped_y[i] = -n.ny[i];
        r.p50_green_flipped = vector_stats(n.nx, flipped_y, n.nz, rnx, rny, rnz, texels, nullptr).p50;
    }
    stage("normal angles");
    for (std::size_t q = 0; q < texels.size(); ++q) {
        const std::size_t i = texels[q];
        heat(angles[q] / 30.0, &rgb[((i / res) * res * 2 + i % res) * 3]);  // 30 degrees saturates
    }
    if (!ref.ao.empty() && n.has_ao()) {
        stage("ao");
        r.ao_compared = true;
        const std::vector<double> ra = box(ref.ao, 0, res);
        r.ao = scalar_stats(n.ao, ra, texels, 0.2);
        for (std::size_t i : texels) heat(std::abs(n.ao[i] - ra[i]) / 0.5, &rgb[((i / res) * res * 2 + res + i % res) * 3]);  // 0.5 AO saturates
    }
    if (!ref.world.empty() && n.has_world()) {
        stage("world normal");
        r.world_compared = true;
        r.world = vector_stats(n.wx, n.wy, n.wz, to_signed(box(ref.world, 0, res)), to_signed(box(ref.world, 1, res)), to_signed(box(ref.world, 2, res)), texels, nullptr);
    }
    if (!ref.position.empty() && n.has_position()) {
        stage("position");
        r.position_compared = true;
        r.position = position_stats(n, box(ref.position, 0, res), box(ref.position, 1, res), box(ref.position, 2, res), texels);
    }
    if (!ref.curvature.empty() && n.has_curvature()) {
        stage("curvature");
        r.curvature_compared = true;
        r.curvature = scalar_stats(n.curvature, box(ref.curvature, 0, res), texels, 0.1);
    }
    if (!ref.thickness.empty() && n.has_thickness()) {
        stage("thickness");
        r.thickness_compared = true;
        r.thickness = scalar_stats(n.thickness, box(ref.thickness, 0, res), texels, 0.2);
    }
    if (!ref.id.empty() && n.has_id()) {
        stage("id");
        r.id_compared = true;
        if (ref.id.width != res) throw std::runtime_error("an ID reference must have the bake resolution (no filtering of colours)");
        std::uint64_t exact = 0;
        std::vector<std::uint32_t> native_colours, reference_colours;
        for (std::size_t i : texels) {
            const std::array<std::uint8_t, 3> rc{static_cast<std::uint8_t>(ref.id.rgba[i * 4] >> 8), static_cast<std::uint8_t>(ref.id.rgba[i * 4 + 1] >> 8),
                                                 static_cast<std::uint8_t>(ref.id.rgba[i * 4 + 2] >> 8)};
            exact += n.id[i] == rc;
            native_colours.push_back((n.id[i][0] << 16) | (n.id[i][1] << 8) | n.id[i][2]);
            reference_colours.push_back((rc[0] << 16) | (rc[1] << 8) | rc[2]);
        }
        r.id.exact_fraction = static_cast<double>(exact) / static_cast<double>(texels.size());
        std::sort(native_colours.begin(), native_colours.end());
        std::sort(reference_colours.begin(), reference_colours.end());
        r.id.native_colours = static_cast<std::size_t>(std::unique(native_colours.begin(), native_colours.end()) - native_colours.begin());
        r.id.reference_colours = static_cast<std::size_t>(std::unique(reference_colours.begin(), reference_colours.end()) - reference_colours.begin());
    }
    if (!heatmap.empty()) write_png8(heatmap, rgb, res * 2, res);
    return r;
}

std::string json_of(const TileResult& r) {
    std::ostringstream j;
    j << std::setprecision(6) << "{\"udim\": " << r.udim << ", \"inside\": " << r.inside << ", \"hits\": " << r.hits << ", \"coverage\": " << r.coverage
      << ", \"compared\": " << r.compared << ", \"angle_p50_deg\": " << r.normal.p50 << ", \"angle_p95_deg\": " << r.normal.p95
      << ", \"angle_p99_deg\": " << r.normal.p99 << ", \"angle_mean_deg\": " << r.normal.mean << ", \"angle_p50_green_flipped_deg\": " << r.p50_green_flipped
      << ", \"mean_dx\": " << r.normal.mean_dx << ", \"mean_dy\": " << r.normal.mean_dy << ", \"fraction_over_10deg\": "
      << (r.compared ? static_cast<double>(r.normal.over10) / static_cast<double>(r.compared) : 0.0);
    j << ", \"ao_compared\": " << (r.ao_compared ? "true" : "false");
    if (r.ao_compared)
        j << ", \"ao_mean_abs_diff\": " << r.ao.mad << ", \"ao_bias\": " << r.ao.bias << ", \"ao_native_mean\": " << r.ao.native_mean
          << ", \"ao_painter_mean\": " << r.ao.reference_mean << ", \"ao_correlation\": " << r.ao.correlation << ", \"fraction_ao_over_0_2\": "
          << (r.compared ? static_cast<double>(r.ao.over) / static_cast<double>(r.compared) : 0.0);
    j << ", \"world_normal_compared\": " << (r.world_compared ? "true" : "false");
    if (r.world_compared)
        j << ", \"world_angle_p50_deg\": " << r.world.p50 << ", \"world_angle_p95_deg\": " << r.world.p95 << ", \"world_angle_mean_deg\": " << r.world.mean
          << ", \"world_best_axes\": \"" << r.world.best.name() << "\", \"world_best_mean_deg\": " << r.world.best_mean
          << ", \"world_axes_identity\": " << (r.world.best_is_identity ? "true" : "false");
    j << ", \"position_compared\": " << (r.position_compared ? "true" : "false");
    if (r.position_compared)
        j << ", \"position_mean_abs_diff\": " << r.position.mad << ", \"position_mean_abs_diff_xyz\": [" << r.position.mad_x << ", " << r.position.mad_y
          << ", " << r.position.mad_z << "], \"position_best_axes\": \"" << r.position.best.name() << "\", \"position_best_mean_abs_diff\": "
          << r.position.best_mad << ", \"position_axes_identity\": " << (r.position.best_is_identity ? "true" : "false");
    j << ", \"curvature_compared\": " << (r.curvature_compared ? "true" : "false");
    if (r.curvature_compared)
        j << ", \"curvature_mean_abs_diff\": " << r.curvature.mad << ", \"curvature_bias\": " << r.curvature.bias << ", \"curvature_correlation\": "
          << r.curvature.correlation << ", \"curvature_fit_slope\": " << r.curvature.slope << ", \"curvature_fit_intercept\": " << r.curvature.intercept;
    j << ", \"thickness_compared\": " << (r.thickness_compared ? "true" : "false");
    if (r.thickness_compared)
        j << ", \"thickness_mean_abs_diff\": " << r.thickness.mad << ", \"thickness_bias\": " << r.thickness.bias << ", \"thickness_correlation\": "
          << r.thickness.correlation << ", \"thickness_fit_slope\": " << r.thickness.slope;
    j << ", \"id_compared\": " << (r.id_compared ? "true" : "false");
    if (r.id_compared)
        j << ", \"id_exact_fraction\": " << r.id.exact_fraction << ", \"id_native_colours\": " << r.id.native_colours << ", \"id_reference_colours\": "
          << r.id.reference_colours;
    j << "}";
    return j.str();
}

void print_tile(const TileResult& r) {
    std::cout << std::fixed << std::setprecision(4) << "tile " << r.udim << ": inside " << r.inside << " hits " << r.hits << " coverage " << r.coverage
              << " compared " << r.compared << "\n  normal: p50 " << r.normal.p50 << " p95 " << r.normal.p95 << " p99 " << r.normal.p99 << " mean "
              << r.normal.mean << " deg, p50 with green flipped " << r.p50_green_flipped << ", >10 deg "
              << (r.compared ? static_cast<double>(r.normal.over10) / static_cast<double>(r.compared) : 0.0) << '\n';
    if (r.ao_compared)
        std::cout << "  ao: mean abs diff " << r.ao.mad << " bias " << r.ao.bias << " native " << r.ao.native_mean << " reference " << r.ao.reference_mean
                  << " correlation " << r.ao.correlation << '\n';
    else
        std::cout << "  ao: not compared (no reference AO)\n";
    if (r.world_compared)
        std::cout << "  world normal: p50 " << r.world.p50 << " p95 " << r.world.p95 << " mean " << r.world.mean << " deg; best axes " << r.world.best.name()
                  << " (mean " << r.world.best_mean << " deg)\n";
    else
        std::cout << "  world normal: not compared\n";
    if (r.position_compared)
        std::cout << "  position: mean abs diff " << r.position.mad << " (x " << r.position.mad_x << " y " << r.position.mad_y << " z " << r.position.mad_z
                  << "); best axes " << r.position.best.name() << " (mean abs diff " << r.position.best_mad << ")\n";
    else
        std::cout << "  position: not compared\n";
    if (r.curvature_compared)
        std::cout << "  curvature: mean abs diff " << r.curvature.mad << " bias " << r.curvature.bias << " correlation " << r.curvature.correlation
                  << " fit reference = " << r.curvature.slope << " * native + " << r.curvature.intercept << '\n';
    else
        std::cout << "  curvature: not compared\n";
    if (r.thickness_compared)
        std::cout << "  thickness: mean abs diff " << r.thickness.mad << " bias " << r.thickness.bias << " correlation " << r.thickness.correlation
                  << " (negative = inverted polarity)\n";
    else
        std::cout << "  thickness: not compared\n";
    if (r.id_compared)
        std::cout << "  id: exact fraction " << r.id.exact_fraction << ", colours native " << r.id.native_colours << " reference " << r.id.reference_colours << '\n';
    else
        std::cout << "  id: not compared\n";
}

// ---- Synthetic self-test: the comparison against the native bake's own files, exact and perturbed ------------------

int selftest_failures = 0;
void expect(bool ok, const std::string& what) {
    if (!ok) {
        ++selftest_failures;
        std::cerr << "SELFTEST FAIL: " << what << '\n';
    }
}

template <class Height>
void add_grid(IndexedMesh& m, int n, double x0, double x1, double y0, double y1, Height z, double u0 = 0, double u1 = 1, double v0 = 0, double v1 = 1) {
    const auto base = static_cast<std::uint32_t>(m.positions.size());
    for (int j = 0; j <= n; ++j)
        for (int i = 0; i <= n; ++i) m.positions.push_back({x0 + (x1 - x0) * i / n, y0 + (y1 - y0) * j / n, z(x0 + (x1 - x0) * i / n, y0 + (y1 - y0) * j / n)});
    auto id = [&](int i, int j) { return base + static_cast<std::uint32_t>(j * (n + 1) + i); };
    auto uv = [&](int i, int j) { return Vec2{u0 + (u1 - u0) * i / n, v0 + (v1 - v0) * j / n}; };
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i) {
            m.triangles.push_back({id(i, j), id(i + 1, j), id(i + 1, j + 1)});
            m.triangles.push_back({id(i, j), id(i + 1, j + 1), id(i, j + 1)});
            if (!m.corner_uv) m.corner_uv.emplace();
            m.corner_uv->push_back({uv(i, j), uv(i + 1, j), uv(i + 1, j + 1)});
            m.corner_uv->push_back({uv(i, j), uv(i + 1, j + 1), uv(i, j + 1)});
            m.material_domain.push_back(0);
            m.material_domain.push_back(0);
        }
}

int run_selftest() {
    const auto dir = fs::temp_directory_path() / ("uzasset_bake_parity_selftest_" + std::to_string(std::random_device{}()));
    fs::create_directories(dir / "exact");
    fs::create_directories(dir / "perturbed");
    fs::create_directories(dir / "native");
    // A plane low over a bumpy, three-domain high (2 cm relief, slopes to about 20 degrees) with a floor 3 cm below
    // it facing down (a back wall, so the thickness map varies), baked with every map at 128 px, no padding.
    IndexedMesh low;
    add_grid(low, 1, 0, 1, 0, 1, [](double, double) { return 0.0; }, 0.08, 0.92, 0.08, 0.92);
    IndexedMesh high;
    add_grid(high, 24, 0, 1, 0, 1, [](double x, double y) { return 0.002 + 0.02 * std::sin(17 * x) * std::cos(13 * y); });
    for (std::size_t t = 0; t < high.material_domain.size(); ++t) high.material_domain[t] = static_cast<std::uint32_t>(t % 3);
    const std::size_t floor_first = high.triangles.size();
    add_grid(high, 1, -0.05, 1.05, -0.05, 1.05, [](double, double) { return -0.03; });  // within the unit-check diagonal ratio
    for (std::size_t t = floor_first; t < high.triangles.size(); ++t) {
        std::swap(high.triangles[t][1], high.triangles[t][2]);  // faces -Z: never a front-facing hit of the cage ray
        high.material_domain[t] = 0;
    }
    high.corner_uv.reset();
    BakeSettings s;
    s.resolution = 128;
    s.cage_extrusion_m = 0.05;
    s.ray_distance_m = 0.1;
    s.ao_samples = 8;
    s.thickness_samples = 4;
    s.padding_px = 0;
    s.threads = 3;
    s.maps = kBakeMapAll;
    s.high_normals = HighNormalSource::averaged;
    const BakeReport report = bake_normal_ao(low, high, s);
    expect(report.passed && report.tiles.size() == 1, "selftest: synthetic pair bakes one passing tile");
    std::cout << "selftest: baked " << report.tiles.size() << " tile(s) in " << report.seconds << " s, coverage " << report.coverage << std::endl;
    const TileBake& tile = report.tiles.at(0);
    const NativeTile native = from_bake(tile);

    // 1. Exact: the native maps written by the library as the reference, every statistic at zero difference.
    write_bake_png16(report, dir / "exact" / "Self");
    const Reference exact = read_reference(dir / "exact", "Self", 1001);
    expect(!exact.ao.empty() && !exact.world.empty() && !exact.position.empty() && !exact.curvature.empty() && !exact.thickness.empty() && !exact.id.empty(),
           "selftest: every reference map read");
    std::cout << "selftest: reference maps written and read back" << std::endl;
    const TileResult same = compare(1001, native, exact, dir / "diff_exact.png");
    expect(same.compared > 1000 && same.coverage == 1.0, "selftest: compared interior texels (" + std::to_string(same.compared) + ")");
    // Identical maps: angles below 1e-3 deg (acos of a dot product of identical quantised vectors rounds to about
    // 1e-7 deg, never exactly 0), scalar differences exactly 0.
    expect(same.normal.p50 < 1e-3 && same.normal.p95 < 1e-3 && same.normal.over10 == 0 && same.p50_green_flipped > 2.0,
           "selftest: identical normal maps give zero angles, green flip detected (" + std::to_string(same.p50_green_flipped) + " deg)");
    expect(same.ao_compared && same.ao.mad == 0.0 && same.ao.bias == 0.0 && same.ao.correlation > 0.999, "selftest: identical AO");
    expect(same.world_compared && same.world.p95 < 1e-3 && same.world.best_is_identity, "selftest: identical world normal, identity axes");
    expect(same.position_compared && same.position.mad == 0.0 && same.position.best_is_identity, "selftest: identical position, identity axes");
    expect(same.curvature_compared && same.curvature.mad == 0.0 && same.curvature.correlation > 0.999 && std::abs(same.curvature.slope - 1.0) < 1e-6,
           "selftest: identical curvature, unit fit");
    expect(same.thickness_compared && same.thickness.mad == 0.0 && same.thickness.correlation > 0.999 && same.thickness.native_mean < 0.99,
           "selftest: identical thickness with a varying back wall (mean " + std::to_string(same.thickness.native_mean) + ")");
    expect(same.id_compared && same.id.exact_fraction == 1.0 && same.id.native_colours == 3 && same.id.reference_colours == 3,
           "selftest: identical ID, three colours each");
    std::cout << "selftest exact:\n";
    print_tile(same);

    // 2. Perturbed reference: green flipped, world axes permuted (+x, -z, +y), position x/z swapped, curvature scaled
    //    twice around 0.5, thickness inverted, one ID domain recoloured. Each perturbation must be seen.
    BakeReport perturbed = report;
    TileBake& p = perturbed.tiles[0];
    const std::size_t texels = static_cast<std::size_t>(p.resolution) * p.resolution;
    for (std::size_t i = 0; i < texels; ++i) {
        p.normal[i * 3 + 1] = static_cast<std::uint16_t>(65535 - p.normal[i * 3 + 1]);
        const std::uint16_t wx = p.world_normal[i * 3], wy = p.world_normal[i * 3 + 1], wz = p.world_normal[i * 3 + 2];
        p.world_normal[i * 3] = wx, p.world_normal[i * 3 + 1] = static_cast<std::uint16_t>(65535 - wz), p.world_normal[i * 3 + 2] = wy;
        std::swap(p.position[i * 3], p.position[i * 3 + 2]);
        const double c = p.curvature[i] / 65535.0;
        p.curvature[i] = static_cast<std::uint16_t>(std::lround(std::clamp(0.5 + 2.0 * (c - 0.5), 0.0, 1.0) * 65535.0));
        p.thickness[i] = static_cast<std::uint16_t>(65535 - p.thickness[i]);
        const auto c0 = material_id_color(0);
        if (p.id[i * 3] == c0[0] * 257u && p.id[i * 3 + 1] == c0[1] * 257u && p.id[i * 3 + 2] == c0[2] * 257u) p.id[i * 3] = 0, p.id[i * 3 + 1] = 65535;
    }
    write_bake_png16(perturbed, dir / "perturbed" / "Self");
    const Reference pert = read_reference(dir / "perturbed", "Self", 1001);
    std::cout << "selftest: perturbed reference written and read back" << std::endl;
    const TileResult seen = compare(1001, native, pert, dir / "diff_perturbed.png");
    expect(seen.normal.p50 > 2.0 && seen.p50_green_flipped < 1e-3, "selftest: a green-flipped reference is seen (p50 " + std::to_string(seen.normal.p50) +
                                                                        " deg, 0 with the flip)");
    expect(seen.world_compared && !seen.world.best_is_identity && seen.world.best.name() == "+x-z+y" && seen.world.best_mean < 1e-3 && seen.world.p50 > 1.0,
           "selftest: permuted world axes found as " + seen.world.best.name() + " (mean " + std::to_string(seen.world.best_mean) + " deg)");
    expect(seen.position_compared && !seen.position.best_is_identity && seen.position.best.name() == "+z+y+x" && seen.position.best_mad < 1e-9 && seen.position.mad > 0.01,
           "selftest: swapped position axes found as " + seen.position.best.name());
    expect(seen.curvature_compared && std::abs(seen.curvature.slope - 2.0) < 0.05 && seen.curvature.correlation > 0.99,
           "selftest: curvature scale found (slope " + std::to_string(seen.curvature.slope) + ")");
    expect(seen.thickness_compared && seen.thickness.correlation < -0.99, "selftest: inverted thickness polarity found (correlation " +
                                                                              std::to_string(seen.thickness.correlation) + ")");
    expect(seen.id_compared && seen.id.exact_fraction < 0.75 && seen.id.exact_fraction > 0.5 && seen.id.reference_colours == 3,
           "selftest: a recoloured ID domain lowers the exact fraction to " + std::to_string(seen.id.exact_fraction));
    expect(seen.ao_compared && seen.ao.mad == 0.0, "selftest: AO untouched by the other perturbations");
    std::cout << "selftest perturbed:\n";
    print_tile(seen);

    // 3. The CLI file path: the native maps written with the Miss map read back by from_files equal from_bake.
    BakeReport with_miss = report;
    write_bake_png16(with_miss, dir / "native" / "bake");
    std::cout << "selftest: native maps written as the CLI would" << std::endl;
    const NativeTile files = from_files(dir / "native", 1001);
    expect(files.res == native.res && files.state == native.state && files.nx == native.nx && files.ny == native.ny && files.nz == native.nz &&
               files.ao == native.ao && files.wx == native.wx && files.px == native.px && files.curvature == native.curvature &&
               files.thickness == native.thickness && files.id == native.id,
           "selftest: maps read from files equal the in-memory bake, state included");
    const TileResult from_cli = compare(1001, files, exact, fs::path{});
    expect(from_cli.compared == same.compared && from_cli.normal.p95 < 1e-3 && from_cli.id.exact_fraction == 1.0 && from_cli.thickness.mad == 0.0,
           "selftest: the file path compares the same texels with the same result");

    fs::remove_all(dir);
    std::cout << (selftest_failures ? "SELFTEST FAILED\n" : "SELFTEST PASS\n");
    return selftest_failures ? 1 : 0;
}

}  // namespace

int main() {
    const std::string low_path = env("UZ_BAKE_PARITY_LOW");
    const bool selftest = env("UZ_BAKE_PARITY_SELFTEST", "1") != "0";
    try {
        if (selftest && run_selftest() != 0) return 1;
        if (low_path.empty()) {
            std::cout << "SKIP: UZ_BAKE_PARITY_LOW is not set (real-pair bake parity runs only on request)\n";
            return 77;
        }
        const fs::path painter = env("UZ_BAKE_PARITY_PAINTER");
        const std::string prefix = env("UZ_BAKE_PARITY_PREFIX", "UndeadHorse_Bone");
        const fs::path native_dir = env("UZ_BAKE_PARITY_NATIVE");
        const fs::path out = env("UZ_BAKE_PARITY_OUT");
        const bool enforce = env("UZ_BAKE_PARITY_ENFORCE", "1") != "0";
        if (painter.empty()) throw std::invalid_argument("UZ_BAKE_PARITY_PAINTER is required");
        if (!out.empty()) fs::create_directories(out);

        std::vector<int> udims;
        const std::string tiles = env("UZ_BAKE_PARITY_TILES");
        if (!tiles.empty()) {
            std::stringstream ss(tiles);
            for (std::string item; std::getline(ss, item, ',');) udims.push_back(std::stoi(item));
        } else {
            for (int u = 1001; u <= 1100; ++u)
                if (fs::exists(painter / (prefix + "_" + std::to_string(u) + "_Normal.png"))) udims.push_back(u);
        }
        if (udims.empty()) throw std::invalid_argument("no reference tiles " + prefix + "_<udim>_Normal.png in " + painter.string());
        std::map<int, Reference> references;
        for (int u : udims) references.emplace(u, read_reference(painter, prefix, u));

        std::map<int, NativeTile> native;
        if (native_dir.empty()) {
            auto load = [](const fs::path& p) {
                auto loaded = load_gltf(p);
                for (auto& t : loaded.mesh.triangles)
                    if (t.uv)
                        for (auto& c : *t.uv) c.y = 1.0 - c.y;  // glTF top-left origin -> UDIM convention
                return weld(loaded.mesh);
            };
            const IndexedMesh low = load(low_path), high = load(env("UZ_BAKE_PARITY_HIGH"));
            BakeSettings s;
            s.resolution = static_cast<std::uint32_t>(env_number("UZ_BAKE_PARITY_RES", 256));
            s.ao_samples = static_cast<std::uint32_t>(env_number("UZ_BAKE_PARITY_AO_SAMPLES", 32));
            s.cage_extrusion_m = env_number("UZ_BAKE_PARITY_CAGE", 0.006);
            s.ray_distance_m = env_number("UZ_BAKE_PARITY_RAY", 0.014);
            s.ao_distance_m = env_number("UZ_BAKE_PARITY_AO_DISTANCE", 1.0);
            s.curvature_radius_m = env_number("UZ_BAKE_PARITY_CURVATURE_RADIUS", 0.005);
            s.thickness_max_m = env_number("UZ_BAKE_PARITY_THICKNESS_MAX", 0.05);
            s.thickness_samples = static_cast<std::uint32_t>(env_number("UZ_BAKE_PARITY_THICKNESS_SAMPLES", 16));
            s.thickness_cone_deg = env_number("UZ_BAKE_PARITY_THICKNESS_CONE", 15.0);
            s.high_normals = env("UZ_BAKE_PARITY_HIGH_NORMALS", "averaged") == "face" ? HighNormalSource::face : HighNormalSource::averaged;
            s.padding_px = 0;
            s.min_coverage = 0.0;
            // Bake only the maps a reference exists for (the normal always; the AO always, as before).
            s.maps = kBakeMapNormal | kBakeMapAO;
            for (const auto& [u, ref] : references) {
                if (!ref.world.empty()) s.maps |= kBakeMapWorldNormal;
                if (!ref.position.empty()) s.maps |= kBakeMapPosition;
                if (!ref.curvature.empty()) s.maps |= kBakeMapCurvature;
                if (!ref.thickness.empty()) s.maps |= kBakeMapThickness;
                if (!ref.id.empty()) s.maps |= kBakeMapId;
            }
            const BakeReport report = bake_normal_ao(low, high, s);
            for (const TileBake& t : report.tiles) native.emplace(t.udim, from_bake(t));
            std::cout << "native bake " << report.seconds << " s, coverage " << report.coverage << ", resolution " << s.resolution << ", maps 0x" << std::hex
                      << s.maps << std::dec << "\n";
        } else {
            for (int u : udims) native.emplace(u, from_files(native_dir, u));
        }

        // Tolerances of the normal and AO (records bake-horse-2026-10-20.md and bake-tunic18-2026-10-21.md) per tile
        // over the compared interior texels; the auxiliary maps are enforced only when their variable is set.
        const double tol_p50 = env_number("UZ_BAKE_PARITY_TOL_P50", 1.5), tol_p95 = env_number("UZ_BAKE_PARITY_TOL_P95", 6.0),
                     tol_ao = env_number("UZ_BAKE_PARITY_TOL_AO", 0.08), tol_cov = env_number("UZ_BAKE_PARITY_TOL_COVERAGE", 0.995);
        const std::optional<double> tol_world = env_optional("UZ_BAKE_PARITY_TOL_WORLD_P95"), tol_position = env_optional("UZ_BAKE_PARITY_TOL_POSITION"),
                                    tol_curvature = env_optional("UZ_BAKE_PARITY_TOL_CURVATURE_CORR"),
                                    tol_thickness = env_optional("UZ_BAKE_PARITY_TOL_THICKNESS_CORR"), tol_id = env_optional("UZ_BAKE_PARITY_TOL_ID");
        int failures = 0;
        std::ostringstream json;
        json << "{\"tiles\": [";
        for (std::size_t k = 0; k < udims.size(); ++k) {
            const int u = udims[k];
            const auto it = native.find(u);
            if (it == native.end()) throw std::runtime_error("native bake has no tile " + std::to_string(u));
            const fs::path heatmap = out.empty() ? fs::path{} : out / ("diff_" + std::to_string(u) + ".png");
            const TileResult r = compare(u, it->second, references.at(u), heatmap);
            print_tile(r);
            json << (k ? ", " : "") << json_of(r);
            auto fail = [&](bool bad, const std::string& what) {
                if (bad) ++failures, std::cerr << "TOLERANCE: tile " << u << ' ' << what << '\n';
            };
            fail(r.compared == 0, "no compared texels");
            fail(r.coverage < tol_cov, "native coverage " + std::to_string(r.coverage));
            fail(r.normal.p50 > tol_p50, "angle p50 " + std::to_string(r.normal.p50));
            fail(r.normal.p95 > tol_p95, "angle p95 " + std::to_string(r.normal.p95));
            fail(r.ao_compared && r.ao.mad > tol_ao, "AO mean abs diff " + std::to_string(r.ao.mad));
            fail(tol_world && (!r.world_compared || r.world.p95 > *tol_world), "world normal p95 " + std::to_string(r.world.p95) + " (or not compared)");
            fail(tol_position && (!r.position_compared || r.position.mad > *tol_position), "position mean abs diff " + std::to_string(r.position.mad) + " (or not compared)");
            fail(tol_curvature && (!r.curvature_compared || r.curvature.correlation < *tol_curvature), "curvature correlation " + std::to_string(r.curvature.correlation) + " (or not compared)");
            fail(tol_thickness && (!r.thickness_compared || r.thickness.correlation < *tol_thickness), "thickness correlation " + std::to_string(r.thickness.correlation) + " (or not compared)");
            fail(tol_id && (!r.id_compared || r.id.exact_fraction < *tol_id), "ID exact fraction " + std::to_string(r.id.exact_fraction) + " (or not compared)");
        }
        json << "]}\n";
        if (!out.empty()) std::ofstream(out / "parity.json") << json.str();
        if (failures && enforce) {
            std::cerr << failures << " tolerance failures\n";
            return 1;
        }
        std::cout << (failures ? "MEASURED (tolerances not enforced)\n" : "PASS\n");
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "ERROR: " << e.what() << '\n';
        return 2;
    }
}
