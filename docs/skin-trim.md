# Few bones in each worn piece: `skin.trim`

Code: `include/uzasset/skin_trim.hpp`, `src/skin_trim.cpp`, `src/ops_skin.cpp`; tests: `skin_trim_tests`, `ops_skin_integration`.

A piece of equipment that was weighted on a whole figure carries every bone of the figure. `skin.trim` writes the same piece with the bones that
have weight in any of its levels of detail, their parents up to the root, and the bones you name to stay. One list holds for all levels.

```
UzAsset3D op skin.trim --source manifest=outfit.json --output-dir trimmed [--uzengine]
```

```json
{"schema": "uzasset.skin-trim/1", "name": "MoonOutfit",
 "pieces": [{"name": "Bridle", "levels": ["horse.glb", "horse-LOD1.glb"], "nodes": ["Bridle Moon"], "keep": ["rein_grip"]},
            {"name": "Saddle", "levels": ["horse.glb"], "nodes": ["Saddle Moon"]}]}
```

- `levels`: the GLBs of the piece, the finest first, beside the manifest or by a path. `nodes`: the meshes of the piece by the names of their nodes;
  left out, every mesh with a skin. `keep`: bones that stay without weight, for a socket for example; a node that is no bone keeps itself and the
  bones above it.
- Written: `<piece>.glb`, `<piece>-LOD<n>.glb`, `<name>.skeleton.json` (`uzasset.worn-skeleton/1`: the bones of all pieces, each name once, with
  parent, rest and inverse bind) and `report.json` (the manifest in `source_files`, the GLB files in `tree_files`; bones before, with weight and after, the names that are gone, tracks and clips of every level).
- Names, parents, rest pose and inverse binds stay to the bit, and so do points, triangles, weights, materials and pictures; only the joint numbers
  are new. Every file is read again and compared before anything is published.
- Clips lose the tracks of the bones that are gone. A clip left without a track is dropped and one whose last key is now earlier is shorter; both are
  named under `warnings`.
- Several pieces are an outfit: their bones are joined by name. A name with another parent, another rest pose or another inverse bind is refused, with
  the bone and both pieces.
- From 240 bones together the report warns. UzEngine takes 256 for one figure: over that, `--uzengine` refuses; without it the report only says so.
- Refused: sparse, compressed or external data, material variants, extensions on a node, a piece on several skins, a bone without a name or a name
  twice, a level without one of the bones that stay.

**Export.** `export.fbx --trim-bones` does the same for the meshes of one source document: the FBX gets only the bones with weight and their parents.
It is off by default, and it sees one file. A piece whose levels are files of their own goes through `skin.trim` first, or each level gets a skeleton
of its own.
