# Changelog

All notable changes to UzToolbox are recorded here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the versions follow
[Semantic Versioning](https://semver.org/). Dates are UTC.

UzToolbox was developed inside the Assets3D repository until 2026-12-23; the commits before that date are there.

## [Unreleased]

### Added

- **Repository:** UzToolbox has its own repository, with licence, notices, one documentation page per area and CI (build,
  tests, release qualification, spelling, draft release).
- **UzCatalog 1.0.0:** native Direct3D 11 viewer of finished models, with animation playback and variants of a model.
  It also follows a model that is being made (steps, progress and their pictures; the paint on the model itself, material by material), shows triangles, vertices, frame rate and
  card time over the model, and switches between its levels of detail. A sign marks finished models, and the props of an
  environment are one scene in which a click shows one of them alone. The list has four
  tabs (creatures, players, maps, visual effects) and can be grouped in each, with groups that close.
  A finished creature with a scene of its own has a tab for its screenshots: the set of each photograph in 3D, lit live
  (shadows, light thrown back by the room, reflections, beams in the air), with a free camera (lens, aperture, focus, light)
  and a button that takes further pictures. The scene can be changed there: pieces, the pose of the creature and every lamp.
  `--tab` also opens a window on that tab. The sounds of a creature (`Audios/sounds.json`) are played in time with its clips, with volume and mute.
- **Delivery:** `delivery.consolidate` joins the pieces of a creature into one skinned mesh with material atlases,
  sockets, collision boxes and LODs. `delivery.cook_uzengine` writes the UzEngine files of a delivery.
- **Export:** `export.skinned_glb`, `export.textured_glb` and `export.skinned_textured_glb`, each verified by importing
  the written file again. `--preserve-normals` keeps authored normals.
- **FBX:** `export.fbx` writes binary FBX (meshes, material slots, skeleton, weights, clips) from a `.uzsource` document,
  without the Autodesk SDK and without Blender. Every file is read back with ufbx before it is published.
  `import.fbx` reads an FBX of any right-handed axes and unit into such a document and names what it could not take.
- **Measures on a mesh:** `geometry.thickness` (way to the next surface behind and in front of every polygon) and
  `geometry.distance` (every vertex to the surface of another mesh), from and to `.uzsource` documents.
- **Blend:** `export.blend` writes a `.blend` (meshes, UV, colours, normals, materials with linked pictures, skeleton, weights, clips
  as actions, custom values on objects and meshes) from a `.uzsource` document, without Blender.
- **Source document:** `.uzsource` (`uzasset.source/2`) holds a scene between two stages: meshes with their layers, weights,
  numbers per vertex and polygon and texts, materials, a skeleton and clips.
- **UV:** `uv.charts_locked` (caller's seams), `uv.floor_repair`, `uv.charts_floor`, `uv.repair` (re-charts only the
  changed region) and `uv.checker` (checker images).
- **UV audit:** `uv.audit`, the gate of a finished UV on a `.uzsource` document, whole or for one material: exact overlap, flips, islands
  and the gaps between them, border, stretch and density by area. The numbers are those of `Pipeline/uv/validate_uv_mesh.py` of Assets3D.
- **Geometry:** `geometry.lod_chain` writes every level; `geometry.remesh` rebuilds a closed solid from voxels.
  `geometry.simplify` rejects collapses that break the UV and writes silhouette comparisons.
- **Bake:** `bake.maps_cage` (explicit cage), a seeded Noise mask and the versioned contract `uzasset.bake/1`.
- **Hair:** `hair.cards_glb`, `hair.cards_skinned_glb`, `hair.motion` and `hair.contracts`; the reports measure root
  support, tangents, alpha per card and whether the cards are ready to rig.
- **Rig:** `rig.weights_transfer` and `rig.rom_evidence` (coverage, silhouettes and posed meshes per pose).
- **Rig library:** `uzasset_rig.dll`, functions for a program that calls them once per frame in its own process. The first
  measures how deep the limbs of a posed creature lie inside its body.
- **Assembly:** `assembly.evidence` writes six views of an assembly with its source hashes.
- **Production log:** `production.inspect` replays an Assets3D log without writing; a separate native runner writes only
  logs that were explicitly migrated to it.
- **Jobs:** operations whose source refers to other files run as jobs on a hashed snapshot of all of them. Published
  retention, revision and event contracts; `memory_limit` is reported as its own failure.
- **Workbench:** browses and submits jobs, opens verified results and repairs a selected UV face.
- **Clients:** library clients for UzPainter's MCP server and for a generation service, tested against mock servers.
- **Release:** the package is the executable, a CycloneDX 1.5 SBOM and a SHA-256 manifest. The qualification checks DLL
  imports, pinned hashes, notices, malformed files and the job service under load.

### Changed

- The toolbox is headless by default: only the `workbench` command and an interactive `preview` open a window.
- The two suites that compare the native production runner with the Python one are registered only when the checkout sits
  inside Assets3D, and the LOD fixture is part of this repository, so a standalone clone can run every other test.
- The job service parses large reports faster (4.3 s to 0.63 s per job in the measured case).

### Fixed

- `asset.inspect` and the workbench read glTF UVs in the UDIM convention like every other operation; a correct Blender
  export is no longer reported as flipped.
- Bake normals are weighted by angle, like Blender's exported normals, and the ray test has no gaps between triangles.
- Vertex welding and layer-label transfer no longer slow down quadratically on large meshes.
- `geometry.simplify` no longer creates back-to-back triangles, joins the two sides of thin cloth or pinches a piece off
  at a thin neck.
- glTF files with extreme JSON nesting are refused before parsing.
- Pinned third-party sources are stored byte for byte, so their recorded SHA-256 hold in every checkout.

## [0.1.0] - 2026-10-20

First feature set of `UzAsset3D.exe`.

### Added

- **Core:** shared indexed mesh, static GLB/glTF import with source hashes, GLB writer that verifies what it wrote and
  never overwrites.
- **Registry:** one implementation per operation for the CLI, the jobs service, HTTP and MCP; generic `op` and
  `operations` commands.
- **UV:** `uv.islands` and `uv.charts`.
- **Geometry:** `geometry.validate`, `geometry.simplify`, `geometry.lod`, `geometry.layers` and `geometry.layer_search`.
- **Bake:** `bake.normal_ao` and `bake.maps`: normal, AO, world normal, position, curvature, thickness, ID and miss maps
  as 16-bit PNG per UDIM tile.
- **Rig:** `rig.validate_skeleton`, `rig.weights`, `rig.weights_masked` and `rig.rom`.
- **Hair:** `hair.atlas`, `hair.cards` and `hair.lod`.
- **References and assembly:** `references.readiness`, `assembly.measure` and `assembly.apply`.
- **Jobs, HTTP and MCP:** token-protected local HTTP and stdio MCP over one job store, with isolated workers, memory
  limits, cancellation and recovery after a restart.
- **Workbench and preview:** desktop UV window and an optional UzEngine diagnostic preview.
- **Notices:** `--licenses` prints every third-party notice.
