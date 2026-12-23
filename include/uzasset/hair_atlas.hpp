#pragma once
// Strand atlas for hair cards, card LOD and atlas alpha diagnostics (phase24 items 1.2 to 1.4).
// The atlas is a set of slot rectangles in one texture; each slot holds a bundle of anti-aliased strands drawn from
// the root edge (top of the slot, the larger V) toward the tip edge (bottom), as Pipeline/generation/hair_atlas_blender.py
// does in Cycles. Slot i of the plan is AtlasSlot i of the cards (strand_atlas_uv_slots), so card slot ids match.
// Image coordinates: pixels, x to the right, y down, row 0 at the top of the PNG. UV: u = x / width, v = 1 - y / height.
#include "uzasset/gltf_write.hpp"
#include "uzasset/hair.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace uzasset {

struct StrandAtlasOptions {
    std::uint64_t seed{0};
    std::uint32_t width{2048}, height{2048};
    std::uint32_t slots{8};
    std::uint32_t columns{0};            // slots per row; 0 puts every slot in one row (vertical strips)
    std::uint32_t padding_px{16};        // gap between slots and between a slot and the texture border
    std::uint32_t strands_per_slot{40};
    std::vector<std::uint32_t> slot_strands; // when not empty: one strand count per slot, overriding strands_per_slot
    std::uint32_t points_per_strand{24};
    double root_width_px{3.0};           // strand width at the root edge of the slot
    double tip_width_fraction{0.3};      // width at the tip edge = root_width_px * this; linear in between
    double spread{0.95};                 // root positions across the slot, as a fraction of the slot width
    double root_stagger{0.14};           // roots start within this fraction of the slot length from the root edge
    double tip_stop{0.25};               // strands stop within this fraction of the slot length before the tip edge
    double clump_narrowing{0.55};        // the bundle narrows toward the tip by this fraction of its root spread
    double drift{0.15};                  // standard deviation of the sideways drift at the tip, fraction of half the slot width
    double wave{0.04};                   // amplitude of the strand wave, fraction of the slot width
    double root_fade{0.08};              // opacity fades in over this fraction of the slot length from the root edge
    std::array<double, 3> root_colour{0.25, 0.25, 0.25}; // BaseColor at the root edge (display values in [0, 1])
    std::array<double, 3> tip_colour{0.75, 0.75, 0.75};  // BaseColor at the tip edge; the default is a grey ramp
    double tone_jitter{0.1};             // per-strand brightness factor drawn in [1 - tone_jitter, 1 + tone_jitter]
    std::uint32_t dilation_px{8};        // BaseColor is carried this many texels into transparent texels
};

struct StrandAtlasRect {
    std::uint32_t x{}, y{}, width{}, height{}; // pixels; the slot covers [x, x + width) x [y, y + height)
};

// One strand of the atlas: a polyline in image pixels with a half width and a slot position per point.
struct AtlasStrand {
    std::uint32_t slot{};
    std::vector<Vec2> points_px;         // root first
    std::vector<double> half_width_px;   // one per point; the strand is the union of round-capped tapered segments
    std::vector<double> slot_t;          // one per point: 0 at the slot root edge, 1 at the tip edge (colour and root-tip)
    double depth{0.5};                   // in [0, 1]; strands are drawn from depth 0 (back) to 1 (front)
    double id{1.0};                      // in (0, 1]: the ID map value
    double tone{1.0};                    // brightness factor on the root/tip colour ramp
};

struct StrandAtlasPlan {
    std::uint32_t width{}, height{}, padding_px{};
    std::uint64_t seed{};
    double root_fade{0.08};
    std::array<double, 3> root_colour{0.25, 0.25, 0.25}, tip_colour{0.75, 0.75, 0.75};
    std::uint32_t dilation_px{8};
    std::vector<StrandAtlasRect> slots;
    std::vector<AtlasStrand> strands;
};

// Lays out the slot grid (equal cells, padding_px around each) and draws the strands of every slot from
// splitmix64(seed, slot). Generated strands keep their anti-aliased footprint at least one texel inside the slot.
// Identical options give an identical plan. Throws std::invalid_argument on invalid options or cells under 4 px.
StrandAtlasPlan plan_strand_atlas(const StrandAtlasOptions& options);

// The card slots of the plan, index for index: u over the slot width, root_v at the top edge, tip_v at the bottom.
std::vector<AtlasSlot> strand_atlas_uv_slots(const StrandAtlasPlan& plan);

