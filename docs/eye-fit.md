# A good eye put into a head: `eye.fit`

Takes the old ball of each eye out of a head and puts in a ball with a cornea and the shade of the lids, a wet edge between lid
and ball and a knob of flesh at the inner corner, for every level of detail. Where the lids lie is found with rays from the
middle of the ball. The maps are not made here: `UzPainter.exe eye` paints them from a few settings and a seed.

```powershell
UzAsset3D.exe op eye.fit --source manifest=eyes.json --output-dir fitted
UzPainter.exe eye eye-settings.json --out fitted
```

## The manifest, `uzasset.eye-fit/1`

```json
{
  "schema": "uzasset.eye-fit/1",
  "name": "Creature",
  "levels": ["head_LOD0.fbx", "head_LOD1.fbx", "head_LOD2.fbx"],
  "old_ball": {"fit": true},
  "eyes": [
    {"id": "right", "middle": [-0.04, -0.09, 1.62], "radius": 0.016, "look": [0, -1, 0]},
    {"id": "left", "middle": [0.04, -0.09, 1.62], "radius": 0.016, "look": [0, -1, 0], "half_turn": true}
  ],
  "picture": {"share": 0.66, "iris": 0.5, "reach": 95},
  "materials": {"ball": "Eye_Creature"},
  "knob": {}
}
```

Places are in metres, Z up, the front toward -Y. Files are named from the folder of the manifest. The job service takes only
files beside or below it. An unknown key is refused.

| Key | What it says |
|-----|--------------|
| `name` | Name of the files: letters without accents, digits, `_`, `-` |
| `levels` | Binary FBX files of the head, the finest first |
| `old_ball` | How the old ball is told: left out (by place), `slot` or `part`. `fit: true` takes middle and radius from a sphere through the old ball of the finest level |
| `eyes[]` | `id`, `middle`, `radius`, `look`; `half_turn` turns the picture of this eye by half a turn |
| `picture` | `share` (0.3 to 0.8), `iris` (0.2 to 0.95) and `reach` (80 to 120, 95 by default) of the settings from which the eye is painted |
| `materials` | Slot names: `ball`; `edge` and `knob` are `<ball>_Edge` and `<ball>_Knob` by default |
| `bulge` | How far the cornea stands out, in half widths of the iris, 0 to 0.4, 0.17 by default |
| `lash` | How dark it is right under the lid, 0 to 1, 0.6 by default |
| `edge` | `degrees` of the wet edge on the ball (0.5 to 10, 2.8 by default) and `color` [r, g, b], 0 to 255 |
| `knob` | Without this key there is no knob. `size` [half length, half height, how far it stands out] in radii of the ball (0.01 to 0.5) and `color` |

By place, the old ball has to be a part of its own, with the middle of its box within 0.15 of the radius from the middle given,
round within 0.1 of the radius and with a radius within 25 % of the one given.

## What comes out

| File | For |
|------|-----|
| `<name>.fbx`, `<name>_LOD<n>.fbx` | The head with the new eyes |
| `report.json` | Triangles per level, ranges of the new pieces, facts of each old ball, bones followed, where the ball stands through a lid, hashes, checks, seconds, warnings |

- Each piece has a material slot of its own. The edge and the knob are made on levels 0 and 1 only.
- The new ball follows the bones of the old one, the edge the skin of the lids beside it; the knob has one set of weights.
- The UV of the ball fits the picture that `UzPainter.exe eye` paints: the pupil in the middle, the far white drawn together.
- The same request gives the same FBX; the seconds are only in the report.
- Every FBX is read again and compared with what was meant and with the source. When that fails, no FBX is written.

## What the engine has to do

- **The shade of the lids** is the red channel of the first vertex colour layer (green and blue hold the same), white
  elsewhere. A layer `EyeShade` is added when the head has none. The shade belongs to the lids: when the eye turns, the engine
  has to keep it with the head, not with the ball.
- **The material of the ball needs an eye shader.** The maps come from `UzPainter.exe eye`, and the **blue** channel of its
  ORM map is height, not metallic.
- Edge and knob have no maps; their materials carry one colour.

## What is unchanged and what is refused

Every face that is not part of an old ball stays as it was, in the same order: points, normals, UVs, colours, material and
weights; the bones stay where they were. Not carried over, with a warning: clips, and what an FBX holds beyond the scene. A
slot that only the old ball used is gone.

Refused, with nothing written: a file that is not a binary FBX (GLB, text FBX), blend shapes, extra mesh attributes, no normals
or UV or material, weights bound in another pose than the rest pose, no old ball at a place, an old ball in two mesh objects, an
old ball that is not round when `fit` is asked for or that follows no bone when the head is skinned, lids that do not close
round the ball or have no weights where the ball has, a material name that the head already has, two eyes with one name or in
one place, an eye that looks straight up or down, numbers out of range, an unknown key, an existing output folder.

## Limits

- The lids are fitted in the pose of the file only. Lids that close need the edge and the knob moved by their bones, and the
  shade does not change with them.
- The ball can stand through a lid. The report says where (`ball_through_lid`); nothing is corrected. The report measures with
  the ideal surface of the ball, whose triangles lie a little lower, so it counts more places than are seen.
- Levels 2 and 3 have no edge and no knob, and a coarse ball.

## First use: the Glutton (2026-12-31)

A head with 97 bones, no eye bone, two old balls on each of four levels. Ball, edge and knob all follow `head`.

| Level | Triangles before | After | Ball, edge, knob of one eye |
|-------|------------------|-------|-----------------------------|
| 0 | 100415 | 102199 | 684, 360, 128 |
| 1 | 50135 | 50887 | 312, 144, 32 |
| 2 | 25099 | 25203 | 112, none, none |
| 3 | 12529 | 12585 | 60, none, none |

The ball through the lids, measured with the real triangles and 2160 rays an eye, one number for each eye (deepest in
brackets):

| Level | Old ball | New ball |
|-------|----------|----------|
| 0 | 0 and 0 | 2 (0.26 mm) and 2 (0.15 mm) |
| 1 | 0 and 0 | 1 (0.22 mm) and 1 (0.18 mm) |
| 2 | none | none |
| 3 | 148 (1.16 mm) and 18 (5.32 mm) | 66 (0.62 mm) and 17 (0.63 mm) |
