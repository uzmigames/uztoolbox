"""UzEngine load of a delivery.cook_uzengine set (Toolbox phase26 1.4).

    python Toolbox/tests/uzengine_load_check.py --cook <cook dir with report.json> --runtime <UzEngine bin dir>
        --out <new dir> --material <name.uzmat> [--frames 300] [--screenshot-frame 240]

The engine writes its log, crash dumps and shader cache next to its executable, and the engine repository is
read-only, so the binaries are copied (hash-checked) once into <out>/../uzengine-runtime/<exe sha256 prefix>/. The
cooked files are copied unchanged (hash-checked against the cook report) to the content root of a new project: the
engine resolves .uzmat texture paths and the .uzmesh skeleton path against the content root. One entity carries the
skinned mesh, its skeleton and one material graph (the engine's scene path binds material slot 0 for every
submesh); a sun, sky and camera light it. uzengine.exe runs with --hidden (its window is created and never shown) and
without a console, and writes a frame and its run manifest. The verdict is computed from the engine's own log and
manifest: the scene's entities loaded, the skeleton and the skinned mesh registered with the cooked counts, the
material graph assigned, readiness reached, no error line, and the frame saved. The frame's colour is measured for
the review; it is not a pass by itself. --inline-set SET --inline-maps DIR is the reference run: the same scene with
the set's source PNGs bound through the engine's own PNG path, so a pixel comparison of the two frames isolates the
cooked files from the engine's lighting.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import time

CREATE_NO_WINDOW = 0x08000000
RUNTIME_FILES = ['uzengine.exe', 'lua51.dll', 'dxcompiler.dll', 'dxil.dll', 'd3dcompiler_47.dll', 'D3D12Core.dll',
                 'd3d12SDKLayers.dll', 'WinPixEventRuntime.dll', 'uz_brixelizer.dll']
RUNTIME_DIRS = ['D3D12', 'content']


def sha(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def write(path, data):
    Path(path).parent.mkdir(parents=True, exist_ok=True)
    Path(path).write_text(json.dumps(data, indent=2) + '\n', encoding='utf8')


def runtime_copy(source, scratch):
    """The engine binaries in lane scratch, identical to the source files."""
    target = scratch / sha(source / 'uzengine.exe')[:12]
    files = [Path(f) for f in RUNTIME_FILES] + [p.relative_to(source) for d in RUNTIME_DIRS for p in (source / d).rglob('*') if p.is_file()]
    for rel in files:
        src, dst = source / rel, target / rel
        if not dst.is_file() or sha(dst) != sha(src):
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(src, dst)
        if sha(dst) != sha(src):
            raise RuntimeError(f'runtime copy differs from its source: {rel}')
    return target, {str(rel): sha(target / rel) for rel in files}


def frame_stats(png):
    """Per-column clusters of the middle rows that differ from the background row colour: one cluster per visible
    mesh section, with its pixel span and mean colour (the review reads them; no threshold here decides a pass)."""
    from PIL import Image
    import numpy as np
    rgb = np.asarray(Image.open(png).convert('RGB'), dtype=np.float64)
    h, w, _ = rgb.shape
    band = rgb[int(h * 0.45):int(h * 0.55)]
    background = np.median(np.concatenate([band[:, :w // 10], band[:, -w // 10:]], axis=1), axis=1, keepdims=True)
    mask = np.abs(band - background).max(axis=2) > 25
    columns = mask.mean(axis=0) > 0.5
    clusters, start = [], None
    for x in range(w + 1):
        inside = x < w and columns[x]
        if inside and start is None:
            start = x
        elif not inside and start is not None:
            if x - start >= 4:
                pixels = band[:, start:x][mask[:, start:x]]
                clusters.append({'x_span': [start, x - 1], 'mean_rgb': pixels.mean(axis=0).round(1).tolist(),
                                 'min_rgb': pixels.min(axis=0).tolist(), 'max_rgb': pixels.max(axis=0).tolist()})
            start = None
    return {'size': [w, h], 'rows_measured': [int(h * 0.45), int(h * 0.55) - 1], 'clusters': clusters}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--cook', required=True)
    parser.add_argument('--runtime', required=True, help='the engine build bin folder (read only)')
    parser.add_argument('--out', required=True)
    what = parser.add_mutually_exclusive_group(required=True)
    what.add_argument('--material', help='the cooked .uzmat bound to the entity (slot 0)')
    what.add_argument('--inline-set', help="reference run: bind the set's source PNGs (<set>_BaseColor/Normal/ORM.png in "
                                           "--inline-maps) through the engine's own PNG path instead of the cooked graph")
    parser.add_argument('--inline-maps', help='folder of the source PNGs for --inline-set')
    parser.add_argument('--frames', type=int, default=300)
    parser.add_argument('--screenshot-frame', type=int, default=240)
    parser.add_argument('--view-mode', help="the engine's debug view (e.g. albedo: the G-buffer base colour, unlit)")
    parser.add_argument('--timeout-s', type=float, default=600)
    args = parser.parse_args(argv)
    cook, source, out = Path(args.cook).resolve(), Path(args.runtime).resolve(), Path(args.out).resolve()
    if out.exists():
        raise SystemExit(f'the output folder must be new: {out}')
    report = json.loads((cook / 'report.json').read_text(encoding='utf8'))
    receipt = {'schema': 'uzasset.uzengine-load-check/1', 'status': 'fail', 'cook': str(cook), 'runtime_source': str(source),
               'material': args.material, 'failures': []}
    failures = receipt['failures']
    try:
        skeleton = report['skeleton']
        skeleton_sha = skeleton.get('sha256')
        if not isinstance(skeleton_sha, str) or not re.fullmatch(r'[0-9a-fA-F]{64}', skeleton_sha):
            raise RuntimeError('the cook report must contain the skeleton SHA-256')
        skeleton_sha = skeleton_sha.lower()
        if sha(cook / skeleton['file']) != skeleton_sha:
            raise RuntimeError(f"{skeleton['file']}: the skeleton differs from the cook report")
        runtime, runtime_files = runtime_copy(source, out.parent / 'uzengine-runtime')
        receipt['runtime'] = {'dir': str(runtime), 'files': runtime_files}
        content = out / 'project/content'
        cooked = [report['mesh']['file'], report['skeleton']['file']] + [f['path'] for m in report['textures']['materials']
                                                                         for f in m['cook']['files']]
        expected = {report['mesh']['file']: report['mesh']['sha256'], skeleton['file']: skeleton_sha}
        # a .uzmat may be derived from UzPainter's (delivery two-sidedness and cutoff): final_sha256 is the shipped file
        expected.update({f['path']: f.get('final_sha256', f['sha256']) for m in report['textures']['materials'] for f in m['cook']['files']})
        copied = {}
        for name in cooked:
            content.mkdir(parents=True, exist_ok=True)
            shutil.copy2(cook / name, content / name)
            copied[name] = sha(content / name)
            if name in expected and copied[name] != expected[name]:
                raise RuntimeError(f'{name}: the copy differs from the cook report')
        if args.inline_set:
            maps = Path(args.inline_maps).resolve()
            material = {}
            for channel, key in (('BaseColor', 'albedo'), ('Normal', 'normal'), ('ORM', 'orm')):
                # The engine prefers a cooked <stem>.uztexture beside a PNG, and Windows paths are case-insensitive
                # (Body_Normal.png would load the cooked Body_normal.uztexture): the reference copies get a prefix.
                source_name, name = f'{args.inline_set}_{channel}.png', f'reference_{args.inline_set}_{channel}.png'
                shutil.copy2(maps / source_name, content / name)
                copied[name] = sha(content / name)
                if copied[name] != sha(maps / source_name):
                    raise RuntimeError(f'{name}: the copy differs from its source')
                material[key] = name
            receipt['reference'] = {'set': args.inline_set, 'maps': str(maps), 'material': material}
        else:
            if args.material not in copied:
                raise RuntimeError(f'{args.material} is not a cooked file')
            material = {'material_graph': args.material}
        receipt['content'] = copied
        mesh, skeleton = report['mesh'], report['skeleton']
        scene = {'name': 'Toolbox UzEngine load check', 'version': '1.0', 'entities': [
            {'name': 'Sun', 'components': {'transform': {'position': [0, 0, 920], 'rotation': [-30, 0, 60], 'scale': [1, 1, 1]},
                                           'light': {'type': 'directional', 'color': [1.0, 0.96, 0.88], 'intensity': 10}}},
            {'name': 'Delivery', 'components': {'transform': {'position': [0, 0, 0], 'rotation': [0, 0, 0], 'scale': [1, 1, 1]},
                                                'skeletal_mesh': {'asset': mesh['file'], 'skeleton': skeleton['file'], 'initialClip': '', 'clips': []},
                                                'material': material}},
            {'name': 'MainCamera', 'components': {'transform': {'position': [-260, -12.5, 50], 'rotation': [0, 0, 0]},
                                                  'camera': {'fov': 55, 'near': 1, 'far': 100000, 'active': True}}},
            {'name': 'SkyAtmosphere', 'components': {'transform': {'position': [0, 0, 1020]}, 'sky_atmosphere': {}}},
            {'name': 'SkyLight', 'components': {'transform': {'position': [0, 0, 690]},
                                                'sky_light': {'intensity': 1.0, 'light_color': [0.85, 0.9, 1.0]}}}]}
        write(content / 'scenes/load.uzscene', scene)
        project = out / 'project/load.uzproject'
        write(project, {'name': 'Toolbox UzEngine load check', 'version': '1.0', 'engine_version': '0.2.0',
                        'default_scene': 'scenes/load.uzscene', 'content_root': 'content',
                        'window': {'title': 'Toolbox UzEngine load check', 'width': 1024, 'height': 1536, 'fullscreen': False},
                        'render': {'backend': 'dx12', 'vsync': False, 'hdr': False}})
        frame, manifest = out / 'frame.png', out / 'run-manifest.json'
        argv = [str(runtime / 'uzengine.exe'), f'--project={project}', '--hidden', f'--frames={args.frames}',
                f'--screenshot={frame}', f'--screenshot-frame={args.screenshot_frame}', '--width=1024', '--height=1536',
                f'--run-manifest={manifest}', '--camera-pos=-260,-12.5,50', '--camera-look=0,-12.5,50', '--verbose']
        if args.view_mode:
            argv.append(f'--view-mode={args.view_mode}')
        receipt['command'] = argv
        started = time.monotonic()
        with open(out / 'uzengine-stdout.log', 'w', encoding='utf8', errors='replace') as stream:
            proc = subprocess.Popen(argv, stdout=stream, stderr=subprocess.STDOUT, cwd=out, creationflags=CREATE_NO_WINDOW)
            try:
                code, timed_out = proc.wait(timeout=args.timeout_s), False
            except subprocess.TimeoutExpired:
                subprocess.run(['taskkill', '/PID', str(proc.pid), '/T', '/F'], capture_output=True, creationflags=CREATE_NO_WINDOW)
                code, timed_out = proc.wait(), True
        receipt['process'] = {'exit_code': code, 'timed_out': timed_out, 'seconds': round(time.monotonic() - started, 2)}
        log = (out / 'uzengine-stdout.log').read_text(encoding='utf8', errors='replace')
        if code != 0 or timed_out:
            failures.append(f'uzengine exit {code}, timeout {timed_out}')
        loaded = re.search(r"Loaded (\d+) entities from 'scenes/load\.uzscene'", log)
        receipt['entities_loaded'] = int(loaded.group(1)) if loaded else None
        if receipt['entities_loaded'] != len(scene['entities']):
            failures.append(f'entities loaded {receipt["entities_loaded"]}, scene has {len(scene["entities"])}')
        skel = re.search(r"LoadSkeletonFromVfs: loaded '([^']+)' \((\d+) bones\)", log)
        receipt['skeleton_loaded'] = {'path': skel.group(1), 'bones': int(skel.group(2))} if skel else None
        if not skel or int(skel.group(2)) != skeleton['bones']:
            failures.append(f'skeleton not loaded with {skeleton["bones"]} bones')
        reg = re.search(r'SkeletalMeshSubsystem: registered entity \S+ \(bones=(\d+), verts=(\d+)', log)
        receipt['skinned_mesh_registered'] = {'bones': int(reg.group(1)), 'vertices': int(reg.group(2))} if reg else None
        if not reg or int(reg.group(2)) != mesh['vertices'] or int(reg.group(1)) != skeleton['bones']:
            failures.append(f'skinned mesh not registered with {mesh["vertices"]} vertices and {skeleton["bones"]} bones')
        if args.material and f"Material graph assigned: '{args.material}'" not in log:
            failures.append('material graph not assigned')
        for name in material.values() if args.inline_set else []:
            if f"'{name}'" not in log:
                failures.append(f'the engine log never names {name}')
        problem_lines = [line.strip() for line in log.splitlines() if re.search(r'\b(Error|Fatal)\b', line)]
        warnings = [line.strip() for line in log.splitlines() if re.search(r'\bWarning\b', line)]
        receipt['error_lines'] = problem_lines[:40]
        receipt['warning_lines'] = warnings[:60]
        if problem_lines:
            failures.append(f'{len(problem_lines)} error line(s) in the engine log')
        if manifest.is_file():
            data = json.loads(manifest.read_text(encoding='utf8'))
            receipt['manifest'] = {k: data.get(k) for k in ('readiness', 'capture_ready', 'frames', 'resolution', 'executable', 'scene')}
            if not data.get('capture_ready'):
                failures.append(f'the engine did not report capture readiness ({data.get("readiness")})')
        else:
            failures.append('no run manifest written')
        if frame.is_file():
            receipt['frame'] = {'path': str(frame), 'sha256': sha(frame), 'view_mode': args.view_mode or 'lit', **frame_stats(frame)}
            if not receipt['frame']['clusters']:
                failures.append('the frame shows no mesh')
        else:
            failures.append('no frame written')
        unchanged = all(sha(content / name) == digest for name, digest in copied.items())
        receipt['content_unchanged'] = unchanged
        if not unchanged:
            failures.append('a cooked file changed during the run')
        receipt['status'] = 'pass' if not failures else 'fail'
    except Exception as exc:  # recorded, never raised past the receipt
        failures.append(f'{type(exc).__name__}: {exc}')
    finally:
        write(out / 'load-receipt.json', receipt)
    print(json.dumps({k: receipt.get(k) for k in ('status', 'failures', 'entities_loaded', 'skeleton_loaded',
                                                    'skinned_mesh_registered', 'process', 'manifest')}, indent=1))
    print(f'Receipt: {out / "load-receipt.json"}')
    return 0 if receipt['status'] == 'pass' else 1


if __name__ == '__main__':
    raise SystemExit(main())
