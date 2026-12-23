#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace uzasset {

struct Vec2 { double x{}, y{}; };
struct Vec3 { double x{}, y{}, z{}; };

struct Triangle {
    std::array<Vec3, 3> positions{}; // Evaluated world coordinates in metres.
    std::optional<std::array<Vec2, 3>> uv;
    std::uint32_t material_domain{};
};

struct Mesh { std::vector<Triangle> triangles; };

struct InspectionOptions {
    std::uint32_t texture_width{4096};
    std::uint32_t texture_height{4096};
    double density_floor_px_cm{30.0};
    double uv_area_epsilon{1e-12};
    double geometry_area_epsilon_m2{1e-14};
    double tile_epsilon{1e-7};
    std::uint64_t max_overlap_candidates{2000000};
};

struct FaceDiagnostic {
    std::size_t triangle{};
    std::uint32_t material_domain{};
    double area_m2{};
    std::optional<double> signed_uv_area;
    std::optional<double> density_px_cm;
    std::optional<int> udim;
    std::vector<std::string> issues;
};

struct Overlap {
    std::size_t first{}, second{};
    double area_uv2{};
};

struct InspectionReport {
    std::vector<FaceDiagnostic> faces;
    std::vector<Overlap> overlaps;
    bool overlap_complete{true};
    std::uint64_t overlap_candidates{};
    double total_area_m2{};
    double density_evaluated_area_m2{};
    double under_floor_area_m2{};
    std::optional<double> minimum_density_px_cm;
};

// Throws std::invalid_argument for invalid options or empty/nonfinite input.
InspectionReport inspect_uv(const Mesh& mesh, const InspectionOptions& options = {});

} // namespace uzasset
