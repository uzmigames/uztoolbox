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
  `--signed`: below 0 where the vertex lies behind that surface, by the normal of the nearest place (of the face, the edge or
  the corner). The report then says under `behind` how many vertices lie there, how deep the deepest is and where (`deepest_patches`:
  vertices that hang together, the deepest first), and under `crossing_faces` how many pairs of faces cross, which also
  happens where no vertex lies behind. On a closed surface behind is inside; a piece of several closed shells that go into
  each other holds a point when one shell does, and a shell turned inside out is a hollow. On an open surface behind is only
  the back of the nearest place, and the report says so.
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

## Edits of a finished mesh (`src/ops_surface_edit.cpp`)

Operations on source documents (`.uzsource`) for work on a mesh that is finished: points, polygons, UV, weights and materials
stay, only what is asked for changes. Tested by `surface_edit_integration`. Why these: the scripts of the creatures had written each
of them again and again (Assets3D, `Docs/analysis/toolbox-editing/`).

### `geometry.clay` (`src/clay.cpp`)

Sources `input` and `views`; writes `clay.png`, all views in one sheet, drawn on the processor. `views` is JSON, alone or under the key
`views`, in the order wanted:

```json
{"face": [0, 0, [0, -0.1, 1.62], 0.3], "side": [90, 10, [0, 0, 1.0], 1.2]}
```

Azimuth and elevation in degrees (0 the front, 90 the left side of the figure, 180 the back), the middle of the picture and its width in
metres; parallel projection. An empty object draws the four sides of the whole. `--size` (700), `--columns` (4), `--samples` (2 per axis),
`--grid` (metres between ruler lines), `--edges` (the polygons), `--backs` (a face seen from its back is red). Normals are made from the
faces and shared by points at one place, so the form is seen and not the normals of the document. The report has the scale of every view in
mm per pixel; a view that shows nothing fails (exit code 2). With one sample the pixels equal those of the script it replaces
(`mesh_look.py`): 3.4 million triangles, three views, no pixel different.

### A region (`uzasset.region/1`, `src/surface_edit.cpp`)

One JSON file says where an edit works and how softly it ends. Every point gets a share from 0 to 1: the greatest of its `places`, less
those of `without`, times the side it faces. Metres.

```json
{"schema": "uzasset.region/1", "mesh": "Body",
 "places": [{"line": [[0.1, -0.2, 1.4], [0.12, -0.2, 1.3]], "radius": 0.02, "soft": 0.008}],
 "without": [{"attribute": "part", "values": [7]}],
 "facing": {"direction": [0, -1, 0], "from": 0, "to": 0.3, "rounds": 8}}
```

| Place | Meaning |
|---|---|
| `line`, `radius`, `soft` | round a line of points, or one point; `radius` is one number, or one for each point. The share runs out over the last `soft` metres inside the radius |
| `ellipsoid`, `radii`, `soft` | middle and three radii; here `soft` is a part of the radius, 0 to 1 |
| `box`, `soft` | `[low, high]` |
| `attribute`, `values` | an attribute of the document: a vertex or a polygon with one of the `values` belongs to it. Without `values` the number itself, 0 to 1, is the share |
| `whole` | `true`: everywhere |

`soft` left out: a hard edge. `mesh` left out: every mesh. `facing`: 0 where the cosine between the normal and `direction` is under `from`,
1 from `to` on; `rounds` evens the normals over the neighbours first, so that wrinkles do not count. Vertices at one place, such as the two
sides of a UV seam, take the least share among them and move as one: the border of a part, shared with its neighbour, holds.

### `geometry.compare`

Sources `before`, `after`, `region` and `views` (as `geometry.clay`); writes `compare.png`: a row before, under it the same views after.
Vertices are followed by their number. Report, inside the region and outside it: how many moved, the greatest and the mean way in
millimetres, and which vertex went farthest and where it lies; faces that turned over; the volume of both; which layers are unchanged.
Fails (exit code 2) when a vertex outside the region went farther than `--tolerance` (1e-6 m), when the polygons differ, or when UV, weights
or materials do (`--layers-may-change` lets these pass). The picture options are those of `geometry.clay`.

### `geometry.smooth`

Sources `input` and `region`, which only `--length` may go without, for the whole document; writes `edited.uzsource`: the same document, other places for the points of the region. Points
with a share of 0, polygons, UV and weights stay bit for bit; normals and tangents that the document holds turn with the skin, also at
the neighbours of the region. Four ways:

