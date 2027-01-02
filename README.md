<p align="center">
  <img src="docs/media/hero.jpg" alt="UzToolbox: from sculpt to game model, measured at every step" width="100%">
</p>

<p align="center">
  <a href="https://github.com/uzmigames/uztoolbox/actions/workflows/build.yml"><img src="https://github.com/uzmigames/uztoolbox/actions/workflows/build.yml/badge.svg?branch=main" alt="Build"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-Apache_2.0-e55d2c.svg" alt="Apache License 2.0"></a>
  <img src="https://img.shields.io/badge/Windows-x64-e55d2c.svg" alt="Windows x64">
  <img src="https://img.shields.io/badge/C%2B%2B-20-e55d2c.svg" alt="C++20">
  <img src="https://img.shields.io/badge/Operations-61-e55d2c.svg" alt="61 operations">
  <img src="https://img.shields.io/badge/MCP-67_tools-e55d2c.svg" alt="67 MCP tools">
</p>

<p align="center">
  <a href="#from-sculpt-to-game-model">Example</a> ·
  <a href="#what-is-inside">What is inside</a> ·
  <a href="#install">Install</a> ·
  <a href="#connect-an-ai-agent">Connect an AI agent</a> ·
  <a href="#documentation">Documentation</a> ·
  <a href="CHANGELOG.md">Changelog</a>
</p>

UzToolbox does the work between a sculpt and a model that a game can load: it checks and repairs the mesh, lays out and
measures the UV, bakes, makes levels of detail and hair cards, binds the skeleton and writes the files. It is one program for the
command line, and each step ends with a report of what it measured.

