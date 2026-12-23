# UzEngine corrected projection candidate, 2026-10-20

Result: **the corrected candidate projects with clip w = depth at two camera distances.** The baseline runtime keeps
w = depth + 1. This covers the synthetic tetrahedron silhouette only; it is not an asset, PBR or appearance check.

## Change and authority

- Owner approval: "Autorizar correção e recompilação" (authorize correction and recompilation), recorded
  2026-10-20T17:47:02Z. The root coordinator applied the reviewed patch to `E:/UzmiGames/UzEngine`. The patch has
  SHA-256 `759115fa...`.
  - `runtime/engine/math/mat4.cpp`: `Mat4::Perspective` sets `_44 = 0`. The default `Mat4` is identity, so clip w
    used to include +1.
  - `runtime/tests/engine/math/test_mat4.cpp`: three reversed-Z regressions. All 3 failed before the patch; 33/33
    passed after it, in an isolated copy.
- Root built the candidate with Zig 0.15.2: `zig build -Ddll=true -Doptimize=ReleaseFast` into
  `_tmp/toolbox-supervision/uzengine-candidate`, exit 0.
- The candidate was built from the current UzEngine head plus the patch. Its dependency DLLs differ from the
  baseline's, so the candidate differs from the baseline in more than the projection.

## Staging (baseline preserved)

- Baseline: `Toolbox/out/renderer`, `uzengine_runtime.dll` SHA-256 `ca6b965b...d1d57`. Its hash is unchanged after
  staging.
- Candidate: `Toolbox/out/renderer-candidate-mat4`, built by `tests/stage_renderer_candidate.ps1 -CandidateBin`.
  - Runtime SHA-256: `947562c30fc1a4b63fa095daf63ee3b05dfa98764b7aa8ffc0afcf9ca3aa8f62`.
  - Every candidate DLL and its `content/` overlay the baseline copy. 10 DLLs and 9 content files were replaced,
    and `avdevice-62`, `avfilter-11`, `avformat-62` and `nvngx_dlss` were added. The generated `cache/` was skipped.
  - All 219 files are hashed in `renderer-candidate.json`.
- `dumpbin /dependents` static imports: avcodec, avutil, swscale, swresample (via avcodec) and lua51. D3D12 Agility,
  DXC and DLSS are loaded at run time.

## Captures (`tests/cook_capture_integration.ps1 -Projection pinhole`)

The evidence folder is `Toolbox/out/test-work/cook-capture-383b77aa898f4d20ace8542002b9e15e`, which holds the
receipts, process records and PNGs. The source is `out/cook-fixture/asymmetric-tetrahedron.glb`, and the source
hash was unchanged.

| Camera | Vertex depths (m) | Mismatches (pinhole) | w=depth+1 model contradicted by | PNG SHA-256 |
|---|---|---|---|---|
| cooked default | 10.90 / 10.26 / 10.87 | 0 | 272 samples | `caa5fb94...` |
| 0.7 x distance | 7.92 / 7.28 / 7.89 | 0 | 940 samples | `f6ddf2be...` |

- Both captures exited naturally with code 0, with `runtime_shutdown` complete and 0 runtime errors.
- The same harness on the baseline DLL (`-Projection runtime07`) gave 0 mismatches for w=depth+1. On the baseline,
  the pinhole model was contradicted by 275 and 965 samples.
- The projection model is bound to the renderer hash. `pinhole` refuses the baseline DLL, and `runtime07` requires
  it.

## Not covered

PBR or asset appearance, face selection, interactive camera provenance, other changes in the UzEngine head since the
baseline build, and promoting the candidate to `Toolbox/out/renderer`. The baseline is still the staged default.
