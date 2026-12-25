# Geometry

Validation, simplification, LOD chains, voxel remesh and the layer gate.

## Geometry kernel (phase20, library only)

`uzasset/geometry.hpp` in `uzasset_core`, tested by `geometry_tests`. `validate` and the
LOD chain error are exposed through CLI/API/MCP as `geometry.validate` and `geometry.lod`.
Every operation reads an `IndexedMesh` and returns new data.

- `validate`: triangle/vertex counts, position-connected components with sizes and
  area, repeated-index and zero-area triangles, edge, boundary, non-manifold and
  inconsistent-winding edge counts, bounds and surface area. Optional
  self-intersection count over triangle pairs sharing no position (BVH broad
  phase); a pair budget marks the count incomplete instead of reporting clean.
- `simplify`: meshoptimizer 0.21 `simplifyWithAttributes` in absolute metres.
  Corners are split by position, material and UV, so UV seams and material
  boundaries are seams the simplifier may only collapse along (`CollapseAlong`) or
  never move (`Lock`); open borders are locked by default. Output positions are an
  exact subset of the source and corner UVs/materials are copied from source
  corners. A component that would vanish is fully locked and the run repeated;
  `target_met: false` reports a target that only removing it could meet. On a
  curved seam `CollapseAlong` keeps seam vertices on original seam vertices, but
  the seam polyline between them becomes chords. meshoptimizer can leave a
  back-to-back triangle pair on three positions (a zero-volume fin hinged on one
  edge, which then has four uses); `simplify` drops such pairs unless both
  triangles are in the source with that winding, and reports `dropped_fin_pairs`
  (Meshy grimoire high at 25 %: 12 pairs, 12 non-manifold edges to 0, measured
  maximum unchanged). meshoptimizer 0.21 also does not test the link condition of
  a collapse: between the two sheets of a thin layer (the front and back of cloth)
  it can glue both sides onto one edge with four triangles and more than two
  distinct opposite vertices. `simplify` then locks the source positions in the
  bounds of that edge (doubling the bounds until they hold an unlocked position)
  and runs again, and reports `locked_positions` and `passes`; a duplicated source
  triangle the simplifier carries is the source's defect and is left alone. Across a
  thin neck it can also pinch a small piece off its component: a source component
  split into several result components has every piece but the largest locked (its
  bounds) before the next round (`relocked_split_pieces`; Meshy tunic high: 3
  components back to the source's 2 at 25 % and 10 %).
- `surface_distance` and `build_lod_chain`: two-sided distance from every vertex
  plus deterministic area-weighted samples to the nearest triangle (max, p95,
  mean, sample count). LOD levels cascade from the previous level and are measured
  against the source; `error_non_decreasing` is reported, not enforced.

Further known answers (`geometry_tests`): thirteen separate closed bone tubes keep 13
components at 10 % with no result component spanning two source bones, and a material
loop on a curved bone stays a closed boundary on source boundary vertices; on degenerate
input a repeated-index triangle is dropped while a zero-area triangle whose corners are
all locked border vertices is carried (never created); building a LOD chain leaves the
source untouched, and a LOD measured against an edited source shows the edit (stale
LOD detected by measurement).

Limits: no authored quad-flow, normals or rig qualification. Native voxel remesh is described below. The simplifier error
estimate is not a measured distance. Sampling bounds the true Hausdorff distance from
below.

### Layer gate for decimation (`uzasset/layers.hpp`, tested by `layers_tests`)

The robe technique's lesson (a garment at 22,000 triangles crossed its layers in
1,219 pairs; at 60,000 it did not) as measured checks. A layer is a label per
triangle: `triangle_components` of the source, or caller colour-ID layers.

- `transfer_layer_labels`: a low triangle whose corners are all source positions
  (every `simplify` result) takes the label shared at its three corners; any other
  triangle falls back to the nearest source triangle to its centroid, which is only
  right while the low deviates less than half the layer gap (counted separately).
- `layer_crossings`: intersecting triangle pairs of the low with different labels
  (BVH broad phase, floating-point plane-side and edge-through-triangle tests,
  touching counted), per layer pair and per layer, same-layer pairs apart; a pair
  budget marks the counts incomplete.
- `layer_gaps`: per low sample, the distance to another layer of the low against
  the source gap at the nearest point of its own source layer; thin samples (source
  gap <= `max_source_gap_m`) whose ratio falls below `min_ratio` are collapses, with
  the worst point and layers.