We wrote it because our creatures are made by AI agents, and an agent cannot look at a mesh and feel that something is off. It needs a
number, and a program that says no. If a check fails, the command fails too. The painting is done by its sister program,
[UzPainter](https://github.com/uzmigames/uzpainter).

<p align="center">
  <img src="docs/media/high-to-low.jpg" alt="A creature in four states: the sculpt, the game mesh with its edges, the game mesh with the baked normal map, and painted" width="100%">
</p>

## Pictures of the work

The three model pictures below were drawn by UzToolbox itself, on the processor and without a window. The creature is the
Cinder Tick, one of the finished models of our game.

<p align="center">
  <img src="docs/media/uv-checker.jpg" alt="The checker of uv.checker on the model and on its UV layout; places with few pixels are orange" width="100%">
</p>

The checker shows how evenly the map is spread over the body. Orange is where the map has fewer pixels per centimetre than you asked for.

<p align="center">
  <img src="docs/media/levels.jpg" alt="Four levels of detail with their edges, from 56,592 to 7,074 triangles" width="100%">
</p>

<p align="center">
  <img src="docs/media/clips.jpg" alt="Five frames of animation clips: walk, pounce, slam, jump and death" width="100%">
</p>

A frame of a clip is a picture like any other, so an agent can look at a walk or a fall without opening an engine.

<p align="center">
  <img src="docs/media/hair-cards.jpg" alt="A card atlas of strands, and the head of an ox with its curly forelock" width="100%">
</p>

Hair comes as strands for the close view and as cards for the levels farther away. On the left, the atlas of an ox's cards.

<sub>The models are assets of <i>Tales of Shadowland</i>, © UZMI GAMES, and are not part of this repository or its licence.</sub>

## From sculpt to game model

These are the commands for the creature above, with what they gave on 27 December 2026. The sculpt has 1,511,258 triangles, the game mesh 56,592.

```powershell
UzAsset3D.exe validate low.glb
UzAsset3D.exe uv-islands low.glb
UzAsset3D.exe bake --low low.glb --high high.glb --output-dir maps --resolution 4096 --cage 0.012
UzAsset3D.exe op geometry.simplify --source input=low.glb --output-dir lod1 --ratio 0.5
```

| Command | What it said | Exit code |
|---------|--------------|-----------|
| `validate` | 17 pieces, no edge shared by more than two triangles, no reversed triangle, no empty one | 0 |
| `uv-islands` | 51 islands, none mirrored, none too close to another. 53,984 triangles have fewer than the 30 pixels per centimetre that it asks for by default | **2** |
| `bake` | `bake_1001_Normal.png` and `bake_1001_AO.png` in 16 bits, and `bake-report.json`: 93 of 8,168,830 pixels found no sculpt under them | 0 |
| `geometry.simplify` | `simplified.glb` with 28,278 triangles, 5.05 mm from the source at the worst point and 1.04 mm or less at 95 of 100 points | **2** |

The two exit codes of 2 are the reason for the program. The first says that a creature of this size does not reach 30 pixels per centimetre on one 4096 map,
and somebody has to decide that this is acceptable. The second says that the search for overlapping UV stopped at its limit, so the result is not proven.
With a higher limit (`--max-overlap-candidates 200000000`) the search ends, finds nothing, and the command returns 0.

### How long it takes

| Step | Time |
|------|------|
| `validate`, 56,592 triangles | 0.25 s |
| `uv-islands`, the same mesh | 0.8 s |
| `uv.checker`, 2048 map | 1.3 s |
| `geometry.simplify` to half, with its measures | 4.8 s |
| Picture of the sculpt, 1.5 million triangles, 1500 × 1000 | 7.2 s |
| Normal and occlusion bake, 4096, 64 samples | 88.6 s |

<sub>Wall time of the whole command, measured on 27 December 2026 on a Ryzen 9 7950X3D with other work running beside it. No step uses the graphics card.</sub>

## What is inside

- **Mesh.** Validation, simplification, levels of detail, remeshing, cutting, smoothing, thickness and distance between two meshes. It also finds layers that lie on or go through one another.
- **UV.** Islands, automatic charts, a checker, an audit, and repairs that touch only the triangles that need it.
- **Bake.** Normal, occlusion and the other mesh maps from a sculpt to a game mesh, in 16 bits.
- **Hair.** The strand atlas, cards along curves, their levels and their motion.
- **Skeleton.** Checks of the skeleton, skin weights computed or carried from another mesh, and a range-of-motion test with pictures.
- **Files.** Reads and writes FBX, and reads and writes `.blend` without Blender. Writes GLB and the files of UzEngine.
- **Pictures.** Painted, in clay or with the edges, at rest or at a frame of a clip.
- **UzCatalog.** A separate viewer for looking at the models, with their levels, clips and production steps.

Every operation keeps the same promises. The source is read and never changed. The result is written in one go to a new path, and an existing file is never replaced.
One `.exe` is all it needs: no Python, Node, Blender or graphics card.

<p align="center">
  <img src="docs/media/uzcatalog.jpg" alt="The window of UzCatalog with a painted creature, the list of models, its textures and its clips" width="100%">
</p>

## Install

There is no public release yet, so the program is built from source.

**What you need.** Windows x64, Visual Studio 2022 or its Build Tools with the C++ workload and a Windows SDK, and CMake 3.24 or newer.
PowerShell 7 (`pwsh`) is used by the integration tests. The finished program needs none of them.

```powershell
git clone https://github.com/uzmigames/uztoolbox.git
cd uztoolbox
cmake -S . -B out/fbx -G "Visual Studio 17 2022" -A x64
cmake --build out/fbx --config Release --parallel
.\out\fbx\Release\UzAsset3D.exe --version
```

The program is called `UzAsset3D.exe`. To write the package, with its list of components (SBOM) and the SHA-256 of each file:

```powershell
cmake --install out/fbx --config Release --prefix out/package
```

**On Linux** (x64, tried on Ubuntu 24.04) it takes GCC 13 or newer with C++20 and CMake 3.24 or newer. The window of `workbench` also needs
SDL 3.2 or newer and Fontconfig; without them everything else is built. Without PowerShell 7 only the C++ tests are registered.
The program is `out/linux/UzAsset3D`, and the window is a program beside it, `UzAsset3DWorkbench`.

```bash
cmake -S . -B out/linux -DCMAKE_BUILD_TYPE=Release
cmake --build out/linux --parallel
ctest --test-dir out/linux -LE release --output-on-failure --parallel 4
```

UzCatalog has a build of its own there. It needs Vulkan 1.3, SDL 3.2 or newer, Fontconfig and the Linux build of the
[DirectX shader compiler](https://github.com/microsoft/DirectXShaderCompiler/releases), named with `DXC_ROOT`; films need `ffmpeg`:

```bash
cmake -S catalog -B out/linux-catalog -DCMAKE_BUILD_TYPE=Release -DDXC_ROOT=/path/to/dxc
cmake --build out/linux-catalog --parallel
ctest --test-dir out/linux-catalog --output-on-failure
```

## Connect an AI agent

The same program is an MCP server over stdio:

```json
{
  "mcpServers": {
    "uztoolbox": {
      "command": "C:/path/to/UzAsset3D.exe",
      "args": ["mcp", "--root", "C:/path/to/project", "--store", "C:/path/to/jobs"]
    }
  }
}
```

- **One tool for each operation**, called `<operation>_submit`, and six to list the operations and to list, read and cancel jobs.
- **It stays in its folder.** Files outside `--root` are refused, and each job has a limit of time and memory.
- **It can be asked twice.** The same request with the same key returns the same receipt.
- **A local HTTP service** does the same (`serve`). It listens on `127.0.0.1` only and needs a token in `UZASSET_TOKEN`.

More in [jobs and MCP](docs/jobs-and-mcp.md).

## Status

Version **0.1.0**, in development. What changed is in the [changelog](CHANGELOG.md).

| Area | Today |
|------|-------|
| Windows x64 | The main target and the one that is qualified, built with MSVC |
| Linux x64 | Every operation and command except `preview`, built with GCC; tested in an Ubuntu 24.04 container, not on a desktop. UzCatalog on Vulkan, tested there on the processor and on a virtual screen, not on a graphics card |
| macOS | Not supported; the build stops with an error |
| Our own use | Qualified on the development machine for the candidate of 3 November 2026 ([record](RELEASE.md)) |
| Public release | Open: the run on a clean Windows and the clearance to redistribute are missing ([checklist](RELEASE.md#release-acceptance-checklist)) |
| UV | Automatic charts do not replace a layout planned by hand |
| Mesh | No authored flow of quads |
| Bake | On the processor only; 16-bit PNG, no EXR |
| Hair | Cards only; a groom is refused as not implemented |
| Skeleton | Linear blend skinning; no physics |
| Export | No blend shapes |

A report is a measurement. It does not say that a model looks good; a person still has to look.

## Reference

<details>
<summary><b>Operations</b></summary>

`UzAsset3D.exe operations` prints all of them with their sources and parameters as JSON.

| Area | Operations | Current limits |
|------|------------|----------------|
| **Inspection** | `asset.inspect` | Static triangle meshes; no animation or morphs ([details](docs/inspection.md)) |
| **UV** | `uv.islands`, `uv.audit`, `uv.charts`, `uv.charts_locked`, `uv.charts_floor`, `uv.floor_repair`, `uv.repair`, `uv.checker` | Automatic charts do not replace a hand-planned layout ([details](docs/uv.md)) |
| **Geometry** | `geometry.validate`, `geometry.simplify`, `geometry.lod`, `geometry.lod_chain`, `geometry.remesh`, `geometry.layers`, `geometry.layer_search`, `geometry.crossings`, `geometry.visible`, `geometry.thickness`, `geometry.distance`, `geometry.clay`, `geometry.compare`, `geometry.smooth`, `geometry.carry`, `geometry.picture`, `geometry.lay_on`, `geometry.footing`, `geometry.cut`, `geometry.cut_with`, `geometry.tangents`, `geometry.subdivide`, `geometry.shell` | No authored quad flow ([details](docs/geometry.md), [surface work](docs/surface-work.md)) |
| **Equipment** | `fit.ties`, `fit.shape` | One mesh on every body, as files and as morphs; needs a fitting body with the same points on each ([details](docs/fitting.md)) |
| **Bones of a piece** | `skin.trim` | A worn piece with only the bones it uses, the same in every level; the bones of an outfit joined by name ([details](docs/skin-trim.md)) |
| **One material** | `material.merge` | Several pieces and materials as one mesh with one material; FBX and `.uzsource` only; the maps are painted by UzPainter ([details](docs/material-merge.md)) |
| **Eyes** | `eye.fit` | The old ball of each eye out; a ball with a cornea, a wet edge and a knob of flesh in, on every level; binary FBX only; the maps are painted by UzPainter ([details](docs/eye-fit.md)) |
| **Bake** | `bake.normal_ao`, `bake.maps`, `bake.maps_cage` | CPU only; 16-bit PNG, no EXR ([details](docs/bake.md)) |
| **References and assembly** | `references.readiness`, `assembly.measure`, `assembly.apply`, `assembly.evidence` | Rigid placement only ([details](docs/assembly.md)) |
| **Hair** | `hair.atlas`, `hair.cards`, `hair.lod`, `hair.cards_glb`, `hair.cards_skinned_glb`, `hair.motion`, `hair.contracts` | Cards only; groom export is refused as not implemented ([details](docs/hair.md)) |
| **Rig** | `rig.validate_skeleton`, `rig.weights`, `rig.weights_masked`, `rig.weights_transfer`, `rig.rom`, `rig.rom_evidence` | Linear blend skinning; no physics ([details](docs/rig.md)) |
| **Export and delivery** | `export.skinned_glb`, `export.textured_glb`, `export.skinned_textured_glb`, `export.fbx`, `import.fbx`, `export.blend`, `import.blend`, `delivery.consolidate`, `delivery.cook_uzengine` | GLB, UzEngine files and FBX of meshes, skeletons and clips, written and read; `.blend` written without Blender; blend shapes only into the FBX of a mesh ([details](docs/export-and-delivery.md), [`.blend` written](docs/blend-export.md) and [read](docs/blend-import.md), [source document](docs/source-document.md)) |
| **Production log** | `production.inspect` | Read-only replay of an Assets3D log ([details](docs/production.md)) |

</details>

<details>
<summary><b>Commands</b></summary>

`UzAsset3D.exe --help` prints every option. Any registered operation runs with `op`:

```powershell
# Measure the UV of a mesh.
UzAsset3D.exe op uv.islands low.glb --output islands.json

# Bake every mesh map from a high to a low.
UzAsset3D.exe op bake.maps --source low=low.glb --source high=high.glb --output-dir bake --resolution 4096
```

| Command | Description |
|---------|-------------|
| `operations` | Print the registry: operations, sources and parameters |
| `op <operation> [--source NAME=PATH]... [--output-dir DIR \| --output report.json] [flags]` | Run any registered operation |
| `inspect <scene.glb\|gltf>` | UV density, overlap and tile diagnostics |
| `uv-islands`, `validate`, `lod`, `bake` | Short forms of the most used mesh operations |
| `serve --root <project> --store <state> --port <port>` | Start the local jobs API |
| `mcp --root <project> --store <state>` | Start the MCP server over stdio |
| `production <command> ROOT LOG` | Native production runner ([read this first](docs/production.md)) |
| `cook-preview`, `preview`, `compare-captures` | Diagnostic preview; `preview` needs an external UzEngine runtime |
| `workbench [scene.glb\|gltf]` | Open the desktop UV window |
| `--version`, `--licenses`, `--help` | Version, third-party notices, usage |

| Exit code | Meaning |
|-----------|---------|
| `0` | The checks passed |
| `2` | A defect was found, or a check did not finish |
| `1` | Invalid input or a runtime error; the error is JSON on stderr |

No command opens a window except `workbench` and an interactive `preview`.

</details>

<details>
<summary><b>File formats</b></summary>

| Format | Use |
|--------|-----|
| `.glb` / `.gltf` | Mesh input, in metres. The mesh operations that take it write `.glb` |
| `.uzsource` (`uzasset.source/2`) | One scene as it goes from step to step: meshes, layers, weights, materials, skeleton and clips ([details](docs/source-document.md)) |
| `.fbx` | Written as binary FBX 7.4 by our own code; read with ufbx ([details](docs/export-and-delivery.md)) |
| `.blend` | Written and read without Blender ([writing](docs/blend-export.md), [reading](docs/blend-import.md)) |
| `uzasset.skeleton/1`, `uzasset.skin-weights/1`, `uzasset.rom/1` | JSON skeleton, skin weights and pose set |
| `uzasset.hair_curves/1` | JSON hair curves |
| `uzasset.uv-seams/1`, `uzasset.uv-changes/1` | JSON locked seams and changed triangles |
| `uzasset.material-manifest/1`, `uzasset.delivery-manifest/1` | JSON materials and delivery contents |
| `.png` | Maps and evidence images |
| `.uzmesh`, `.uzskeleton`, `.uzmat`, `.uztexture` | UzEngine files from `delivery.cook_uzengine`; textures and materials are written through an external UzPainter |

</details>

<details>
<summary><b>Conventions</b></summary>

| Category | Convention |
|----------|------------|
| Units and axes | glTF: metres, Y up |
| UV | UDIM convention, `v' = 1 - v` of the glTF value |
| Tangent frame | MikkTSpace |
| Normal maps | OpenGL (+Y) |
| Resources | Identified by SHA-256 |
| Outputs | A new path or folder; existing files are never replaced |
| `.uzsource` | Metres, Z up, front towards −Y |

</details>

<details>
<summary><b>Architecture</b></summary>

```
CLI ───────────────┐
HTTP jobs API ─────┼──→ operation registry ──→ operation family ──→ core library
MCP over stdio ────┘      (operations.cpp)        (ops_*.cpp)         (uzasset_core)
      │
      └── jobs run in a separate worker process of the same executable
```

The parameters of an operation are declared once; the CLI flags, the JSON schema and the MCP tool come from that
declaration. The registry is described in [operations](docs/operations.md).

</details>

<details>
<summary><b>Repository layout</b></summary>

| Folder | Description | Build |
|--------|-------------|-------|
| [`include/uzasset/`](include/uzasset/) | Public headers of the core library | — |
| [`src/`](src/) | Core library, operations, CLI, jobs service, MCP server and workbench | CMake (`CMakeLists.txt`) |
| [`catalog/`](catalog/) | UzCatalog, the native 3D model viewer: a separate project | CMake (`catalog/CMakeLists.txt`) |
| [`tests/`](tests/) | C++ unit tests, PowerShell integration suites, fixtures, benchmark and parity records | CTest |
| [`third_party/`](third_party/) | Pinned third-party sources; [`README.md`](third_party/README.md) is the source of the SBOM | Built with the core |
| [`cmake/`](cmake/) | SBOM generator | — |
| [`docs/`](docs/) | One page per area | Markdown |

Inside `src/`:

```
src/
├── main.cpp            Command dispatch for UzAsset3D.exe
├── operations.cpp      Operation registry and dispatcher
├── ops_*.cpp           One file per operation family
├── jobs.cpp            Job store, workers and receipts
├── server.cpp          Loopback HTTP jobs API
├── mcp.cpp             MCP server over stdio
├── gltf_*.cpp          glTF/GLB import and export
├── uv*.cpp             UV islands, charts, checker and view
├── geometry.cpp        Validation, simplification, LOD; layers.cpp is the layer gate
├── bake.cpp            CPU baker
├── rig.cpp, rom.cpp    Skeleton, weights, range of motion
├── rig_library.cpp     uzasset_rig.dll: limb_contacts.cpp for a caller's own process
├── hair*.cpp           Hair cards and strand atlas
├── delivery.cpp        Consolidated delivery
├── production_*.cpp    Assets3D production log
└── workbench*.cpp      Optional desktop window; workbench_model.cpp is all of it but the window itself
```

</details>

<details>
<summary><b>Tests and CI</b></summary>

```powershell
ctest --test-dir out/fbx -C Release -LE release --output-on-failure --parallel 4   # unit and integration tests
ctest --test-dir out/fbx -C Release -L release --output-on-failure                 # release qualification
```

Desktop and GPU tests are off by default (`-DUZASSET_WORKBENCH_TESTS=ON`, `-DUZASSET_PREVIEW_RUNTIME=<dll>`).
`bake_parity_tests` is skipped unless a real asset pair is supplied. Two suites compare the native production runner
with the Python one and are registered only when this checkout sits inside Assets3D.

| Tool | Use |
|------|-----|
| **Compiler** | MSVC, `/W4 /permissive-`, or GCC, `-Wall -Wextra`; third-party sources are built apart |
| **Tests** | CTest: C++ unit tests and PowerShell integration suites |
| **Release qualification** | Package contents, DLL imports, pinned hashes, notices, malformed files, job service under load |
| **CI** | Build, tests, release qualification, spelling |

| Workflow | Runner | Runs |
|----------|--------|------|
| `build.yml` | Windows Server 2022 | Builds UzAsset3D, runs its tests and the release qualification, uploads the package; builds and tests UzCatalog |
| `codespell.yml` | Ubuntu | Spelling of the tree |
| `release.yml` | Windows Server 2022 | On a `v*` tag: the same checks, then a **draft** release with the zipped package and its SHA-256 |

Hosted runners have no GPU, UzPainter, Blender or Assets3D checkout; checks that need them run only on a local machine.

</details>

<details>
<summary><b>UzCatalog</b></summary>

UzCatalog is a native viewer (Direct3D 11 and 12) for the models of an Assets3D checkout, finished or being made: a list of models, the
steps of a production with their pictures, studio light, levels of detail and animation playback. It reads the index that
`Pipeline/panel/portal.py` of that repository writes, so it is of no use alone. It has its own CMake project:

```powershell
cmake -S catalog -B out/catalog -G "Visual Studio 17 2022" -A x64
cmake --build out/catalog --config Release --parallel
ctest --test-dir out/catalog -C Release --output-on-failure
```

A machine without a graphics card draws the tests on the software renderer: configure with `-DCATALOG_TESTS_SOFTWARE=ON` and leave out by
name what needs a card, as `.github/workflows/build.yml` does.

A material whose extras name a height map, `"relief": {"height": 5, "depth": 0.0189}`, is drawn with the relief of its surface: a scale hides
the one behind it and shades it, without one triangle more. `height` is the number of a texture (1 is the surface, 0 the deepest place),
`depth` is in units of the model; `channel`, `minSteps`, `maxSteps`, `selfShadow` and `cutAtUvBorder` may follow. The box "height" beside the
other maps turns it off. `Pipeline/panel/relief.py` of that repository writes it into a file.

`uzpack` puts a model with all its originals into one small file and brings it into another checkout or into an empty folder. Equal files,
and the maps inside `.uzp` and `.glb`, are stored once; every file comes back with the same bytes. The list of files comes from
`Pipeline/package/choose.py` of that repository, which also stops at keys, account names, paths of the computer and files of others.

```powershell
uzpack pack list.json "Farm Sheep.uzpack"        # makes it
uzpack check "Farm Sheep.uzpack"                 # makes every file and compares it, writes nothing
uzpack import "Farm Sheep.uzpack" --root D:\Work  # stops, exit code 3, if a file there differs: --keep or --replace
UzCatalog.exe --root D:\Work                     # looks at it
```

In the window, "Export package" stands beside the name of a creature and "Import package" at the foot of the list. The export first chooses and checks the
files and says what stays out; the import asks before it touches a file that differs, and what it replaces is moved to `Temp/before-import` of the creature.
Both go on beside the window and can be stopped; a stopped export leaves no file behind. Exporting needs Python and the scripts of the checkout; importing needs neither.

</details>

<details>
<summary><b>Third-party code</b></summary>

All sources lie in the repository, each pinned with its hash and licence: cgltf, nlohmann/json, cpp-httplib, meshoptimizer, MikkTSpace, spng, miniz, xatlas,
ufbx and Zstandard under [`third_party/`](third_party/README.md), and Dear ImGui for UzCatalog under
[`catalog/third_party/`](catalog/third_party/README.md). `UzAsset3D.exe --licenses` prints the notices of the
executable; [`NOTICE`](NOTICE) lists them all. UzPainter, Blender and the UzEngine preview runtime are optional programs outside, never bundled.

The same source gives the same executable, byte for byte.

</details>

## Documentation

| Where | What |
|-------|------|
| [Operations](docs/operations.md) | The registry, shared parameters, `bake.maps` |
| [Inspection](docs/inspection.md), [UV](docs/uv.md), [Geometry](docs/geometry.md), [Surface work](docs/surface-work.md), [Equipment](docs/fitting.md), [Bake](docs/bake.md) | Mesh operations and pictures |
| [Assembly](docs/assembly.md), [Hair](docs/hair.md), [Rig](docs/rig.md) | Character operations |
| [Export and delivery](docs/export-and-delivery.md), [Source document](docs/source-document.md), [writing](docs/blend-export.md) and [reading `.blend`](docs/blend-import.md) | Files |
| [Jobs and MCP](docs/jobs-and-mcp.md), [UzPainter client](docs/uzpainter-client.md), [Production log](docs/production.md) | Integration |
| [Workbench and preview](docs/workbench.md) | The optional window and preview |
| [Release qualification](RELEASE.md) | Package, evidence, limits and the release checklist |
| [Superseded measurements](docs/history.md) | Numbers of earlier binaries |
| [Changelog](CHANGELOG.md) | Changes by version |

"Phase" numbers in the documents are task numbers of the Assets3D repository, where the toolbox was first developed.

## Contributing

Add a test with every change of behaviour and run the suites of the affected area. An operation belongs in the registry,
never in one front end only. Commits follow Conventional Commits (`feat`, `fix`, `docs`, `refactor`, `perf`, `test`,
`build`, `ci`, `chore`).

## License

[Apache License 2.0](LICENSE). Copyright 2026 UzmiGames. See [NOTICE](NOTICE) for the third-party components.

<p align="center">
  <br>
  <img src="docs/media/uzmi.png" alt="UZMI GAMES" width="72"><br>
  <sub>Made by <a href="https://github.com/uzmigames">UZMI GAMES</a></sub>
</p>
