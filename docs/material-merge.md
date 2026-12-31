# One material for several pieces: `material.merge`

Joins several pieces and their materials into one mesh with one material, so that a model costs the game fewer draw calls.
The UV islands of all levels of detail are packed into one sheet (the [packer](uv.md)). The maps are not made here: the
operation writes a plan (`uz/merge-plan/1`) and `UzPainter.exe merge` paints them from it.

```powershell
UzAsset3D.exe op material.merge --source manifest=outfit.json --output-dir merged --threads 2
UzPainter.exe merge merged/Outfit.merge-plan.json --out maps
```

## The manifest, `uzasset.material-merge/1`

```json
{
  "schema": "uzasset.material-merge/1",
  "name": "Outfit",
  "sheet": {"size": 4096, "far_size": 2048, "far_from_level": 2, "gutter_texels": 16},
  "materials": {
    "Skin": {"maps": {"BaseColor": "Skin_BaseColor.png", "Normal": "Skin_Normal.png", "ORM": "Skin_ORM.png"}},
    "Fringe": {"alpha": "masked"}
  },
  "pieces": [
    {"id": "Body", "levels": ["body_LOD0.fbx", "body_LOD1.fbx"]},
    {"id": "Saddle", "levels": ["saddle_LOD0.fbx"], "weight": 1.5, "slots": {"Leather": {"material": "Skin", "region": "Seat"}}}
  ],
  "variants": [{"name": "Raven", "maps": {"Skin": {"BaseColor": "Raven/Skin_BaseColor.png"}}}]
}
```

Files are named from the folder of the manifest. The job service takes only files beside or below it. An unknown key is refused.

| Key | What it says |
|-----|--------------|
| `name` | Name of the merged material and of the files: letters without accents, digits, `_`, `-` |
| `sheet.size` | 4096 by default and at most; 8192 needs its reason in `allow_8192` |
| `sheet.far_size`, `far_from_level` | A smaller set of the same layout for the levels from that one on; both or neither |
| `sheet.gutter_texels` | 16 by default, at least 4, on the far sheet too |
| `normal_green.in`, `.out` | `up` (default) or `down` |
| `materials.<name>.maps` | PNG files: `BaseColor`, `Normal`, `ORM`, `Emissive`. The largest gives the size of the source |
| `.size` | `[width, height]`, only for a material without maps |
| `.orm` | Meaning of the channels of the ORM map; by default r occlusion, g roughness, b metallic |
| `.factors` | Numbers that UzPainter multiplies into the maps |
| `.address`, `.bake_repeat` | `clamp` (default) or `repeat`; `bake_repeat` writes the repeats out |
| `.alpha` | `opaque` (the alpha of the file does not count), `masked` or `translucent` (both left out) |
| `.two_sided` | Overrides what the mesh says |
| `.leave_out`, `.drop` | A reason to leave it out; `drop` takes it out of the delivery too |
| `pieces[].id`, `levels` | FBX or `.uzsource` files, the finest first. A piece with fewer levels repeats its last one |
| `pieces[].weight` | Share of the sheet against the others, 0.01 to 100, 1 by default |
| `pieces[].slots` | Material and region of a slot of the file; a slot that is not named keeps its name for both |
| `variants` | `name`, the `maps` that differ, `hues`: `[{"id": piece, "hues": [r, g, b, a]}]`, the number of the hue for each channel of its mask, 0 as painted (passed to the plan) |
| `hue_strips` | The table of the hues (`SmartMaterials/Hues/hues.png` of Assets3D), needed by UzPainter when a variant has `hues` |
| `dye`, `dye_areas` | `applied` or `mask`; each area has `piece`, `id`, `source`, `mask`, `channel` and optionally `parts`, `to`, `middle` (as in `dye.json`). Passed to the plan |

## What comes out

| File | For |
|------|-----|
| `<name>.fbx`, `<name>_LOD<n>.fbx` | The game. The merged part is one slot; each material that was left out keeps a slot of its own |
| `<name>.merge-plan.json` and `<name>_Plan_LOD<n>.fbx` | UzPainter: the merged part only, with the old UV in a second layer, `OldUV` |
| `report.json` | Parts with texels per cm before and after, what was left out and why, hashes, checks, seconds, warnings |

- The new meshes name the maps `<name>_<Role>.png`; the far levels name `<name>_Far_<Role>.png`.
- The plan names the maps of the sources by paths from its own folder, with their SHA-256. A plan made by the job service leads into
  the snapshot of the job.
- The same request gives the same FBX and plan; the seconds are only in the report.
- Every FBX is read again and compared with what was meant and with the sources. When that fails, no FBX or plan is written.

## What is carried, left out and refused

Carried unchanged: points, normals, weights and bones (joined by name), vertex colours (white where a piece has none). Not carried,
with a warning: further UV layers, clips, and what an FBX holds beyond the scene.

Left out of the merge, with the reason in the report:

- a material that is masked or translucent, by the manifest or by the alpha cutoff of the file;
- a BaseColor with alpha that is not solid, unless `"alpha": "opaque"`;
- a UV outside 0 to 1, unless `"address": "repeat"` with `"bake_repeat": true`;
- what `leave_out` or `drop` names.

Refused, with nothing written: GLB, blend shapes, polygons that are not triangles, no normals or UV or material, a material slot
without an entry, weights bound in another pose than the rest pose, meshes with weights beside meshes without, a bone with two
parents or two places at rest, every material left out, a level with nothing to merge, an existing output folder, islands that do
not fit.

## Limits

- One material with two weights (two pieces that use it with different `weight`) counts as two sources for the packer.
- A material never gets more texels than it has.
- The coarse levels of detail join no islands: they share the layout of all levels.
- An FBX has no place for the ORM map or for drawing on both sides; the report says `two_sided`.
