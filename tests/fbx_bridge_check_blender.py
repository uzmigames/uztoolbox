"""FBX bridge qualification (phase26 1.3; panel decision 2026-11-02, Q1 A: FBX stays the Blender headless bridge).

A Toolbox delivery GLB goes through the project's proven Blender FBX export, the settings of
Pipeline/engine/export_split_regions_blender.py (lines 401-430): centimetres by scene unit scale 0.01 and the armature
scaled x100 and applied, identity root bone when one is named 'root', add_leaf_bones False, deform bones only, primary
bone axis Y / secondary X, FBX_SCALE_UNITS, no animation, FACE smoothing, no tangent space, STRIP paths, no embedded
textures. The FBX is then imported into an empty scene and compared with the scene it was exported from, in world
metres.

    blender -b --factory-startup --python fbx_bridge_check_blender.py -- --glb SKM_Name.glb --out DIR

Writes DIR/<stem>.fbx and DIR/fbx-bridge-report.json. Exit 0 when every gated comparison passes, 1 otherwise.
Gated: bone names, parents and head positions; vertex and polygon counts and polygon corner order; vertex positions;
per-corner UVs; material names and per-polygon material; per-vertex bone weights. Measured, not gated: loop normals
(FBX carries Blender's split normals; the angle is reported).
"""
import argparse
import hashlib
import json
import math
import pathlib
import sys

import bpy


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


def asset_meshes():
    """Mesh objects of the asset: every mesh except the bone display shapes the glTF importer creates (an 'Icosphere'
    bound as pose-bone custom shape), which are importer artefacts, not delivery geometry."""
    shapes = {pb.custom_shape for o in bpy.context.scene.objects if o.type == 'ARMATURE' for pb in o.pose.bones if pb.custom_shape}
    return [o for o in bpy.context.scene.objects if o.type == 'MESH' and o not in shapes]


def capture():
    """The scene's armature and every asset mesh object, in world metres; mesh objects keyed by name."""
    arms = [o for o in bpy.context.scene.objects if o.type == 'ARMATURE']
    meshes = asset_meshes()
    state = {'armatures': len(arms), 'objects': sorted(f'{o.type}:{o.name}' for o in bpy.context.scene.objects),
             'bones': {}, 'meshes': {}}
    if len(arms) == 1:
        arm = arms[0]
        for b in arm.data.bones:
            state['bones'][b.name] = {'parent': b.parent.name if b.parent else None,
                                      'head': list(arm.matrix_world @ b.head_local),
                                      'tail': list(arm.matrix_world @ b.tail_local)}
    for obj in meshes:
        me = obj.data
        mw = obj.matrix_world
        groups = {g.index: g.name for g in obj.vertex_groups}
        uv = me.uv_layers.active.data if me.uv_layers.active else None
        state['meshes'][obj.name] = {
            'vertices': [list(mw @ v.co) for v in me.vertices],
            'polygons': [list(p.vertices) for p in me.polygons],
            'polygon_material': [p.material_index for p in me.polygons],
            'materials': [s.material.name if s.material else None for s in obj.material_slots],
            'uv': [list(d.uv) for d in uv] if uv else None,
            'weights': [{groups[g.group]: g.weight for g in v.groups if g.group in groups and g.weight > 0.0} for v in me.vertices],
            'normals': [list((mw.to_3x3().inverted().transposed() @ n.vector).normalized()) for n in me.corner_normals]
            if hasattr(me, 'corner_normals') else None,
            'armature_modifier': any(m.type == 'ARMATURE' and m.object is not None for m in obj.modifiers),
        }
    return state


