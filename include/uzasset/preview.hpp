#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
namespace uzasset {
// Trusted local UzEngine runtime only. Lifecycle stays on the calling UI thread.
int run_preview(const std::filesystem::path& dll, const std::filesystem::path& asset);

// Private mode of the workbench's docked 3D pane (not a public CLI feature): the preview window becomes a child of
// `parent_window`, which must be a live UzAsset3DPreviewPane of a UzAsset3DWorkbench window owned by the process that
// started this one (same executable, started earlier, per-monitor-v2 DPI aware); anything else is refused before the
// runtime loads. The view follows the pane's client size (uz_resize_viewport, at least 64 x 64 render pixels, clipped
// by the pane), returns keyboard focus to the pane on Tab, and exits 0 when the pane's owner closes it or goes away.
int run_embedded_preview(const std::filesystem::path& dll, const std::filesystem::path& asset, std::uintptr_t parent_window);

// Hidden capture options. A reference PNG of the viewport size is compared with the capture (RGB, per pixel) and
// the comparison goes into the receipt; `difference` publishes the 8-bit grey difference image (never replacing a
// file). `tolerance` is the per-channel difference a pixel may have and still count as matching.
struct CaptureOptions {
    unsigned frames{120};
    std::filesystem::path reference;
    std::filesystem::path difference;
    std::uint8_t tolerance{0};
};
// Hidden viewport; writes PNG and a .json evidence sidecar without replacing files. The receipt records the scene
// hash, every mesh resource the scene references (path, bytes, SHA-256, rehashed after rendering), the cook manifest
// beside the scene when there is one (verified against the files it lists: the source artifact hashes, the camera
// and the linked selection), the active camera and the optional reference comparison.
int capture_preview(const std::filesystem::path& dll, const std::filesystem::path& asset,
                    const std::filesystem::path& output, unsigned frames = 120);
int capture_preview(const std::filesystem::path& dll, const std::filesystem::path& asset,
                    const std::filesystem::path& output, const CaptureOptions& options);

// CPU comparison of two 8-bit PNG files of equal size (RGB; alpha is ignored). Deterministic; needs no renderer.
struct ImageComparison {
    std::uint32_t width{}, height{};
    std::uint64_t compared_pixels{}, mismatching_pixels{};
    double mismatch_fraction{};
    std::uint8_t max_abs_difference{};
    double mean_abs_difference{};        // over every RGB channel of every pixel
    std::int64_t box_left{-1}, box_top{-1}, box_right{-1}, box_bottom{-1}; // bounds of the mismatching pixels, -1 = none
    std::string first_sha256, second_sha256, difference_sha256; // difference_sha256 empty when no image was written
};
// Throws std::runtime_error on an unreadable file, a non-8-bit PNG, a size mismatch or an existing difference path.
ImageComparison compare_png_files(const std::filesystem::path& first, const std::filesystem::path& second,
                                  const std::filesystem::path& difference = {}, std::uint8_t tolerance = 0);
}
