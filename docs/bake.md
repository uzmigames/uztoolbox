# Bake

High-to-low mesh maps. The `bake.maps` parameters are described in [operations](operations.md).

## Explicit cage (`bake.maps_cage`, phase22)

`bake.maps_cage` takes a third source, `cage`: a mesh with the low's exact topology (same triangles and corner
order) whose positions are the ray origins. Use it where the averaged-normal cage of `bake.maps` reaches the wrong
layer (thin layered garments). A cage point inside or on the low is a miss counted as `cage_reversed`; a topology
mismatch is refused before anything is written. Correspondence is checked both ways: every cage vertex stands for one
low vertex, and the copies of one low vertex in a split cage must sit at exactly the same position (a
split-and-displaced or scrambled cage is refused). The report records the cage SHA-256.

## Bake contract `uzasset.bake/1` (phase22)

The full text is the header comment of `include/uzasset/bake.hpp`; `kBakeContract` names the version and every
`bake.maps`/`bake.maps_cage` report carries it as `bake_contract`. Any change to the bytes of a map for the same inputs
and settings is a new version.

- **Image:** square tiles per UDIM (1001 + u + 10 v), V up, row 0 at the top, texel centres at (i + 0.5) / resolution;
  a UV corner exactly on a tile border belongs to the lower tile, a triangle crossing a border is rasterised in both.
  Padding: N passes of 8-neighbour dilation (unit-vector mean for normals, mean for scalars, majority for ID).
- **Tangent basis:** MikkTSpace on the low's triangles with corner-angle-weighted smooth normals (Blender's exported
  normals), bitangent sign from MikkTSpace, OpenGL green (+V).
- **Ray:** averaged-normal cage (`cage_extrusion_m` out, `cage_extrusion_m + ray_distance_m` in) or an explicit cage
  mesh; nearest front-facing hit on the high through the watertight test of Woop, Benthin and Wald (2013); a miss is
  counted, flagged in the Miss map and fails the per-tile coverage floor; a reversed explicit cage is a counted miss.
- **Colour space:** every map non-colour linear data, 16-bit PNG without sRGB/gAMA (Miss 8-bit). EXR is not written
  (it needs a new pinned library).
- **Seeds and scales:** AO, thickness and Noise are seeded per texel from `seed`, UDIM and texel, so any thread count
  gives the same bytes; every distance is in metres and Noise scales with the meshes (doubling both keeps the bytes).

Evidence in `bake_tests`: golden fixtures (AO under a parallel plate equals (h/D)^2 within 4 sigma; AO holds exact
k/samples levels; pinned FNV-1a digests of all nine maps of a fixed fixture), seams and UDIM edges (welded and split
seams on the border and triangles straddling it bake the same values as one tile), image precision (1024 distinct
position levels within half a level at 1024 px), thin layers, reversed rays and tangent splits (explicit cage cases).

**Projection structure (Embree not used):** the bake's own BVH (median split, 4-triangle leaves, deterministic order)
returns exactly the per-triangle brute-force nearest hit on 20,000 random rays with and without back-face culling,
and with the watertight test 0 of 20,652 rays aimed at shared edges and vertices leak (Moller-Trumbore, used before,
leaked 740). Single-thread throughput about 1.3-1.5 million rays/s on 2,200 triangles; a 4096 px tunic normal over a
1.45-million-triangle high bakes in 3.8 s (normal plus one AO sample, every hardware thread). Embree would add speed, not a contract property the tests measure.

**Approved-reference parity:** `tests/parity/bake-tunic18-2026-10-21.md` (owner-approved tunic 18 v10 Blender
normal, 4096 px: p50 0.13, p95 1.79 deg, coverage 0.998; tolerances p50 <= 0.3, p95 <= 2.5 deg).
`tests/parity/bake-horse-2026-10-20.md` holds the Painter comparison of a bake whose review failed.

`bake_parity_tests` now runs a synthetic comparator self-test, then compares supplied
Normal/AO/WorldNormal/Position/Curvature/Thickness/ID references. Without a real pair
it exits 77 (CTest skip) after the self-test; missing maps are not passes. Supply
`UZ_BAKE_PARITY_LOW`, `UZ_BAKE_PARITY_HIGH`, `UZ_BAKE_PARITY_PAINTER` and the reference
prefix. Tunic acceptance specifically requires `UZ_BAKE_PARITY_RES=4096`,
`UZ_BAKE_PARITY_TOL_P50=0.3`, `UZ_BAKE_PARITY_TOL_P95=2.5`; defaults do not enforce
those approved limits. Auxiliary tolerances are enforced only when supplied through
their `UZ_BAKE_PARITY_TOL_*` variables. Phase22 1.4 received an administrative waiver
after panel cross-reading (2-1, GPT dissent); approved auxiliary-map tolerances and a
second approved pair remain unverified. This is not full bake-parity qualification.
