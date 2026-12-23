#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace uzasset {
struct Mesh;
struct InspectionReport;
// A texture channel drawn under the UV layout in tile 0 (u, v in 0..1, v up like the canvas): 8-bit BGRA rows, top
// row first (image v = 1 at the top), width * height * 4 bytes. Borrowed like the mesh.
struct UvBackground {
    std::uint32_t width{}, height{};
    std::vector<std::uint8_t> bgra;
    std::wstring label;   // shown in the status line, e.g. "base colour of material 0 (1024x1024)"
};
// Borrowed inputs must remain alive and unchanged until the next set_mesh call.
// All calls belong to the window UI thread. User selection sends WM_APP+42 to
// the parent, with the source triangle index (or SIZE_MAX) in wParam.
HWND create_uv_view(HWND parent, int control_id);
void uv_view_set_mesh(HWND, const Mesh*, const InspectionReport*);
void uv_view_set_material(HWND, std::optional<std::uint32_t>);
void uv_view_select_face(HWND, std::optional<std::size_t>);
// nullptr restores the checker. The background is cleared by set_mesh.
void uv_view_set_background(HWND, const UvBackground*);
void uv_view_fit(HWND);
std::optional<std::size_t> uv_view_selected_face(HWND);
} // namespace uzasset
