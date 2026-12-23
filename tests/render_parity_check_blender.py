"""Reference-workflow parity of an exported UzPainter BaseColor (phase23 1.4; panel decision 2026-11-02, option B).

The exported map is rendered through the project's render standard (Pipeline/render/Render-Comparison-Standard.json,
`apply()` then `base_color_diagnostic()` of Pipeline/render/blender_render_standard.py: emission of the decoded
BaseColor, strength 1, Standard view, sRGB) on the UzPainter parity plane, orthographic, framed exactly, and compared
with the analytic image of the known texel values. Acceptance (the panel's): MAE <= 1/255 and p99 <= 3/255 over the
pixels away from the half border and the frame edge.

    blender -b --factory-startup --python render_parity_check_blender.py -- --mesh plane.obj --basecolor BaseColor.png
        --left 0 0 255 --right 255 0 0 --out DIR [--samples 256] [--exclude-px 12]

Writes DIR/base_color_render.png and DIR/render-parity.json; exit 0 when the acceptance holds.
"""
import argparse
import hashlib
import json
import pathlib
import sys

import bpy
import numpy as np

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'Pipeline/render'))
import blender_render_standard as standard  # noqa: E402


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


def main(argv):
    p = argparse.ArgumentParser()
    p.add_argument('--mesh', required=True)
    p.add_argument('--basecolor', required=True)
    p.add_argument('--left', type=int, nargs=3, required=True, help='expected sRGB8 of the u < 0.5 half')
    p.add_argument('--right', type=int, nargs=3, required=True, help='expected sRGB8 of the u >= 0.5 half')
    p.add_argument('--out', required=True)
    p.add_argument('--samples', type=int, default=256)
    p.add_argument('--exclude-px', type=int, default=12)
    a = p.parse_args(argv)
    out = pathlib.Path(a.out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    config = ROOT / 'Pipeline/render/Render-Comparison-Standard.json'
    report = {'format': 'uzasset.render-parity/1', 'pass': 'base_color', 'blender': bpy.app.version_string,
              'standard': str(config), 'standard_sha256': sha256(config), 'mesh': a.mesh, 'mesh_sha256': sha256(a.mesh),
              'basecolor': a.basecolor, 'basecolor_sha256': sha256(a.basecolor)}

    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    bpy.ops.wm.obj_import(filepath=a.mesh)  # OBJ Y-up -> Blender Z-up: the plane lies in XY, normal +Z, u along +X
    plane = [o for o in scene.objects if o.type == 'MESH']
    if len(plane) != 1:
        raise SystemExit(f'expected one mesh, got {len(plane)}')
    plane = plane[0]
    lo = [min((plane.matrix_world @ v.co)[i] for v in plane.data.vertices) for i in range(3)]
    hi = [max((plane.matrix_world @ v.co)[i] for v in plane.data.vertices) for i in range(3)]
    material = bpy.data.materials.new('UzPainterExport')
    material.use_nodes = True
    tree = material.node_tree
    shader = next(n for n in tree.nodes if n.type == 'BSDF_PRINCIPLED')
    image = bpy.data.images.load(a.basecolor)
    image.colorspace_settings.name = 'sRGB'
    texture = tree.nodes.new('ShaderNodeTexImage')
    texture.image = image
    tree.links.new(texture.outputs['Color'], shader.inputs['Base Color'])
    plane.data.materials.clear()
    plane.data.materials.append(material)

    camera_data = bpy.data.cameras.new('ParityCamera')
    camera_data.type = 'ORTHO'
    width, height = hi[0] - lo[0], hi[1] - lo[1]
    camera_data.ortho_scale = max(width, height)
    camera = bpy.data.objects.new('ParityCamera', camera_data)
    camera.location = ((lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2, hi[2] + 10.0)
    scene.collection.objects.link(camera)
    scene.camera = camera

    evidence = standard.apply(str(config), scene)
    scene.cycles.samples = a.samples
    scene.render.resolution_x = scene.render.resolution_y = 1200
    scene.render.resolution_percentage = 100
    scene.render.image_settings.file_format = 'PNG'
    scene.render.image_settings.color_depth = '8'
    scene.render.image_settings.color_mode = 'RGB'
    render = out / 'base_color_render.png'
    scene.render.filepath = str(render)
    with standard.base_color_diagnostic(scene) as diagnostic:
        bpy.ops.render.render(write_still=True)
    report['standard_evidence'] = {'preset': evidence.get('preset'), 'view_transform': scene.view_settings.view_transform,
                                   'look': scene.view_settings.look, 'samples': scene.cycles.samples, 'engine': scene.render.engine}
    report['diagnostic'] = diagnostic
    report['render'] = {'path': str(render), 'sha256': sha256(render), 'size': [1200, 1200]}

    result = bpy.data.images.load(str(render))
    pixels = np.array(result.pixels[:], dtype=np.float64).reshape(1200, 1200, result.channels)[::-1, :, :3]  # rows top first
    rgb = np.round(pixels * 255.0)
    expected = np.zeros_like(rgb)
    half = 600
    expected[:, :half] = a.left
    expected[:, half:] = a.right
    mask = np.ones((1200, 1200), dtype=bool)
    e = a.exclude_px
    mask[:e, :] = mask[-e:, :] = False
    mask[:, :e] = mask[:, -e:] = False
    mask[:, half - e:half + e] = False
    diff = np.abs(rgb - expected)[mask]
    per_pixel = diff.max(axis=1)
    mae = float(diff.mean())
    p99 = float(np.percentile(per_pixel, 99))
    report['comparison'] = {'pixels_compared': int(mask.sum()), 'excluded': f'{e} px frame edge and {e} px each side of the half border',
                            'expected_left_srgb8': a.left, 'expected_right_srgb8': a.right,
                            'mae_255': mae, 'p99_255': p99, 'max_255': float(per_pixel.max()),
                            'mean_left_srgb8': [float(v) for v in rgb[e:-e, e:half - e].reshape(-1, 3).mean(axis=0)],
                            'mean_right_srgb8': [float(v) for v in rgb[e:-e, half + e:-e].reshape(-1, 3).mean(axis=0)],
                            'acceptance': {'mae_255_max': 1.0, 'p99_255_max': 3.0}}
    report['basecolor_sha256_after'] = sha256(a.basecolor)
    ok = mae <= 1.0 and p99 <= 3.0 and report['basecolor_sha256_after'] == report['basecolor_sha256']
    report['status'] = 'pass' if ok else 'fail'
    (out / 'render-parity.json').write_text(json.dumps(report, indent=1), encoding='utf-8')
    print('RENDER_PARITY', report['status'], json.dumps(report['comparison']))
    if not ok:
        raise SystemExit(1)


if __name__ == '__main__':
    main(sys.argv[sys.argv.index('--') + 1:] if '--' in sys.argv else [])
