#include "uzasset/hair_atlas.hpp"

#include <nlohmann/json.hpp>
#include <spng.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <memory>
#include <numeric>
#include <stdexcept>
#include <utility>

namespace uzasset {
namespace {

std::uint64_t splitmix64(std::uint64_t& state) {
    std::uint64_t z = (state += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

double unit_draw(std::uint64_t& state) { return static_cast<double>(splitmix64(state) >> 11) * 0x1.0p-53; }

// Standard normal draw (Box-Muller); always consumes two draws so the stream stays aligned.
double normal_draw(std::uint64_t& state) {
    const double u1 = 1.0 - unit_draw(state); // in (0, 1]
    const double u2 = unit_draw(state);
    return std::sqrt(-2.0 * std::log(u1)) * std::cos(6.283185307179586 * u2);
}

double lerp(double a, double b, double t) { return a + t * (b - a); }

bool in_unit(double v) { return v >= 0.0 && v <= 1.0; }

// ---- strand atlas validation ----

void validate_options(const StrandAtlasOptions& o) {
    if (o.width < 1 || o.height < 1) throw std::invalid_argument("strand atlas size must be positive");
    if (o.slots < 1) throw std::invalid_argument("strand atlas needs at least one slot");
    if (!o.slot_strands.empty() && o.slot_strands.size() != o.slots)
        throw std::invalid_argument("strand atlas slot_strands must list one count per slot");
    if (o.points_per_strand < 2) throw std::invalid_argument("strand atlas strands need at least two points");
    if (!(std::isfinite(o.root_width_px) && o.root_width_px > 0.0)) throw std::invalid_argument("strand root width must be > 0");
    if (!in_unit(o.tip_width_fraction)) throw std::invalid_argument("strand tip_width_fraction must be in [0, 1]");
    if (!in_unit(o.spread)) throw std::invalid_argument("strand spread must be in [0, 1]");
    if (!(o.root_stagger >= 0.0 && o.tip_stop >= 0.0 && o.root_stagger + o.tip_stop < 1.0))
        throw std::invalid_argument("strand root_stagger and tip_stop must be >= 0 with a sum below 1");
    if (!in_unit(o.clump_narrowing)) throw std::invalid_argument("strand clump_narrowing must be in [0, 1]");
    if (!(std::isfinite(o.drift) && o.drift >= 0.0) || !(std::isfinite(o.wave) && o.wave >= 0.0))
        throw std::invalid_argument("strand drift and wave must be finite and >= 0");
    if (!in_unit(o.root_fade)) throw std::invalid_argument("strand root_fade must be in [0, 1]");
    for (double c : o.root_colour)
        if (!in_unit(c)) throw std::invalid_argument("strand root colour must be in [0, 1]");
    for (double c : o.tip_colour)
        if (!in_unit(c)) throw std::invalid_argument("strand tip colour must be in [0, 1]");
    if (!(o.tone_jitter >= 0.0 && o.tone_jitter < 1.0)) throw std::invalid_argument("strand tone_jitter must be in [0, 1)");
}

bool rects_overlap(const StrandAtlasRect& a, const StrandAtlasRect& b) {
    return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height && b.y < a.y + a.height;
}

void validate_plan(const StrandAtlasPlan& plan) {
    if (plan.width < 1 || plan.height < 1) throw std::invalid_argument("strand atlas plan size must be positive");
    if (plan.slots.empty()) throw std::invalid_argument("strand atlas plan has no slot");
    if (!in_unit(plan.root_fade)) throw std::invalid_argument("strand atlas root_fade must be in [0, 1]");
    for (const auto* colour : {&plan.root_colour, &plan.tip_colour})
        for (double c : *colour)
            if (!in_unit(c)) throw std::invalid_argument("strand atlas colours must be in [0, 1]");
    for (std::size_t i = 0; i < plan.slots.size(); ++i) {
        const StrandAtlasRect& r = plan.slots[i];
        if (r.width < 1 || r.height < 1 || static_cast<std::uint64_t>(r.x) + r.width > plan.width ||
            static_cast<std::uint64_t>(r.y) + r.height > plan.height)
            throw std::invalid_argument("strand atlas slot is empty or outside the image");
        for (std::size_t j = 0; j < i; ++j)
            if (rects_overlap(r, plan.slots[j])) throw std::invalid_argument("strand atlas slots overlap");
    }
    for (const AtlasStrand& s : plan.strands) {
        if (s.slot >= plan.slots.size()) throw std::invalid_argument("strand atlas strand slot out of range");
        if (s.points_px.size() < 2 || s.half_width_px.size() != s.points_px.size() || s.slot_t.size() != s.points_px.size())
            throw std::invalid_argument("strand atlas strand needs two or more points with one half width and slot_t each");
        for (std::size_t k = 0; k < s.points_px.size(); ++k)
            if (!std::isfinite(s.points_px[k].x) || !std::isfinite(s.points_px[k].y) || !std::isfinite(s.slot_t[k]) ||
                !(std::isfinite(s.half_width_px[k]) && s.half_width_px[k] >= 0.0))
                throw std::invalid_argument("strand atlas strand data must be finite with half widths >= 0");
        if (!in_unit(s.depth) || !(s.id > 0.0 && s.id <= 1.0) || !(std::isfinite(s.tone) && s.tone >= 0.0))
            throw std::invalid_argument("strand atlas strand needs depth in [0, 1], id in (0, 1] and tone >= 0");
    }
}

} // namespace

StrandAtlasPlan plan_strand_atlas(const StrandAtlasOptions& o) {
    validate_options(o);
    const std::uint32_t cols = o.columns == 0 ? o.slots : o.columns;
    const std::uint32_t rows = (o.slots + cols - 1) / cols;
    const std::int64_t free_w = static_cast<std::int64_t>(o.width) - static_cast<std::int64_t>(o.padding_px) * (cols + 1);
    const std::int64_t free_h = static_cast<std::int64_t>(o.height) - static_cast<std::int64_t>(o.padding_px) * (rows + 1);
    const std::int64_t cell_w = free_w / cols, cell_h = free_h / rows;
    if (free_w < 0 || free_h < 0 || cell_w < 4 || cell_h < 4) throw std::invalid_argument("strand atlas cells are under 4 px");

    StrandAtlasPlan plan;
    plan.width = o.width;
    plan.height = o.height;
    plan.padding_px = o.padding_px;
    plan.seed = o.seed;
    plan.root_fade = o.root_fade;
    plan.root_colour = o.root_colour;
    plan.tip_colour = o.tip_colour;
    plan.dilation_px = o.dilation_px;
    for (std::uint32_t i = 0; i < o.slots; ++i) {
        const std::uint32_t c = i % cols, r = i / cols;
        plan.slots.push_back({static_cast<std::uint32_t>(o.padding_px + c * (cell_w + o.padding_px)),
                              static_cast<std::uint32_t>(o.padding_px + r * (cell_h + o.padding_px)),
                              static_cast<std::uint32_t>(cell_w), static_cast<std::uint32_t>(cell_h)});
    }

    // The anti-aliased footprint reaches half width + 0.5 px; 1.5 px of margin keeps it one texel inside the slot.
    const double root_half = 0.5 * o.root_width_px;
    const double margin = root_half + 1.5;
    for (std::uint32_t i = 0; i < o.slots; ++i) {
        const StrandAtlasRect& rect = plan.slots[i];
        if (rect.width <= 2.0 * margin || rect.height <= 2.0 * margin + 1.0)
            throw std::invalid_argument("strand atlas slot is too small for the strand width");
        const std::uint32_t count = o.slot_strands.empty() ? o.strands_per_slot : o.slot_strands[i];
        std::uint64_t state = o.seed ^ (0xD1B54A32D192ED03ull * (static_cast<std::uint64_t>(i) + 1));
        for (std::uint32_t k = 0; k < count; ++k) {
            AtlasStrand s;
            s.slot = i;
            const double x0 = 0.5 + (2.0 * unit_draw(state) - 1.0) * 0.5 * o.spread;
            const double start = unit_draw(state) * o.root_stagger;
            const double end = 1.0 - unit_draw(state) * o.tip_stop;
            const double drift = normal_draw(state) * o.drift;
            const double frequency = 20.0 + 25.0 * unit_draw(state);
            const double phase = 6.0 * unit_draw(state);
            s.depth = unit_draw(state);
            s.id = static_cast<double>(1 + splitmix64(state) % 255) / 255.0;
            s.tone = 1.0 + o.tone_jitter * (2.0 * unit_draw(state) - 1.0);
            for (std::uint32_t j = 0; j < o.points_per_strand; ++j) {
                const double t = lerp(start, end, static_cast<double>(j) / (o.points_per_strand - 1));
                const double half = root_half * lerp(1.0, o.tip_width_fraction, t);
                const double xf = 0.5 + (x0 - 0.5) * (1.0 - o.clump_narrowing * t) + drift * 0.5 * std::pow(t, 1.5) +
                                  o.wave * std::sin(t * frequency + phase);
                const double lo = rect.x + half + 1.5, hi = rect.x + rect.width - half - 1.5;
                const double x = std::clamp(rect.x + xf * rect.width, lo, hi);
                const double y = rect.y + margin + t * (rect.height - 2.0 * margin);
                s.points_px.push_back({x, y});
                s.half_width_px.push_back(half);
                s.slot_t.push_back((y - rect.y) / rect.height);
            }
            plan.strands.push_back(std::move(s));
        }
    }
    return plan;
}

std::vector<AtlasSlot> strand_atlas_uv_slots(const StrandAtlasPlan& plan) {
    std::vector<AtlasSlot> out;
    for (const StrandAtlasRect& r : plan.slots)
        out.push_back({static_cast<double>(r.x) / plan.width, static_cast<double>(r.x + r.width) / plan.width,
                       1.0 - static_cast<double>(r.y) / plan.height, 1.0 - static_cast<double>(r.y + r.height) / plan.height});
    return out;
}

StrandAtlasImage rasterize_strand_atlas(const StrandAtlasPlan& plan) {
    validate_plan(plan);
    const std::size_t w = plan.width, h = plan.height, n = w * h;
    StrandAtlasImage img;
    img.width = plan.width;
    img.height = plan.height;
    img.opacity.assign(n, 0.0f);
    img.depth.assign(n, 0.0f);
    img.id.assign(n, 0.0f);
    img.root_tip.assign(n, 0.0f);
    img.strand_touches_border.assign(plan.strands.size(), 0);
    std::vector<double> alpha(n, 0.0), colour(3 * n, 0.0), depth(n, 0.0), root_tip(n, 0.0); // premultiplied

    std::vector<std::size_t> order(plan.strands.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return plan.strands[a].depth < plan.strands[b].depth; });

    std::vector<double> cov, tpar;
    for (std::size_t si : order) {
        const AtlasStrand& s = plan.strands[si];
        const StrandAtlasRect& rect = plan.slots[s.slot];
        double min_x = s.points_px[0].x, max_x = min_x, min_y = s.points_px[0].y, max_y = min_y, max_r = 0.0;
        for (std::size_t k = 0; k < s.points_px.size(); ++k) {
            min_x = std::min(min_x, s.points_px[k].x);
            max_x = std::max(max_x, s.points_px[k].x);
            min_y = std::min(min_y, s.points_px[k].y);
            max_y = std::max(max_y, s.points_px[k].y);
            max_r = std::max(max_r, s.half_width_px[k]);
        }
        const double reach = max_r + 1.0;
        const auto bx0 = static_cast<std::int64_t>(std::max(0.0, std::floor(min_x - reach)));
        const auto by0 = static_cast<std::int64_t>(std::max(0.0, std::floor(min_y - reach)));
        const auto bx1 = static_cast<std::int64_t>(std::min(static_cast<double>(w), std::ceil(max_x + reach)));
        const auto by1 = static_cast<std::int64_t>(std::min(static_cast<double>(h), std::ceil(max_y + reach)));
        if (bx0 >= bx1 || by0 >= by1) continue;
        const std::size_t bw = static_cast<std::size_t>(bx1 - bx0), bh = static_cast<std::size_t>(by1 - by0);
        cov.assign(bw * bh, 0.0);
        tpar.assign(bw * bh, 0.0);
        for (std::size_t k = 0; k + 1 < s.points_px.size(); ++k) {
            const Vec2 a = s.points_px[k], b = s.points_px[k + 1];
            const double ra = s.half_width_px[k], rb = s.half_width_px[k + 1];
            const double sr = std::max(ra, rb) + 1.0;
            const auto x0 = std::max(bx0, static_cast<std::int64_t>(std::floor(std::min(a.x, b.x) - sr)));
            const auto x1 = std::min(bx1, static_cast<std::int64_t>(std::ceil(std::max(a.x, b.x) + sr)));
            const auto y0 = std::max(by0, static_cast<std::int64_t>(std::floor(std::min(a.y, b.y) - sr)));
            const auto y1 = std::min(by1, static_cast<std::int64_t>(std::ceil(std::max(a.y, b.y) + sr)));
            const double ex = b.x - a.x, ey = b.y - a.y, len2 = ex * ex + ey * ey;
            for (std::int64_t py = y0; py < y1; ++py) {
                for (std::int64_t px = x0; px < x1; ++px) {
                    const double cx = px + 0.5, cy = py + 0.5;
                    const double u = len2 > 0.0 ? std::clamp(((cx - a.x) * ex + (cy - a.y) * ey) / len2, 0.0, 1.0) : 0.0;
                    const double dx = cx - (a.x + u * ex), dy = cy - (a.y + u * ey);
                    const double c = std::clamp(lerp(ra, rb, u) + 0.5 - std::sqrt(dx * dx + dy * dy), 0.0, 1.0);
                    const std::size_t li = static_cast<std::size_t>(py - by0) * bw + static_cast<std::size_t>(px - bx0);
                    if (c > cov[li]) {
                        cov[li] = c;
                        tpar[li] = lerp(s.slot_t[k], s.slot_t[k + 1], u);
                    }
                }
            }
        }
        const double fade_px = plan.root_fade * rect.height;
        for (std::size_t ly = 0; ly < bh; ++ly) {
            for (std::size_t lx = 0; lx < bw; ++lx) {
                const double c = cov[ly * bw + lx];
                if (c <= 0.0) continue;
                const std::size_t px = lx + static_cast<std::size_t>(bx0), py = ly + static_cast<std::size_t>(by0);
                const bool interior = px > rect.x && px + 1 < static_cast<std::size_t>(rect.x) + rect.width && py > rect.y &&
                                      py + 1 < static_cast<std::size_t>(rect.y) + rect.height;
                if (!interior) img.strand_touches_border[si] = 1;
                const double from_root = static_cast<double>(py) + 0.5 - rect.y;
                const double fade = fade_px > 0.0 ? std::pow(std::clamp(from_root / fade_px, 0.0, 1.0), 0.7) : 1.0;
                const double a = c * fade;
                if (a <= 0.0) continue;
                const double t = tpar[ly * bw + lx];
                const std::size_t i = py * w + px;
                for (int ch = 0; ch < 3; ++ch) {
                    const double col = std::clamp(lerp(plan.root_colour[ch], plan.tip_colour[ch], std::clamp(t, 0.0, 1.0)) * s.tone, 0.0, 1.0);
                    colour[3 * i + ch] = a * col + colour[3 * i + ch] * (1.0 - a);
                }
                depth[i] = a * s.depth + depth[i] * (1.0 - a);
                root_tip[i] = a * std::clamp(1.0 - t, 0.0, 1.0) + root_tip[i] * (1.0 - a);
                alpha[i] = a + alpha[i] * (1.0 - a);
                if (a >= 0.5) img.id[i] = static_cast<float>(s.id);
            }
        }
    }

    // Straight colour where covered, then carried outward ring by ring (mean of the already filled 8-neighbours).
    std::vector<double> straight(3 * n, 0.0);
    std::vector<char> filled(n, 0);
    std::vector<std::size_t> frontier;
    for (std::size_t i = 0; i < n; ++i) {
        img.opacity[i] = static_cast<float>(alpha[i]);
        img.depth[i] = static_cast<float>(depth[i]);
        img.root_tip[i] = static_cast<float>(root_tip[i]);
        if (alpha[i] > 0.0) {
            for (int ch = 0; ch < 3; ++ch) straight[3 * i + ch] = std::clamp(colour[3 * i + ch] / alpha[i], 0.0, 1.0);
            filled[i] = 1;
            frontier.push_back(i);
        }
    }
    std::vector<char> queued(n, 0);
    for (std::uint32_t ring = 0; ring < plan.dilation_px && !frontier.empty(); ++ring) {
        std::vector<std::size_t> candidates;
        for (std::size_t i : frontier) {
            const std::size_t x = i % w, y = i / w;
            for (std::size_t ny = y > 0 ? y - 1 : 0; ny <= std::min(y + 1, h - 1); ++ny)
                for (std::size_t nx = x > 0 ? x - 1 : 0; nx <= std::min(x + 1, w - 1); ++nx) {
                    const std::size_t j = ny * w + nx;
                    if (!filled[j] && !queued[j]) {
                        queued[j] = 1;
                        candidates.push_back(j);
                    }
                }
        }
        std::vector<double> values(3 * candidates.size(), 0.0);
        for (std::size_t c = 0; c < candidates.size(); ++c) {
            const std::size_t x = candidates[c] % w, y = candidates[c] / w;
            int count = 0;
            for (std::size_t ny = y > 0 ? y - 1 : 0; ny <= std::min(y + 1, h - 1); ++ny)
                for (std::size_t nx = x > 0 ? x - 1 : 0; nx <= std::min(x + 1, w - 1); ++nx) {
                    const std::size_t j = ny * w + nx;
                    if (!filled[j]) continue;
                    ++count;
                    for (int ch = 0; ch < 3; ++ch) values[3 * c + ch] += straight[3 * j + ch];
                }
            for (int ch = 0; ch < 3; ++ch) values[3 * c + ch] /= count;
        }
        for (std::size_t c = 0; c < candidates.size(); ++c) {
            filled[candidates[c]] = 1;
            for (int ch = 0; ch < 3; ++ch) straight[3 * candidates[c] + ch] = values[3 * c + ch];
        }
        frontier = std::move(candidates);
    }
    img.base_color.resize(3 * n);
    for (std::size_t i = 0; i < 3 * n; ++i) img.base_color[i] = static_cast<float>(straight[i]);
    return img;
}

StrandAtlasDiagnostics diagnose_strand_atlas(const StrandAtlasPlan& plan, const StrandAtlasImage& image,
                                             const StrandAtlasDiagnosticOptions& options) {
    validate_plan(plan);
    const std::size_t w = plan.width, h = plan.height;
    if (image.width != plan.width || image.height != plan.height || image.opacity.size() != w * h ||
        image.strand_touches_border.size() != plan.strands.size())
        throw std::invalid_argument("strand atlas image does not match its plan");
    if (!(options.transparent_threshold >= 0.0 && options.opaque_threshold > 0.0 && options.opaque_threshold <= 1.0))
        throw std::invalid_argument("strand atlas diagnostic thresholds out of range");

    StrandAtlasDiagnostics out;
    std::vector<char> in_slot(w * h, 0);
    for (std::uint32_t si = 0; si < plan.slots.size(); ++si) {
        const StrandAtlasRect& r = plan.slots[si];
        StrandAtlasSlotDiagnostic d;
        d.slot = si;
        double sum = 0.0;
        std::uint64_t opaque = 0;
        for (std::size_t y = r.y; y < static_cast<std::size_t>(r.y) + r.height; ++y)
            for (std::size_t x = r.x; x < static_cast<std::size_t>(r.x) + r.width; ++x) {
                const double a = image.opacity[y * w + x];
                in_slot[y * w + x] = 1;
                sum += a;
                opaque += a >= options.opaque_threshold ? 1 : 0;
                d.max_opacity = std::max(d.max_opacity, a);
                const bool ring = x == r.x || y == r.y || x + 1 == static_cast<std::size_t>(r.x) + r.width ||
                                  y + 1 == static_cast<std::size_t>(r.y) + r.height;
                if (ring && a > 0.0) ++d.border_texels;
            }
        const double area = static_cast<double>(r.width) * r.height;
        d.coverage = sum / area;
        d.opaque_fraction = static_cast<double>(opaque) / area;
        d.transparent = d.max_opacity <= options.transparent_threshold;
        out.slots.push_back(std::move(d));
    }
    for (std::size_t k = 0; k < plan.strands.size(); ++k) {
        ++out.slots[plan.strands[k].slot].strands;
        if (image.strand_touches_border[k]) out.slots[plan.strands[k].slot].touching_strands.push_back(k);
    }
    double total = 0.0;
    for (std::size_t i = 0; i < w * h; ++i) {
        total += image.opacity[i];
        if (!in_slot[i] && image.opacity[i] > 0.0f) ++out.padding_texels;
    }
    out.coverage = total / static_cast<double>(w * h);
    for (const StrandAtlasSlotDiagnostic& d : out.slots) {
        if (d.transparent) out.transparent_slots.push_back(d.slot);
        if (d.border_texels > 0 || !d.touching_strands.empty()) out.bleeding_slots.push_back(d.slot);
    }
    return out;
}

namespace {

// PNG bytes of interleaved samples in [0, 1] (1 grey, 3 RGB or 4 RGBA channels), quantised round(clamp(v) * top).
std::string encode_png(std::uint32_t width, std::uint32_t height, int channels, int bit_depth, const std::vector<float>& values,
                       const std::string& what) {
    const std::size_t count = static_cast<std::size_t>(width) * height * channels;
    if (values.size() != count) throw std::invalid_argument("strand atlas map size does not match the image");
    std::unique_ptr<spng_ctx, decltype(&spng_ctx_free)> ctx(spng_ctx_new(SPNG_CTX_ENCODER), spng_ctx_free);
    if (!ctx) throw std::runtime_error("spng: cannot create encoder");
    spng_ihdr ihdr{};
    ihdr.width = width;
    ihdr.height = height;
    ihdr.bit_depth = static_cast<std::uint8_t>(bit_depth);
    ihdr.color_type = static_cast<std::uint8_t>(channels == 4   ? SPNG_COLOR_TYPE_TRUECOLOR_ALPHA
                                                : channels == 3 ? SPNG_COLOR_TYPE_TRUECOLOR
                                                                : SPNG_COLOR_TYPE_GRAYSCALE);
    int err = spng_set_option(ctx.get(), SPNG_ENCODE_TO_BUFFER, 1);
    if (!err) err = spng_set_ihdr(ctx.get(), &ihdr);
    const double top = bit_depth == 16 ? 65535.0 : 255.0;
    auto quantise = [&](float v) { return std::lround(std::clamp(static_cast<double>(v), 0.0, 1.0) * top); };
    if (bit_depth == 16) {
        // SPNG_FMT_PNG takes 16-bit samples in host byte order and stores them big-endian, as PNG requires.
        std::vector<std::uint16_t> samples(count);
        for (std::size_t i = 0; i < count; ++i) samples[i] = static_cast<std::uint16_t>(quantise(values[i]));
        if (!err) err = spng_encode_image(ctx.get(), samples.data(), count * sizeof(std::uint16_t), SPNG_FMT_PNG, SPNG_ENCODE_FINALIZE);
    } else {
        std::vector<std::uint8_t> samples(count);
        for (std::size_t i = 0; i < count; ++i) samples[i] = static_cast<std::uint8_t>(quantise(values[i]));
        if (!err) err = spng_encode_image(ctx.get(), samples.data(), count, SPNG_FMT_PNG, SPNG_ENCODE_FINALIZE);
    }
    if (err) throw std::runtime_error(std::string("spng: ") + spng_strerror(err) + " writing " + what);
    std::size_t size = 0;
    std::unique_ptr<void, decltype(&std::free)> buffer(spng_get_png_buffer(ctx.get(), &size, &err), std::free);
    if (!buffer || err) throw std::runtime_error(std::string("spng: ") + spng_strerror(err) + " writing " + what);
    return std::string(static_cast<const char*>(buffer.get()), size);
}

void write_png(const std::filesystem::path& path, std::uint32_t width, std::uint32_t height, int channels, int bit_depth,
               const std::vector<float>& values) {
    const std::string bytes = encode_png(width, height, channels, bit_depth, values, path.string());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.close();
    if (!out) throw std::runtime_error("cannot write " + path.string());
}

} // namespace

std::vector<std::filesystem::path> write_strand_atlas_png(const StrandAtlasImage& image, const std::filesystem::path& prefix,
                                                          int bit_depth) {
    if (bit_depth != 8 && bit_depth != 16) throw std::invalid_argument("strand atlas PNG bit depth must be 8 or 16");
    const auto base = prefix.filename().string();
    std::vector<std::filesystem::path> paths;
    const std::pair<const char*, const std::vector<float>*> maps[] = {
        {"_BaseColor.png", &image.base_color}, {"_Opacity.png", &image.opacity}, {"_Depth.png", &image.depth},
        {"_ID.png", &image.id}, {"_RootTip.png", &image.root_tip}};
    for (const auto& [suffix, data] : maps) {
        const auto path = prefix.parent_path() / (base + suffix);
        write_png(path, image.width, image.height, data == &image.base_color ? 3 : 1, bit_depth, *data);
        paths.push_back(path);
    }
    return paths;
}

std::string strand_atlas_slots_to_json(const StrandAtlasPlan& plan) {
    using nlohmann::json;
    std::vector<std::size_t> counts(plan.slots.size(), 0);
    for (const AtlasStrand& s : plan.strands)
        if (s.slot < counts.size()) ++counts[s.slot];
    const std::vector<AtlasSlot> uv = strand_atlas_uv_slots(plan);
    json slots = json::array();
    for (std::size_t i = 0; i < plan.slots.size(); ++i) {
        const StrandAtlasRect& r = plan.slots[i];
        slots.push_back({{"id", i}, {"x", r.x}, {"y", r.y}, {"width", r.width}, {"height", r.height},
                         {"u_min", uv[i].u_min}, {"u_max", uv[i].u_max}, {"root_v", uv[i].root_v}, {"tip_v", uv[i].tip_v},
                         {"strands", counts[i]}});
    }
    json j{{"schema", "uzasset.hair_atlas/1"}, {"width", plan.width}, {"height", plan.height},
           {"padding_px", plan.padding_px}, {"seed", plan.seed}, {"root_edge", "top"}, {"v_axis", "up"},
           {"maps", {"BaseColor", "Opacity", "Depth", "ID", "RootTip"}}, {"slots", std::move(slots)}};
    return j.dump(2);
}

std::string strand_atlas_diagnostics_to_json(const StrandAtlasDiagnostics& d) {
    using nlohmann::json;
    json slots = json::array();
    for (const StrandAtlasSlotDiagnostic& s : d.slots)
        slots.push_back({{"slot", s.slot}, {"strands", s.strands}, {"coverage", s.coverage}, {"opaque_fraction", s.opaque_fraction},
                         {"max_opacity", s.max_opacity}, {"transparent", s.transparent}, {"border_texels", s.border_texels},
                         {"touching_strands", s.touching_strands}});
    json j{{"schema", "uzasset.hair_atlas_diagnostics/1"}, {"coverage", d.coverage}, {"padding_texels", d.padding_texels},
           {"transparent_slots", d.transparent_slots}, {"bleeding_slots", d.bleeding_slots}, {"slots", std::move(slots)}};
    return j.dump(2);
}

// ---- card delivery ----

std::string encode_strand_atlas_rgba_png(const StrandAtlasImage& image) {
    const std::size_t texels = static_cast<std::size_t>(image.width) * image.height;
    if (texels == 0 || image.base_color.size() != texels * 3 || image.opacity.size() != texels)
        throw std::invalid_argument("strand atlas image maps do not match its size");
    std::vector<float> rgba(texels * 4);
    for (std::size_t i = 0; i < texels; ++i) {
        for (std::size_t c = 0; c < 3; ++c) rgba[i * 4 + c] = image.base_color[i * 3 + c];
        rgba[i * 4 + 3] = image.opacity[i];
    }
    std::string bytes = encode_png(image.width, image.height, 4, 8, rgba, "the RGBA strand atlas");
    const PngInfo info = inspect_png(bytes);
    check_png_role(info, TextureRole::base_color, AlphaMode::mask, "RGBA strand atlas");
    if (info.width != image.width || info.height != image.height || info.color_type != 6)
        throw std::runtime_error("RGBA strand atlas PNG does not describe the image");
    return bytes;
}

std::vector<std::array<Vec3, 3>> hair_card_corner_normals(const IndexedMesh& mesh) {
    std::vector<Vec3> sum(mesh.positions.size(), Vec3{});
    for (const auto& t : mesh.triangles) {
        for (const auto v : t)
            if (v >= mesh.positions.size()) throw std::invalid_argument("hair card triangle index out of range");
        const Vec3 a = mesh.positions[t[0]], b = mesh.positions[t[1]], c = mesh.positions[t[2]];
        const Vec3 e1{b.x - a.x, b.y - a.y, b.z - a.z}, e2{c.x - a.x, c.y - a.y, c.z - a.z};
        const Vec3 n{e1.y * e2.z - e1.z * e2.y, e1.z * e2.x - e1.x * e2.z, e1.x * e2.y - e1.y * e2.x};
        for (const auto v : t) sum[v] = {sum[v].x + n.x, sum[v].y + n.y, sum[v].z + n.z};
    }
    std::vector<std::array<Vec3, 3>> corners;
    corners.reserve(mesh.triangles.size());
    for (const auto& t : mesh.triangles) {
        std::array<Vec3, 3> c{};
        for (int k = 0; k < 3; ++k) {
            const Vec3 n = sum[t[k]];
            const double length = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
            if (!(length > 0.0) || !std::isfinite(length)) throw std::invalid_argument("A hair card has a vertex without area");
            c[k] = {n.x / length, n.y / length, n.z / length};
        }
        corners.push_back(c);
    }
    return corners;
}

GlbWriteOptions hair_card_glb_options(const HairCards& cards, const StrandAtlasPlan& plan, std::string base_color_rgba_png,
                                      const HairCardGlbOptions& options) {
    if (!(options.alpha_cutoff > 0.0 && options.alpha_cutoff < 1.0))
        throw std::invalid_argument("hair card alpha cutoff must be in (0, 1)");
    if (options.material_name.empty()) throw std::invalid_argument("hair card material needs a name");
    const IndexedMesh& mesh = cards.mesh;
    if (mesh.triangles.empty() || cards.cards.empty()) throw std::invalid_argument("no hair cards to deliver");
    if (!mesh.corner_uv || mesh.corner_uv->size() != mesh.triangles.size())
        throw std::invalid_argument("hair cards without corner UVs cannot carry the strand atlas");
    if (mesh.material_domain.size() != mesh.triangles.size())
        throw std::invalid_argument("hair card material domains do not match the triangles");
    for (const std::uint32_t d : mesh.material_domain)
        if (d != 0) throw std::invalid_argument("hair cards must use material domain 0, the single atlas material");
    const std::vector<AtlasSlot> slots = strand_atlas_uv_slots(plan);
    constexpr double kUvTolerance = 1e-12;
    for (std::size_t k = 0; k < cards.cards.size(); ++k) {
        const HairCardRecord& r = cards.cards[k];
        if (r.slot >= slots.size())
            throw std::invalid_argument("hair card " + std::to_string(k) + " uses slot " + std::to_string(r.slot) +
                                        ", which the atlas does not have");
        if (static_cast<std::uint64_t>(r.first_triangle) + r.triangle_count > mesh.triangles.size())
            throw std::invalid_argument("hair card records do not match the mesh");
        const AtlasSlot& s = slots[r.slot];
        const double v_lo = std::min(s.root_v, s.tip_v), v_hi = std::max(s.root_v, s.tip_v);
        for (std::uint32_t t = r.first_triangle; t < r.first_triangle + r.triangle_count; ++t)
            for (const Vec2& uv : (*mesh.corner_uv)[t])
                if (!(uv.x >= s.u_min - kUvTolerance && uv.x <= s.u_max + kUvTolerance && uv.y >= v_lo - kUvTolerance &&
                      uv.y <= v_hi + kUvTolerance))
                    throw std::invalid_argument("hair card " + std::to_string(k) + " has a UV outside atlas slot " +
                                                std::to_string(r.slot));
    }
    const PngInfo info = inspect_png(base_color_rgba_png);
    check_png_role(info, TextureRole::base_color, AlphaMode::mask, "hair card base colour");
    if (info.color_type != 6 || info.width != plan.width || info.height != plan.height)
        throw std::invalid_argument("hair card base colour must be the RGBA atlas of the plan's size");

    GlbWriteOptions w;
    w.basis = SourceBasis::gltf_y_up;
    w.normals = NormalMode::provided;
    w.corner_normals = hair_card_corner_normals(mesh);
    w.tangents = true;
    w.mesh_name = options.mesh_name;
    GlbMaterial m;
    m.name = options.material_name;
    m.metallic_factor = 0.0;
    m.roughness_factor = 1.0;
    m.alpha_mode = AlphaMode::mask;
    m.alpha_cutoff = options.alpha_cutoff;
    m.double_sided = true;
    m.base_color_png = std::move(base_color_rgba_png);
    w.materials = {std::move(m)};
    return w;
}

// ---- card LOD ----

double hair_strand_card_area(const HairStrand& s) {
    if (s.points.size() < 2) throw std::invalid_argument("hair strand needs at least two points");
    if (!(std::isfinite(s.root_width_m) && std::isfinite(s.tip_width_m) && s.root_width_m >= 0.0 && s.tip_width_m >= 0.0))
        throw std::invalid_argument("hair strand widths must be finite and >= 0");
    if (!in_unit(s.root_taper_fraction) || !in_unit(s.root_taper_start) || !(s.cut_fraction > 0.0 && s.cut_fraction <= 1.0))
        throw std::invalid_argument("hair strand taper or cut out of range");
    double length = 0.0;
    for (std::size_t k = 1; k < s.points.size(); ++k) {
        const Vec3 a = s.points[k - 1], b = s.points[k];
        length += std::sqrt((b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y) + (b.z - a.z) * (b.z - a.z));
    }
    if (!std::isfinite(length)) throw std::invalid_argument("hair strand point is not finite");
    // Same width law as build_hair_cards: taper ramp (piecewise linear) times the root-to-tip lerp, over t = s / length.
    auto width = [&](double t) {
        const double taper = s.root_taper_fraction > 0.0
            ? s.root_taper_start + (1.0 - s.root_taper_start) * std::min(1.0, t / s.root_taper_fraction) : 1.0;
        return taper * lerp(s.root_width_m, s.tip_width_m, t);
    };
    const double cut = s.cut_fraction;
    const double m = s.root_taper_fraction > 0.0 ? std::min(s.root_taper_fraction, cut) : 0.0;
    // Quadratic on [0, m] (Simpson is exact), linear on [m, cut] (trapezoid is exact).
    const double ramp = m > 0.0 ? m / 6.0 * (width(0.0) + 4.0 * width(0.5 * m) + width(m)) : 0.0;
    const double rest = 0.5 * (cut - m) * (width(m) + width(cut));
    return length * (ramp + rest);
}

HairCardLod reduce_hair_cards(const HairCurveSet& curves, const HairCardLodOptions& options) {
    if (!(options.card_ratio > 0.0 && options.card_ratio <= 1.0)) throw std::invalid_argument("hair LOD card_ratio must be in (0, 1]");
    if (!(options.segment_ratio > 0.0 && options.segment_ratio <= 1.0)) throw std::invalid_argument("hair LOD segment_ratio must be in (0, 1]");
    if (options.source_segments < 1) throw std::invalid_argument("hair LOD source_segments must be >= 1");

    std::vector<double> area(curves.strands.size()), length(curves.strands.size());
    std::map<std::string, std::vector<std::size_t>> groups;
    for (std::size_t i = 0; i < curves.strands.size(); ++i) {
        const HairStrand& s = curves.strands[i];
        area[i] = hair_strand_card_area(s);
        double l = 0.0;
        for (std::size_t k = 1; k < s.points.size(); ++k) {
            const Vec3 a = s.points[k - 1], b = s.points[k];
            l += std::sqrt((b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y) + (b.z - a.z) * (b.z - a.z));
        }
        length[i] = l * s.cut_fraction;
        groups[s.group].push_back(i);
    }

    HairCardLod lod;
    lod.segments = static_cast<std::uint32_t>(std::max<long long>(1, std::llround(options.segment_ratio * options.source_segments)));
    lod.curves.atlas_slots = curves.atlas_slots;
    std::vector<std::pair<std::size_t, double>> kept; // source index, widen factor
    for (const auto& [name, members] : groups) {
        const std::size_t n = members.size();
        const std::size_t k = std::min<std::size_t>(n, static_cast<std::size_t>(std::max<long long>(1, std::llround(options.card_ratio * n))));
        HairCardLodGroup& g = lod.groups[name];
        g.cards_before = n;
        g.cards_after = k;
        for (std::size_t b = 0; b < k; ++b) {
            const std::size_t first = b * n / k, last = (b + 1) * n / k;
            std::size_t best = members[first];
            double bucket = 0.0;
            for (std::size_t m = first; m < last; ++m) {
                const std::size_t i = members[m];
                bucket += area[i];
                if (area[i] > area[best] || (area[i] == area[best] && length[i] > length[best])) best = i;
            }
            kept.push_back({best, area[best] > 0.0 ? bucket / area[best] : 1.0});
        }
        for (std::size_t i : members) g.area_before_m2 += area[i];
    }
    std::sort(kept.begin(), kept.end());
    for (const auto& [index, factor] : kept) {
        HairStrand s = curves.strands[index];
        s.root_width_m *= factor;
        s.tip_width_m *= factor;
        const double a = hair_strand_card_area(s);
        lod.groups[s.group].area_after_m2 += a;
        lod.area_after_m2 += a;
        lod.kept.push_back(index);
        lod.widen.push_back(factor);
        lod.curves.strands.push_back(std::move(s));
    }
    for (const auto& [name, g] : lod.groups) lod.area_before_m2 += g.area_before_m2;
    return lod;
}

std::string hair_card_lod_to_json(const HairCardLod& lod) {
    using nlohmann::json;
    json groups = json::object();
    for (const auto& [name, g] : lod.groups)
        groups[name] = {{"cards_before", g.cards_before}, {"cards_after", g.cards_after},
                        {"area_before_m2", g.area_before_m2}, {"area_after_m2", g.area_after_m2}};
    json j{{"schema", "uzasset.hair_card_lod/1"}, {"units", "m"}, {"segments", lod.segments}, {"kept", lod.kept},
           {"widen", lod.widen}, {"area_before_m2", lod.area_before_m2}, {"area_after_m2", lod.area_after_m2},
           {"groups", std::move(groups)}};
    return j.dump(2);
}

// ---- per-card alpha ----

HairCardAlphaDiagnostics diagnose_card_alpha(const HairCards& cards, const StrandAtlasPlan& plan, const StrandAtlasImage& image,
                                             const HairCardAlphaOptions& options) {
    validate_plan(plan);
    const std::size_t w = plan.width, h = plan.height;
    if (image.width != plan.width || image.height != plan.height || image.opacity.size() != w * h)
        throw std::invalid_argument("strand atlas image does not match its plan");
    if (!(options.opaque_threshold > 0.0 && options.opaque_threshold <= 1.0) ||
        !(options.min_mean_opacity >= 0.0 && options.min_mean_opacity <= 1.0))
        throw std::invalid_argument("card alpha thresholds out of range");
    if (!cards.mesh.corner_uv || cards.mesh.corner_uv->size() != cards.mesh.triangles.size())
        throw std::invalid_argument("hair cards need one UV per triangle corner");
    for (const HairCardRecord& rec : cards.cards)
        if (static_cast<std::size_t>(rec.first_triangle) + rec.triangle_count > cards.mesh.triangles.size())
            throw std::invalid_argument("hair card record does not match its mesh");

    std::vector<char> in_slot(w * h, 0);
    for (const StrandAtlasRect& r : plan.slots)
        for (std::size_t y = r.y; y < static_cast<std::size_t>(r.y) + r.height; ++y)
            for (std::size_t x = r.x; x < static_cast<std::size_t>(r.x) + r.width; ++x) in_slot[y * w + x] = 1;

    HairCardAlphaDiagnostics out;
    out.opaque_threshold = options.opaque_threshold;
    out.min_mean_opacity = options.min_mean_opacity;
    for (std::size_t c = 0; c < cards.cards.size(); ++c) {
        const HairCardRecord& rec = cards.cards[c];
        // Card triangles in pixel coordinates (x right, y down).
        std::vector<std::array<Vec2, 3>> tris;
        double lo_x = std::numeric_limits<double>::infinity(), lo_y = lo_x, hi_x = -lo_x, hi_y = -lo_x;
        for (std::uint32_t k = 0; k < rec.triangle_count; ++k) {
            const auto& uv = (*cards.mesh.corner_uv)[rec.first_triangle + k];
            std::array<Vec2, 3> t{};
            for (int i = 0; i < 3; ++i) {
                if (!std::isfinite(uv[i].x) || !std::isfinite(uv[i].y)) throw std::invalid_argument("hair card UV is not finite");
                t[i] = {uv[i].x * static_cast<double>(w), (1.0 - uv[i].y) * static_cast<double>(h)};
                lo_x = std::min(lo_x, t[i].x);
                hi_x = std::max(hi_x, t[i].x);
                lo_y = std::min(lo_y, t[i].y);
                hi_y = std::max(hi_y, t[i].y);
            }
            tris.push_back(t);
        }
        HairCardAlpha a;
        a.card = c;
        // Texel centres x + 0.5 inside [lo, hi], clipped to the image.
        const long long x0 = std::max(0LL, static_cast<long long>(std::ceil(lo_x - 0.5)));
        const long long x1 = std::min(static_cast<long long>(w) - 1, static_cast<long long>(std::floor(hi_x - 0.5)));
        const long long y0 = std::max(0LL, static_cast<long long>(std::ceil(lo_y - 0.5)));
        const long long y1 = std::min(static_cast<long long>(h) - 1, static_cast<long long>(std::floor(hi_y - 0.5)));
        double sum = 0.0;
        std::uint64_t opaque = 0;
        for (long long y = y0; y <= y1; ++y)
            for (long long x = x0; x <= x1; ++x) {
                const Vec2 p{static_cast<double>(x) + 0.5, static_cast<double>(y) + 0.5};
                bool inside = false;
                for (const auto& t : tris) {
                    const double d1 = (t[1].x - t[0].x) * (p.y - t[0].y) - (t[1].y - t[0].y) * (p.x - t[0].x);
                    const double d2 = (t[2].x - t[1].x) * (p.y - t[1].y) - (t[2].y - t[1].y) * (p.x - t[1].x);
                    const double d3 = (t[0].x - t[2].x) * (p.y - t[2].y) - (t[0].y - t[2].y) * (p.x - t[2].x);
                    const bool negative = d1 < 0.0 || d2 < 0.0 || d3 < 0.0;
                    const bool positive = d1 > 0.0 || d2 > 0.0 || d3 > 0.0;
                    const bool degenerate = d1 == 0.0 && d2 == 0.0 && d3 == 0.0;
                    if (!(negative && positive) && !degenerate) {
                        inside = true;
                        break;
                    }
                }
                if (!inside) continue;
                const std::size_t i = static_cast<std::size_t>(y) * w + static_cast<std::size_t>(x);
                ++a.texels;
                a.padding_texels += in_slot[i] ? 0 : 1;
                sum += image.opacity[i];
                opaque += image.opacity[i] >= options.opaque_threshold ? 1 : 0;
            }
        if (a.texels > 0) {
            a.mean_opacity = sum / static_cast<double>(a.texels);
            a.opaque_fraction = static_cast<double>(opaque) / static_cast<double>(a.texels);
        }
        a.empty = a.texels == 0 || a.mean_opacity < options.min_mean_opacity;
        if (a.empty) out.empty_cards.push_back(c);
        if (a.padding_texels > 0) out.padding_cards.push_back(c);
        out.cards.push_back(a);
    }
    return out;
}

std::string hair_card_alpha_to_json(const HairCardAlphaDiagnostics& diagnostics) {
    using nlohmann::json;
    json cards = json::array();
    for (const HairCardAlpha& a : diagnostics.cards)
        cards.push_back({{"card", a.card}, {"texels", a.texels}, {"padding_texels", a.padding_texels},
                         {"mean_opacity", a.mean_opacity}, {"opaque_fraction", a.opaque_fraction}, {"empty", a.empty}});
    json j{{"schema", "uzasset.hair_card_alpha/1"}, {"opaque_threshold", diagnostics.opaque_threshold},
           {"min_mean_opacity", diagnostics.min_mean_opacity}, {"empty_cards", diagnostics.empty_cards},
           {"padding_cards", diagnostics.padding_cards}, {"cards", std::move(cards)}};
    return j.dump(2);
}

// ---- engine delivery contracts ----

const std::vector<HairDeliveryFormat>& hair_delivery_formats() {
    static const std::vector<HairDeliveryFormat> formats = {
        {"hair_curves_json", "curves", true, "hair.lod",
         "The shared strand source (uzasset.hair_curves/1, metres): cards and a future groom are both derived from it; "
         "hair.cards, hair.cards_glb and hair.lod read it, hair.lod writes it.",
         {{"schema", "uzasset.hair_curves/1"}, {"units", "m"}, {"points_per_strand", ">= 2"}, {"source_bytes", "<= 67108864"}},
         ""},
        {"cards_glb", "cards", true, "hair.cards_glb",
         "Static hair cards as one glTF 2.0 binary: one double-sided MASK material whose base colour is the embedded straight "
         "8-bit RGBA strand atlas (opacity in alpha), card normals, MikkTSpace tangents and TEXCOORD_0; published only after "
         "the reimport verification passes.",
         {{"materials", "1"}, {"alpha_mode", "MASK"}, {"alpha_cutoff", "(0, 0.999]"}, {"double_sided", "true"},
          {"attributes", "POSITION, NORMAL, TANGENT, TEXCOORD_0"}, {"texture", "PNG RGBA 8-bit, straight alpha, embedded"},
          {"atlas_px", "16 to 8192 per side"}, {"atlas_slots", "1 to 256"}, {"segments_per_card", "1 to 256"},
          {"skin", "none (static cards)"}, {"lod", "one level per file; hair.lod reduces the curves for another build"}},
         ""},
        {"cards_glb_blend", "cards", false, "",
         "Cards with alpha BLEND and per-card sorting.", {},
         "not implemented: the toolbox writes MASK cards only; BLEND needs a sorting contract that is not defined"},
        {"cards_skinned_glb", "cards", true, "hair.cards_skinned_glb",
         "Hair cards skinned to the body's skeleton as one glTF 2.0 binary: the cards_glb material and attributes plus a skin; "
         "each card vertex carries the blended weights of its root attachment point on the body (rig.weights document), and "
         "the file is published only when the skin and material reimport verifications pass and every root stays attached "
         "without slipping in every pose of the pose set.",
         {{"materials", "1"}, {"alpha_mode", "MASK"}, {"alpha_cutoff", "(0, 0.999]"}, {"double_sided", "true"},
          {"attributes", "POSITION, NORMAL, TANGENT, TEXCOORD_0, JOINTS_0, WEIGHTS_0"},
          {"texture", "PNG RGBA 8-bit, straight alpha, embedded"}, {"influences", "up to 4 per vertex"},
          {"skin", "every skeleton bone a joint, inverse binds, the mesh node carries no transform"},
          {"motion", "linear blend skinning check over the pose set; no physics or simulation"}},
         ""},
        {"groom_alembic", "groom", false, "",
         "Groom strands from the curves source as Alembic curves for an engine groom import.", {},
         "not implemented: the toolbox has no Alembic writer; the curves source is kept for a later groom adapter"},
    };
    return formats;
}

const HairDeliveryFormat& require_hair_delivery_format(std::string_view id) {
    for (const HairDeliveryFormat& f : hair_delivery_formats()) {
        if (f.id != id) continue;
        if (!f.implemented) throw std::invalid_argument("hair delivery format " + f.id + " refused: " + f.refusal);
        return f;
    }
    throw std::invalid_argument("unknown hair delivery format: " + std::string(id));
}

std::string hair_delivery_contracts_json() {
    using nlohmann::json;
    json formats = json::array();
    for (const HairDeliveryFormat& f : hair_delivery_formats()) {
        json limits = json::object();
        for (const auto& [name, value] : f.limits) limits[name] = value;
        formats.push_back({{"id", f.id}, {"kind", f.kind}, {"status", f.implemented ? "implemented" : "not_implemented"},
                           {"operation", f.operation.empty() ? json(nullptr) : json(f.operation)},
                           {"description", f.description}, {"limits", std::move(limits)},
                           {"refusal", f.refusal.empty() ? json(nullptr) : json(f.refusal)}});
    }
    json j{{"schema", "uzasset.hair_delivery_contracts/1"},
           {"engine_import_verified", false},
           {"note", "Contracts of what the toolbox writes; no engine import is run or verified here."},
           {"formats", std::move(formats)}};
    return j.dump(2);
}

} // namespace uzasset
