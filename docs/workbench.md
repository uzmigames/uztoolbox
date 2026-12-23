# Native workbench and preview

The optional desktop window (`UzAsset3D workbench`), diagnostic cooking (`cook-preview`) and the optional UzEngine preview.

## Workbench

The toolbox is headless by default: without arguments it prints a short usage and exits. The native workbench opens
only with the explicit `workbench` command (alone, or with a static source):

```powershell
out/package/UzAsset3D.exe workbench path/to/static-scene.glb
out/package/UzAsset3D.exe workbench path/to/static-scene.glb --renderer C:/path/to/renderer/uzengine_runtime.dll
```

Open/reload, material filtering and the diagnostic face list share original face
IDs with the UV canvas. The canvas provides checker/wireframe, diagnostic/selected
colors, fit, zoom, middle-button pan and arrow-key selection. Loading and preview
cooking run outside the UI thread. Source assets remain read-only. The list caps
display at 5,000 diagnostic entries and the canvas at 100,000 source faces;
display limits are labeled and do not truncate the underlying inspection.

The 3D button cooks the current source and launches an owned child process using
an explicitly chosen UzEngine DLL in a pane beside the UV view. Its splitter supports
dragging, arrow keys and Home/End; Tab enters and leaves the viewport. Ctrl+P refreshes
the cooked view, and View > Close 3D Preview closes it. Open/reload stay disabled until
that preview closes. Closing the workbench stops its preview child first. A background import
that does not finish within a three-second wait aborts this workbench process with
exit code 1460; any unfinished private cook folder is retained, not published as
success. Filesystem cleanup is not an absolute shutdown-time guarantee. The
emergency abort branch has static review, not dynamic qualification.

The native UV view needs only the executable. The optional 3D runtime still needs
its external DLLs, shaders and resources. The camera preset combo controls each
cook, and the selected source face is carried into the 3D highlight. `View > Capture
3D Preview...` (Ctrl+Shift+P) runs a hidden capture, verifies its receipt and displays
the result. `File > Compare Capture With Reference...` compares two PNGs on the
background worker. Source assets remain read-only.

The UV background combo displays embedded PNG BaseColor, Normal, AO, Roughness,
Metallic or Emissive beneath the layout and chooses the corresponding 3D channel;
Checker selects the full material in 3D. The View menu provides reference-camera
orbit, zoom and reset by re-cooking the scene. Orbit uses Ctrl+Shift+arrows and zoom
uses Ctrl+Shift+Plus/Minus. The embedded pane's resize, focus return, child lifetime,
DPI context and accessible names passed hidden-window tests. Windowed camera input,
real cross-monitor DPI transitions, full accessibility and production acceptance
remain unqualified. Material-specific notices identify unsupported alpha, sidedness,
UV, sampler and extension features in the cook manifest, capture receipt and workbench;
these views do not claim full source-material parity.

Cook and capture commands:

```text
UzAsset3D cook-preview source.glb --output new-folder --camera front --channel material --yaw 15 --pitch 10 --select-face 0
UzAsset3D preview scene.uzscene --renderer trusted-runtime.dll --capture new.png --reference ref.png --difference diff.png
UzAsset3D compare-captures first.png second.png --difference diff.png --tolerance 0
```

`cook-preview` also accepts custom `--camera-eye x,y,z` / `--camera-look-at x,y,z`,
`--distance-factor`, `--fov` and nonnegative `--highlight-intensity`; `--select-face`
is repeatable. Capture accepts `--frames` and pixel `--tolerance 0..255`. Comparison
returns 0 for a match, 2 for a difference and 1 for invalid input. Capture receipts
bind the active camera, source manifest, every scene resource, renderer and PNG by
hash. Missing manifest entries, ambiguous active cameras and aliased destinations
are refused before rendering.

Hidden integration hooks: `UZASSET_TEST_DPI`, `UZASSET_TEST_CAPTURE_OUTPUT`,
`UZASSET_TEST_COMPARE`, `UZASSET_PREVIEW_LOG`. Test scripts accept `-WorkRoot`;
workbench adds `-GpuCapture -Renderer`, preview adds `-CookFixture`, and fixture
generation accepts `-FixtureDirectory`. CMake uses a build-local fixture and scratch
folder; `UZASSET_PREVIEW_RUNTIME` enables GPU tests, including workbench capture
when `UZASSET_WORKBENCH_TESTS=ON`. Tests do not use global mouse or keyboard input.