- `search_layer_safe_count` / `search_decimation`: deterministic binary search for
  the smallest target triangle count with zero complete crossings and per-layer
  measured max distance under a bound; returns the whole (target, triangles,
  crossings, max, p95) curve and whether it was monotone. The predicate is assumed
  monotone; meshoptimizer results are not strictly monotone (fixture: target 1162
  and 1163 both give 1,162 triangles, one with 5 crossings, one with none).
- `silhouette_difference`: symmetric difference of orthographic silhouettes
  rasterised at pixel centres on one shared grid per view (default: three axes and
  four body diagonals), in pixels, m2 and relative to the source. With `keep_masks`
  each view keeps both masks; `silhouette_preview_rgb` / `silhouette_preview_png`
  turn a view into a headless CPU comparison image (8-bit RGB PNG by the pinned spng,
  deterministic bytes, image v up): grey in both, red only in the source (lost by
  the low), blue only in the low (added).
- `transfer_layer_labels` also reports `nearest_max_distance_m`, the furthest its
  nearest-surface fallback had to reach; it is only trustworthy below half the layer
  gap. Its position hash spreads float-origin coordinates (splitmix64 per coordinate):
  the earlier FNV hash put every glTF float position in one bucket and did not finish
  a 652k-triangle high in 4 minutes (now 0.75 s; scale regression test).

Known answers: flat parallel planes 2 mm apart never cross and keep exactly 2 mm at
any ratio; staggered 102/100 mm tubes cross in 90 pairs at 15 facets and none at 16;
the search returns 64 triangles (16 facets), or 80 under a 1.32 mm error bound;
two concentric spheres 2 mm apart cross at 2 % (255 pairs) and not at 90 %; a 1 m
square shifted 0.25 m differs by 0.5 m2. The crossing test is not exact-predicate
arithmetic; nothing here is wired to the CLI, the runner or a recipe.

## Representative decimation benchmark (phase20 1.1, `tests/bench/`)

`geometry_bench` (one candidate run per process, so the peak working set is the run's
own) and `run_geometry_bench.ps1` (hashes each asset, copies it to a temporary folder,
reads only the copy, rehashes the original at the end and deletes the copies). The
report is `tests/bench/geometry_bench_report.json`. Build lines are not in
`CMakeLists.txt` yet (coordinator-owned); run:

```
pwsh tests/bench/run_geometry_bench.ps1 -Exe out/Release/geometry_bench.exe `
  -Work <new temp folder> -Output tests/bench/geometry_bench_report.json `
  -Asset "anatomy_generated_high=<glb>", "garment_generated_high=<glb>", ...
```

Measured per run: load, candidate and measurement times, peak working set, simplifier
estimate, two-sided surface distance (max, p95, means), silhouette difference (7 views
at 256 px), source/result `validate` counts, material domains and UV presence carried,
and layers (source connected components carried by `transfer_layer_labels`) with
cross-layer crossings on source and result.

Run of 2026-10-21 (AMD Ryzen 9 7950X3D, 32 threads; 20,000 samples per side), on
read-only copies of Skeletal Mage assets (not a production character). Meshy highs
come normalised to about 1.9 m on their longest side, so their distances are relative to
that box, not to the creature's real scale. SHA-256 prefixes; every original rehashed
unchanged.

| Class | Asset | SHA-256 | Triangles |
|---|---|---|---|
| anatomy, generated high | `Meshy-High-v1/00-Corpo/model.glb` | `b683d7228041b081` | 817,720 |
| garment, generated high | `Meshy-High-v1/18-Tunica/model.glb` | `d4d8d12d616eb31d` | 1,453,234 |
| hard surface, generated high | `Meshy-High-v1/13-Grimorio/model.glb` | `f97789b9201cb2ce` | 651,924 |
| armour, generated high | `Meshy-High-v1/21-Bracal-Esquerdo/model.glb` | `5360975efe03ffd0` | 1,169,546 |
| garment, authored low with UV | `18-Tunica/Export/18-Tunica-v10.glb` | `4b5e0d652275646b` | 11,000 |

Adopted `simplify` (collapse along seams), after the fin fix:

