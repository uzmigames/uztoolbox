# References and assembly

Readiness of a reference package, and rigid assembly of separate parts.

## Asset operations: references and assembly (`src/ops_assets.cpp`)

Four registered operations over the reference package (`references.hpp`) and the
rigid assembly (`assembly.hpp`). Their sources are JSON roots of a file tree, so
they carry the capability `requires_tree_snapshot` and a tree enumerator: the job
service and MCP run them on a snapshot of the source and the files it references
(see "Tree snapshots" above; reports equal the CLI's apart from absolute paths, and
a reference outside the tree is refused at submission where the CLI reports an
`unsafe_path` issue). With the generic CLI:

- `UzAsset3D op references.readiness --source manifest=<creature>/Concept/reference-package.json
  --source recipe=<recipe.json>`: the native modeling-readiness check. The creature
  root is the manifest's grandparent; any other layout is refused. Required detail
  views come from the recipe's `reference_details` (humanoid default `face`,
  `hand_front`, `hand_back`). The report lists every issue (`kind`, `item`, `message`),
  the labels, file hashes and image headers; exit 0 when ready, 2 otherwise.
  Declared runner pieces and recorded hashes from `production.json` are not checked.
  Besides the Python gate's checks (a ready package also passes `reference_gate.py`), each
  issue is named for: side errors (`side_error`: a left/right piece on a socket of the other
  side, `_l`/`_r` or `.L`/`.R`; a helm off the midline; footwear neither `pair` nor a left
  and right counterpart), the pivot a slot requires (hand items `hand_item_grip`, helms
  `head_item_headband`), attachment `parent_part`s that name no other known piece, metre
  scale (`scale_invalid`: `height_m` outside 0.05..30 m, read as a probable unit error; an
  optional `"height": {"value", "unit": m|cm|mm}` is converted and must equal `height_m`), and
  image provenance (`provenance_missing` for every named image without an entry;
  `provenance_invalid` for an unknown origin, a generated/edited/rendered image without its
  tool or process record, an edited image without inputs, or an entry naming no package
  image). The package's `"provenance"` maps each image path to `{origin: generated | edited
  | rendered | owner_supplied, tool, record, inputs}`; records and inputs must resolve inside
  `Concept/`, are hashed with the rest and snapshotted for jobs, so a changed record is stale
  against the registration. The 0.05..30 m range is this tool's assumption, not a project
  rule.
- `UzAsset3D op assembly.measure --source assembly=<assembly.json>`: the assembly
  document (`schema: uzasset.assembly`, replay-verified revisions) at its head. Part
  `source_path`s are `.glb` files relative to the document's folder; absolute paths,
  `:`, `..` and links resolving outside are refused. Part GLBs (glTF +Y up) are
  converted to the Blender assembly frame by (x, y, z) -> (x, -z, y). Per part: world
  bounds, height, dimensions, centroid, landmarks, side check, pivot check by slot
  and source hash (recorded vs now). Exit 0 only with no side finding, pivot failure
  or changed source.
- `UzAsset3D op assembly.apply --source assembly=<assembly.json> --output-dir DIR`:
  refuses a changed source, then writes the derived copy `assembled.glb` (one
  material domain per part, named by part id; UVs kept when every part has them; no
  normals; reload-verified) and `placements.json` (per part: source hash, transform,
  world bounds, material domain), rehashes every source after writing and reports
  the same checks as `assembly.measure`. A part with a recorded covered-anatomy cut is
  assembled from its derivative, and `placements.json` records the cut.
- `UzAsset3D op assembly.evidence --source assembly=<assembly.json> --output-dir DIR
  [--size 512] [--margin 0.05]`: saved multiview evidence of the head revision, headless.
  Six 16-bit grey PNGs (`front`, `back`, `left`, `right`, `front_three_quarter` from the
  front-left, `rear_three_quarter` from the rear-right; sides are anatomical, from the
  document's `side_convention`) are a deterministic CPU orthographic silhouette/depth raster
  (0 background, 65535 nearest) framed on one bounding sphere, so every view has the same
  metres per pixel. The report records each image's SHA-256, camera basis and visible
  pixels per part; per part the transform, side, slot and recorded/current source hash;
  for a cut, the derivative's recorded/current hash, rule, covering parts and the
  deletion-only check (every derivative triangle is a source triangle, bitwise, and at
  least one is gone). Every source and derivative is rehashed after writing. Exit 0 only
  with unchanged sources, valid cuts and the `assembly.measure` checks passing. These are
  silhouettes, not `ref_match` renders: shading, materials and acceptance stay with the
  reviewers and the runner.

Tests: `ops_assets_integration` (`tests/ops_assets_tests.ps1`, fixtures from
`references_tests --write-fixture` and `ops_assets_fixture`).

## Rigid assembly kernel (phase19 1.3, library only)

`include/uzasset/assembly.hpp` (in `uzasset_core`; tests `assembly_tests`). Frame: metres, +Z up, the creature
faces -Y, anatomical left +X by default (`SideConvention`). Transforms are translation + unit quaternion + one
uniform scale > 0; `from_matrix` rejects nonuniform scale, shear, mirror and projective matrices; applying a
transform returns a copy and never modifies the source mesh. Part records carry the source path and SHA-256,
side (left/right/center/pair), game slot and attachment; hand items require the grip pivot rule and helms the
headband rule, checked by `validate_pivot` (anchor landmark at the origin, z = 0 section centred on the axis, hand
item grip -> working end along +Z, optional front toward -Y). `measure`/`measure_assembly` report world bounds,
height, surface centroid, world landmarks and side findings. `AssemblyDocument` is an append-only revision tree
(add part, set transform, remove part) with undo/checkout; each revision records the SHA-256 of the canonical
state JSON, and loading replays every revision and rejects a mismatching hash. `record_cut` (phase19 1.4) records
or clears a part's covered-anatomy derivative (separate file and hash, rule, covering parts; a covering part cannot
be removed under a cut); states without cuts keep their earlier hashes. `check_cut` proves a derivative only deletes
source triangles; `rasterize_view`/`encode_depth_png` produce the multiview evidence images. Registered for the CLI, jobs
API and MCP through `assembly.measure`, `assembly.apply` and `assembly.evidence` (above); not to the workbench.