def compare(a, b):
    gates, measures, failures = {}, {}, []

    def gate(name, ok, detail=''):
        gates[name] = bool(ok)
        if not ok:
            failures.append(f'{name}: {detail}' if detail else name)

    gate('one armature before and after', a['armatures'] == b['armatures'] == 1, f"{a['armatures']} -> {b['armatures']}")
    gate('the same mesh objects', sorted(a['meshes']) == sorted(b['meshes']) and len(a['meshes']) > 0,
         f"{sorted(a['meshes'])} -> {sorted(b['meshes'])}")
    gate('bone names', set(a['bones']) == set(b['bones']), f"{sorted(a['bones'])} -> {sorted(b['bones'])}")
    head_error = 0.0
    parents_ok = True
    for name, bone in a['bones'].items():
        other = b['bones'].get(name)
        if not other:
            continue
        parents_ok = parents_ok and other['parent'] == bone['parent']
        head_error = max(head_error, max(abs(x - y) for x, y in zip(bone['head'], other['head'])))
    gate('bone parents', parents_ok)
    measures['max_bone_head_error_m'] = head_error
    gate('bone heads within 1e-4 m', head_error <= 1e-4, f'{head_error}')
    measures.update({'mesh_objects': len(a['meshes']), 'vertices': 0, 'polygons': 0, 'max_position_error_m': 0.0, 'max_weight_error': 0.0,
                     'vertices_without_weights': 0, 'max_uv_error': 0.0, 'max_loop_normal_angle_deg': 0.0})
    for name in sorted(set(a['meshes']) & set(b['meshes'])):
        ma, mb = a['meshes'][name], b['meshes'][name]
        tag = f'{name}: '
        gate(tag + 'vertex count', len(ma['vertices']) == len(mb['vertices']), f"{len(ma['vertices'])} -> {len(mb['vertices'])}")
        gate(tag + 'polygon corner order', ma['polygons'] == mb['polygons'], f"{len(ma['polygons'])} -> {len(mb['polygons'])} polygons")
        gate(tag + 'skinned by the armature after the round trip', mb['armature_modifier'] == ma['armature_modifier'])
        measures['vertices'] += len(ma['vertices'])
        measures['polygons'] += len(ma['polygons'])
        if len(ma['vertices']) == len(mb['vertices']):
            pos = max((max(abs(x - y) for x, y in zip(p, q)) for p, q in zip(ma['vertices'], mb['vertices'])), default=0.0)
            measures['max_position_error_m'] = max(measures['max_position_error_m'], pos)
            gate(tag + 'positions within 1e-5 m', pos <= 1e-5, f'{pos}')
            werr = 0.0
            same_bones = True
            for wa, wb in zip(ma['weights'], mb['weights']):
                same_bones = same_bones and set(wa) == set(wb)
                for k in set(wa) | set(wb):
                    werr = max(werr, abs(wa.get(k, 0.0) - wb.get(k, 0.0)))
            measures['max_weight_error'] = max(measures['max_weight_error'], werr)
            gate(tag + 'weights name the same bones per vertex', same_bones)
            gate(tag + 'weights within 1e-5', werr <= 1e-5, f'{werr}')
            unweighted = sum(1 for w in mb['weights'] if not w)
            measures['vertices_without_weights'] += unweighted
            gate(tag + 'every vertex weighted after the round trip', unweighted == 0, f'{unweighted}')
        gate(tag + 'material names', ma['materials'] == mb['materials'], f"{ma['materials']} -> {mb['materials']}")
        gate(tag + 'per-polygon material', ma['polygon_material'] == mb['polygon_material'])
        if ma['uv'] is None or mb['uv'] is None:
            gate(tag + 'UV present', ma['uv'] is not None and mb['uv'] is not None)
        else:
            uverr = max((max(abs(x - y) for x, y in zip(p, q)) for p, q in zip(ma['uv'], mb['uv'])), default=0.0) if len(ma['uv']) == len(mb['uv']) else float('inf')
            measures['max_uv_error'] = max(measures['max_uv_error'], uverr)
            gate(tag + 'UVs within 1e-6', uverr <= 1e-6, f'{uverr}')
        if ma['normals'] and mb['normals'] and len(ma['normals']) == len(mb['normals']):
            for p, q in zip(ma['normals'], mb['normals']):
                dot = max(-1.0, min(1.0, sum(x * y for x, y in zip(p, q))))
                measures['max_loop_normal_angle_deg'] = max(measures['max_loop_normal_angle_deg'], math.degrees(math.acos(dot)))
    return gates, measures, failures


