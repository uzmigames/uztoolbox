#pragma once
// Operation families defined outside operations.cpp, one declaration per family (src/ops_<family>.cpp).
// Add the declaration here and one line to families() in operations.cpp.
#include "uzasset/operations.hpp"

namespace uzasset::ops {

Family uv_family();  // src/ops_uv.cpp: uv.charts, uv.charts_locked, uv.floor_repair, uv.charts_floor, uv.repair
Family bake_maps_family();  // src/ops_bake_maps.cpp: bake.maps
Family geometry_mesh_family();  // src/ops_geometry_mesh.cpp: geometry.simplify, geometry.layers, geometry.layer_search
Family surface_probe_family();  // src/ops_surface_probe.cpp: geometry.thickness, geometry.distance, uv.audit
Family surface_edit_family();  // src/ops_surface_edit.cpp: geometry.clay, geometry.compare, geometry.smooth, geometry.carry
Family surface_work_family();  // src/ops_surface_work.cpp: geometry.picture, geometry.lay_on
Family fit_family();  // src/ops_fit.cpp: fit.ties, fit.shape
Family contacts_family();  // src/ops_contacts.cpp: geometry.crossings, geometry.visible
Family assets_family();  // src/ops_assets.cpp: references.readiness, assembly.measure, assembly.apply, assembly.evidence
Family hair_family();  // src/ops_hair.cpp: hair.contracts, hair.atlas, hair.cards, hair.lod, hair.cards_glb, hair.cards_skinned_glb, hair.motion
Family rig_family();  // src/ops_rig.cpp: rig.validate_skeleton, rig.weights, rig.weights_masked, rig.weights_transfer, rig.rom, rig.rom_evidence
Family export_family();  // src/ops_export.cpp: export.skinned_glb, export.textured_glb, export.skinned_textured_glb
Family skin_family();  // src/ops_skin.cpp: skin.trim
Family material_family();  // src/ops_material.cpp: material.merge
Family eye_family();  // src/ops_eye.cpp: eye.fit
Family fbx_family();  // src/fbx_ops.cpp: export.fbx, import.fbx
Family blend_family();  // src/blend_ops.cpp: export.blend
Family blend_import_family();  // src/blend_import_ops.cpp: import.blend
Family production_family();  // src/ops_production.cpp: production.inspect
Family delivery_family();  // src/ops_delivery.cpp: delivery.consolidate
} // namespace uzasset::ops