| Asset | Ratio | Result tris | Run | Peak | Max / p95 distance | Silhouette | Non-manifold (src 0) |
|---|---|---|---|---|---|---|---|
| anatomy | 50 / 25 / 10 % | 408,726 / 204,194 / 81,646 | 1.4-2.7 s | 240 MB | 1.08 / 0.17, 1.09 / 0.27, 1.98 / 0.47 mm | 0.28-0.87 % | 6 / 9 / 9 |
| garment high | 50 / 25 / 10 % | 726,558 / 363,190 / 145,232 | 2.8-2.9 s | 434 MB | 0.79 / 0.15, 0.89 / 0.24, 1.35 / 0.41 mm | 0.04-0.12 % | 6 / 5 / 7 |
| hard surface | 50 / 25 / 10 % | 325,954 / 162,956 / 65,150 | 1.2-1.6 s | 204 MB | 1.04 / 0.16, 1.13 / 0.28, 1.56 / 0.48 mm | 0.03-0.11 % | 0 / 0 / 0 |
| armour | 50 / 25 / 10 % | 584,742 / 292,338 / 116,902 | 2.0-3.0 s | 364 MB | 0.91 / 0.14, 1.18 / 0.23, 1.42 / 0.42 mm | 0.02-0.11 % | 0 / 0 / 2 |
| tunic v10 low | 50 / 25 / 10 % | 5,486 / 4,876 / 4,872 | 0.01 s | 67 MB | 24.9 / 6.5, 25.3 / 7.3, 25.3 / 7.1 mm | 2.3-2.5 % | 3 / 4 / 3 |

Findings:

- Before the fin fix (`geometry_bench_report_before_fin_fix.json`) the same runs created
  4 to 123 non-manifold edges on manifold sources. Every one on the grimoire was the
  hinge of a back-to-back fin; `simplify` now drops those (61 to 114 pairs on the body,
  4 to 24 on the grimoire and the bracer). The remaining 2 to 9 edges used by four distinct triangles
  (no duplicates) on the anatomy, garment-high and armour runs and the tunic low were
  two sheets glued on one edge; since the link-condition lock (2026-10-21) the body
  high at 25 % and 10 %, the garment high at 25 % and 10 %, the bracer high at 10 %
  and the tunic low at 50 % and 25 % have 0 non-manifold edges (2 to 7 passes, 19 to
  197 locked positions, measured maximum 0.9 to 2.0 mm on the highs, unchanged).
- On the garment high, the fin drop raises components from 2 to 3 at 25 % and 10 %
  (hypothesis, not inspected: a part attached only through a fin); the maximum distance
  moves from 0.87 to 0.89 mm.
- Layers (source components carried to the result): 0 cross-layer pairs in every
  `simplify` run.
- The tunic low (UV seams, two materials) cannot reach 25 % or 10 %: it stops at about
  4,870 triangles with `target_met: false`; locking seams stops at 7,676.
- UV: the four Meshy highs load without corner UVs, so their runs measure positions
  only.
- `simplify_lock` equals `simplify` on the UV-less highs (they have no seams).

Rejected candidate, measured: `meshopt_simplifySloppy` (vertex clustering, pinned in the
same sources). It is 15 to 50 times faster, but it creates 392 to 15,302 non-manifold
edges with hundreds to thousands of duplicate triangles. It carries no materials or UVs, gives 1.9 to
14.5 times the maximum distance (up to 19.5 mm on the garment high) and, on the tunic low,
merges its two layers into one component with 10 cross-layer pairs. It is not used.

### Native voxel remesh

The 2026-11-02 Kimi/Grok/GPT panel unanimously selected a native voxel method without
a new dependency. It classifies corners from three-axis crossing rays and extracts
the boundary with marching tetrahedra, then optionally smooths, simplifies and
projects to the source. `automatic`, `non_zero` and `even_odd` fill rules distinguish
solid unions from cavities. Output is triangles, not authored quad-flow topology.

Closed solids only: thin sheets, small gaps and fingers can disappear or merge.
Distance alone cannot detect every merged finger; construction counts remain mandatory.
Layered garments retain their established layer-safe route. `max_cells` bounds the
lattice before allocation; crossing lists and the full extracted mesh still consume
memory. Thread-count determinism and synthetic thin-feature/count fixtures pass in
the lane build. The retained whole-character pair measured runtime, memory, distances and
construction counts; the native run failed its then-active voxel-size distance bound.
Its original failed report remains unchanged. Evidence:
`Assets3D/Archives/_tmp/toolbox-completion-20261102/remesh-production-qualification/pair-32g-01-minimal.json`.
The subsequent panel decision removes that default bound for new remesh operations;
it does not replace the current ChibiKnight low or approve its UV, bake or appearance.
Final shared integration remains pending.

## Operation family geometry_mesh (`src/ops_geometry_mesh.cpp`)

Run with `UzAsset3D op <name> ...`, as jobs or MCP `<name>_submit`; tested by
`ops_geometry_integration`.