// Straight (not premultiplied) maps, row 0 at the top. Values in [0, 1].
struct StrandAtlasImage {
    std::uint32_t width{}, height{};
    std::vector<float> base_color;       // RGB per texel; carried dilation_px texels into transparent texels
    std::vector<float> opacity;          // coverage of the strands times the root fade
    std::vector<float> depth;            // composited strand depth times opacity (0 where transparent)
    std::vector<float> id;               // id of the front strand covering at least half the texel, else 0
    std::vector<float> root_tip;         // 1 at the slot root edge to 0 at the tip edge, times opacity
    std::vector<char> strand_touches_border; // per plan strand: its footprint reaches the outer texel ring of its slot or beyond
};

// Rasterises every strand: per-texel coverage of a round-capped segment of radius r at distance d is
// clamp(r + 0.5 - d, 0, 1) (one-texel box filter); a strand takes the maximum over its segments, so a straight
// strand of width w and length L sums to w * L plus its two caps. Strands composite with the over operator in
// depth order; the root fade multiplies coverage by clamp(distance from the root edge / (root_fade * slot height))^0.7.
// Strands are clipped to the image, not to their slot, so leaks stay visible to the diagnostics.
// Throws std::invalid_argument on a malformed plan (overlapping or out-of-image slots, bad strand data).
StrandAtlasImage rasterize_strand_atlas(const StrandAtlasPlan& plan);

struct StrandAtlasDiagnosticOptions {
    double transparent_threshold{0.5 / 255.0}; // a slot whose maximum opacity is at most this is transparent
    double opaque_threshold{0.5};              // texels at or above this count as opaque
};

struct StrandAtlasSlotDiagnostic {
    std::uint32_t slot{};
    std::size_t strands{};
    double coverage{};                   // mean opacity over the slot rectangle
    double opaque_fraction{};            // fraction of slot texels with opacity >= opaque_threshold
    double max_opacity{};
    bool transparent{};
    std::uint64_t border_texels{};       // texels of the slot's outer ring with opacity > 0 (bleeding risk)
    std::vector<std::size_t> touching_strands; // plan strand indices whose footprint reaches the ring or beyond
};

struct StrandAtlasDiagnostics {
    std::vector<StrandAtlasSlotDiagnostic> slots;
    std::vector<std::uint32_t> transparent_slots;
    std::vector<std::uint32_t> bleeding_slots;  // slots with border texels or touching strands
    std::uint64_t padding_texels{};             // texels outside every slot with opacity > 0
    double coverage{};                          // mean opacity over the whole image
};

StrandAtlasDiagnostics diagnose_strand_atlas(const StrandAtlasPlan& plan, const StrandAtlasImage& image,
                                             const StrandAtlasDiagnosticOptions& options = {});

// Writes <prefix>_BaseColor.png (RGB), _Opacity.png, _Depth.png, _ID.png and _RootTip.png (grey) at 8 or 16 bits
// per channel, without colour-space chunks, through the pinned spng encoder. Returns the paths in that order.
std::vector<std::filesystem::path> write_strand_atlas_png(const StrandAtlasImage& image, const std::filesystem::path& prefix,
                                                          int bit_depth);

// JSON "uzasset.hair_atlas/1": image size, padding, seed and one entry per slot (id, pixel rectangle, card UV
// rectangle, strand count). "uzasset.hair_atlas_diagnostics/1": the diagnostics.
std::string strand_atlas_slots_to_json(const StrandAtlasPlan& plan);
std::string strand_atlas_diagnostics_to_json(const StrandAtlasDiagnostics& diagnostics);

// ---- card delivery (textured GLB) ----

// Straight (not premultiplied) 8-bit RGBA PNG for the base-colour texture of a glTF MASK card material: RGB is
// base_color with its dilation into transparent texels, A is opacity; each sample is round(clamp(v, 0, 1) * 255), row 0
// at the top, no colour-space chunks. The bytes pass inspect_png and check_png_role(base_color, MASK) before return.
std::string encode_strand_atlas_rgba_png(const StrandAtlasImage& image);

// Smooth card normals per triangle corner: the normalised area-weighted sum of the card fronts at each vertex.
// Throws std::invalid_argument on a vertex without area.
std::vector<std::array<Vec3, 3>> hair_card_corner_normals(const IndexedMesh& mesh);

struct HairCardGlbOptions {
    double alpha_cutoff{0.5};            // in (0, 1); written as the MASK alphaCutoff
    std::string material_name{"hair"};
    std::string mesh_name{"hair_cards"};
};

// Write options for cards built on the slots of `plan` (strand_atlas_uv_slots, slot i = AtlasSlot i): one material,
// domain 0, double-sided MASK with the RGBA atlas as base colour (metallic 0, roughness 1), the smooth card normals
// (source in glTF Y-up, unchanged) and MikkTSpace tangents as every textured export writes them (bottom-left source
// UVs, bitangent toward +V). The caller adds the reload and reload_materials readers. Throws std::invalid_argument
// when the cards have no corner UVs, use another material domain, name a slot the plan lacks or carry a UV outside
// their slot, or when the PNG is not a valid RGBA base colour of the plan's size.
GlbWriteOptions hair_card_glb_options(const HairCards& cards, const StrandAtlasPlan& plan, std::string base_color_rgba_png,
                                      const HairCardGlbOptions& options = {});

