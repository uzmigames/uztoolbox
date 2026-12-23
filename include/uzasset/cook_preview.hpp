#pragma once

#include <nlohmann/json.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace uzasset {

// Camera of the cooked scene. Presets are named by the side of the model the camera sits on, in the source (glTF)
// axes, as Blender names its views: front = glTF +Z, back = -Z, right = +X, left = -X, top = +Y, bottom = -Y;
// three-quarter is the front-right-upper glTF (3, 2, 3) direction. Top and bottom are tilted 3 degrees
// toward the front so the runtime's look-at stays well defined. The camera looks at the bounds centre from
// distance_factor times the distance that fits the bounding sphere in the vertical field of view. "custom" takes an
// explicit eye and look-at in glTF metres (the source basis) and ignores the distance rule.
// yaw_deg/pitch_deg orbit a preset around the bounds centre: yaw turns about the up axis from front toward right
// (front + 90 = right), pitch raises the camera toward top (elevation clamped to +-89 degrees); they make fixed
// reference views reproducible.
struct CookCamera {
    std::string preset{"three-quarter"};
    std::optional<std::array<double, 3>> eye;      // custom only, glTF metres
    std::optional<std::array<double, 3>> look_at;  // custom only, glTF metres
    double distance_factor{1.2};
    double fov_deg{50.0};
    double yaw_deg{0}, pitch_deg{0};               // presets only, -360..360 and -180..180
};

// What the cooked meshes show (phase18 PBR inspection in 3D). "none": no material, the runtime's default grey (the
// diagnostic look, and the default). "material": the source glTF material carried as an inline scene material
// (base colour texture and factor, normal map, metallic/roughness/occlusion packed into one ORM texture with the
// factors baked in, emissive texture and factor). A channel name shows that one channel as the albedo of a rough
// dielectric (single channels as grey). Only GLB-embedded PNG/JPEG images on TEXCOORD_0 are carried; every source
// feature a material view does not render is listed per artifact in manifest material_view.notices, and
// material_view.rendering_assumptions states the colour, sampling, face and lighting assumptions.
inline constexpr const char* kCookChannels[] = {"none", "material", "base_color", "normal", "occlusion", "roughness", "metallic", "emissive"};

// Linked selection: source triangles rendered as one extra entity (PreviewSelection) with an emissive material of
// the UV view's selection colour, offset along their flat normals so they draw over the model. Empty = no entity.
struct CookOptions {
    CookCamera camera;
    std::vector<std::size_t> selected_faces;                // source triangle indices, any order, duplicates ignored
    std::array<double, 3> highlight_color{0.23, 0.86, 0.79}; // linear RGB (the UV view stroke 59,220,202)
    double highlight_intensity{1.0};
    std::string channel{"none"};                            // one of kCookChannels
};

inline constexpr const char* kCookCameraPresets[] = {"three-quarter", "front", "back", "left", "right", "top", "bottom", "custom"};

// The materials and embedded images of a GLB as the preview and the workbench use them. Images come only from buffer
// views of the BIN chunk (PNG or JPEG); an external, data-URI or other image keeps the reason in `error`.
struct PreviewGlbImage {
    std::string mime;                 // image/png or image/jpeg
    std::vector<std::uint8_t> bytes;  // empty when `error` says why
    std::string error;
};
struct PreviewTextureRef {
    std::size_t image{};
    std::uint32_t texcoord{};
};
struct PreviewGlbMaterial {
    std::string name;
    std::optional<PreviewTextureRef> base_color, metallic_roughness, normal, occlusion, emissive;
    std::array<double, 4> base_color_factor{1, 1, 1, 1};
    double metallic_factor{1}, roughness_factor{1}, normal_scale{1}, occlusion_strength{1};
    std::array<double, 3> emissive_factor{0, 0, 0};
    std::vector<std::string> notes;   // values or references that were invalid and replaced by the glTF defaults
};
// A material feature of the source the preview does not render (alpha modes, double-sided faces, texture transforms,
// samplers, other UV sets, vertex colours, extensions), named by the artifact that carries it, so a material view is
// never taken for full material parity.
struct PreviewMaterialNotice {
    std::string kind;                    // alpha_mode, double_sided, uv_set, texture_transform, sampler, vertex_color,
                                         // material_extension, texture_extension, extension
    std::optional<std::size_t> material; // source material index, when the notice belongs to one
    std::string artifact;                // e.g. "material 0 'Body' baseColorTexture (texture 2, sampler 1)"
    std::string detail;
};
struct PreviewGlbMaterials {
    std::vector<PreviewGlbImage> images;
    std::vector<PreviewGlbMaterial> materials;
    std::vector<PreviewMaterialNotice> notices;  // at most kPreviewMaxNotices; the rest are counted
    std::size_t notices_omitted{};
    std::string note;     // nonempty: why no material data was read (not a GLB, malformed, over the limits)
    std::string sha256;   // of the exact bytes parsed (empty when the file could not be read)
};
inline constexpr std::size_t kPreviewGlbMaxImages = 64, kPreviewGlbMaxMaterials = 256, kPreviewMaxNotices = 256;
// Bounded (64 MiB file, 64 images, 256 materials, glTF JSON nesting 64). Never throws.
PreviewGlbMaterials read_preview_glb_materials(const std::filesystem::path& path);

// 8-bit RGBA pixels, top row first.
struct PreviewRgba8Image {
    std::uint32_t width{}, height{};
    std::vector<std::uint8_t> rgba;
};
// Decodes a PNG (any colour type and bit depth) to RGBA8; throws std::runtime_error with the reason, also for a side
// larger than max_side.
PreviewRgba8Image decode_preview_png_rgba8(const std::uint8_t* bytes, std::size_t size, std::uint32_t max_side = 4096);
// Deterministic 8-bit PNG: channels 1 = grey from R, 3 = RGB, 4 = RGBA.
std::vector<std::uint8_t> encode_preview_png_rgba8(const PreviewRgba8Image& image, int channels);

// Cooks a glTF/GLB into a diagnostic geometry preview for the UzEngine runtime: one static
// UZMS v2 .uzmesh per material domain plus a .uzscene and manifest.json. Positions, triangle
// count, per-corner UV and material-domain grouping are kept; normals are flat face normals
// and no source normals are carried; materials and textures only with options.channel. output_directory must
// not exist and its parent must; the result is published atomically. Throws on any failure
// and returns the manifest that was written.
nlohmann::json cook_preview(const std::filesystem::path& input, const std::filesystem::path& output_directory,
                            const CookOptions& options = {});

} // namespace uzasset