def engine_layout(arm, meshes, name, report):
    """The preparation of Pipeline/engine/export_skm_blender.py and engine_check_blender.py on the in-memory copy:
    the armature object named 'Armature' (the Unreal importer drops only that name), rest pose with cleared pose
    channels, meshes named SKM_<name>_<part>, an empty 'root' vertex group removed (a weighted root is refused), every
    exported bone deform. Returns the skm_rest.json data (bones in metres, Blender armature world, before the export fix)."""
    from mathutils import Vector  # noqa: F401  (kept for parity with the exporter's imports)
    other = bpy.data.objects.get('Armature')
    if other is not None and other != arm:
        other.name = '__FbxBridge_UnselectedArmature'
    arm.name = 'Armature'
    arm.data.pose_position = 'REST'
    for pb in arm.pose.bones:
        pb.location = (0.0, 0.0, 0.0)
        pb.rotation_quaternion = (1.0, 0.0, 0.0, 0.0)
        pb.rotation_euler = (0.0, 0.0, 0.0)
        pb.scale = (1.0, 1.0, 1.0)
    for c in [c for pb in arm.pose.bones for c in pb.constraints]:
        c.mute = True
    bpy.context.view_layer.update()
    roots = [b for b in arm.data.bones if b.parent is None]
    if len(roots) != 1 or roots[0].name != 'root' or roots[0].head_local.length > 1e-6:
        raise SystemExit('engine layout: the armature must have exactly one root named root at the origin')
    removed = []
    for ob in meshes:
        group = ob.vertex_groups.get('root')
        if group:
            if any(g.group == group.index and g.weight > 0 for v in ob.data.vertices for g in v.groups):
                raise SystemExit(f'engine layout: {ob.name}: the root bone carries skin weights')
            ob.vertex_groups.remove(group)
            removed.append(ob.name)
    for i, ob in enumerate(meshes):
        ob.name = f'SKM_{name}_Mesh' if len(meshes) == 1 else f'SKM_{name}_Mesh{i}'
    for b in arm.data.bones:
        b.use_deform = True
    bones = {b.name: {'parent': b.parent.name if b.parent else None,
                      'matrix_local': [list(r) for r in (arm.matrix_world @ b.matrix_local)],
                      'head': list(arm.matrix_world @ b.head_local)} for b in arm.data.bones}
    coordinates = [ob.matrix_world @ v.co for ob in meshes for v in ob.data.vertices]
    lo = [min(v[i] for v in coordinates) for i in range(3)]
    hi = [max(v[i] for v in coordinates) for i in range(3)]
    report['engine_layout'] = {'armature': 'Armature', 'empty_root_groups_removed': removed, 'meshes': [o.name for o in meshes]}
    return {'units': 'metres, Blender armature space, before the export fix', 'bones': bones,
            'meshes': {o.name: {'tris': sum(len(p.vertices) - 2 for p in o.data.polygons), 'verts': len(o.data.vertices),
                                'slots': [m.name for m in o.data.materials]} for o in meshes},
            'bbox_m': {'min': lo, 'max': hi}}


