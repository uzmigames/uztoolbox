# Operation registry

One dispatcher serves the CLI, the jobs API and MCP.

## Operation registry and one dispatcher (phase17 1.1/1.4 increment)

`uzasset/operations.hpp` is the single dispatcher of the native operations:
`asset.inspect`, `uv.islands`, `geometry.validate`, `geometry.lod` and
`bake.normal_ao`, each version 1. One parameter table per operation gives the
JSON name, CLI flag, type, range and default; the CLI (`inspect`, `uv-islands`,
`validate`, `lod`, `bake`), the job worker and MCP all normalize parameters with
it and call the same `ops::run`. The worker process runs the internal
`run-operation <operation.json> <staging-dir>` entry, so a job report is the CLI
report (only timing and the read source path differ).

- `GET /v1/operations` and the MCP tool `operations_list` return the registry:
  name, version, description, declared sources, their kinds (`source_kinds`,
  `glb`, `json`, `uzsource` or `fbx`, aligned with `sources`; a descriptor without kinds is all
  `glb`), parameters JSON schema,
  capability/runtime labels (`uv`, `geometry`, `bake`, `diagnostic`,
  `read_only_sources`, `writes_outputs`, `cpu_parallel`, `native_worker_process`)
  and `writes_outputs`. `GET /v1/capabilities` lists the registered names.
- Single-source operations take `input` + `source_sha256`. `bake.normal_ao` takes
  `"sources": {"low": {"input", "source_sha256"}, "high": {...}}` with exactly the
  declared names; each source is snapshotted, hash-checked and contained like
  `input`. Parameters go in `options` with the registry names (for example bake
  `resolution`, `cage_extrusion_m`, `ray_distance_m`, `ao_samples`). Unknown
  fields/parameters and wrong types return 400; out-of-range values, unknown
  operations or versions return 422.
- Output files (bake maps) are written into the job's staging folder and published
  only with a succeeded receipt: one rename of the outputs folder, then the report,
  then the receipt listing each output's name, bytes and SHA-256 under
  `<store>/jobs/<id>/outputs/`. Cancelled, failed or timed-out jobs publish nothing;
  recovery withdraws outputs/report left without a succeeded receipt and refuses to
  start when a published output no longer matches its receipt.

`bake.maps` (version 1, `src/ops_bake_maps.cpp`, sources `low` and `high`) bakes
the full mesh-map set used in Painter in one projection pass of the `bake.hpp`
kernel: `Normal`, `AO`, `WorldNormal`, `Position`, `Curvature`, `Thickness`, `ID`
(16-bit, non-colour, no sRGB/gAMA chunk) and the 8-bit `Miss` mask, as
`bake_<udim>_<Map>.png`. Boolean parameters `normal`, `ao`, `world_normal`,
`position`, `curvature`, `thickness`, `id` default to true (CLI `--no-<map>`
turns one off; a boolean parameter whose default is true takes an inverting CLI
switch) and `miss` and `noise` to false (`--miss`, `--noise`; the seeded 3D `Noise` mask, Gray16, takes
`noise_scale_m` and `noise_octaves`). Every `BakeSettings` number is a
parameter (`resolution`, `cage_extrusion_m`, `ray_distance_m`, `ao_samples`,
`ao_distance_m`, `curvature_radius_m`, `thickness_samples`, `thickness_max_m`,
`thickness_cone_deg`, `padding_px`, `seed`, `threads`, `min_coverage`,
`min_scale_ratio`, `max_scale_ratio`, plus `averaged_high_normals` and
`allow_failed`). The report carries per-tile inside/hits/misses/coverage, the
map contract (file, encoding, colour space, meaning per map) and the
`scale_check`; a high/low diagonal ratio outside the range fails with the
unit-mismatch error before anything is written. With the same settings its
Normal and AO bytes equal `bake.normal_ao`. A failed coverage floor writes the
report only (`diagnostics_pass: false`, `maps_published: false`, no maps) unless
`allow_failed`; an empty map selection fails the job.

```powershell
out/Release/UzAsset3D.exe op bake.maps --source low=low.glb --source high=high.glb --output-dir new-dir --miss --no-position
```

Expected-revision mutations, artifact/cache retention policy, an output download
route and UI parity remain phase17 work.
