# Changelog

All notable changes to UzToolbox are recorded here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the versions follow
[Semantic Versioning](https://semver.org/). Dates are UTC.

UzToolbox was developed inside the Assets3D repository until 2026-12-23; the commits before that date are there.

## [Unreleased]

### Added

- **Smoothing by a length:** `geometry.smooth --length 30` takes away the dents and folds shorter than 30 mm and leaves the longer ones, at any density
  of the mesh; rims, sharp edges (`--keep-angle`) and seams stay, and so do cords, fingers and other stretches too thin for the length, which the report
  names with their place, as it names parts that go through one another now. With `--length` the command line may leave the region out, for the whole
  document; a length that changes nothing is a failure with its reason ([docs/geometry.md](docs/geometry.md)).
- **The relief goes into the export for UzEngine:** `delivery.cook_uzengine` cooks the height map of a material with `extras.relief` and writes it with
  its depth into the `.uzmat`; a material without one gives the same files as before
  ([docs/export-and-delivery.md](docs/export-and-delivery.md)).
- **A good eye in a head that exists:** `eye.fit` takes the old eye balls out of a head and puts in a ball with a cornea and the shade of the lids in
  its vertex colours, a wet edge and a knob of flesh, for every level of detail, leaving the rest of the head as it is; `UzPainter.exe eye` paints
  the maps ([docs/eye-fit.md](docs/eye-fit.md)).
- **One material for several pieces:** `material.merge` joins pieces and materials into one mesh with one material, on one skeleton, with the old UV
  beside the new in the meshes of a plan from which `UzPainter.exe merge` paints the maps ([docs/material-merge.md](docs/material-merge.md)). A variant may
  name the hues of its pieces, and `hue_strips` their table; the plan carries both.
- **Packer of UV islands:** `uv::pack_clusters` lays the islands of several sources, over all their levels of detail, into one sheet
  ([docs/uv.md](docs/uv.md)).
- **Few bones in each worn piece:** `skin.trim` writes a skinned piece, all its levels alike, with the bones it uses, their parents and the ones named
  to stay, and joins the bones of an outfit by name; `export.fbx --trim-bones` does it for one document ([docs/skin-trim.md](docs/skin-trim.md)).
- **One mesh on every body:** `fit.ties` and `fit.shape` bring a piece of equipment that was made on one body to the others with the same points,
  triangles and UV, soft parts and stiff ones, clear of the skin and of the layer below ([docs/fitting.md](docs/fitting.md)).
- **Production writer:** only a clear yes of the owner opens a gate: `accept`, `decide` and `references` by quote take `--answer yes` and
  `--question`, and `references --answer no` opens an accepted package again. Reports of agents are not read as the owner's words, and the views of
  a package have to show one body, a mount also saddled with its rider ([docs/production.md](docs/production.md)).
- **Morphs:** the source document holds them (`uzasset.source/3`, written only for a mesh that has some) and `export.fbx` writes them as blend shapes.
- **Linux:** the toolbox builds with GCC on Linux x64 from the same `CMakeLists.txt`, with every operation of the
  registry, the job service, MCP and the clients. The preview stays on Windows.
- **Tests on Linux:** the integration and release scripts run there with PowerShell 7, but for the ones that drive the Win32
  window or the renderer DLL. The release qualification checks the needed libraries and run paths of the programs.
- **Workbench on Linux:** the same window, on SDL 3 and Dear ImGui, drawn by the card or by the processor, on Wayland and
  X11. The list of findings has no limit there, the UV view draws up to 4,000,000 faces, a file or a store can be dropped on
  the window, and the 3D button opens the model in UzCatalog.
- **UzCatalog on Linux:** the program on Vulkan 1.3, a third backend beside those of Direct3D, on the card or on the
  processor, with its window, controllers and sound through SDL 3. Films are encoded by ffmpeg. A GLB can be dropped on the
  window, and a second start of the same user hands its `--model` to the window that is open. Tested on the processor and on
  a virtual X11 screen; a real card, Wayland, controllers and sound were not tried yet. Effects of UzVFX are not played
  there: `uzvfx-live` is made for Direct3D only.
- **CI on Linux:** both programs are built and tested on Ubuntu 24.04, and a release gets a Linux package beside the Windows
  one, with the window of the workbench in it. A failure on Linux does not hold the release of Windows.
- **Workbench:** a GLB opens without decoding its textures; one is decoded when its channel is chosen. Textures and
  material notices are read from files of up to 1 GiB, as the importer reads them, instead of 64 MiB.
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
  An effect of UzVFX in the list plays at a click, moving, on both backends (`vfx/uzvfx-live.dll` beside the program); `--effect` draws one without a window.
  The list "Para ver" holds what became ready and was not seen yet, laid from outside as small files, with "aceito" and "refazer" on each item.
  In the riding ground the mount, its colour and its saddle are chosen on the same tiles as the saddles of a model: every mount of
  `Play/mounts.json` is there without a restart, a colour is a change of maps and the choice is kept (`--mount "NAME/COLOUR/SADDLE"`).
  A piece one wears can lock other choices: extras `"locks": ["saddle"]` beside `choice` dims those tiles while it is worn, in the model view and in the riding ground.
  In the riding ground the rein is a strap of constant length in the hands of the rider, with the loop between them, that lies on neck and harness; leather tongues on it hang and flutter by their weight.
  Every ground of the game stays as it was left while the program runs: place, look, camera, and who rode sits again.
  `--tab` also opens a window on that tab. The sounds of a creature (`Audios/sounds.json`) are played in time with its clips, with volume and mute.
  While a session outside controls the window (`cache/show.json`, `cache/hold.json`) it has a warm border and a badge, until a click, the wheel or a drag of the user takes it back; `--controlled` draws them for a picture.
- **Delivery:** `delivery.consolidate` joins the pieces of a creature into one skinned mesh with material atlases,
  sockets, collision boxes and LODs. `delivery.cook_uzengine` writes the UzEngine files of a delivery.
- **Export:** `export.skinned_glb`, `export.textured_glb` and `export.skinned_textured_glb`, each verified by importing
  the written file again. `--preserve-normals` keeps authored normals.
- **FBX:** `export.fbx` writes binary FBX (meshes, material slots, skeleton, weights, clips) from a `.uzsource` document,
  without the Autodesk SDK and without Blender. Every file is read back with ufbx before it is published.
  `import.fbx` reads an FBX of any right-handed axes and unit into such a document and names what it could not take.
- **Read a .blend:** `import.blend` reads a `.blend` of Blender 5 (meshes, UV, colours, normals, materials, skeleton, weights, clips; sockets and
  objects in the report) into a `.uzsource` document, without Blender. What it does not compute it refuses by name.
- **Measures on a mesh:** `geometry.thickness` (way to the next surface behind and in front of every polygon) and
  `geometry.distance` (every vertex to the surface of another mesh), from and to `.uzsource` documents.
- **Two pieces:** `geometry.distance --signed` says how much of a piece lies behind the surface of another one: how many
  vertices, how deep, in which places, and how many faces cross.
- **Edits of a finished mesh:** `geometry.clay` draws a form in plain clay from fixed cameras, on the processor, in one sheet.
  `geometry.compare` follows every vertex of a mesh through an edit, inside a region (`uzasset.region/1`) and outside it, and shows both forms.
  `geometry.smooth` makes a region even, by rounds of the mean, with or without shrinking, or laid new as a thin plate; nothing else moves.
  `geometry.carry` gives a new form the weights, UV and attributes of the nearest place of the old one, by part, by facing, and on one island per polygon.
- **Blend:** `export.blend` writes a `.blend` (meshes, UV, colours, normals, materials with linked pictures, skeleton, weights, clips
  as actions, custom values on objects and meshes) from a `.uzsource` document, without Blender. `--armature` calls the skeleton
  `Armature`; bones may stand in any order that has a parent before its child. The scene has the view
  transform `Standard`.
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

- `geometry.remesh` counts edges in a flat hash map and measures distance, silhouette and validity on their own threads,
  with the same bytes in the output.
- **Production writer:** `count` runs `Pipeline/qa/construction_counts.py` with `--python` in place of a Blender script, and `accept --panel` takes
  `--context-evidence` at the slice checkpoint, both as `run.py` does since 2026-12-26.
- The toolbox is headless by default: only the `workbench` command and an interactive `preview` open a window.
- The two suites that compare the native production runner with the Python one are registered only when the checkout sits
  inside Assets3D, and the LOD fixture is part of this repository, so a standalone clone can run every other test.
- The job service parses large reports faster (4.3 s to 0.63 s per job in the measured case).

### Fixed

- **A file opened by `--model` with maps no longer says "Not painted yet":** the panel asked only the list of pictures in the index, which a file
  outside the list has not; now it also asks the model, and the boxes of the maps, "height" too, stand there.
- **Relief upside down in UzEngine:** `delivery.cook_uzengine` wrote the sign of the tangents for a model that is not mirrored, so the fine relief of every
  cooked `.uzmesh` was lit from the wrong side. A mesh cooked before has to be cooked again; its textures stay as they are.
- `asset.inspect` and the workbench read glTF UVs in the UDIM convention like every other operation; a correct Blender
  export is no longer reported as flipped.
- Bake normals are weighted by angle, like Blender's exported normals, and the ray test has no gaps between triangles.
- A new recipe with required pieces no longer reads a JSON value that was already destroyed.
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
