# Rig and range of motion

Skeleton checks, skin weights and range-of-motion evidence.

## Rig operation family (`src/ops_rig.cpp`, tested by `ops_rig_integration`)

Four registered operations, run by `UzAsset3D op <name> --source NAME=PATH ...`, the job service and MCP. The mesh is
a `.glb` source; skeleton, weights, regions and poses are `json` sources (`source_kinds`). Vertex indices are the
welded positions of the mesh as UzAsset3D loads it. `z_up` (`--z-up`) converts glTF Y-up positions to Blender Z-up
`(x, -z, y)` when the skeleton is authored there (the quadruped inventory is).

- `rig.validate_skeleton` (source `skeleton`, `uzasset.skeleton/1`): structural, bind and mirror issues per bone;
  passes with no issue. `--skip-mirror` skips the sided-name symmetry check.
- `rig.weights` (sources `mesh`, `skeleton`; writes outputs): `compute_skin_weights` with `--seed-radius`,
  `--blend-width`, `--max-influences` (1..8), `--min-weight`; writes `weights.json` (`uzasset.skin-weights/1`:
  `mesh_sha256`, `mesh_frame`, `vertex_count`, `bones` in skeleton order, per vertex `[bone index, weight]` pairs by
  decreasing weight summing to 1) and reports zero-weight, invalid, unnormalized, too-many, outside-region,
  unreachable and fallback counts with the first 64 vertices of each. Fallback vertices fail unless
  `--allow-fallback`. An invalid skeleton is refused.
- `rig.weights_masked` (sources `mesh`, `skeleton`, `regions`): the same with per-bone regions
  (`uzasset.weight-regions/1`: `{"regions": {bone: {"vertices": [...], "boxes": [{"min", "max"}]}}}`, inclusive boxes
  in the mesh frame; unnamed bones are unrestricted; a non-deform or unknown bone is refused).
- `rig.weights_transfer` (sources `mesh` target, `source_mesh`, `skeleton`, `source_weights`, `regions`): transfers
  `uzasset.skin-weights/1` weights by barycentric interpolation on the closest allowed source triangle, searched
  through a box tree per region.
  - Both meshes are in the skeleton's armature space in metres; nothing is transformed between them.
  - Regions are `uzasset.transfer-regions/1`: named `source_boxes`/`target_boxes`. A source triangle belongs to the
    first region that holds its centroid.
  - Ties within `--tie-tolerance` take the lowest source triangle index. The result is pruned to `max_influences`
    and `min_weight`, then renormalized.
  - Unmapped, too-distant and invalid target vertices are listed and left unweighted, and the run then fails. There
    is no borrowing across regions.
  - Non-finite input is refused. A zero-area (sliver) source triangle refuses the whole input by default;
    `--skip-degenerate-source` excludes such triangles from the search and lists them
    (`skipped_degenerate_source_triangles`), and the report states the policy in `transfer_contract`.
  - It writes a new `weights.json` bound to the target mesh hash into a new directory (an existing one is refused);
    the sources stay byte-identical.
- `rig.rom` (sources `mesh`, `skeleton`, `weights`, `poses`): `run_rom` over the poses file, judged against its own
  `required` list or, with `--quadruped`, the quadruped archetype inventory; the weights must name the same mesh hash
  and frame. The report carries a per-pose summary, the missing/invalid/extra poses and the full
  `uzasset.rom-report/1` under `rom`; it passes only with status `pass`.
