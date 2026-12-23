# Hair

Hair cards built from curves: atlas, cards, LOD, skinned delivery and motion checks.

Hair family (`src/ops_hair.cpp`, phase24; realistic hair is cards or groom from
curves, never a generated high): `hair.atlas` (no source) writes
`Hair_BaseColor/Opacity/Depth/ID/RootTip.png` and `slots.json`
(`uzasset.hair_atlas/1`); it passes with no transparent or bleeding slot.
`hair.cards` (sources `curves` json `uzasset.hair_curves/1`, `body` glb, `slots`
json from `hair.atlas`) writes a reload-verified `cards.glb` (material `hair`,
smooth card normals). Roots are measured against the declared support surface
(`support_domain`: the body triangles of one material domain, -1 = whole body);
the report adds card, group and bundle bounds, the support area covered by roots
(`coverage_radius_m`) and tangent continuity per card (centre-line and UV-tangent
turns against `max_turn_deg`, UV flips, zero-area UVs). `rig_ready` is computed from
these measurements only (every root within `root_tolerance_m` of the support, no
reversed card, 0 crossings against the body, continuous tangents), each failure is
named in `rig_ready_blockers`, and the operation passes only when it is rig-ready.
`hair.lod` (source `curves`)
writes `curves_lod.json` and passes when every group keeps its card area.
`hair.cards_glb` (sources `curves`, `body`; the `hair.atlas` parameters plus
`card_seed`, `segments`, `width_jitter`, root tolerances and `alpha_cutoff`) builds the
atlas and the cards on its slots and delivers `Hair_BaseColorAlpha.png` (straight 8-bit
RGBA: colour with its dilation, opacity in alpha) and `hair_cards.glb`: one
double-sided MASK material with that PNG embedded, card normals and MikkTSpace
tangents, verified by reimport (image hash, cutoff, UVs); it refuses a strand on a
slot the atlas lacks and passes with rig-ready cards, a clean atlas, every card's
footprint visible (`card_alpha`: mean opacity, fraction above the cutoff, texels in
the slot padding) and unchanged sources. `hair.contracts` (no source) writes
`hair_delivery_contracts.json` (`uzasset.hair_delivery_contracts/1`): `cards_glb`,
`cards_skinned_glb` and the `hair_curves_json` source are implemented, with the limits
the operations enforce; BLEND cards and groom (`groom_alembic`) are declared and
refused as not implemented, and no engine import is verified.
`hair.cards_skinned_glb` (sources `curves`, `body`, `skeleton`, `weights`, `poses`;
the `hair.cards_glb` parameters plus `--stick-tolerance` and `--z-up`) writes
`SKM_Hair.glb` with a skin over the skeleton (`SK_Hair`, every bone a joint): each
card vertex takes the blended weights of its root attachment on the declared support,
the file is published only after the skin and material reimport checks pass, and the
delivery passes (exit 0) only when the cards are rig-ready at rest and every root stays
attached without slipping in every pose (`hair_motion.json` beside it). `hair.motion` (sources
`curves`, `body`, `skeleton`, `weights`, `poses`) poses the cards with the body
(`hair_cards_in_motion` in `hair.hpp`) by linear blend skinning (`rom.hpp`) through
every pose of the pose set: each card vertex takes the blended weights of its root
attachment point on the declared support (`--support-domain`), and every pose reports
the root offset from its attachment point, the distance to the posed support and the
card length ratio in `hair_motion.json`. The weights are the `rig.weights` document of
this body file and frame (`--z-up` converts body and strands like the rig operations);
slipping or detached roots block rig-ready in motion and exit 2. There is no physics.

```powershell
out/Release/UzAsset3D.exe op hair.cards --source curves=c.json --source body=b.glb --source slots=slots.json --output-dir new-dir
```