| Options | What it does | For |
|---|---|---|
| `--rounds` (40), `--factor` (0.5) | every round a point goes that part of the way to the mean of its neighbours, times its share | joints, steps, seams; it also shrinks a little |
| the same and `--back` | after every round one back by that factor, a little over `--factor` (0.55 and 0.565) | noise and rings; the form keeps its volume |
| `--length` (mm) | waves shorter than the length go, longer ones stay, at any density of the mesh: a wave of the length keeps 1/2 of its height, one of half the length 1/20, one of twice the length 0.98 | small dents and folds of a whole piece; what is too thin for the length is held |
| `--plate` | the skin over the region laid new as a thin plate that leaves the border in the direction in which the skin comes | dents, false grooves, a cut-off nail; the old form inside the region is forgotten |

`--along-normal` lets a point go only along its normal, `--limit` holds its way (metres). Report per mesh: points in the region, points moved,
their ways, faces that turned over and the volume before and after: measured, not judged; look at it with `geometry.compare`. A region that
holds no point is an error. A job and an MCP tool name every source: there `{"schema": "uzasset.region/1", "places": [{"whole": true}]}` is the whole mesh.

**By length** (`src/bending.cpp`). Rounds reach as far as the mesh is coarse; a length does not depend on it. The surface is a sheet held by its old form
that resists bending: `(M + t B) x = M x0`, with the area `M` of each point and the bending `B` of the old form, and the same once more for what went
away, which gives the volume back: a tube keeps its radius as long as its girth is well over the length (a girth of twice
the length loses 2 % of it, 1.7 lengths 5 %, one length the half). `t = (1 + sqrt 2) (length / 2 pi)^4`, so that
both passes together keep a half at the length. `B` is the cotangent Laplacian squared, not the quadratic bending over hinges (Bergou and others, 2006):
on a regular net the hinges give 3 to 9 times the bending of a wave, by its direction to the edges, and the length would not be the one asked for.

- Held bit for bit: open rims, edges of three and more polygons, edges whose polygons turn by more than `--keep-angle` (60 degrees; 180: none), and the
  seams of UV and material, which `--free-seams` lets go; and every piece of the mesh that is no longer than the length (a buckle, a rivet), which
  would melt. At a rim and a sharp edge the surface may have a kink; over a seam it runs on. A triangle so thin that its normal means nothing hides
  no sharp edge: the polygons on both sides of it are compared.
- Held too: thin stretches of a longer piece, a cord, a finger, the tip of a tail. At each point the shortest way round the surface is looked for; where it
  is under 1.7 lengths and the walls along it do not lean (by more than 17 degrees: that is a bump or a dent, which goes), the point stays, with the skin
  up to 0.3 girths from it. A stretch shorter than a quarter of its girth is the wall of a fold and goes too. The loose shreds of a generated high and
  a fold that lies over itself like a finger are thin as well: they stay and are named, clean them first. The report names their number (`held.thin_places`, `thin_parts`) and the ten largest stretches with place and least girth
  (`thin_at`): to smooth them, a shorter length in a region of their own.
- A region ends like a held seam; its shares between 0 and 1 go that part of the way. `--limit` and `--along-normal` work as in the other ways.
- Nothing solved, or no point moved by a thousandth of a millimetre, is a failure (exit 2) and `reason` says why: no point in the region, or all of them held.
- The report adds the held edges by kind, the points solved, the most that the solver may be off in the mean (`error_mm`; over 1/10,000 of the length it is refused), the points at triangles so thin that their bending counts less, the memory of the solver, and
  the pairs of triangles of the same mesh that cross now and did not before, with ten places. Crossings between two meshes: `geometry.crossings`.
- One thread, the same result every time. Measured with reading, writing and the crossings (a generated pair of trousers, 60 mm): 175,000
  points in 24 s with 0.6 GB for the solver; 700,000 points in under 4 minutes with 2.6 GB for the solver and about 11 GB for the whole program. A solver that
  would need more than 6 GB is refused with an error: a smaller region, or fewer points.
- Cloth on a coarse low: its folds turn by more than 60 degrees from face to face and would be held as corners; there `--keep-angle 180`, with the real
  corners (plates, straps) out of the region. "Turned over" counts every face whose normal turned by more than 90 degrees: on a high this is mostly the wall
  of a tight fold that opened, so look at the places before calling it an error.
