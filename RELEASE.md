# UzAsset3D release qualification (phase28)

Status: **qualified for internal use; not publicly released.** Shared integration is complete for the
2026-11-03 candidate below. Earlier measurements apply only to their named binaries. A public release
claim still needs the clean-machine run (1.2), redistribution clearance and the declared capability limits resolved.
Task: phase28 of the Assets3D repository. Paths that begin with `Assets3D/` are in that repository, not here.

## Internal candidate, 2026-11-03

`out/candidates/20261103-f5a76bc4/` is the qualified internal Windows x64 package. The default `out/Release`
was not overwritten. Executable SHA-256: `f5a76bc4c655d109cc3ef375605965f854d7bbeae1ae3ddf02bc9d8df46b2c3e`.

- Final integrated checks: 45 distinct tests passed; the optional real-pair `bake_parity_tests` was skipped.
  Cook/Painter/FBX adapter checks ran with pinned external tools. Hidden workbench/GPU checks passed.
- Release qualification: 71 checks passed on the development machine. This does not close clean-Windows item 1.2.
- Two independent fresh builds produced identical executable, SBOM and checksum manifest; all three match the
  tested integrated installed package. Relocated version/operation smoke passed and preserved the package.
- Native count ran on an isolated historical ChibiKnight copy with real registered artifacts and headless Blender;
  its JSON matched the Python runner exactly, and backup/migration/rollback preserved the copy and live sources.
  This diagnostic canary does not authorize native production cutover.
- Compiled Toolbox sources, build configuration and tool identities stayed unchanged through qualification.
  Concurrent parent-owned exporter test changes were recorded separately.

Receipts: `Assets3D/Archives/_tmp/toolbox-completion-20261102/final-package-equivalence.json`,
`release-reproducibility-final.json`, `final-ctest-cpu.log`, `final-ctest-gpu.log` in that same work directory,
and `build-integration/release-qualification/release-qualification-20261103T020933Z.json`.
The optional renderer remains separate; clean-guest availability and public redistribution compliance remain open.
ChibiKnight's scoped cooker and LOD pins are unchanged by this internal package qualification.

## Package

`cmake --install out --config Release --prefix <folder>` installs exactly three files:

| File | Content |
|---|---|
| `UzAsset3D.exe` | The whole toolbox: CLI, operations, jobs API, MCP, workbench. Static MSVC CRT. |
| `UzAsset3D.sbom.json` | CycloneDX 1.5 SBOM generated at configure time from [third_party/README.md](third_party/README.md). |
| `UzAsset3D.sha256` | SHA-256 of the two files above, `sha256sum` format, LF line endings. |

Third-party notices: `UzAsset3D.exe --licenses`. No Python, Node, VC++ redistributable, test executable or
renderer DLL is packaged. The optional UzEngine preview renderer is an external DLL passed by absolute path.
Native production reference-panel and JPEG/proxy transport paths require a separately supplied Python 3.11+
and Pillow with JPEG support; normal-detail map checks also require numpy. Project helper modules are selected
by `--pipeline`. These paths fail closed
when unavailable and report runtime versions/module hashes. These external tools are not redistributed by this
three-file package or included as shipped components in its SBOM; their deployment retains their own notices.

## Capability manifest

Every operation is reachable from the CLI (`UzAsset3D op <name>`), the jobs API and MCP through one registry
(`UzAsset3D operations` prints it). "Release smoke" means one operation per namespace ran from the installed
package with `PATH` reduced to System32 (`release_qualification`). An owning phase that is still open means the
capability is tested but not qualified as complete; no full-feature claim is made for it.