def main(argv):
    p = argparse.ArgumentParser()
    p.add_argument('--glb', required=True)
    p.add_argument('--out', required=True)
    p.add_argument('--engine-layout', action='store_true',
                   help='prepare as the production SKM exporter (Armature, rest pose, deform, root group) and write skm_rest.json')
    p.add_argument('--name', help='with --engine-layout: the character name (SKM_<name>.fbx)')
    a = p.parse_args(argv)
    if a.engine_layout and not a.name:
        raise SystemExit('--engine-layout needs --name')
    glb = pathlib.Path(a.glb).resolve()
    out = pathlib.Path(a.out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    report = {'format': 'uzasset.fbx-bridge-check/1', 'blender': bpy.app.version_string, 'glb': str(glb),
              'glb_sha256': sha256(glb), 'settings_source': 'Pipeline/engine/export_split_regions_blender.py lines 401-430',
              'warnings': []}

    bpy.ops.wm.read_factory_settings(use_empty=True)
    bpy.ops.import_scene.gltf(filepath=str(glb))
    report['objects_after_glb_import'] = capture()['objects']
    arms = [o for o in bpy.context.scene.objects if o.type == 'ARMATURE']
    meshes = asset_meshes()
    report['not_carried'] = {'empties': sorted(o.name for o in bpy.context.scene.objects if o.type == 'EMPTY'),
                             'reason': 'the bridge exports object_types ARMATURE and MESH only (sockets stay engine-side)'}
    if len(arms) != 1 or not meshes:
        report['status'] = 'fail'
        report['failures'] = [f'expected one armature and its meshes, got {report["objects_after_glb_import"]}']
        (out / 'fbx-bridge-report.json').write_text(json.dumps(report, indent=1), encoding='utf-8')
        raise SystemExit(1)
    arm = arms[0]
    rest = engine_layout(arm, meshes, a.name, report) if a.engine_layout else None
    before = capture()  # after the layout's renames, before the unit change: the reference of the round trip

    # The proven export (export_split_regions_blender.py): identity root, centimetres, settings as in production.
    bpy.ops.object.select_all(action='DESELECT')
    if 'root' in arm.data.bones:
        bpy.context.view_layer.objects.active = arm
        arm.select_set(True)
        bpy.ops.object.mode_set(mode='EDIT')
        rb = arm.data.edit_bones['root']
        from mathutils import Vector
        rb.tail = rb.head + Vector((0.0, rb.length, 0.0))
        rb.roll = 0.0
        bpy.ops.object.mode_set(mode='OBJECT')
    else:
        report['warnings'].append('no root bone: Unreal folds the armature scale and orientation into the top bone')
    bpy.context.scene.unit_settings.scale_length = 0.01
    arm.scale = (100.0, 100.0, 100.0)
    bpy.context.view_layer.update()
    for o in bpy.context.view_layer.objects:
        o.select_set(o == arm or o in meshes)
    bpy.context.view_layer.objects.active = arm
    bpy.ops.object.transform_apply(location=False, rotation=False, scale=True)
    fbx = out / ((f'SKM_{a.name}' if a.engine_layout else glb.stem) + '.fbx')
    bpy.ops.export_scene.fbx(
        filepath=str(fbx), use_selection=True, object_types={'ARMATURE', 'MESH'},
        add_leaf_bones=False, use_armature_deform_only=True,
        primary_bone_axis='Y', secondary_bone_axis='X',
        apply_scale_options='FBX_SCALE_UNITS', bake_anim=False,
        mesh_smooth_type='FACE', use_tspace=False, use_mesh_modifiers=False,
        path_mode='STRIP', embed_textures=False)
    report['fbx'] = {'path': fbx.name, 'bytes': fbx.stat().st_size, 'sha256': sha256(fbx)}
    with open(fbx, 'rb') as f:
        report['fbx']['binary_header'] = f.read(18) == b'Kaydara FBX Binary'
    if rest is not None:
        rest.update({'source_glb': str(glb), 'source_glb_sha256': report['glb_sha256'], 'fbx': fbx.name,
                     'fbx_sha256': report['fbx']['sha256'],
                     'fbx_units': 'cm (scene unit scale 0.01, armature x100 applied), root bone identity'})
        (out / 'skm_rest.json').write_text(json.dumps(rest, indent=1), encoding='utf-8')

    bpy.ops.wm.read_factory_settings(use_empty=True)
    bpy.ops.import_scene.fbx(filepath=str(fbx))
    after = capture()
    report['objects_after_fbx_import'] = after['objects']
    gates, measures, failures = compare(before, after)
    if not report['fbx']['binary_header']:
        failures.append('the FBX is not a Kaydara binary file')
    report['gates'] = gates
    report['measures'] = measures
    report['failures'] = failures
    report['glb_sha256_after'] = sha256(glb)
    report['source_unchanged'] = report['glb_sha256_after'] == report['glb_sha256']
    if not report['source_unchanged']:
        failures.append('the source GLB changed')
    report['status'] = 'pass' if not failures else 'fail'
    (out / 'fbx-bridge-report.json').write_text(json.dumps(report, indent=1), encoding='utf-8')
    print('FBX_BRIDGE', report['status'], json.dumps(measures))
    if failures:
        raise SystemExit(1)


if __name__ == '__main__':
    main(sys.argv[sys.argv.index('--') + 1:] if '--' in sys.argv else [])
