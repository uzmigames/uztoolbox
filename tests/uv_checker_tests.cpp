// render_uv_checker on synthetic meshes with known UVs: exact decoded texel colours (checker parity, outline,
// under-floor and flipped tints, transparent outside), per-tile counts, one PNG per used UDIM tile, refusal without
// UVs and byte-identical reruns.
#include "uzasset/uv_checker.hpp"

#include <spng.h>

#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

using namespace uzasset;

namespace {

int failures = 0;
int checks = 0;

void check(bool ok, const std::string& what) {
    ++checks;
    if (!ok) {
        ++failures;
        std::cerr << "FAIL: " << what << '\n';
    }
}

Triangle tri(Vec3 a, Vec3 b, Vec3 c, Vec2 ua, Vec2 ub, Vec2 uc) {
    Triangle t;
    t.positions = {a, b, c};
    t.uv = std::array<Vec2, 3>{ua, ub, uc};
    return t;
}

struct Image {
    std::uint32_t width{}, height{};
    std::vector<std::uint8_t> rgba;
    Rgba8 at(std::uint32_t x, std::uint32_t y) const {
        const std::size_t i = (static_cast<std::size_t>(y) * width + x) * 4;
        return {rgba[i], rgba[i + 1], rgba[i + 2], rgba[i + 3]};
    }
};

Image decode(const std::string& png) {
    std::unique_ptr<spng_ctx, decltype(&spng_ctx_free)> ctx(spng_ctx_new(0), spng_ctx_free);
    if (!ctx) throw std::runtime_error("spng decoder");
    Image out;
    spng_ihdr ihdr{};
    std::size_t size = 0;
    if (spng_set_png_buffer(ctx.get(), png.data(), png.size()) || spng_get_ihdr(ctx.get(), &ihdr) ||
        spng_decoded_image_size(ctx.get(), SPNG_FMT_RGBA8, &size))
        throw std::runtime_error("spng header");
    if (ihdr.bit_depth != 8 || ihdr.color_type != SPNG_COLOR_TYPE_TRUECOLOR_ALPHA) throw std::runtime_error("not RGBA8");
    out.width = ihdr.width;
    out.height = ihdr.height;
    out.rgba.resize(size);
    if (spng_decode_image(ctx.get(), out.rgba.data(), size, SPNG_FMT_RGBA8, 0)) throw std::runtime_error("spng decode");
    return out;
}

// Three triangles in tile 1001 (tile_px 64, cell 8, floor 30 px/cm at 4096):
//  A healthy: 0.1 m legs on UV legs 0.5 (204.8 px/cm), pixels (0,64) (32,64) (0,32);
//  B under the floor: 2 m along x on 0.4 UV (8.19 px/cm), pixels (38.4,64) (64,64) (38.4,38.4);
//  C flipped: clockwise UVs, 163.84 px/cm, pixels (0,25.6) (0,0) (25.6,25.6).
Mesh three_triangles() {
    return {{tri({0, 0, 0}, {0.1, 0, 0}, {0, 0.1, 0}, {0, 0}, {0.5, 0}, {0, 0.5}),
             tri({1, 0, 0}, {3, 0, 0}, {1, 0.1, 0}, {0.6, 0}, {1.0, 0}, {0.6, 0.4}),
             tri({0, 1, 0}, {0.1, 1, 0}, {0, 1.1, 0}, {0, 0.6}, {0, 1.0}, {0.4, 0.6})}};
}

UvCheckerOptions small() {
    UvCheckerOptions o;
    o.tile_px = 64;
    o.cell_px = 8;
    o.texture_resolution = 4096;
    o.density_floor_px_cm = 30.0;
    return o;
}

void test_colours_and_counts() {
    const UvCheckerResult r = render_uv_checker(weld(three_triangles()), small());
    check(r.tiles.size() == 1 && r.tiles[0].udim == 1001 && r.tiles[0].size == 64, "one 64 px tile 1001");
    check(r.triangles == 3 && r.under_floor_triangles == 1 && r.flipped_triangles == 1 && r.outside_tiles_triangles == 0,
          "mesh counts: 3 triangles, 1 under floor, 1 flipped");
    if (r.tiles.size() != 1) return;
    const UvCheckerTile& t = r.tiles[0];
    check(t.triangles == 3 && t.covered_triangles == 3 && t.under_floor_triangles == 1 && t.flipped_triangles == 1,
          "tile counts: 3 covered, 1 under floor, 1 flipped");
    const Image img = decode(t.png);
    check(img.width == 64 && img.height == 64, "decoded 64 x 64 RGBA8");
    check(img.at(5, 55) == kCheckerLight, "A: cell (0,6) even parity is the light checker");
    check(img.at(13, 55) == kCheckerDark, "A: cell (1,6) odd parity is the dark checker");
    check(img.at(0, 50) == kEdge, "A: texel on its u = 0 edge is outlined");
    check(img.at(42, 60) == kUnderFloorLight, "B: cell (5,7) even parity carries the under-floor light tint");
    check(img.at(50, 60) == kUnderFloorDark, "B: cell (6,7) odd parity carries the under-floor dark tint");
    check(img.at(4, 20) == kFlippedLight, "C: cell (0,2) even parity carries the flipped light tint");
    check(img.at(12, 20) == kFlippedDark, "C: cell (1,2) odd parity carries the flipped dark tint");
    check(img.at(60, 4) == kUncovered && img.at(33, 40) == kUncovered, "uncovered texels are transparent");
    std::uint64_t opaque = 0;
    for (std::size_t i = 3; i < img.rgba.size(); i += 4) opaque += img.rgba[i] != 0;
    check(opaque == t.covered_pixels && t.covered_pixels > 0, "covered_pixels counts the opaque texels");
    check(t.covered_fraction == static_cast<double>(t.covered_pixels) / 4096.0, "covered_fraction = covered / 64^2");

    const UvCheckerResult again = render_uv_checker(weld(three_triangles()), small());
    check(again.tiles.size() == 1 && again.tiles[0].png == t.png, "rerun gives identical PNG bytes");
}

void test_two_tiles() {
    Mesh m = three_triangles();
    m.triangles.push_back(tri({0, 2, 0}, {0.1, 2, 0}, {0, 2.1, 0}, {1.1, 0.1}, {1.6, 0.1}, {1.1, 0.6}));
    const UvCheckerResult r = render_uv_checker(weld(m), small());
    check(r.tiles.size() == 2 && r.tiles[0].udim == 1001 && r.tiles[1].udim == 1002, "UVs in u 0..2 give tiles 1001 and 1002");
    if (r.tiles.size() != 2) return;
    check(r.tiles[0].triangles == 3 && r.tiles[1].triangles == 1 && r.tiles[1].under_floor_triangles == 0 &&
              r.tiles[1].flipped_triangles == 0,
          "tile 1002 holds the one healthy triangle");
    const Image second = decode(r.tiles[1].png);
    // u 1.1 + 5.5/64 local, v 0.1 + (64 - 55.5)/64: inside the 1002 triangle, cell (1,6) odd.
    check(second.at(10, 55) == kCheckerDark && second.at(60, 4) == kUncovered, "tile 1002 drawn in its own frame");
}

void test_refusals() {
    Mesh no_uv;
    Triangle t;
    t.positions = {Vec3{0, 0, 0}, Vec3{1, 0, 0}, Vec3{0, 1, 0}};
    no_uv.triangles.push_back(t);
    bool threw = false;
    try {
        render_uv_checker(weld(no_uv), small());
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    check(threw, "a mesh without UVs is refused");
    UvCheckerOptions bad = small();
    bad.cell_px = 65;
    threw = false;
    try {
        render_uv_checker(weld(three_triangles()), bad);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    check(threw, "cell_px above tile_px is refused");
    Mesh outside{{tri({0, 0, 0}, {0.1, 0, 0}, {0, 0.1, 0}, {-0.5, 0.1}, {-0.1, 0.1}, {-0.5, 0.5})}};
    const UvCheckerResult r = render_uv_checker(weld(outside), small());
    check(r.tiles.empty() && r.outside_tiles_triangles == 1, "a triangle at u < 0 is counted outside and not drawn");
}

} // namespace

int main() {
    try {
        test_colours_and_counts();
        test_two_tiles();
        test_refusals();
    } catch (const std::exception& e) {
        std::cerr << "FAIL: exception " << e.what() << '\n';
        return 1;
    }
    std::cout << checks << " checks, " << failures << " failures\n";
    return failures == 0 ? 0 : 1;
}