- `geometry.simplify` (`input`, writes `simplified.glb`): `simplify` with
  `target_ratio`/`target_triangles`, `max_error_m` (default 1e6 m, no practical
  bound), `uv_weight`, `lock_seams`, `unlock_borders`. Reports source/result
  triangles, `target_met`, locked components, the simplifier's estimate, the
  measured two-sided surface distance and `validate` of source and result, and
  writes one silhouette comparison preview per default view (`silhouette_<i>.png`,
  `preview_resolution` pixels on the longer side, default 256) with its pixel and
  area counts. Pass: target met, measured maximum within `max_error_m`, no topology
  defect beyond the source's (repeated-index, zero-area, non-manifold and
  inconsistent-winding counts each at most the source's), no new degenerate/folded/flipped
  UVs, under-floor triangles or overlaps, an independently clean UV legality guard
  (`uv_illegal_in_result == 0`), and complete source/result searches. Capped searches are inconclusive
  and fail the gate. `max_overlap_candidates` controls the overlap budget;
  `error_bound_given` identifies an explicit distance bound. The silhouette is
  reported, not gated.
  UV guard options: `uv_texture_px` (`--uv-texture`, default 4096 pixels per side;
  0 disables the guard and density count), and `uv_density_floor_px_cm`
  (`--uv-floor`, default 1 px/cm, strictly positive). For meshes with corner UVs,
  every rebuilt triangle must have absolute UV area above `1e-12`, consistent
  orientation from its oriented source corners, and, where its 3D area permits a
  Jacobian, local minimum density at least the floor. A corner shared by opposite
  source orientations does not vote; absent or conflicting votes refuse the triangle.
  Illegal triangles lock their source corners and source one-ring neighbours; if
  needed, the lock region expands. Locks grow monotonically and each retry starts
  from the original input, preserving source positions and corner UV coordinates.
  Constraints can prevent the requested target: `target_met` remains false and
  diagnostics fail; neither the target nor UV limits are relaxed.
  Reports include `uv_illegal_candidates` (summed over passes),
  `uv_illegal_in_result`, `uv_guard_clean`, `uv_unoriented_vertices`, and
  `under_floor_triangles` in source/result UV counts (null when density checking is
  off). Non-adjacent UV overlaps remain checked by the post-gate.
- `geometry.layers` (`high`, `low`, no files): layers are the high's connected
  components or, with `material_layers`, its material domains; labels transfer to
  the low. Reports cross-layer crossings (high and low), thin-sheet gaps and the
  silhouette difference. Pass: zero low crossings with a complete count and no
  collapsed gap, with no added same-layer self-intersection and conclusive source/result
  checks; the silhouette is reported, not gated.
- `geometry.layer_search` (`input`, writes `layer_safe.glb`): `search_decimation`
  for the smallest target whose result reaches it with zero crossings and every
  layer within `max_error_m`; reports the full curve and rechecks the written mesh.
- `geometry.thickness` (`input`, a `.uzsource`; writes `measured.uzsource`): per polygon the way to the next surface of the
  same mesh behind it (`thickness`) and in front of it (`opening`), in metres, as face attributes. The rays start `--offset`
  (2e-5) beside the middle of the polygon; `--miss` (9) stands where nothing is met. Two-sided, no gate.
- `geometry.distance` (`input`, `against`, both `.uzsource`; writes `measured.uzsource`): per vertex of `input` the shortest
  way to the surface of `against`, in metres, as a vertex attribute `distance`, with percentiles in the report. No gate.
- `geometry.lod_chain`: writes every requested LOD with per-level measured distance,
  topology and UV-defect checks. Uses the same UV guard options, defaults and
  report fields as `geometry.simplify`, including the independent residual guard
  gate. Inconclusive or failing levels remain failures; UV-clean output above its
  requested triangle target still fails.
- `geometry.remesh` (`input`, writes a derived mesh): `voxel_size_m`, `max_cells`,
  fill rule, smoothing, optional target triangle count and source projection. Reports
  lattice/classification counts, extraction statistics, topology and two-sided surface
  distance. The 2026-11-02 panel's majority contract gates closed, manifold, nondegenerate
  output and the requested triangle target. `--max-error` adds a distance requirement;
  the default is the shared 1e6 m sentinel, with no practical creature-scale bound.
  `error_bound_given` means a value below that sentinel, not proof that a CLI option was typed.
  The runner must separately gate construction counts, component contract and class budget;
  bake coverage and game-framing appearance remain later requirements. Unsafe degenerate
  collapses are refused and counted; any remaining zero-area triangle fails diagnostics.
  No material/UV preservation is implied. Buried faces in an overlapping source soup
  are not an exterior union reference.

Written GLBs carry positions, corner UVs and material domains (`domain_<d>`), are
reload-verified before publication and have no normals or material definitions.
