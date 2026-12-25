# A `.blend` out of a source document (`export.blend`)

One `.uzsource` in, one `.blend` out, by our own code: no Blender, no part of Blender, no file of Blender as a template.
For whoever wants to go on working on a model in Blender. The pipeline itself goes on with the `.uzsource`.

Code: `include/uzasset/blend*.hpp`, `src/blend_*.cpp`, `src/blend_schema.inc`, `src/blend_defaults.inc`.
Tests: `blend_tests`, and the operation by the command line. The input: `source-document.md`.
Read and checked with Blender 5.3.1. Other versions were not tried.

## Use

```
UzAsset3D.exe op export.blend MODEL.uzsource --output-dir OUT
```

`OUT` must not exist yet. It gets `<name of the scene>.blend` and `report.json`: counts, notes about everything that was changed or
left out, pictures that were not found.

| Option | Effect |
|---|---|
| `--relative-pictures` | pictures are named as in the document, relative to the .blend. Right when the .blend lies in the folder of the document |
| `--uncompressed` | without gzip; about five times the size for a creature with 61 clips |

Pictures are linked, never packed. By default the .blend names them by their absolute path, found from the folder of the input. A picture that is
not found keeps its relative name and stands under `missing_pictures`. **The job service** works on a copy of the document alone, so its
.blend always has relative names and lists all of them there.

## What is written

| In the document | In the .blend |
|---|---|
| mesh | a mesh and an object of the same names. With weights: child of the rig, with an Armature modifier |
| polygons, smooth flags | corners, edges in the order in which they first appear, `sharp_face` |
| normals | with weights: packed, see below. Without: the vectors as they are |
| UV layers | all |
| colour layers | bytes when every value is a whole 255th, else linear floats |
| attributes | whole number, flag or 32-bit real |
| `properties` of a mesh | custom properties of the object and of its mesh |
| material | Principled; base colour, normal, roughness and metallic out of the ORM, light, cut-out, one-sided or two-sided |
| bones | one armature `<scene>_Rig`: rest, lengths, parents; a bone without `deform` does not deform |
| weights | vertex groups named after the bones |
| clips | one action each: place, turn and size per bone, linear keys on every frame, markers. The first one is assigned |

A second ID of the same name gets `.001`, as Blender would do it, and a note. Refused, with the reason: names that Blender cannot hold, a
bone name with `"` or `\`, weights on a bone that does not deform, clips of different frame rates, clips without bones.

**Not in it:** tangents (Blender computes its own), the occlusion of the ORM (its material has no place for it; the picture still holds it), and what
a document does not hold: hair, cloth simulation, cameras, lights, blend shapes, bone collections, seams.

The file has one window with a single 3D view. Blender's own start screen has more areas; open the file with "Load UI" off to keep the
layout that is on the screen.

## Normals

Blender has two forms for the corner normals of a mesh, and only one of them is right for a mesh that moves:

- **Vectors** are exact, but the Armature modifier does not turn them: in a clip the mesh is shaded with the normals of its rest pose.
  Used for a mesh without weights.
- **Packed:** two whole numbers of 16 bits per corner, relative to the faces round the point. They follow the pose. Used for a mesh with weights.

The rule of the packed form was found by writing pairs into meshes and reading the normals back (the scripts
`blend_normal_study.py` and `blend_normal_rule.py` of the production repository, `Docs/analysis/blender-free/scripts/`). For a fan, the corners round a point that no parting edge separates (sharp, border, beside a flat
face, or between two faces wound against each other):

- `N` = sum of the face normals, each weighted by its corner angle, to length 1. `A` = mean angle between `N` and the edges of the fan.
- The fan starts at its first edge, counter-clockwise from outside. A closed one starts at its one sharp edge, else at its lowest corner.
  `B` = turn from the first to the last edge round `N`; 360 degrees for a closed fan, and when the last edge lies within about 0.81 degrees of the first.
- The pair is (polar angle, turn): a positive `x` is `x / 32767` of `A` (of `B`), a negative one `|x| / 32767` of `360 - A` (of `360 - B`), backwards.

What it costs: the form cannot hold a direction better than about 0.005 degrees. At a folded point, where the faces nearly cancel each other, the axis `N` hangs on the last bits of the
arithmetic, and Blender's rounding decides. A point where that would turn a normal by more than 1 degree is parted: its edges are marked sharp and every corner stands alone. The report counts both.
The limit is 1 degree and not less because every parted point also parts the tangents: at 0.002 degrees the Abyssal Goatfiend had 13,506
sharp edges and 16,964 corners with a tangent that was off by more than 1 degree; at 1 degree 63 and 104.

## Where the knowledge of the format comes from

Blender is GPL, this repository Apache 2.0. No source of Blender, its add-ons included, was opened, copied, translated or used as a model.

- A .blend describes its own structures (block `DNA1`), and a reader matches them by name. `blend_schema.inc` names **only the structures and members that
  we fill**, in our own order; offsets are computed. The names, types and enum numbers were read out of files saved by an installed Blender.
- `blend_defaults.inc` is a **table of values observed in a file saved by Blender**: the settings of an untouched scene, object, mesh and rig that are not
  zero, 3D view and tools included. No block of that file is embedded; the values are written member by member. `blend_scene_defaults.py`
  (same folder as above) makes the table; what it leaves out stands in its list `SKIP`.
- The rest was learned by writing small files and looking at what Blender does. The list, with the study: `Docs/analysis/blender-free/06-blend-export.md`.

Whoever changes the writer keeps to that: names and values from saved files, behaviour from experiments.

## What a reader forgives and what not

- `DNA1` must have its exact length: "Invalid data in SDNA file" otherwise. It must name `Library`, and the file needs tool settings, window manager,
  window, workspace, layout and screen.
- Every member that owns memory needs a block of its own, or Blender crashes when it closes.
- A shader node needs bit 65536 in its `flag`, else Blender sets it up again and leaks what it had; with the bit, an Image Texture needs its `NodeTexImage`.
- **Values that are zero by omission can crash a render although the file opens and every value of the model is right:** the shutter curve (Cycles) and
  `display.matcap_ssao_samples` (Workbench). A change of the writer is tried with a render of every engine, not only by reading values back.

## Checked

Numbers and limits: `Docs/analysis/blender-free/06-blend-export.md`, "Result". The tests of this repository read the file with a reader of their own;
that Blender opens it is checked by hand with the scripts of that study, after every change of the writer.
