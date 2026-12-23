# Bake parity: native bake vs the Painter bake of the Undead Horse (2026-10-20)

phase22 item 1.4. Diagnostic comparison only; not a production, artistic or owner approval.

## Result

After two native fixes (below), the native `bake.maps` at 1024 px per tile matches the Painter bake of
`03-bake/a12` on all 17 UDIM tiles: tangent-normal angle p50 0.08-0.39 deg, p95 0.84-2.83 deg, p99 2.0-6.6 deg;
AO mean absolute difference 0.036-0.054 with the AO distance set to 1.0 m. Green channel: both OpenGL (Y+).
The remaining AO difference is at the Monte Carlo noise level of 64 native samples.

## Sources (SHA-256, computed 2026-10-20)

| File | SHA-256 |
|---|---|
| `Creatures/Undead/Undead Horse/Project/00-Body/Stages/03-bake/a12/work/low-named.blend` | `d2c68992f16ec81248be09fa4a71bfba1ca63cbec484f3e5754efdebc0d80438` |
| `Creatures/Undead/Undead Horse/Project/00-Body/Stages/01-high/a2/high/body.blend` | `5fa49358baf17e0badf857f1ef366584d05171549967c82a79eb21a772ccbb9d` |
| exported `E:/tmp/bake-parity/low.glb` | `2ba002dcdeffa394c40a52c12d92cab9ccf05e519a43fb7a38a6189194f69435` |
| exported `E:/tmp/bake-parity/high.glb` | `f629898ea6e2de035f4de3982eb4114abded65d4791d387e02693d8de5744e09` |

Painter tiles, `.../03-bake/a12/maps/tiles/UndeadHorse_Bone_<udim>_<map>.png` (4096 px, 16-bit):

| UDIM | Normal | AO |
|---|---|---|
| 1001 | `5d3ab240187d299e81a8e64d7ed4df2e6b2685dacebaeff1b6463c7f25963a1e` | `a4136966ce82732bdfd2e9f777afbfbb8a93e06cf47f04921349f2a18b211105` |
| 1002 | `8c21fb63069a5ea693d16a4be4d2ebf96087da3116cce0b9a860488394151932` | `c582f2d3ce034dafeef397ed528158b303d67ef24a8a03b26e8f24a5c1db5d52` |
| 1003 | `9c9215f3d0277674ea12028d09c8adbc7e628fb46b160dcf9688d0ca2b4277f5` | `295da54a397878d5394ba0146b54edb26b183329d394481c293857ee1dff83e0` |
| 1004 | `2f3e16822a1f6f0d417736da4d479d1194574ef023c9b09c64029ac28e13f60a` | `5ac1722d2b3a2c563e09dedfd9c86707f91ca670cfb3155d104d2eb6ce527f96` |
| 1005 | `cde56af2488b14c462974aa365526e7c464f6957768ab81dc25fc5c0091cbf48` | `50a1ee7782f3be67acc0079f4354e6359e140479b863cb1bc89b3b1c22761e0f` |
| 1006 | `6a5aba1281420c00602d521c0e00ffb8142c5a29d2089596f48058ef64b33447` | `3201253a73fe6bc1c12f15f182d26dc03a1bb2c5f0739d5ff2035679138f8e85` |
| 1007 | `dc84e91e7a58ef198ca2069a69c1ee0d00aaeaa56c4c75ec5b7686a974a18718` | `47fc3355aaab5330da65ac9960612cfe24c914aca2d7bdbf34dd47b1e7a133b9` |
| 1008 | `f8dfed8d5d73c561178d578944f73c3effef57157c708396892baabf2ba9a797` | `c62c7da480af168cafe270e2c4e343635d5a38099c5702d785da131fbd2c5d1b` |
| 1009 | `67d26c254a8b5faa15cb402d2a6f92715d68dc1f1abac2ab662776107ff63099` | `f8d6c819a33ebc8f06a7afe1fc907753db1e106947e5579a0382a597cd6b0bda` |
| 1010 | `efc6bb23fd6fbd3e699f603c31b3ad10a9032ec839dd0bf94c23e88be9e9b479` | `f7809487c810825fdfa263bea06a6f7c2908cdeaa5248bd52a968958d4f5a0c7` |
| 1011 | `391366da54d6c179863338db773a6a468a0652327d57ccb017de1e0ef36d4f3d` | `13ef53e07e3c0d6a9bd0b948c1a6ccd1a182456608364837b9289422f99a9ecb` |
| 1012 | `0b6054ba9dbf9583cfee5cc4fcba77df5ba4c8d36da6dc80d50ebbba5b155f7a` | `6127020d7880f38a96cd5b856e685586e28a1994986bb40ab3811ba25a73cd6f` |
| 1013 | `658d984ec92c7ce103de3851239a96ad15be9e79d4abf183066fca4a6ccdc4c9` | `cf0d12831fd642f507038ad1a982d8eecde38031f991c9c3ae0bcf4598ed4d33` |
| 1014 | `d817276bf02265aa988a6d78b6aa3bc3acdd4018efeb17a4d4b51acab099f3d0` | `1b95a51e7ab41a7630638c916ec74550ad0d6e846d3417bc80a305830f58c44d` |
| 1015 | `4be5085b52f6ea1df22233d52ba8f89c34bb3243deecd822c075884eb9c92918` | `d5f50b38a96681531bfc60a53e540d9757162481d5ec5c34b45f9d4986f3724c` |
| 1016 | `f0e288d81918c5cb4931ec6721485437d6122e259b2db7429314064fe24e079c` | `ebfe20bd03b739709bbb69f289c3ec0326740c800c5a481d55d05cefe61063c5` |
| 1017 | `1bfef243e9091377b3111d30eac7da019381b47ba44be1449bca5f393865f345` | `24394aaeb6af04925133ed25ad8a1b7eb7544aa93e268be3d80b2fec78a33164` |

