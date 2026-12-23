# Mesh and UV inspection

The `inspect` command and the `asset.inspect` operation: accepted input, what is measured and what is not.

```powershell
out/Release/UzAsset3D.exe inspect path/to/static-scene.glb
out/Release/UzAsset3D.exe inspect path/to/scene.gltf --width 4096 --height 4096 --density-floor 30 --output new-report.json
out/Release/UzAsset3D.exe --licenses
```

Exit codes: `0` means the implemented diagnostic subset has no findings; `2`
means defects or an incomplete overlap scan; `1` means invalid input or runtime
failure. Errors are JSON on stderr. Reports are JSON on stdout or atomically
published to a new output path. Existing files are never overwritten.

## Supported input

- Static triangle GLB/glTF, default scene or first scene when no default exists.
- Indexed/unindexed geometry with evaluated node transforms in glTF metres.
- Per-corner `TEXCOORD_0`; missing UV produces a diagnostic, not a silent pass.
- Embedded GLB, validated base64 data buffers and safe relative external buffers.
- Unicode/space paths; SHA-256 of the exact source and loaded external buffers.

Animations, skins, morphs, GPU instancing, sparse/compressed accessors, required
extensions and non-triangle primitives are rejected explicitly. POSITION must be
float VEC3. UV accepts float or normalized unsigned 8/16-bit VEC2. Images are not
loaded; normals, tangents and material appearance are not inspected. Source limit
is 64 MiB, declared buffer total 256 MiB, triangle count 2 million and node depth
256. External paths must remain within the source directory.

## Diagnostic contract

`asset.inspect@1` reports physical area, missing/degenerate/flipped UV,
tile containment, positive-area same-material overlaps and area-based density:
`sqrt(abs(uv_area) * width * height / area_m2) / 100`, in px/cm.
Density below the requested floor is reported per triangle and weighted by
physical surface area. Separate material domains do not overlap each other.

UV area tolerance is `1e-12`, physical area tolerance `1e-14 m2`, and tile
containment tolerance `1e-7`. Degeneracy includes equality. Overlap uses geometric
floating-point clipping, not exact arithmetic; boundary contact alone is not
positive-area overlap. Global UV coordinates retain tile-straddling defects.
`--max-overlap-candidates` caps broad-phase pair visits, including pairs rejected
on the V axis. Exhaustion returns `overlap_complete: false`, never a clean result.

Area density is not anisotropic/local minimum density. Pairwise intersection areas
are not union occupancy. The report names these limits; no production ledger is written.

The core library also provides `analyze_uv_islands` (`uzasset/uv_islands.hpp`, not yet
exposed through the CLI/API). Islands join triangles across a manifold welded position
edge whose corner UVs match within `1e-7` at both ends and whose material domain is equal.
Per triangle it reports the singular values of the 3D-to-pixel Jacobian (px/m),
anisotropy `s1/s2`, the direction-wise local density `s2/100` px/cm with its floor flag,
flips (negative UV area) and folds (an island neighbour on the same UV side of the shared
edge). Per island: tiles touched, tile crossing, UV/3D area, mean and minimum local density,
maximum anisotropy, under-floor area and distance to the tile border. Padding is the exact
segment distance between boundary edges of different islands per tile and material domain,
measured within `gap_search_px` by a uniform grid; `max_padding_candidates` bounds the pair
tests and exhaustion returns `padding_complete: false`. Seam design, charting, packing,
checker/PBR preview, saved-reference comparison and artistic acceptance remain unimplemented.
