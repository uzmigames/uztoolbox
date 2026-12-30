# One mesh on every body: `fit.ties`, `fit.shape`

A piece of equipment is made once, on one body, and comes out for every other body with the same points, triangles and UV: one low, one
bake, one paint. Code: `src/fitting.cpp` (the method), `src/ops_fit.cpp`; tests: `fit_tests`, `fit_integration`.

It stands on a **fitting body**: one mesh with weights that was laid on every body beforehand, so that point 1200 is the same place on all of
them. Soft points follow the places of the fitting body near them. A stiff part follows as one: a move, a turn and one scale. Then
everything is brought clear of the skin and of the layer below.

```
UzAsset3D op fit.ties  --source input=cuirass.uzsource --source body=man.uzsource --source how=ties.json --output-dir ties
UzAsset3D op fit.shape --source ties=ties/ties.uzsource --source how=bodies/shape.json --output-dir shapes
```

## `fit.ties`

`input`: one mesh of the piece, on the body it was made on. A pair (boots, gloves) is one mesh. `body`: the fitting body on that body, with
bones and weights. Both are [source documents](source-document.md). The attributes of the points say what is stiff:

| Attribute | Meaning |
|---|---|
| `group` | -1 soft, or 0, 1, ... for each stiff part (a breast plate, a left shoulder); no number is left out, a part has three points or more |
| `stiffness` | for a soft point 0 (cloth) to 1 (goes with the stiff parts it lies at); 0.5 for a strap between two plates |

`how`, all optional: `mesh`, `body` (the names, when a file has several meshes), `group`, `stiffness` (other names of the attributes; a name that is
given has to be there), `leave_out` (bones whose skin carries nothing, by name or by the start before a `_`). Without `leave_out`: `head`,
`thumb`, `index`, `middle`, `ring`, `pinky`. A helmet needs the head and gloves need the fingers: name what is still left out, or `[]` for nothing. That is only as
good as the fitting body lies there. `--near` (40): the places that carry each point.

`ties.uzsource` holds the piece with its ties as attributes, and the fitting body.

## `fit.shape`

```json
{"clear": 0.006, "bones": {"2": "clavicle_l"}, "influences": 4,
 "bodies": [{"name": "orc", "file": "orc.uzsource", "under": {"file": "tunic/orc.uzsource", "mesh": "tunic", "faces": "outer"}}]}
```

- `bodies`: the files lie beside the JSON or in folders below it. Each holds the bones of that body and the meshes `fit` (the fitting body on it) and `skin`
  (the real skin); other names with the keys `fit` and `skin`. `under`: the layer worn below, and the attribute of its faces that marks its outer sheet.
  Flaps in the skin or that layer (two triangles on the same three corners facing opposite ways) are left out and counted (`triangles_left_out`): they have
  no outside, and with them the last digit of a point decides on which side a plate is.
- `clear`: metres that stiff parts keep from the skin. `over`, `over_soft`: metres over the layer below, stiff and soft.
- `bones`: the bone of a stiff part, instead of the one found. `influences`: most bones for one point.

Written: `<name>.uzsource` for each body, the piece with that body's bones and weights, and `shapes.uzsource`, the made piece with every body as a
[morph](source-document.md); `export.fbx` writes both. A stiff part has one bone, a strap the bones of its parts.

The report has, for each body, the scale of each part, how much it bends (`bend_mm`, zero but for rounding), the points in the skin and in the layer below, and
how far the edges are stretched; for each part its share of points inside (`inside_skin`, `inside_under`), and `clear`, true when the push ended with under
0.2 % of it inside. Exit code 2, with everything written:

- in the skin: more than 0.2 % of the points, or 1 % of one stiff part;
- in the layer below: more than 5 % of the stiff points, 20 % of one stiff part, 2 % of the straps (soft points of a piece with stiff parts), or 0.2 % of a
  piece that is all soft;
- a stiff part that is bent, or clear only with a scale more than 15 % away from the one its places ask for (`scale_found`).

The limits for stiff parts come from the plate armour accepted on five bodies, over a tunic with folds: at most 0.3 % of a part in the skin, and in the tunic
3.8 % of all stiff points, 14.8 % of one part (a buckle that lies on the cloth) and 1.4 % of the straps. Cloth inside a plate is hidden by cutting it there.

## Limits

- Points are brought clear, not faces: between two points a coarse mesh may still cut the skin.
- Measured at rest. A clip is judged in motion.
- The fitting body with other points or another order of triangles than at `fit.ties` is refused.