Job navigation (phase18 1.3 increment): the left column lists the dispatcher's
registered operations and, after `File > Open Job Store...` or
`UzAsset3D.exe workbench <store-folder>`, that store's jobs. The store is read only:
no job service runs and receipts pass the service's own validation. Listing reads
receipts only (at most 4,096 jobs); each selection rehashes `report.json` and the
outputs on the workbench's one background worker, cancelled by a newer selection
or by closing, within 2 GiB and 1,024 outputs per job (beyond: "not verified:
limit", nothing opens). The details pane shows state, the `uzasset.job-event/1`
event, source hashes, report and output hashes with their verification and the
report contents, displayed from the same bytes that were hashed. `File > Open
Selected Job Result` (or a double-click) loads a succeeded job's self-contained GLB
output in the UV view only when the report and outputs match their receipt and the
one loaded file hashes to the receipt's output hash; `.gltf` results and GLBs with
external files are not opened. Otherwise the status bar shows `INTEGRITY FAILURE`
and nothing opens. The opened result (store, job, output, hash) persists in
`%LOCALAPPDATA%\UzAsset3D\workbench-settings.json`; `UzAsset3D workbench` without a source
restores exactly that output with that hash, or refuses without a substitute.
Submitting jobs (phase18 1.3 increment): `File > Open Writable Job Service...` is a deliberate choice, separate from
read-only browsing. It takes a project root and a store and runs the same `JobService` as `serve` inside the
workbench. A store whose `service.lock` another service holds is refused. `File > Submit Operation...` opens a native
form: it lists the registry's operations and fills the request with their source names and the registry parameter
defaults, and a hint shows each parameter's schema.
- Parameter normalization, root-relative source resolution, hashing, submission and polling run on the owned worker,
  through the same request contract as the CLI and HTTP paths.
- `Cancel Submitted Job` raises the submission's token, and the worker cancels through the service, also before
  hashing and before submission.
- A terminal job is relisted from the owned store and selected; a success opens through the verified receipt/output
  path.
- Closing shuts the service down.
- Interactive UV edit (phase21 1.4): `File > Repair Selected UV Face` writes the selected source triangle as a new
  `uzasset.uv-changes/1` file under `<service root>/.uzasset-edits/`; it is never overwritten. It then submits
  `uv.repair` (mesh and previous: the loaded file) through the same validated path, and the repaired result opens
  through the verified receipt path. The loaded source stays unchanged.
- Test switches: `UZASSET_TEST_SERVICE_ROOT`, `UZASSET_TEST_SERVICE_STORE` and `UZASSET_TEST_SUBMIT`. The last one is
  a JSON `{operation, sources, parameters}` that takes the form's place.

The 2 GiB budget counts the actual bytes read on the handle that is hashed, and declared
sizes are summed with an overflow check. Reload verifies the loaded result in its own
store, even after another store is browsed. A completion superseded by a newer request is
discarded and never starts a load. Test-only switches:
- `UZASSET_TEST_VERIFY_BUDGET_BYTES` lowers the budget.
- `UZASSET_TEST_VERIFY_BARRIER=<folder>` holds a finished verification at `<id>.held` until
  `<id>.release` exists.
- `UZASSET_TEST_OPEN_STORE=<folder>` makes `File > Open Job Store` open that folder without a
  dialog.
- `UZASSET_TEST_VERIFY_DELAY_MS` delays verification.

Enable desktop integration with `-DUZASSET_WORKBENCH_TESTS=ON` when configuring
CMake. The suite creates its own test windows and uses no global mouse/keyboard
input. It has a 180-second CTest limit; the independent UV view test is always
registered and uses a hidden window.

## Diagnostic Preview Cooking

```powershell
out/Release/UzAsset3D.exe cook-preview path/to/static-scene.glb --output new-preview-directory
out/Release/UzAsset3D.exe preview new-preview-directory/scene.uzscene --renderer E:/Renderer/uzengine_runtime.dll --capture new.png --frames 120
```

`cook-preview` accepts the static importer subset and writes one UZMS v2 mesh per
material domain, `scene.uzscene` and `manifest.json`. The destination must not
exist and its parent must exist. A sibling staging directory is published without
replacement; failures clean only that staging directory. Source hashes are
rechecked before publication, without claiming a cross-process source lock.

Positions preserve evaluated metre scale using engine `(x,y,z) = glTF(z,-x,y)`;
source corner order is kept. This reflection fixes the measured left/right mirror
of the former cyclic mapping. UV stays per corner. Source normals/tangents are
carried when every primitive supplies them; otherwise the cook generates them,
using UV-gradient tangents for normal maps. This is diagnostic preview cooking,
not production export. Mirrored source transforms, float32-collapsed/degenerate
faces, unrepresentable camera values and more than 1024 material domains are rejected.

`--channel none` retains geometry-only cooking. `material` carries supported GLB
material factors and embedded PNG/JPEG maps on TEXCOORD_0, including packed ORM;
`base_color`, `normal`, `occlusion`, `roughness`, `metallic` and `emissive` show one
channel as the albedo of a rough dielectric. A generated white albedo activates
the runtime's lazy texture loading when a material only has other maps. Texture
transforms, samplers, alpha modes, other UV sets and MikkTSpace-averaged tangents
remain unsupported. `--yaw` and `--pitch` adjust the chosen reference camera and
are recorded with the channel and coordinate mapping in the cook manifest.

## Experimental native preview

The lifecycle/fixture blocker is fixed: the hidden cube capture shows three lit
faces and exits normally after 120 frames. The DLL remains pinned until process
exit to avoid hot-unload deadlock; viewport/runtime shutdown still completes
before PNG/receipt publication. Standalone packaging, full workbench and
production visual qualification remain pending.

```powershell
out/Release/UzAsset3D.exe preview scene.uzscene --renderer E:/Renderer/uzengine_runtime.dll
out/Release/UzAsset3D.exe preview scene.uzscene --renderer E:/Renderer/uzengine_runtime.dll --capture new.png --frames 120
```

This loads explicitly trusted local native code: use only a trusted absolute DLL
path. Adapter currently requires UzEngine runtime C ABI `0.7.0`, its dependent
DLLs, `shaders/runtime` and content resources. These optional runtime resources
are not included by `cmake --install` and are not standalone release packaging.
No fallback renderer is substituted when they are missing.

The adapter accepts static `.uzscene` with actual mesh entities, not raw GLB.
Scripts, prefabs and skeletal scenes are rejected. Interactive mode owns a native
window; capture mode uses a hidden 1280x720 viewport and a bounded frame count.
PNG and JSON sidecar publish without overwriting destinations; the sidecar is
the completion marker. A PNG without its receipt is incomplete.

Capture records source/DLL/PNG hashes, camera scene data and runtime errors.
Runtime draw/triangle counters are placeholders and are not GPU render evidence.
Capture requires confirmed mesh and requested-texture uploads from the supported
runtime 0.7 renderer, followed by eight settling frames; missing readiness fails
closed. Receipts record expected/confirmed textures, readiness frame and unrequested
maps. Upload events establish loading; separate pixel tests verify quadrant
orientation, normal-map lighting and selected-face highlights on both tested runtimes.
The staged runtime 0.7 projection has a known defect: `Mat4::Perspective` retains
identity `_44=1`, producing clip `w = depth + 1`. The synthetic silhouette test
checks that exact current behavior and exposes it explicitly; it does not certify
ideal camera projection. Fix and requalification belong to the UzEngine runtime,
which this increment did not modify. Reference-match acceptance remains blocked.
The corrected candidate runtime has passed the lane's texture/orientation checks;
promotion and the final integrated GPU run remain pending. Capture receipts bind
dependent texture/mesh hashes, camera, channel and selected source faces. Source-face
selection is linked to the 3D highlight; keyboard/DPI checks pass in the lane.
Full accessibility, material editing and a docked workbench remain pending.