| Namespace | Operations (version 1) | Evidence (CTest) | Owning phase |
|---|---|---|---|
| asset | `asset.inspect` | `cli_integration`, `service_integration`, `jobs_contract_integration`, `mcp_integration`, release smoke | phase16 (archived), phase17 (archived) |
| uv | `uv.islands`, `uv.audit`, `uv.charts`, `uv.charts_locked`, `uv.floor_repair`, `uv.charts_floor`, `uv.repair`, `uv.checker` | `uv_tests`, `uv_islands_tests`, `uv_audit_tests`, `uv_charts_tests`, `uv_checker_tests`, `ops_uv_integration`, release smoke | phase21 archived |
| geometry | `geometry.validate`, `geometry.lod`, `geometry.simplify`, `geometry.lod_chain`, `geometry.remesh`, `geometry.layers`, `geometry.layer_search`, `geometry.thickness`, `geometry.distance` | `geometry_tests`, `layers_tests`, `ops_geometry_integration`, `surface_probe_integration`, release smoke | phase20 open |
| bake | `bake.normal_ao`, `bake.maps`, `bake.maps_cage` | `bake_tests`, `ops_bake_maps_integration`, release smoke; `bake_parity_tests` skipped unless a real pair is given | phase22 open |
| references | `references.readiness` | `references_tests`, `ops_assets_integration`, release smoke | phase19 archived |
| assembly | `assembly.measure`, `assembly.apply`, `assembly.evidence` | `assembly_tests`, `ops_assets_integration`, release smoke | phase19 archived |
| hair | `hair.contracts`, `hair.atlas`, `hair.cards`, `hair.lod`, `hair.cards_glb`, `hair.cards_skinned_glb`, `hair.motion` | `hair_tests`, `ops_hair_integration`, release smoke | phase24 archived |
| rig | `rig.validate_skeleton`, `rig.weights`, `rig.weights_masked`, `rig.weights_transfer`, `rig.rom`, `rig.rom_evidence` | `rig_tests`, `rom_tests`, `ops_rig_integration`, release smoke | phase25 archived |
| export | `export.skinned_glb`, `export.textured_glb`, `export.skinned_textured_glb`, `export.fbx` | `gltf_write_tests`, `ops_export_integration`, `fbx_tests`, `fbx_ops_integration`, release smoke | phase26 open |
| export | `export.blend` | `blend_tests`, `blend_ops_integration` | Assets3D phase31 open |
| import | `import.fbx` | `fbx_tests`, `fbx_ops_integration`, release smoke | Assets3D phase31 open |
| delivery | `delivery.consolidate`, `delivery.cook_uzengine` | `delivery_tests`, `ops_delivery_integration`, release smoke | phase26 open |
| production | `production.inspect` (read-only) | `production_inspect_tests`, `ops_production_integration`, release smoke | phase27 open |

Not operations: the native workbench, `cook-preview`, `preview` and `compare-captures` (phase18 open;
desktop tests opt-in, GPU tests need a trusted renderer DLL), the UzPainter client (phase23 open), the
generation client (phase19 library) and the `production` runner command line (phase27 open). The runner
mutates an explicitly migrated ledger; it is not a jobs operation. Its adoption requires both native and
legacy writer guards and parity qualification.

The native runner covers `count`, `restore-assembly`, `restore-adoption`, `restart` and
`extend-equipment` in addition to its stage, review and decision commands. Source-stable parity tests cover
explicit empty reference-details, terminal Final adoption/acceptance, scoped panel windows and Latin-1 quote
casefolding. Hidden-donor/support-only/hair checkpoints, shared-input policy, reconstruct-piece and quote
authorization beyond Latin-1 remain explicit unsupported refusals before mutation. This capability list is
not approval to migrate a live creature; the Python runner remains the ChibiKnight production writer.

The new cook adapter's UzPainter checks run only with `UZASSET_UZPAINTER_EXE`; its engine-header drift
check also needs `UZASSET_UZENGINE_RUNTIME`; the FBX bridge needs `UZASSET_BLENDER_EXE`.
Missing environment means not run. Header/readback checks
do not establish an engine load or PBR parity.

The 2026-11-02 painter/export lane additionally ran the retained synthetic fixture
`tests/fixtures/engine-gate/` through the actual production Unreal 5.8 importer and a fresh-process render,
and loaded cooked mesh/skeleton/material/texture files in UzEngine. The production Unreal persistence/MRQ
regressions are fixed. The UzEngine fixture's cooked-versus-PNG comparison was within 1/255 on the tubes.
`delivery.cook_uzengine` now derives only the declared two-sided and alpha-cutoff fields from a hash-verified
UzPainter graph, retaining original and shipped hashes in `uzmat_contract`. These changes are included in the
qualified internal candidate. Lane evidence: `Assets3D/Archives/_tmp/toolbox-completion-20261102/painter-export/result.md`;
final integrated evidence is listed in the internal-candidate section.

