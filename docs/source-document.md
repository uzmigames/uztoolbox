# The source document (`.uzsource`, `uzasset.source/2`, with morphs `/3`)

One scene as it goes from stage to stage: meshes with their layers and weights, materials, one skeleton at rest, clips.
Code: `include/uzasset/fbx_scene.hpp`, `src/fbx_scene.cpp`; tests: `fbx_tests`. Taken by `export.fbx`, `export.blend`, `geometry.thickness`, `geometry.distance`, `geometry.clay`, `geometry.compare`, `geometry.smooth`, `geometry.carry`, `geometry.picture`, `geometry.lay_on`, `geometry.footing`, `geometry.cut`, `geometry.cut_with`, `geometry.tangents`, `geometry.subdivide`, `geometry.shell`, `uv.audit`, `fit.ties` and `fit.shape`, written by `import.fbx`.

## The file

1. the 8 bytes `UZSOURCE`;
2. the length of the JSON, a 64-bit little-endian number;
3. the JSON, UTF-8, filled up with spaces to a multiple of 8;
4. one block with all the arrays, little-endian.

An array stands in the JSON as `{"type": "f32" | "f64" | "i32" | "u32" | "u8", "offset": bytes into the block, "count": numbers}`.

Metres, right-handed, +Z up, the front toward -Y. V of a UV runs from the bottom. Matrices are written row by row and act on
columns: the place of a bone is the 4th, 8th and 12th number.

## The JSON

Top: `schema` (`"uzasset.source/2"`), `units` (`"metres"`), `frame` (`"z_up"`), `name`, `materials`, `bones`, `rest`, `meshes`, `clips`.
What is marked with 2 came with version 2, with 3 with version 3.

**`materials`**

| Key | Meaning |
|---|---|
| `name` | |
| `base_color`, `emissive_color` | three numbers |
| `emissive_factor`, `roughness`, `metallic` | one number |
| `base_color_map`, `emissive_map`, `normal_map` | a picture, relative to the folder of the document, `/` between the folders (a folder: 2) |
| `orm_map` (2) | occlusion, roughness and metallic in R, G and B |
| `alpha_cutoff` (2) | the alpha of the base colour cuts below this number; left out: opaque |
| `two_sided` (2) | left out: false |

**`bones`**, a parent before its children, and `rest`, an array of 16 numbers per bone: bone to world, turn and place only.

| Key | Meaning |
|---|---|
| `name`, `parent` | the number of an earlier bone, or -1 |
| `deform` (2) | false for a root, a socket, a helper; left out: true |
| `length` (2) | metres along the Y axis of the bone; left out: not said |

**`meshes`**, one per object, the points in the world. An object has no place of its own.

| Key | Meaning |
|---|---|
| `name`, `node` | the mesh, and the object that carries it (left out: the same) |
| `positions` | 3 per vertex |
| `face_sizes`, `corners` | corners per polygon (left out: triangles), and the vertex of each corner |
| `corner_normals` or `vertex_normals` | 3 per corner or per vertex, or none |
| `corner_tangents` | 4 per corner, the last one the side |
| `uv`, `colors` | lists of `name` and `values`, 2 or 4 per corner |
| `materials`, `face_materials`, `face_smooth` | the slots, the slot of each polygon, whether it is smooth |
| `skin` | `offsets` (one per vertex and one more), `bones`, `weights` |
| `attributes` (2) | list of `name`, `domain` (`"vertex"` or `"face"`) and `values`, one number each: `i32` whole numbers, `u8` 0 or 1, `f32` or `f64` real numbers |
| `properties` (2) | texts by name |
| `morphs` (3) | list of `name` and `offsets`, 3 per vertex: how far each point moves in that shape |

**`clips`**: `name`, `fps`, `frames`, and for every frame from 0 to `frames` and every bone, relative to its parent: `translation`,
`rotation` (x, y, z, w) and `scale` (left out: 1). `markers` (2): list of `name` and `frame`.

## Rules

- An unknown key, an index out of range, a number that is not finite, a layer of the wrong length, two objects, bones, clips or
  attributes of one name: refused, with the place named.
- Version 1 is still read. A key of version 2 in a file of version 1 is refused. What is written is version 2, or 3 when a mesh has morphs.
- A program gets the same scene back that it wrote: whole numbers and flags as they are, real numbers as `f64`.
- `export.fbx` has no place for attributes, properties, markers, lengths, the ORM map and the cut-out. It leaves out the bones that neither
  deform nor hold a weight nor carry such a bone (`bones_left_out` in its report) and names a map by its file name alone.

Morphs come from `fit.shape` and go into the mesh file of `export.fbx`. `import.fbx` does not read them back, `export.blend` leaves them out.

Not in it: cameras, lights, hair curves, modifiers, a second skeleton, sockets as anything but bones.

A new key comes with a new version, a test and a line here, and only when a stage needs it.