// ---- card LOD ----

struct HairCardLodOptions {
    double card_ratio{0.5};              // in (0, 1]: kept cards per group = max(1, round(ratio * cards))
    std::uint32_t source_segments{8};    // segments of the source cards
    double segment_ratio{0.5};           // in (0, 1]: LOD segments = max(1, round(ratio * source_segments))
};

struct HairCardLodGroup {
    std::size_t cards_before{}, cards_after{};
    double area_before_m2{}, area_after_m2{};
};

struct HairCardLod {
    HairCurveSet curves;                 // kept strands, widened; build the LOD cards with HairCardOptions::segments = segments
    std::vector<std::size_t> kept;       // source strand index of each kept strand
    std::vector<double> widen;           // width factor applied to each kept strand
    std::uint32_t segments{};
    std::map<std::string, HairCardLodGroup> groups;
    double area_before_m2{}, area_after_m2{};
};

// Width-length area of a strand's card in m^2: the exact integral of its width (taper and root/tip widths) over the
// kept length, without the seeded width jitter of the card build.
double hair_strand_card_area(const HairStrand& strand);

// Per group, in source order, the strands are split into as many consecutive buckets as cards are kept; each bucket
// keeps its most visible strand (largest card area; ties: longer, then earlier) and widens it by the bucket area over
// its own area, so every bucket and group keeps its width-length area. Deterministic. A kept strand with slot -1 keeps
// the -1, so its seeded slot draw can differ from the source card's (the draw depends on the strand index).
HairCardLod reduce_hair_cards(const HairCurveSet& curves, const HairCardLodOptions& options);
std::string hair_card_lod_to_json(const HairCardLod& lod);

// ---- per-card alpha ----

struct HairCardAlphaOptions {
    double opaque_threshold{0.5};        // texels at or above this count as opaque (the MASK cutoff of the delivery)
    double min_mean_opacity{0.05};       // a card whose footprint averages less renders (almost) invisible
};

struct HairCardAlpha {
    std::size_t card{};
    std::uint64_t texels{};              // atlas texels whose centre lies in one of the card's UV triangles
    std::uint64_t padding_texels{};      // of them, texels outside every slot of the plan (the card samples the gutter)
    double mean_opacity{};               // mean opacity over the footprint (0 for an empty footprint)
    double opaque_fraction{};            // fraction of the footprint at or above opaque_threshold
    bool empty{};                        // no footprint texel or mean_opacity < min_mean_opacity
};

struct HairCardAlphaDiagnostics {
    std::vector<HairCardAlpha> cards;
    std::vector<std::size_t> empty_cards, padding_cards;
    double opaque_threshold{}, min_mean_opacity{};
};

// Alpha coverage of every card over the atlas: its footprint is the set of texels whose centre (u = (x + 0.5) / width,
// v = 1 - (y + 0.5) / height) lies in one of its closed UV triangles, each texel counted once. Throws
// std::invalid_argument when the cards have no corner UVs, a card record does not match its mesh, the image does not
// match the plan or the options are out of range. Deterministic.
HairCardAlphaDiagnostics diagnose_card_alpha(const HairCards& cards, const StrandAtlasPlan& plan, const StrandAtlasImage& image,
                                             const HairCardAlphaOptions& options = {});
std::string hair_card_alpha_to_json(const HairCardAlphaDiagnostics& diagnostics);

// ---- engine delivery contracts ----

// A delivery format of hair: what the toolbox writes, or declares without writing. Only implemented formats name a
// producing operation; their limits are the ones the operation enforces. Engine import is not verified by these
// contracts (no engine runs in the toolbox tests).
struct HairDeliveryFormat {
    std::string id;                      // hair_curves_json, cards_glb, cards_glb_blend, cards_skinned_glb, groom_alembic
    std::string kind;                    // curves, cards or groom
    bool implemented{};
    std::string operation;               // producing operation; empty when not implemented
    std::string description;
    std::vector<std::pair<std::string, std::string>> limits; // name, value (as text)
    std::string refusal;                 // why a not-implemented format is refused; empty when implemented
};

// Every declared format, in a fixed order.
const std::vector<HairDeliveryFormat>& hair_delivery_formats();
// The implemented format named id. Throws std::invalid_argument naming the refusal for a declared but not implemented
// format, and for an unknown id.
const HairDeliveryFormat& require_hair_delivery_format(std::string_view id);
// JSON "uzasset.hair_delivery_contracts/1": every format with its status, operation, limits and refusal.
std::string hair_delivery_contracts_json();

} // namespace uzasset