This fixture does not prove creature acceptance or general shading/animation parity. UzEngine currently binds
one material per mesh entity, so multiple material sections are not appearance-equivalent; cooked material
paths resolve from the content root. Lit Iray comparison remains unavailable. The optional corrected renderer
is packaged separately under `Assets3D/Archives/_tmp/toolbox-completion-20261102/renderer-package/`; relocation and two-depth
projection tests passed on the development machine. This is not the clean-Windows check.

## Limitations

- Windows x64 only; MSVC build; no code signing and no update channel yet.
- Operation reports are diagnostics, never production approval. The separate `production` CLI can write
  explicitly migrated ledgers; current ChibiKnight remains on the Python runner.
- The jobs API binds `127.0.0.1` only and requires a 32..512 character token from the environment. Its store is
  trusted application data, not a boundary against other programs of the same Windows user.
- GPU fallback: not applicable. The package has no GPU dependency; preview and workbench rendering need the optional
  external renderer DLL, and every operation runs headless without it.
- Resolved security finding (security corpus, 2026-10-21): the importer accepted unbounded JSON nesting in a GLB and
  its time grew superlinearly (25,000 levels: 0.6 s; 50,000: 3.2 s; 100,000: 8.6 s). Every glTF/GLB parse now runs
  `require_bounded_gltf_json` first (at most 64 levels, one linear scan of the JSON chunk), so the case is refused.
- Resolved finding (job matrix, 2026-10-21): one `asset.inspect` job on a 32,768-triangle grid took 4.3 s through
  the service on an idle machine against 0.35 s direct; the service spent 3.7 s of CPU parsing the 8 MB report with
  nlohmann's depth callback (3.2 s against 73 ms for a plain parse). Nesting is now bounded by a linear scan before a
  plain parse (`json_nesting_exceeds`): the single job takes 0.63 s and 4 concurrent jobs 2.3 s (1.7 jobs/s, was 0.17).
- Memory bounds are measured on synthetic grids up to 131,072 triangles; production-size assets are not in the
  matrix yet.

## Reproducible build evidence

The evidence below is historical. The 2026-11-02 integrated candidate still needs the two-build comparison
after all worker sources stabilize.

`tests/release_reproducibility.ps1` configures, builds (`BUILD_TESTING=OFF`, target `UzAsset3D`) and installs the
package twice from the same source into two fresh build folders with different paths, then compares every file.
`-Jobs` defaults to 2; `-WorkRoot` places both temporary build folders under a chosen scratch root.
Run 2026-10-21T17:04:52Z to 17:11:00Z, Release, MSVC 14.44.35207, both builds 174 to 194 s:

| File | Bytes | SHA-256 (both builds) |
|---|---|---|
| `UzAsset3D.exe` | 3,853,312 | `5ca1326a387b0493c67afa01e4dfaa816bd7cc2bb0ac43044b7f74e1253e9447` |
| `UzAsset3D.sbom.json` | 7,925 | `186d315d39205d6a37704b03d90241ca4d7517abedeaa3e84aaafd2a236654db` |
| `UzAsset3D.sha256` | 166 | `1140b12f872f99829d8eddca28d9b4fd95a232f86401a0d789d2610c38adcbad` |

All three are byte-identical; the incremental build in `out` gave the same executable hash. What makes the
executable reproducible: `/Brepro` on the compiler and linker of `UzAsset3D` (the COFF timestamp becomes a content
hash) and a Release link without `/DEBUG` (no PDB path or debug directory). Before `/Brepro`, two Release builds of
identical sources gave different executables (2026-10-20 increment in the task file). The checksum manifest is
written with `NEWLINE_STYLE UNIX`: a first run with `file(WRITE)` produced CRLF in one build. The proof covers the
same source path, toolchain and machine; a different MSVC version or source path is not covered. CTest runs it
only when configured with `-DUZASSET_REPRODUCIBILITY_TEST=ON` (label `release-slow`, about 6 minutes).