- A low that moved needs its bake again: the cage and the normals are those of another form.

### `geometry.carry`

Sources `input` (the new form) and `from` (the old one); writes `carried.uzsource`: `input` with the layers of the nearest place on the
surface of `from`. Asked for by name: `--weights` (and the bones, when the input has none), `--uv` (every layer; the corners of a polygon stay
on one island), `--attributes`. Which places a point may ask: `--same-part` only polygons with its number in the face attribute `part`,
`--min-cosine` only faces that look its way (0 for the two sides of a thin sheet). `--influences` (8) and `--min-weight` cut the weights,
which then add up to 1 again. `--max-distance`: a place farther away is a defect (exit code 2), and so is a point with no allowed place.
The report counts both, the ways, and polygons whose UV has no area or turned over. Normals are not carried: they come from the form.

## Contacts of posed parts (`src/ops_contacts.cpp`)

Two questions about parts that move together: what goes through what (`geometry.crossings`), and what can be seen (`geometry.visible`).
Both take one source, `input`, and answer for all its frames in one start. They judge on the processor; `--threads` limits their part of
it (0: every hardware thread). The result does not depend on the number of threads.

### The poses (`uzasset.poses/1`, `src/poses.cpp`)

A document in the container of `.uzsource`, in metres: `points` (how many), `triangles`, `parts` (a name and the list of its triangles each),
`clips` (a name and the places of the points, frame by frame). Optional: `rest`, `pairs` (which two parts to compare; a part with itself looks for
folds), and for the rays `samples` (point and normal, per frame), `viewers` (a name, its samples, and the parts that may stand in the way), `per` (samples that make one result) and
`directions`. **Points at one place have to be one point.** Points doubled along the seams of a UV are welded first, otherwise every
triangle at a seam cuts its neighbour. `Pipeline/rig/contacts.py` welds, writes the document and reads the answer.

### `geometry.crossings`

For every pair and frame: the triangles that cut each other, the size of the cut, and how deep the points beside the cut lie in the other part. The size
is the diagonal of the box round the centres of the triangles of the second part that are cut: how far the cut reaches, not the length of its line.
A crossing in `rest` is counted apart, as `at_rest`; it was built so and is not a clash.

| Option | Default | Meaning |
|---|---|---|
| `--reach` | 0.15 | how far the surface of the other part is looked for, in metres |
| `--few` | 3 | parts that cross in `rest` already count only from this many new pairs of triangles on |
| `--deep` | 0.01 | a clash: deeper than this, in metres |
| `--cut` | 0.03 | a clash: a cut longer than this, in metres |

A clash gives exit code 2. The summary holds per clip and pair the frames, triangles, the longest cut and the greatest depth, each with its frame; the
file `crossings.uzsource` (`uzasset.crossings/1`) holds the triangle pairs themselves. The side of a point whose nearest place is an edge or a corner is
decided by all the triangles that meet there, not by one of them. Limits: a part that lies wholly inside another without cutting it is not seen; two triangles that share a point never count; the depth is
measured at points, so a flat part with few points can go deeper between them; near the open end of a part "inside" has no sharp meaning.

### `geometry.visible`

For every result (one sample, or `per` of them, such as the points of a face): the share of its rays that reach the open, the greatest one of all frames, and which part stops the others.

| Option | Default | Meaning |
|---|---|---|
| `--rays` | 42 | rays over the half sphere, when the document brings no `directions` |
| `--lowest` | 0.05 | the smallest cosine to the normal that a ray may have |
| `--offset` | 0.001 | how far above the surface a ray starts, in metres |
| `--reach` | 10 | where the open begins, in metres |
| `--enough` | 0 | a result that this many rays have left in one frame is not asked again; 0 looks at every frame |
| `--hidden` | 0 | a share up to this counts as hidden |

It measures and does not judge: exit code 0. `visible.uzsource` (`uzasset.visible/1`) holds per viewer `share` and `by`, the part that stops most rays; the summary
adds up the hidden ones and the parts in the way by name. A card with an alpha counts as solid.

Tested by `contacts_tests` (the tree against the plain search, the length of a cut, the depth) and `contacts_integration` (a load laid 5 cm deep and
a sheet through itself are found, a clean clip is not, one thread gives the same as many). Compared with the Blender scripts they replace: `Docs/analysis/blender-free/22-geometry.md` of the asset repository.
