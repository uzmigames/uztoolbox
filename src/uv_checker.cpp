#include "uzasset/uv_checker.hpp"

#include "uzasset/uv_islands.hpp"

#include <spng.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <map>
#include <memory>
#include <stdexcept>

namespace uzasset {
namespace {

constexpr double kTileEpsilon = 1e-7;      // as UvIslandOptions::tile_epsilon: a corner on a tile line stays inside
constexpr std::int64_t kMaxTileV = 99;     // v tiles 0..99 (UDIM 1001..1999 + 10 * v)
constexpr std::int64_t kMaxTilesPerTriangle = 100;

struct Span {
    std::int64_t u0{}, u1{}, v0{}, v1{};
};

// Tiles a triangle's UV box touches, shrunk by kTileEpsilon; false when outside the valid UDIM range.
bool tiles_of(const std::array<Vec2, 3>& uv, Span& s) {
    const auto axis = [](double a, double b, double c, std::int64_t& lo, std::int64_t& hi) {
        const double mn = std::min({a, b, c}), mx = std::max({a, b, c});
        double flo = std::floor(mn + kTileEpsilon), fhi = std::floor(mx - kTileEpsilon);
        if (flo > fhi) flo = fhi = std::floor((mn + mx) / 2.0);
        if (!(flo >= 0.0 && fhi <= static_cast<double>(kMaxTileV))) return false;
        lo = static_cast<std::int64_t>(flo);
        hi = static_cast<std::int64_t>(fhi);
        return true;
    };
    if (!axis(uv[0].x, uv[1].x, uv[2].x, s.u0, s.u1) || !axis(uv[0].y, uv[1].y, uv[2].y, s.v0, s.v1)) return false;
    return s.u1 <= 9 && (s.u1 - s.u0 + 1) * (s.v1 - s.v0 + 1) <= kMaxTilesPerTriangle;
}

std::string encode_rgba8(std::uint32_t side, const std::vector<std::uint8_t>& rgba) {
    std::unique_ptr<spng_ctx, decltype(&spng_ctx_free)> ctx(spng_ctx_new(SPNG_CTX_ENCODER), spng_ctx_free);
    if (!ctx) throw std::runtime_error("spng: cannot create encoder");
    spng_ihdr ihdr{};
    ihdr.width = side;
    ihdr.height = side;
    ihdr.bit_depth = 8;
    ihdr.color_type = SPNG_COLOR_TYPE_TRUECOLOR_ALPHA;
    int err = spng_set_option(ctx.get(), SPNG_ENCODE_TO_BUFFER, 1);
    if (!err) err = spng_set_ihdr(ctx.get(), &ihdr);
    if (!err) err = spng_encode_image(ctx.get(), rgba.data(), rgba.size(), SPNG_FMT_PNG, SPNG_ENCODE_FINALIZE);
    if (err) throw std::runtime_error(std::string("spng: ") + spng_strerror(err) + " writing the UV checker");
    std::size_t size = 0;
    std::unique_ptr<void, decltype(&std::free)> buffer(spng_get_png_buffer(ctx.get(), &size, &err), std::free);
    if (!buffer || err) throw std::runtime_error(std::string("spng: ") + spng_strerror(err) + " writing the UV checker");
    return std::string(static_cast<const char*>(buffer.get()), size);
}

struct Flags {
    bool under_floor{}, flipped{};
};

// Draws triangle t into the tile (tu, tv); returns whether it covered a texel centre. Later triangles overwrite earlier
// ones (mesh order), so the result is deterministic.
bool draw(std::vector<std::uint8_t>& rgba, std::vector<std::uint8_t>& covered, const std::array<Vec2, 3>& uv, std::int64_t tu,
          std::int64_t tv, const Flags& f, const UvCheckerOptions& o) {
    const double side = o.tile_px;
    std::array<double, 3> x{}, y{};
    for (int k = 0; k < 3; ++k) {
        x[k] = (uv[k].x - static_cast<double>(tu)) * side;
        y[k] = (static_cast<double>(tv) + 1.0 - uv[k].y) * side;  // row 0 is the top of the tile
    }
    const double area2 = (x[1] - x[0]) * (y[2] - y[0]) - (y[1] - y[0]) * (x[2] - x[0]);
    if (!(std::abs(area2) > 0.0)) return false;
    std::array<double, 3> length{};
    for (int k = 0; k < 3; ++k) length[k] = std::hypot(x[(k + 1) % 3] - x[k], y[(k + 1) % 3] - y[k]);
    const auto clamp_index = [&](double v) { return static_cast<std::int64_t>(std::clamp(v, 0.0, side - 1.0)); };
    const std::int64_t x0 = clamp_index(std::floor(std::min({x[0], x[1], x[2]}) - 0.5));
    const std::int64_t x1 = clamp_index(std::ceil(std::max({x[0], x[1], x[2]}) - 0.5));
    const std::int64_t y0 = clamp_index(std::floor(std::min({y[0], y[1], y[2]}) - 0.5));
    const std::int64_t y1 = clamp_index(std::ceil(std::max({y[0], y[1], y[2]}) - 0.5));
    const Rgba8 light = f.flipped ? kFlippedLight : f.under_floor ? kUnderFloorLight : kCheckerLight;
    const Rgba8 dark = f.flipped ? kFlippedDark : f.under_floor ? kUnderFloorDark : kCheckerDark;
    const double sign = area2 > 0.0 ? 1.0 : -1.0;
    bool any = false;
    for (std::int64_t py = y0; py <= y1; ++py) {
        for (std::int64_t px = x0; px <= x1; ++px) {
            const double cx = static_cast<double>(px) + 0.5, cy = static_cast<double>(py) + 0.5;
            double nearest = std::numeric_limits<double>::infinity();
            bool inside = true;
            for (int k = 0; k < 3 && inside; ++k) {
                const int n = (k + 1) % 3;
                const double w = sign * ((x[n] - x[k]) * (cy - y[k]) - (y[n] - y[k]) * (cx - x[k]));
                if (w < 0.0) inside = false;
                else nearest = std::min(nearest, w / length[k]);
            }
            if (!inside) continue;
            any = true;
            const std::size_t index = static_cast<std::size_t>(py) * o.tile_px + static_cast<std::size_t>(px);
            covered[index] = 1;
            const bool even = ((px / o.cell_px) + (py / o.cell_px)) % 2 == 0;
            const Rgba8& c = nearest < o.edge_px ? kEdge : even ? light : dark;
            std::copy(c.begin(), c.end(), rgba.begin() + static_cast<std::ptrdiff_t>(index * 4));
        }
    }
    return any;
}

} // namespace

UvCheckerResult render_uv_checker(const IndexedMesh& mesh, const UvCheckerOptions& o) {
    if (o.tile_px < 1 || o.tile_px > 16384) throw std::invalid_argument("tile_px must be 1..16384");
    if (o.cell_px < 1 || o.cell_px > o.tile_px) throw std::invalid_argument("cell_px must be 1..tile_px");
    if (!(o.edge_px >= 0.0) || !std::isfinite(o.edge_px)) throw std::invalid_argument("edge_px must be finite and >= 0");
    if (!(o.density_floor_px_cm >= 0.0) || !std::isfinite(o.density_floor_px_cm))
        throw std::invalid_argument("density_floor_px_cm must be finite and >= 0");
    if (!mesh.corner_uv) throw std::invalid_argument("mesh has no corner UVs");

    UvIslandOptions io;
    io.texture_width = io.texture_height = o.texture_resolution;
    io.density_floor_px_cm = o.density_floor_px_cm;
    io.padding_px = 0.0;     // padding is not part of this evidence
    io.gap_search_px = 1.0;
    const UvIslandReport islands = analyze_uv_islands(mesh, io);

    UvCheckerResult result;
    result.triangles = mesh.triangles.size();
    std::map<int, std::vector<std::pair<std::size_t, std::array<std::int64_t, 2>>>> by_tile;
    std::vector<Flags> flags(mesh.triangles.size());
    for (std::size_t t = 0; t < mesh.triangles.size(); ++t) {
        const UvTriangleDiagnostic& d = islands.triangles[t];
        flags[t] = {d.under_floor, d.flipped};
        result.under_floor_triangles += d.under_floor;
        result.flipped_triangles += d.flipped;
        Span s;
        if (!tiles_of((*mesh.corner_uv)[t], s)) {
            ++result.outside_tiles_triangles;
            continue;
        }
        for (std::int64_t tv = s.v0; tv <= s.v1; ++tv)
            for (std::int64_t tu = s.u0; tu <= s.u1; ++tu) by_tile[static_cast<int>(1001 + tu + 10 * tv)].push_back({t, {tu, tv}});
    }

    const std::size_t texels = static_cast<std::size_t>(o.tile_px) * o.tile_px;
    for (const auto& [udim, members] : by_tile) {
        std::vector<std::uint8_t> rgba(texels * 4, 0);  // kUncovered
        std::vector<std::uint8_t> covered(texels, 0);
        UvCheckerTile tile;
        tile.udim = udim;
        tile.size = o.tile_px;
        tile.triangles = members.size();
        for (const auto& [t, origin] : members) {
            tile.covered_triangles += draw(rgba, covered, (*mesh.corner_uv)[t], origin[0], origin[1], flags[t], o);
            tile.under_floor_triangles += flags[t].under_floor;
            tile.flipped_triangles += flags[t].flipped;
        }
        for (std::uint8_t c : covered) tile.covered_pixels += c;
        tile.covered_fraction = static_cast<double>(tile.covered_pixels) / static_cast<double>(texels);
        tile.png = encode_rgba8(o.tile_px, rgba);
        result.tiles.push_back(std::move(tile));
    }
    return result;
}

} // namespace uzasset