Painter settings read back in `maps/painter-report.json`: relative scale, MaxHeight 0.00319, MaxDepth 0.00745
(6 mm / 14 mm at the 1.88 m contract height used by `painter_bake_project.py`), ignore backface, Normal and AO
bakers; tiles exported 16-bit with infinite padding. Painter's AO occluder distance was not set by the script and
is not in the read-back.

## Pair export

Headless Blender 5.2.2 (`E:/tmp/bake-parity/export_pair.py`, paths read from `paths.json` beside it):
`blender.exe -b --factory-startup --python-exit-code 2 --python E:/tmp/bake-parity/export_pair.py`.
It takes the evaluated `UndeadHorse_Low` (identity transform, no modifiers), keeps only the `Bone` faces
(80,000 triangles, already triangulated, so the triangulation equals the FBX Painter baked; the 7,492 `Mane` quads
are dropped), and the evaluated `High` (1,909,438 triangles, identity transform), and writes each to GLB
(`export_yup`, normals and UVs, no materials). Low bbox diagonal 3.3544 m, high 3.3558 m (ratio 1.0004).

## Commands

```powershell
Toolbox/out/Release/UzAsset3D.exe op bake.maps --source low=E:/tmp/bake-parity/low.glb `
  --source high=E:/tmp/bake-parity/high.glb --output-dir E:/tmp/bake-parity/native1024 --resolution 1024 `
  --cage 0.006 --ray 0.014 --ao-samples 64 --ao-distance 1.0 --averaged-high-normals --padding 0 --miss `
  --no-world-normal --no-position --no-curvature --no-thickness --no-id
# 31.0 s bake, coverage 0.99940 (3,629 misses of 6,056,830 texels)

