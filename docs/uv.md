# UV

Automatic charts, locked seams, floor repair, changed-region repair and checker evidence.

## The gate of a finished layout: `uv.audit` (`src/uv_audit.cpp`, tested by `uv_audit_tests` and `surface_probe_integration`)

Source `input`, a `.uzsource` whose faces are triangles; the first UV layer, one tile. Writes no file. Options: `--resolution` (4096),
`--density-floor` (px/cm, only measured), `--material` (place of a material in the document, from 0: only its faces).

It passes with no overlap, no flip, no face without area in the UV, no corner outside, islands at least 15.9 px apart, 7.9 px to the border and
an anisotropy of at most 1.3 for 90 % of the surface; otherwise the exit code is 2 and the report is there all the same. The numbers, their names and
thresholds are those of `Pipeline/uv/validate_uv_mesh.py` in Assets3D, compared in its `Docs/analysis/blender-free/09-uv-audit.md`.

- Overlap: every pair of triangles, neighbours included, cut exactly (Sutherland-Hodgman); above 1e-12 of the tile it counts.
- Islands: triangles that share an edge, the UV of its ends equal to six decimals; materials do not part them, nor does an edge with three faces.
- Stretch and density: weighted by area; percentiles rounded to 0.0001.
- `uv.islands` is another measure: local density in the worst direction, UDIM tiles and materials apart, on a GLB.

## The packer of several sources: `uzasset/uv_pack.hpp` (`src/uv_pack.cpp`, tested by `uv_pack_tests`)

`uv::pack_clusters` lays the UV of several sources, over all their levels of detail, into one square sheet. `material.merge` uses it.
It takes triangles in texels of the old maps and gives each cluster one scale, quarter turns and an offset; it never mirrors.

- Cluster: triangles of one source, of any level, that share a UV point (to 1/256 texel) or overlap in the old UV by more than
  1/100 texel. So all levels keep one layout, and mirrored halves keep sharing their texels. Triangles without area go with the
  triangle they touch.
- Scale: one per source, `min(k * weight / texels_per_cm, 1)`: never more texels than the source has. The largest `k` that fits is
  searched to 0.3 %. At scale 1 the offsets are whole texels.
- Place: on cells of 1 texel up to a sheet of 2048 and of 2 texels above. A cell is taken when a triangle touches it, and the
  gutter is a disc around it; half of it stays free at the border. The largest shape comes first, in the lowest free place, holes
  included. Two orders (area, longest side) times two choices of the turn (lowest top edge, lowest row); the first that fits counts.
- The result has the same bytes with any number of threads. When nothing fits, the error names the clusters, the gutter and the sheet.
- The Destrier with the Moon saddle and bridle (297,760 triangles in four levels, 397 clusters, sheet 4096, gutter 16): 77.8 % of the
  texels used, 9.69 texels/cm on every part, 7.8 s with 2 threads. The coarse levels join no islands.

## UV operation family (`src/ops_uv.cpp`, tested by `uv_charts_tests` and `ops_uv_integration`)

Library in `uzasset/uv_charts.hpp`. Each operation writes one GLB only when its verification passes, and reports
island evidence (`uv.islands` rules) on the reloaded file.

- `uv.charts` (source `input`): pinned xatlas charts per material domain at a physical density, UDIM tiles from 1001;
  writes `charted.glb`.
- `uv.charts_locked` (sources `input`, `seams`): the same with caller-locked seams, `uzasset.uv-seams/1`
  `{"edges": [[[x, y, z], [x, y, z]], ...]}` in the source frame (glTF Y-up metres), each endpoint matched to the
  nearest welded position within `--seam-tolerance` (default 1e-6 m). Every locked edge is cut, open cuts that do not
  split their region included (a sleeve seam): the corner fans on the two sides become separate chart vertices, and
  their charting copies are pushed half a texel into their own fan so a flat or developable slit opens by about one
  texel. `verification.locked_edges_uncut` must be 0.