- `rig.rom_evidence` (sources `mesh`, `skeleton`, `weights`, `poses`, `layers`; writes outputs): `rig.rom` with the same
  parameters, plus per executed pose:
  - Layers are `uzasset.rom-layers/1`: `{"layers": [{"name", "materials": [domain...]}], "cover": [{"outer", "inner",
    "reach_m"}], "follow": [{"layer", "bone", "kind": "equipment"|"hair", "vertices": [...]}]}`. A material domain
    belongs to one layer; hair lists its root vertices.
  - Coverage: an inner vertex is covered at rest when the closest outer point is within `reach_m` and the vertex is
    behind the outer face (`measure_pose_coverage`; outer normals must face outward). Per pose it is still covered,
    poking through (front side; `max_penetration_m`) or uncovered (beyond reach: an opening or a garment that left);
    `min_clearance_m` is the contact distance. More than `--max-poke-through` (default 0) fails
    `coverage_poke_through`.
  - Follow: equipment layers and listed hair roots against their bone's rigid motion; above `--follow-tolerance`
    (default 0.1 mm) fails `follow_deviation`. Hair strands and cards are not simulated.
  - Files, flat in the output directory: `NN_<pose>_front.png` and `NN_<pose>_side.png` (deterministic CPU
    orthographic silhouettes, 8-bit grey, one frame per view shared by all poses, `--resolution` px on the longer side,
    layer grey `255 - 128 * index / (layers - 1)`), `NN_<pose>.glb` (the static posed mesh, reload-verified) and
    `capabilities.json` (`uzasset.rig-capabilities/1`: native, evidence-only, adapter and unsupported capabilities; an
    animated GLB is unsupported by the writer, so the preview is the per-pose GLB sequence).
  - It passes only when the ROM passes and every pose's coverage passes; a missing pose keeps it `incomplete`.

## Range-of-motion execution (phase25 1.3, library only)

`include/uzasset/rom.hpp` (in `uzasset_core`; tests `rom_tests`). Pose schema `uzasset.rom/1`: archetype, required
inventory and named poses, each a set of per-bone rotations relative to the bind pose, as a quaternion [w x y z] or
Euler XYZ degrees (X first about fixed axes, R = Rz Ry Rx), in `local` (bone bind frame, about its head) or
`armature` space (armature axes, about the posed head, after the parent; the Blender `pb.matrix = T R T^-1 pb.matrix`
rule of `quadruped_rom_blender.py`). `archetype_pose_set("quadruped")` is the port of that script's ten poses.
Linear blend skinning is written as v + sum w (S v - v), so bones at bind contribute nothing and the rest pose is
bitwise the rest mesh. `run_rom` judges a pose set against the caller's required inventory: a required pose that is
absent (`missing`) or not executable (`invalid`: unknown or duplicate bone, nonunit quaternion, duplicate pose) makes
the run `incomplete` and is named; it never passes. Per pose: maximum displacement; new contacts under 2 mm between
triangles of different dominant bones (rest contacts carried rigidly excluded by `repeats_rest_contact`, pairs inside
a joint counted apart, as in the Python rule); crossings between triangles at least 1 cm apart at rest
(self-intersections, bounded by a pair-test limit that marks the pose `incomplete`); triangles whose normal turned more
than 120 degrees from their bone's rigid turn; per-bone edge length ratio min/p01/p50/p99/max and the fraction beyond
25 % (candy-wrapper collapse). Pass limits: 0 inversions, 0 self-intersections, 0 stretched edges (Python LIMITS);
contacts are evidence, not gated. `rom_report_to_json` writes `uzasset.rom-report/1`. Wired to the CLI, jobs API and
MCP by the rig operation family below; garment coverage in motion, hair cards and renders of the poses are not
implemented.

## Limb contacts (`uzasset_rig.dll`)

A shared library beside the executable, for programs that ask once per frame of an animation: starting `UzAsset3D.exe` for
each pose would cost more than the answer. It is not part of the release package. Build and test:

```
cmake --build Toolbox/out --config Release --target uzasset_rig limb_contacts_tests
```

`include/uzasset/limb_contacts.hpp` (tests `limb_contacts_tests`) says which vertices of the free limbs lie inside the
rest of a closed skin in one pose, and the shortest way out of each. A vertex is inside when the signed crossings of at least
two of three axis rays say so, both for the whole skin and for one part of it; the way out ends at the nearest point of the
eight faces of that part whose centres are nearest. One thread per call; one object must not be used by two threads at once.

The C functions are in `src/rig_library.cpp`:

| Function | Does |
|---|---|
| `uzrig_version` | Version of these functions, 1; a caller refuses another |
| `uzrig_contacts_create` | Takes the rest mesh, its parts and the limbs; null when they do not fit together |
| `uzrig_contacts_depths` | Answers for one pose into arrays of the caller; -1 when a coordinate is no number |
| `uzrig_contacts_free` | Releases the object |

`Pipeline/rig/limb_contacts.py` of Assets3D is the caller and has no other version of this measure. Its test compares the
library with 16 poses recorded from the Python version it replaced.
