# UzToolbox

[![Build](https://github.com/uzmigames/uztoolbox/actions/workflows/build.yml/badge.svg)](https://github.com/uzmigames/uztoolbox/actions/workflows/build.yml)
[![License](https://img.shields.io/badge/License-Apache_2.0-blue.svg)](LICENSE)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-blue.svg)]()
[![MSVC](https://img.shields.io/badge/MSVC-2022-purple.svg)]()
[![CMake](https://img.shields.io/badge/CMake-3.24%2B-green.svg)]()
[![Platform](https://img.shields.io/badge/Windows-x64-lightgrey.svg)]()

Native tools for 3D game assets, built for AI agents and automated pipelines. **One executable that inspects, repairs, bakes, rigs and exports, and measures its own result.**

UzToolbox is a C++20 asset processor: UV, geometry, bake, hair, rig, export and delivery operations behind one registry, reachable from the command line, a local HTTP jobs API and MCP. It replaces the heavy Python and Blender steps of the UzmiGames Assets3D pipeline. The executable is named `UzAsset3D.exe`. It is qualified for internal use and has no public release yet.

## Contents

- [Key Features](#key-features)
- [Project Status](#project-status)
- [Capabilities](#capabilities)
- [Repository Layout](#repository-layout)
- [Getting Started](#getting-started)
- [Command-Line Reference](#command-line-reference)
- [File Formats](#file-formats)
- [Jobs API and MCP Server](#jobs-api-and-mcp-server)
- [UzCatalog](#uzcatalog)
- [Architecture](#architecture)
- [Conventions](#conventions)
- [Quality](#quality)
- [Third-party Dependencies](#third-party-dependencies)
- [Documentation](#documentation)
- [Contributing](#contributing)
- [License](#license)

## Key Features

- **One registry** — 47 operations with one implementation each; the CLI, the jobs API and MCP call the same code with the same parameters
- **Headless** — no command opens a window except `workbench` and an interactive `preview`
- **Measured results** — every operation writes a JSON report with what it measured; a failed check is a non-zero exit code, never a silent pass
- **Safe with sources** — inputs are read-only and hashed; outputs are published in one step and never overwrite a file
- **Self-contained** — one `.exe` with a static C runtime; no Python, Node, Blender or GPU needed to run an operation
- **Reproducible** — the same source gives the same executable byte for byte, shipped with an SBOM and SHA-256 manifest
- **Vendored dependencies** — every third-party source is pinned in the repository with its hash and licence

## Project Status

UzToolbox is at version **0.1.0**, in development — see [`CHANGELOG.md`](CHANGELOG.md).

| Platform | Status |
|----------|--------|
| **Windows x64** | Only target. MSVC build |
| **Linux / macOS** | Not supported; the build stops with an error |

| Gate | State |
|------|-------|
| Internal use | Qualified on the development machine for the 2026-11-03 candidate ([record](RELEASE.md)) |
| Public release | Open: the clean-Windows run and the redistribution clearance are missing ([checklist](RELEASE.md#release-acceptance-checklist)) |

## Capabilities

`UzAsset3D.exe operations` prints every operation with its sources and parameters as JSON.

| Area | Operations | Current limits |
|------|------------|----------------|
| **Inspection** | `asset.inspect` | Static triangle meshes; no animation or morphs ([details](docs/inspection.md)) |
| **UV** | `uv.islands`, `uv.audit`, `uv.charts`, `uv.charts_locked`, `uv.charts_floor`, `uv.floor_repair`, `uv.repair`, `uv.checker` | Automatic charts do not replace a hand-planned layout ([details](docs/uv.md)) |
| **Geometry** | `geometry.validate`, `geometry.simplify`, `geometry.lod`, `geometry.lod_chain`, `geometry.remesh`, `geometry.layers`, `geometry.layer_search`, `geometry.thickness`, `geometry.distance` | No authored quad flow ([details](docs/geometry.md)) |
| **Bake** | `bake.normal_ao`, `bake.maps`, `bake.maps_cage` | CPU only; 16-bit PNG, no EXR ([details](docs/bake.md)) |
| **References and assembly** | `references.readiness`, `assembly.measure`, `assembly.apply`, `assembly.evidence` | Rigid placement only ([details](docs/assembly.md)) |
| **Hair** | `hair.atlas`, `hair.cards`, `hair.lod`, `hair.cards_glb`, `hair.cards_skinned_glb`, `hair.motion`, `hair.contracts` | Cards only; groom export is refused as not implemented ([details](docs/hair.md)) |
| **Rig** | `rig.validate_skeleton`, `rig.weights`, `rig.weights_masked`, `rig.weights_transfer`, `rig.rom`, `rig.rom_evidence` | Linear blend skinning; no physics ([details](docs/rig.md)) |
| **Export and delivery** | `export.skinned_glb`, `export.textured_glb`, `export.skinned_textured_glb`, `export.fbx`, `import.fbx`, `export.blend`, `delivery.consolidate`, `delivery.cook_uzengine` | GLB, UzEngine files and FBX of meshes, skeletons and clips, written and read; `.blend` written without Blender; no blend shapes ([details](docs/export-and-delivery.md), [.blend](docs/blend-export.md), [source document](docs/source-document.md)) |
| **Production log** | `production.inspect` | Read-only replay of an Assets3D log ([details](docs/production.md)) |

An operation report is a measurement, not the approval of an asset.

## Repository Layout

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
└── workbench.cpp       Optional desktop window
```

## Getting Started

Run these commands from the repository root in PowerShell.

### Prerequisites

- Windows x64
- Visual Studio 2022 or its Build Tools, with the C++ workload and a Windows SDK
- CMake 3.24 or newer
- PowerShell 7 (`pwsh`), used by the integration tests

These are build requirements. The built executable needs none of them.

### Build

```powershell
git clone git@github.com:uzmigames/uztoolbox.git
cd uztoolbox
cmake -S . -B out -G "Visual Studio 17 2022" -A x64
cmake --build out --config Release --parallel
.\out\Release\UzAsset3D.exe --version
```

To write the package (the executable, its SBOM and the SHA-256 manifest):

```powershell
cmake --install out --config Release --prefix out/package
```

### Run

```powershell
# List every operation with its parameters.
.\out\Release\UzAsset3D.exe operations

# Measure the UV of a mesh.
.\out\Release\UzAsset3D.exe op uv.islands low.glb --output islands.json

# Bake every mesh map from a high to a low.
.\out\Release\UzAsset3D.exe op bake.maps --source low=low.glb --source high=high.glb --output-dir bake --resolution 4096

# Simplify a mesh to half of its triangles.
.\out\Release\UzAsset3D.exe op geometry.simplify --source input=mesh.glb --output-dir lod1 --ratio 0.5
```

### Test

```powershell
ctest --test-dir out -C Release -LE release --output-on-failure --parallel 4   # unit and integration tests
ctest --test-dir out -C Release -L release --output-on-failure                 # release qualification
```

Desktop and GPU tests are off by default (`-DUZASSET_WORKBENCH_TESTS=ON`, `-DUZASSET_PREVIEW_RUNTIME=<dll>`).
`bake_parity_tests` is skipped unless a real asset pair is supplied. Two suites compare the native production runner
with the Python one and are registered only when this checkout sits inside Assets3D.

## Command-Line Reference

`UzAsset3D.exe --help` prints every option.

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

## File Formats

| Format | Use |
|--------|-----|
| `.glb` / `.gltf` | Mesh input, in metres; every mesh written is `.glb` |
| `uzasset.skeleton/1`, `uzasset.skin-weights/1`, `uzasset.rom/1` | JSON skeleton, skin weights and pose set |
| `uzasset.hair_curves/1` | JSON hair curves |
| `uzasset.uv-seams/1`, `uzasset.uv-changes/1` | JSON locked seams and changed triangles |
| `uzasset.material-manifest/1`, `uzasset.delivery-manifest/1` | JSON materials and delivery contents |
| `.png` | Maps and evidence images |
| `.uzmesh`, `.uzskeleton`, `.uzmat`, `.uztexture` | UzEngine files from `delivery.cook_uzengine`; textures and materials are written through an external UzPainter |

## Jobs API and MCP Server

Both use one job store, isolated worker processes, hashed inputs and receipts.

- **Jobs API** — `serve` listens on `127.0.0.1` only and needs a token in `UZASSET_TOKEN`
- **MCP** — `mcp` talks over stdio; each operation is a `<operation>_submit` tool, plus tools to list, read and cancel jobs
- **Limits** — file access stays inside `--root`; workers have time and memory limits
- **Repeat calls** — the same request with the same key returns the same receipt

See [jobs and MCP](docs/jobs-and-mcp.md).

## UzCatalog

UzCatalog is a native viewer (Direct3D 11 and 12) for the models of an Assets3D checkout, finished or being made: a model list, the
steps of a production with their pictures, studio light, levels of detail and
animation playback. It reads the index written by `Pipeline/panel/portal.py` of that repository, so it is of no use alone.

```powershell
cmake -S catalog -B out/catalog -G "Visual Studio 17 2022" -A x64
cmake --build out/catalog --config Release --parallel
ctest --test-dir out/catalog -C Release --output-on-failure
```

## Architecture

```
CLI ───────────────┐
HTTP jobs API ─────┼──→ operation registry ──→ operation family ──→ core library
MCP over stdio ────┘      (operations.cpp)        (ops_*.cpp)         (uzasset_core)
      │
      └── jobs run in a separate worker process of the same executable
```

The parameters of an operation are declared once; the CLI flags, the JSON schema and the MCP tool come from that
declaration. The registry is described in [operations](docs/operations.md).

UzPainter, Blender and the UzEngine preview runtime are optional external programs, never bundled.

## Conventions

| Category | Convention |
|----------|------------|
| Units and axes | glTF: metres, Y up |
| UV | UDIM convention, `v' = 1 - v` of the glTF value |
| Tangent frame | MikkTSpace |
| Normal maps | OpenGL (+Y) |
| Resources | Identified by SHA-256 |
| Outputs | A new path or folder; existing files are never replaced |

## Quality

| Tool | Use |
|------|-----|
| **Compiler** | MSVC, `/W4 /permissive-`; third-party sources are built apart |
| **Tests** | CTest: C++ unit tests and PowerShell integration suites |
| **Release qualification** | Package contents, DLL imports, pinned hashes, notices, malformed files, job service under load |
| **CI** | Build, tests, release qualification, spelling ([CI](#ci)) |

### CI

| Workflow | Runner | Runs |
|----------|--------|------|
| `build.yml` | Windows Server 2022 | Builds UzAsset3D, runs its tests and the release qualification, uploads the package; builds and tests UzCatalog |
| `codespell.yml` | Ubuntu | Spelling of the tree |
| `release.yml` | Windows Server 2022 | On a `v*` tag: the same checks, then a **draft** release with the zipped package and its SHA-256 |

Hosted runners have no GPU, UzPainter, Blender or Assets3D checkout; checks that need them run only on a local machine.

## Third-party Dependencies

All sources are vendored: cgltf, nlohmann/json, cpp-httplib, meshoptimizer, MikkTSpace, spng, miniz and xatlas under
[`third_party/`](third_party/README.md), and Dear ImGui for UzCatalog under
[`catalog/third_party/`](catalog/third_party/README.md). `UzAsset3D.exe --licenses` prints the notices of the
executable; [`NOTICE`](NOTICE) lists them all.

## Documentation

| Where | What |
|-------|------|
| [Operations](docs/operations.md) | The registry, shared parameters, `bake.maps` |
| [Inspection](docs/inspection.md), [UV](docs/uv.md), [Geometry](docs/geometry.md), [Bake](docs/bake.md) | Mesh operations |
| [Assembly](docs/assembly.md), [Hair](docs/hair.md), [Rig](docs/rig.md), [Export and delivery](docs/export-and-delivery.md) | Character operations |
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

[Apache License 2.0](LICENSE) — Copyright 2026 UzmiGames. See [NOTICE](NOTICE) for the third-party components.