- `uv.floor_repair` (source `input` with UVs): port of `Pipeline/uv/uv_local_floor_blender.py` on the Jacobian
  local density (sigma_min). Islands under floor x 1.02 are scaled (cap `--max-scale` 1.3), triangles still under
  the floor become single-triangle islands at the target, the rest splits into edge-connected pieces; moved islands
  go into the free space of their own tile, then the two emptiest tiles, then at most `--max-new-tiles` (3) new
  tiles. Free-space packing ports `Pipeline/uv/uv_free_space_pack.py` (conservative raster at `--cell` 4 px, square
  dilation by `--padding` 18 px, `--border` 10 px, four quarter turns, lowest row then leftmost). Every other
  island keeps its UVs bitwise. Passes only with nothing unplaced and no surface under the floor. Writes
  `repaired.glb`.
- `uv.charts_floor` (source `input`): `uv.charts`, then `uv.floor_repair` on its layout in memory (the repair packs
  at the charts' resolution, tile sets, `--padding` and floor; plus `--border`, `--cell`, `--max-new-tiles`,
  `--floor-margin`, `--max-scale`). The repair's island gap is `--padding` (default 16 px, not `uv.floor_repair`'s
  18). Writes one `charted.glb` only when the charts are complete, every triangle holds the local floor, the repair's
  overlap/flip/straddle/padding checks pass, nothing is unplaced, no tile set exceeds `--max-tiles` and no material
  domain's final area-weighted anisotropy p90 (the measure of `Pipeline/uv/uv_construction_panels.py`) exceeds
  `--max-stretch-p90` (default 1.3, the project gate). The report gives per material domain, before and after the
  repair, the mean and minimum area density, the minimum local density, the triangles and area under the floor and
  the anisotropy p90, plus `summary.fixed_triangles`. A refusal writes no GLB; `report.json` is still written, as by
  the other UV operations, naming the cause, `summary.shortfall_px_cm` (floor minus the final minimum local density)
  and `summary.max_anisotropy_p90`. On the 0.3 m test sphere at 4096: 132
  triangles under the floor before (local minimum 27.76 px/cm), 0 after (30.6 px/cm), stretch p90 1.296.
- `uv.repair` (sources `mesh`, `previous` with UVs, `changes`): `uzasset.uv-changes/1` `{"triangles": [...]}`,
  indices in the mesh source as read. Unlisted triangles must match a `previous` triangle exactly (positions in
  cyclic order, domain) and keep its UVs bitwise; kept islands that continued across an edge now shared with a
  changed triangle are re-charted with the changed triangles (xatlas at `--density`, raised at most 4 times until the
  local floor holds) and packed into free space as above. The report gives kept/moved islands, new charts and
  `kept_bitwise_after_reload`; the gate covers the moved islands (overlaps, flips, padding, local floor). Writes
  `repaired.glb`.

- `uv.checker` (source `input` with UVs): fixed, headless checker evidence. It rasterizes on the CPU one RGBA8
  `checker_<udim>.png` per used UDIM tile. The options are `--tile-px` (default 1024), `--cell` (default 32 px) and the
  `--resolution`/`--density-floor` of the local-density floor.
  - Content: a UV-space checker inside covered triangles, with 1 px black edges.
  - Tints: triangles under the local (Jacobian sigma_min) floor are orange (#ff9628/#aa5000), flipped triangles are
    blue (#50a0ff/#0046aa) and win over under-floor, and uncovered texels are transparent.
  - The report gives per-tile hashes, the covered, under-floor and flipped counts, the covered fraction and the colour
    legend. It is evidence only, never artistic acceptance.
  - The output is deterministic, and `diagnostics_pass` is false with any under-floor, flipped or outside triangle.

Limitations: `uv.charts` gates its floor on area density, so its layouts can hold triangles under the local
(sigma_min) floor (the 0.3 m test sphere: 0.146 m2, minimum 27.8 px/cm); `uv.floor_repair` or the composed
`uv.charts_floor` lifts them. Repairs move
islands whole (uniform scale, quarter turns, translation) and do not improve the xatlas packing occupancy.