$env:UZ_BAKE_PARITY_LOW='E:/tmp/bake-parity/low.glb'; $env:UZ_BAKE_PARITY_HIGH='E:/tmp/bake-parity/high.glb'
$env:UZ_BAKE_PARITY_PAINTER='<repo>/Creatures/Undead/Undead Horse/Project/00-Body/Stages/03-bake/a12/maps/tiles'
$env:UZ_BAKE_PARITY_NATIVE='E:/tmp/bake-parity/native1024'; $env:UZ_BAKE_PARITY_OUT='E:/tmp/bake-parity/cmp1024'
Toolbox/out/Release/bake_parity_tests.exe
```

Resolution reduced to 1024 per tile for time; each Painter 4096 tile is box-filtered 4 x 4 to 1024. Compared
texels: native hits whose 8 neighbours are also hits (UV-border texels mix Painter's padding). Heatmaps
`E:/tmp/bake-parity/cmp1024/diff_<udim>.png`: left angle difference (black 0, white 30 deg), right AO difference
(white 0.5), blue native misses, grey uncompared borders.

## Numbers per tile (1024 px, 64 AO samples, AO distance 1.0 m, after the fixes)

| UDIM | inside | coverage | compared | p50 deg | p95 deg | p99 deg | p50 green flipped | AO MAD | AO bias (native - Painter) |
|---|---|---|---|---|---|---|---|---|---|
| 1001 | 263217 | 0.998 | 182683 | 0.249 | 2.672 | 6.596 | 9.975 | 0.047 | -0.022 |
| 1002 | 317188 | 0.999 | 236937 | 0.207 | 2.128 | 5.410 | 9.398 | 0.049 | -0.027 |
| 1003 | 248329 | 0.999 | 187406 | 0.204 | 2.442 | 6.073 | 9.290 | 0.047 | -0.023 |
| 1004 | 291984 | 1.000 | 229079 | 0.230 | 2.396 | 5.803 | 9.926 | 0.045 | -0.020 |
| 1005 | 330166 | 0.998 | 267933 | 0.221 | 2.387 | 5.993 | 10.671 | 0.044 | -0.022 |
| 1006 | 416733 | 1.000 | 358668 | 0.181 | 2.295 | 5.460 | 10.309 | 0.042 | -0.014 |
| 1007 | 413545 | 1.000 | 356062 | 0.201 | 1.796 | 4.091 | 11.139 | 0.042 | -0.017 |
| 1008 | 407582 | 1.000 | 348210 | 0.244 | 2.118 | 4.725 | 11.634 | 0.044 | -0.016 |
| 1009 | 394736 | 0.999 | 333852 | 0.309 | 2.378 | 5.103 | 13.032 | 0.042 | -0.015 |
| 1010 | 384581 | 1.000 | 317465 | 0.387 | 2.826 | 6.125 | 14.827 | 0.042 | -0.013 |
| 1011 | 395345 | 1.000 | 345317 | 0.173 | 1.774 | 4.033 | 6.684 | 0.039 | -0.013 |
| 1012 | 419363 | 1.000 | 381814 | 0.148 | 1.247 | 2.959 | 8.647 | 0.041 | -0.018 |
| 1013 | 461633 | 0.999 | 413319 | 0.132 | 1.312 | 3.091 | 6.707 | 0.037 | -0.015 |
| 1014 | 540455 | 1.000 | 505384 | 0.082 | 0.840 | 2.017 | 7.714 | 0.036 | -0.014 |
| 1015 | 376475 | 0.999 | 334452 | 0.146 | 1.305 | 3.145 | 7.568 | 0.042 | -0.014 |
| 1016 | 318102 | 1.000 | 272400 | 0.191 | 1.773 | 3.893 | 6.723 | 0.044 | -0.020 |
| 1017 | 77396 | 1.000 | 66913 | 0.120 | 0.917 | 2.618 | 5.323 | 0.054 | -0.031 |

Fraction of compared texels over 10 deg: at most 0.4 % per tile; AO difference over 0.2: at most 0.8 %.

## Investigation (256 px, 32 AO samples, texel-weighted over all tiles)

| Run | p50 deg | p95 deg | p99 deg | AO MAD | AO bias |
|---|---|---|---|---|---|
| before fix, AO 0.05 m (native default) | 3.93 | 13.69 | 22.64 | 0.212 | +0.206 |
| before fix, AO 0.25 m | 3.93 | 13.69 | 22.64 | 0.085 | +0.058 |
| before fix, AO 1.0 m | 3.93 | 13.69 | 22.64 | 0.054 | -0.016 |
| before fix, AO 3.36 m (bbox diagonal) | 3.93 | 13.69 | 22.64 | 0.057 | -0.025 |
| before fix, face high normals | 4.61 | 14.79 | 23.66 | 0.212 | +0.204 |
| before fix, cage/ray scaled to the bbox diagonal (10.7 / 25 mm) | 3.93 | 13.70 | 22.68 | 0.212 | +0.206 |
| after fix, AO 1.0 m | 0.57 | 3.11 | 5.92 | 0.054 | -0.015 |

1. **Low normals (fixed, native was wrong).** The native bake averaged the low's face normals by area; Blender
   computes corner-angle-weighted smooth normals, exports them in the FBX/glTF, and Painter and the engines shade
   with them. On this low the two differ by p50 8.5 / p95 31.2 / max 141 deg (exported normals vs corner-angle
   weighting: p50 0.002, max 0.45 deg). The tangent frame and cage direction therefore differed in smooth blobs per
   vertex region (heatmaps). `bake_vertex_normals` now uses corner-angle weighting for the low and for averaged
   high normals; unit test `test_vertex_normals_corner_angle` (bake_tests). Effect: p50 3.93 -> 0.57, p95 13.7 -> 3.1.
2. **Weld hash (fixed, native was wrong).** The exact weld hashed raw double bits with xor-multiply; glTF float32
   positions widened to double have 29 zero low bits, so every key fell into one MSVC bucket and welding the
   1.9M-triangle high ran for over 10 minutes single-threaded (stopped). A splitmix64 finaliser per component fixed
   it (the whole 128 px parity then ran in 47 s); unit test `test_float32_positions_weld_fast` (indexed_mesh_tests).
3. **Green channel:** both OpenGL. Flipping native green raises p50 from 0.2 to 5-15 deg per tile.
4. **Tangent basis:** MikkTSpace on the same triangulation (the Bone faces were already triangles). No residual
   tangent-basis bias: mean tangent X/Y differences are at most 0.001 in magnitude on every tile.
5. **High normals:** Painter uses the high's smooth normals: `--averaged-high-normals` matches better than face
   normals (p50 3.93 vs 4.61 before the low fix).
6. **Cage mode:** scaling the cage/ray to the bounding-box diagonal instead of the height changes nothing measurable
   in the normals (coverage 0.9977 -> 0.9985). Which length Painter's "relative" uses is not determined by this pair.
7. **AO distance (Painter-side convention, documented, native default unchanged):** Painter's AO uses a far larger
   occluder distance than the native default 0.05 m (bias +0.21). 1.0 m fits best; for Painter parity bake with
   `--ao-distance 1.0`. The residual AO MAD 0.04-0.05 matches the expected noise of 64 samples
   (0.8 * sqrt(0.6 * 0.4 / 64) = 0.049); the AO half of the heatmaps is uniform speckle. Confirmed at 1024 px with
   256 samples (132.9 s CLI bake + comparison): AO MAD 0.042 -> 0.027 (per tile 0.023-0.039), bias unchanged at
   -0.017, normals identical. The -0.017 bias (native slightly darker) is the remaining systematic AO difference.

## Proposed tolerances (per tile, compared interior texels, Painter box-filtered to the native resolution)

| Run | angle p50 | angle p95 | AO MAD | native coverage |
|---|---|---|---|---|
| 256 px, 32 AO samples (CTest default) | <= 1.5 deg (measured max 1.02) | <= 6 deg (4.53) | <= 0.08 (0.068) | >= 0.995 (0.9981) |
| 1024 px, 64 AO samples | <= 0.6 deg (0.39) | <= 4 deg (2.83) | <= 0.065 (0.054) | >= 0.995 (0.9978) |

The pre-fix bake fails the p50 limit on every tile (3.16-5.41 deg at 256 px), so the check catches that regression.

## CTest

`bake_parity_tests` is registered with `SKIP_RETURN_CODE 77`: without `UZ_BAKE_PARITY_LOW` it skips. With the
variables above (and no `UZ_BAKE_PARITY_NATIVE`) it loads the GLBs, bakes in-process at 256 px / 32 samples /
AO 1.0 m and enforces the 256 px tolerances; the 1024 px limits apply through `UZ_BAKE_PARITY_RES=1024`,
`UZ_BAKE_PARITY_AO_SAMPLES=64`, `UZ_BAKE_PARITY_TOL_P50=0.6`, `_TOL_P95=4`, `_TOL_AO=0.065`.

## Limitations

- One pair, one texture set (Bone); the Mane hair cards were not baked by Painter and are excluded.
- Reduced resolution (1024, Painter box-filtered 4 x 4); 4096 parity not measured.
- Painter's own misses are not observable: its tiles are exported with infinite padding. Native coverage only.
- Painter's AO parameters are inferred by the distance sweep, not read back; secondary rays, spread and backface
  handling of the occluders are not identified.
- Remaining normal hotspots sit at a few chart corners and small charts (heatmaps); not diagnosed further.