## Security corpus

The 2026-11-02 preview lane rerun reports 100 cases as expected, zero open findings and zero failures.
Evidence: `out/release-qualification/security-corpus-20261102T213221Z.json`. This lane result does not
replace the final integrated run.

`tests/security_corpus.ps1` (CTest `security_corpus`, label `release`). Run 2026-10-21T17:11Z: 100 cases, 99 refused
as expected, 1 open finding (above, since resolved: the corpus now expects and gets its refusal), 0 failures.

| Category | Cases | Expected refusal |
|---|---|---|
| Malformed GLB (CLI) | 19 | exit 1 with a message, no report, no crash code, within 30 s |
| External buffer URIs in `.gltf` (traversal, `%2E%2E`, drive, root, UNC, device, stream, query, NUL, `http:`) | 12 | exit 1 before any file or network access |
| CLI output | 1 | an existing output is never overwritten |
| API startup token (missing, 31 characters, with a space) | 3 | exit 1 before listening |
| API authentication (missing, wrong, truncated, suffixed, `Basic`, lowercase, bare; Origin; foreign Host) on three routes, query string, control | 29 | 401 with `WWW-Authenticate`, 403, 400; token never echoed |
| Job input paths (traversal, absolute, UNC, `\\.\`, `\\?\`, devices, streams, trailing dot/space, 1,100 characters, junction, job store, NUL) | 22 | 400/422 `invalid_input`, no job created |
| Malformed GLB jobs | 8 | 422 `invalid_glb`/`json_depth_limit`, or a failed job without a report |
| DLL search order | 5 | System32 copies of `bcrypt.dll` and `comctl32.dll` planted beside a copy of the exe are not mapped; `DependentLoadFlags` = 0x800 |

DLL hardening in the executable: static imports resolve from System32 only (`/DEPENDENTLOADFLAG:0x800`) and `wmain`
calls `SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32)` before anything else. Limit of the planted-DLL proof:
with the flag cleared, the planted `bcrypt.dll` was still not mapped on this Windows 11 build (the loader already had
the System32 copy), so the probe shows that no planted copy is used, not that the flag alone prevents it.

## Job-service matrix

The 2026-11-02 lane rerun reports 18/18 checks, four jobs in 2,433 ms (1.64 jobs/s), receipt latency
p50 1,987 ms / p90 2,303 ms and cancellation in 122.7 / 123.7 / 128.7 ms. Evidence:
`out/release-qualification/job-matrix-20261102T213226Z.json`. The final integrated job-matrix test also passed;
its evidence is in `Assets3D/Archives/_tmp/toolbox-completion-20261102/final-ctest-cpu.log`.

`tests/job_matrix.ps1` (CTest `job_matrix`, label `release`, 4 jobs). Run 2026-10-21T17:20:36Z with 16 jobs, 32 logical
processors, CPU load 71 to 100 % from other work on the machine. Wall times are noisy under that load: the same
`geometry.simplify` on 2,048 triangles took 936 ms in the previous run and 2,518 ms in this one.

| Measurement | Result |
|---|---|
| Direct `asset.inspect`, 2,048 / 32,768 / 131,072 triangles | 477 / 1,721 / 2,129 ms; peak working set 13 / 50 / 163 MiB |
| Direct `geometry.simplify` 0.5, same grids | 2,518 / 1,129 / 1,567 ms; peak working set 12 / 20 / 50 MiB |
| One `asset.inspect` job alone (32,768 triangles), between two direct runs | 6,649 ms receipt latency; direct 1,294 ms before, 451 ms after |
| Throughput, 16 `asset.inspect` jobs (32,768 triangles), two workers | 16 succeeded in 90.1 s, 0.18 jobs/s; receipt latency p50 42.8 s, p90 66.9 s  Before the report-parse fix; after it, 4 jobs: 2.3 s, 1.7 jobs/s, p90 2.2 s (2026-10-21, idle machine). |
| Cancellation of a running job, 3 runs | cancelled receipt after 112 / 101 / 140 ms; worker exit 20 to 31 ms later; report 409 |
| 1 ms deadline | failed `timeout` |
| Inspection over the 512 MiB worker limit | failed `memory_limit` after 6.1 s |
| Server killed with a job running | worker exited 26 ms later; restart ready in 0.59 s; job failed `interrupted`; earlier report still served with its hash; a new job succeeded |
| Sources | unchanged (SHA-256 before and after) |

## Release acceptance checklist

| # | Item | State | Evidence |
|---|---|---|---|
| 1 | Package holds only the exe, SBOM and checksum manifest | done | `release_qualification` |
| 2 | Package is byte-reproducible from the same source | done for the internal candidate | `Assets3D/Archives/_tmp/toolbox-completion-20261102/release-reproducibility-final.json`, `final-package-equivalence.json` |
| 3 | Imports only allow-listed System32 DLLs; dumpbin agrees | done | `release_qualification` |
| 4 | Pinned third-party sources, notices and SBOM agree | done | `release_qualification` |
| 5 | DLL search-order hardening | done | `release_qualification`, `security_corpus` |
| 6 | Security corpus refuses every case | Passed (nesting finding resolved 2026-10-21) | `security_corpus` |
| 7 | Job service throughput/cancel/deadline/memory/crash matrix | done (measured) | `job_matrix` |
| 8 | Offline smoke with no Python/Node on `PATH` | done on the build machine | `release_qualification` |
| 9 | Clean Windows x64 without developer runtimes | not run | needs the environment below |
| 10 | Code signing and update strategy | waived for current internal use; external distribution reopens as blocking | unanimous Kimi/Grok/GPT panel, 2026-11-02; trusted-build SHA-256 manifest and verified replacement |
| 11 | Crash reports without secrets | waived for current internal use; external distribution reopens with privacy review | same panel; stderr errors, exit codes and job recovery retained, no minidump claim |
| 12 | Every advertised capability qualified | integrated internal scope qualified; optional real-pair bake parity and declared unsupported paths remain limited | capability manifest and internal-candidate receipts |

Rows 1-8 passed again for the named internal candidate; the historical measurements above remain separately
identified. This does not close the clean-machine or public-distribution requirements. Panel record for rows 10-11:
`Assets3D/Archives/_tmp/toolbox-completion-20261102/preview-release/panel-signing-crash-reports/`.

### Clean-machine run (1.2): required environment

Read-only host inventory on 2026-11-02 found no usable clean environment: Hyper-V services exist but this
session lacks Hyper-V authorization; Windows Sandbox is disabled; no VM/clean ISO was found. This gate
remains external and unproven. A restricted `PATH` on this development machine is not a substitute.

A Windows 11 x64 (and, for the minimum OS claim, Windows 10 22H2 x64) machine or VM that never had Visual Studio,
Build Tools, the Windows SDK, any VC++ redistributable, Python, Node or Git installed; PowerShell 7 is needed only to
run the script (a portable zip, not on the measured `PATH`; the script already spawns every measured run with `PATH`
reduced to System32). No network. Copy the three package files to one folder, and `tests` and
`third_party` (plain files, for the fixtures and the pinned-hash checks) plus the two static fixture writers
`references_tests.exe` and `ops_assets_fixture.exe` from the build machine to another. Then run

```powershell
pwsh -NoProfile -File tests/release_qualification.ps1 -Build <writable work folder> -Package <package folder> `
    -ReferencesFixture <references_tests.exe> -AssetsFixture <ops_assets_fixture.exe>
```

`-Package` copies the given package instead of running `cmake --install`; the dumpbin cross-check is recorded as
not run there (verified on the build machine: 68/68 checks in this mode). Also run `tests/security_corpus.ps1` and
`tests/job_matrix.ps1` with `-Exe <package>/UzAsset3D.exe`. A Windows Sandbox or Hyper-V image made from a clean
Windows ISO satisfies this; the build machine cannot, because Visual Studio, Python and Node are installed on it.
