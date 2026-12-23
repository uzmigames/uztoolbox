"""Unreal 5.8 import (and optional offscreen render) of a Toolbox engine-gate fixture (phase26 1.4).

    python Toolbox/tests/unreal_import_check.py --fixture <engine_gate_fixture.ps1 folder> [--render] [--timeout-min 40]

Reuses the production engine check unchanged where it can: Pipeline/engine/engine_check_editor.py runs in the
private UnrealEditor-Cmd commandlet (-run=pythonscript -unattended -nop4 -nosplash -NullRHI) under the collaboration
Unreal lock, imports the fixture's FBX and maps into a new namespace of the single project Unreal/Assets3D.uproject
(/Game/<name>/Checks/<tag>), and writes engine-observed.json. The verdict is engine_check.py's own judge() function,
loaded from that file's source (exactly that function; the runner module it imports is not loaded), applied to the
observed data, never the process exit code alone. The judge reads the importing process's memory, so a new commandlet
(unreal_saved_state_editor.py) then loads the saved mesh and material instances from disk and must find the same
slots, parents and textures (a difference fails the import). --render then builds the Preview level with
Pipeline/engine/ue_preview_run.py and runs engine_check_editor.py's render stage (MRQ, PIE executor) in UnrealEditor
-RenderOffscreen. The script is launched with -ExecCmds="py <script>", the route of the lesson
Docs/Lessons/engine-single-project-preview.md (item 5): -ExecutePythonScript, which engine_check.py uses, quits the
editor one frame after the script returns and ends PIE before MRQ renders (observed 2026-11-02: QUIT_EDITOR one frame
after the job started, "PIE Ended while Movie Pipeline was still active", no image). The fixture's own Preview level is
rebuilt only with --replace-preview and only when an earlier receipt of this tool in the same fixture built it.
--editor-script runs another copy of engine_check_editor.py to diagnose a change to it; such a receipt is marked
diagnostic (status diagnostic-pass at best) and never qualifies the production check. The saved frame still needs a
visual review. Every child is started without a console window. Writes <fixture>/unreal-<UTC>/engine-receipt.json.
"""
import argparse
import ast
import hashlib
import json
import math
import os
from pathlib import Path
import shutil
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[2]
ENGINE = ROOT / 'Pipeline/engine'
PRODUCTION_EDITOR = ENGINE / 'engine_check_editor.py'
SAVED_STATE_EDITOR = Path(__file__).resolve().parent / 'unreal_saved_state_editor.py'
PROJECT = ROOT / 'Unreal/Assets3D.uproject'
COLLAB = ROOT / 'Docs/Colaboracao/scripts/collab.py'
UNREAL = Path(os.environ.get('UZ_UNREAL_EDITOR', r'W:\UE_5.8\Engine\Binaries\Win64\UnrealEditor.exe'))
CREATE_NO_WINDOW = 0x08000000


def sha(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def write(path, data):
    Path(path).parent.mkdir(parents=True, exist_ok=True)
    Path(path).write_text(json.dumps(data, indent=2) + '\n', encoding='utf8')


def production_judge():
    """engine_check.judge, compiled from the production file's source so the check is the production one."""
    source = (ENGINE / 'engine_check.py').read_text(encoding='utf8')
    tree = ast.parse(source)
    node = next(n for n in tree.body if isinstance(n, ast.FunctionDef) and n.name == 'judge')
    namespace = {'math': math}
    exec(compile(ast.Module(body=[node], type_ignores=[]), str(ENGINE / 'engine_check.py'), 'exec'), namespace)
    return namespace['judge'], sha(ENGINE / 'engine_check.py')


def collab_lock(action, owner=None, token=None):
    argv = [sys.executable, str(COLLAB), '--root', str(ROOT / 'Docs/Colaboracao'), 'lock', action, '--app', 'Unreal']
    if owner:
        argv += ['--owner', owner, '--task', 'Toolbox engine-gate fixture import (phase26 1.4)']
    if token:
        argv += ['--token', token]
    proc = subprocess.run(argv, capture_output=True, text=True, encoding='utf8', creationflags=CREATE_NO_WINDOW)
    data = json.loads(proc.stdout)
    if not data.get('ok'):
        raise RuntimeError(f'Unreal lock {action} failed: {data.get("error")}')
    return data['result']


def run_hidden(argv, env, log, timeout_s):
    started = time.monotonic()
    with open(log, 'w', encoding='utf8', errors='replace') as stream:
        proc = subprocess.Popen(argv, stdout=stream, stderr=subprocess.STDOUT, env=env, creationflags=CREATE_NO_WINDOW)
        try:
            code = proc.wait(timeout=timeout_s)
            timed_out = False
        except subprocess.TimeoutExpired:
            subprocess.run(['taskkill', '/PID', str(proc.pid), '/T', '/F'], capture_output=True, creationflags=CREATE_NO_WINDOW)
            code, timed_out = proc.wait(), True
    return code, round(time.monotonic() - started, 2), timed_out


def saved_state(observed, channels, out, deadline):
    """Reads the candidate back from disk in a new commandlet and compares it with the importing process's memory
    (engine-observed.json): material slots, each instance's parent and texture parameters."""
    in_memory = {slot['slot']: slot['material'] for slot in observed['material_slots']}
    request = {'mesh': observed['mesh'], 'instances': {s: in_memory[s] for s in channels if in_memory.get(s)},
               'textures': {s: list(c) for s, c in channels.items()}, 'out': str(out / 'saved-state.json')}
    env = dict(os.environ, UZ_SAVED_STATE_ARGS=json.dumps(request))
    code, seconds, timed_out = run_hidden(
        [str(UNREAL.with_name('UnrealEditor-Cmd.exe')), str(PROJECT), '-run=pythonscript', f'-script={SAVED_STATE_EDITOR}',
         '-unattended', '-nop4', '-nosplash', '-NullRHI', '-stdout', '-FullStdOutLogOutput'],
        env, out / 'unreal-saved-state.log', max(1.0, deadline - time.monotonic()))
    path = out / 'saved-state.json'
    saved = json.loads(path.read_text(encoding='utf8')) if path.is_file() else {'result': f'no output (exit {code}, timeout {timed_out})'}
    failures = []
    if saved.get('result') != 'ok':
        failures.append(f'saved-state readback failed: {saved.get("error") or saved.get("result")}')
    else:
        on_disk = {slot['slot']: slot['material'] for slot in saved['slots']}
        if on_disk != in_memory:
            failures.append(f'the saved mesh slots differ from the importing process: saved {on_disk}, in memory {in_memory}')
        for set_name, entry in saved['instances'].items():
            parent = observed['materials'][set_name]['parent']
            if entry.get('parent') != parent:
                failures.append(f'{set_name}: saved instance parent {entry.get("parent")}, in memory {parent}')
            for channel, texture in entry.get('textures', {}).items():
                if texture != observed['textures'][set_name][channel]['asset']:
                    failures.append(f'{set_name}/{channel}: saved texture {texture}, in memory '
                                    f'{observed["textures"][set_name][channel]["asset"]}')
    return {'seconds': seconds, 'exit_code': code, 'timed_out': timed_out, 'saved': saved, 'failures': failures}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--fixture', required=True)
    parser.add_argument('--render', action='store_true')
    parser.add_argument('--replace-preview', action='store_true',
                        help="rebuild the fixture's Preview level when an earlier receipt of this fixture built it")
    parser.add_argument('--editor-script', default=str(PRODUCTION_EDITOR),
                        help='diagnosis only: another copy of engine_check_editor.py; the receipt is then marked diagnostic')
    parser.add_argument('--timeout-min', type=float, default=40)
    args = parser.parse_args(argv)
    fixture = Path(args.fixture).resolve()
    spec = json.loads((fixture / 'fixture.json').read_text(encoding='utf8'))
    name, sets, masked = spec['name'], spec['sets'], set(spec['masked_sets'])
    out = fixture / ('unreal-' + time.strftime('%Y%m%dT%H%M%SZ', time.gmtime()))
    editor_path = Path(args.editor_script).resolve()
    production = editor_path == PRODUCTION_EDITOR.resolve()
    receipt = {'schema': 'uzasset.unreal-import-check/1', 'status': 'fail', 'character': name, 'fixture': str(fixture),
               'project': str(PROJECT), 'editor': str(UNREAL), 'timings_s': {},
               'editor_script': {'path': str(editor_path), 'sha256': sha(editor_path), 'production': production,
                                 'production_sha256': sha(PRODUCTION_EDITOR)}}
    if not production:
        receipt['diagnostic'] = ('the editor script is not Pipeline/engine/engine_check_editor.py: this receipt diagnoses '
                                 'a change to it and never qualifies the production check')
    token = None
    deadline = time.monotonic() + args.timeout_min * 60
    try:
        if not UNREAL.with_name('UnrealEditor-Cmd.exe').is_file():
            raise RuntimeError(f'Unreal commandlet not found: {UNREAL.with_name("UnrealEditor-Cmd.exe")}')
        judge, judge_sha = production_judge()
        receipt['judge'] = {'source': 'Pipeline/engine/engine_check.py:judge', 'source_sha256': judge_sha}
        # The import source: a byte-identical copy of the fixture FBX in this attempt (engine_check.py delivered_source).
        export = out / 'export'
        export.mkdir(parents=True)
        fbx = fixture / spec['fbx']
        target = export / f'SKM_{name}.fbx'
        shutil.copy2(fbx, target)
        if sha(target) != sha(fbx):
            raise RuntimeError('the copy of the fixture FBX differs from its source')
        rest = json.loads((fixture / spec['rest']).read_text(encoding='utf8'))
        receipt['lineage'] = {'fixture_fbx': str(fbx), 'fbx_sha256': sha(fbx), 'rest_fbx_sha256': rest.get('fbx_sha256'),
                              'glb': spec['glb'], 'glb_sha256': rest.get('source_glb_sha256'), 're_export': False}
        if rest.get('fbx_sha256') != sha(fbx):
            raise RuntimeError('skm_rest.json names another FBX')
        maps = fixture / spec['maps']
        textures = {}
        for s in sets:
            channels = ['BaseColor', 'Normal', 'ORM'] + (['Opacity'] if s in masked else [])
            textures[s] = {c: {'path': str(maps / f'{s}_{c}.png'), 'sha256': sha(maps / f'{s}_{c}.png')} for c in channels}
        material_settings = {s: {'masked': s in masked} for s in sets}
        tag = hashlib.sha256(str(out).encode()).hexdigest()[:12]
        config = {'character': name, 'source_glb': str(fixture / spec['glb']), 'out': str(out), 'texture_sets': sets,
                  'textures': textures, 'objects': None, 'materials': material_settings, 'root': str(ROOT),
                  'namespace': f'/Game/{name}/Checks/{tag}'}
        receipt['namespace'] = config['namespace']
        config_path = out / 'engine-config.json'
        write(config_path, config)
        env = dict(os.environ, UZ_ENGINE_CHECK_CONFIG=str(config_path), UZ_ENGINE_CHECK_MODE='import')
        token = collab_lock('acquire', owner='Claude/painter-export-engine-gate')['token']
        editor = str(editor_path)
        code, seconds, timed_out = run_hidden(
            [str(UNREAL.with_name('UnrealEditor-Cmd.exe')), str(PROJECT), '-run=pythonscript', f'-script={editor}',
             '-unattended', '-nop4', '-nosplash', '-NullRHI', '-stdout', '-FullStdOutLogOutput'],
            env, out / 'unreal-import.log', max(1.0, deadline - time.monotonic()))
        receipt['timings_s']['import'] = seconds
        receipt['import_process'] = {'exit_code': code, 'timed_out': timed_out}
        observed_path = export / 'engine-observed.json'
        if not observed_path.is_file():
            raise RuntimeError(f'the editor wrote no engine-observed.json (exit {code}, timeout {timed_out}); see unreal-import.log')
        observed = json.loads(observed_path.read_text(encoding='utf8'))
        receipt['observed'] = observed
        verdict = judge(rest, observed, textures, material_settings)
        receipt['judge_result'] = verdict
        if timed_out or code != 0:
            verdict['failures'].append(f'import process exit {code}, timeout {timed_out}')
        if verdict['failures']:
            raise RuntimeError('; '.join(verdict['failures']))
        # The judge reads the importing process's memory; what the project keeps is what a new process loads.
        readback = saved_state(observed, {s: list(c) for s, c in textures.items()}, out, deadline)
        receipt['timings_s']['saved_state'] = readback.pop('seconds')
        receipt['saved_state'] = readback
        if readback['failures']:
            raise RuntimeError('; '.join(readback['failures']))
        receipt['import'] = 'pass (judge on the importing process; saved state read back by a new process)'
        if args.render:
            preview = ROOT / 'Unreal/Content' / name / 'Scenes/Preview.umap'
            if preview.exists():
                built_here = [str(p) for p in sorted(fixture.glob('unreal-*/engine-receipt.json')) if p.parent != out
                              and (lambda r: r.get('character') == name and 'preview' in r.get('timings_s', {}))(
                                  json.loads(p.read_text(encoding='utf8')))]
                if not (args.replace_preview and built_here):
                    raise RuntimeError(f'Preview already exists and no earlier receipt of this fixture built it '
                                       f'(or --replace-preview is absent); refusing to replace it: {preview}')
                receipt['preview_replaced'] = {'path': str(preview), 'built_by': built_here}
            preview_config = {'unreal_project': str(PROJECT.relative_to(ROOT)), 'staging': str(out),
                              'template_level': '/Engine/Maps/Templates/Template_Default',
                              'characters': {name: {'kind': 'skeletal', 'mesh': observed['mesh'], 'attach': []}}}
            preview_path = out / 'preview-config.json'
            write(preview_path, preview_config)
            code, seconds, timed_out = run_hidden([sys.executable, str(ENGINE / 'ue_preview_run.py'), name, '--config', str(preview_path)],
                                                  env, out / 'preview.log', max(1.0, deadline - time.monotonic()))
            receipt['timings_s']['preview'] = seconds
            if code != 0 or timed_out:
                raise RuntimeError(f'preview level failed: exit {code}, timeout {timed_out}; see preview.log')
            receipt['preview_built'] = str(preview)
            env['UZ_ENGINE_CHECK_MODE'] = 'render'
            # -ExecCmds keeps the editor alive after the script; engine_check_editor.py quits from MRQ's finished callback.
            render_argv = [str(UNREAL), str(PROJECT), f'-ExecCmds=py {editor}', '-unattended', '-nop4', '-nosplash',
                           '-RenderOffscreen', '-stdout', '-FullStdOutLogOutput']
            receipt['render_command'] = render_argv
            code, seconds, timed_out = run_hidden(render_argv, env, out / 'unreal-render.log', max(1.0, deadline - time.monotonic()))
            receipt['timings_s']['render'] = seconds
            rendered_path = out / 'review/render-receipt.json'
            rendered = json.loads(rendered_path.read_text(encoding='utf8')) if rendered_path.is_file() else {}
            receipt['render_receipt'] = rendered
            images = sorted((out / 'review').glob('unreal-*.png'))
            if code != 0 or timed_out or rendered.get('result') != 'ok' or not images:
                raise RuntimeError(f'MRQ did not confirm a saved render (exit {code}, timeout {timed_out}, result {rendered.get("result")})')
            from PIL import Image, ImageStat
            stats = []
            for path in images:
                with Image.open(path) as image:
                    rgb = image.convert('RGB')
                    stat = ImageStat.Stat(rgb)
                    stats.append({'path': str(path), 'sha256': sha(path), 'size': list(rgb.size),
                                  'mean_rgb': [round(v, 2) for v in stat.mean], 'stddev_rgb': [round(v, 2) for v in stat.stddev]})
                    if min(rgb.size) < 1000 or max(stat.stddev) < 3:
                        raise RuntimeError(f'empty or undersized render: {path}')
            receipt['renders'] = stats
            receipt['render'] = 'pass (non-empty MRQ render); visual review pending'
        sources_unchanged = sha(fbx) == receipt['lineage']['fbx_sha256'] and all(
            sha(t['path']) == t['sha256'] for s in textures.values() for t in s.values())
        receipt['sources_unchanged'] = sources_unchanged
        if not sources_unchanged:
            raise RuntimeError('a fixture source changed during the check')
        receipt['status'] = 'pass' if production else 'diagnostic-pass'
    except Exception as exc:  # recorded, never raised past the receipt
        receipt['error'] = f'{type(exc).__name__}: {exc}'
    finally:
        if token:
            try:
                collab_lock('release', token=token)
            except Exception as exc:
                receipt['status'] = 'fail'
                receipt['lock_release_error'] = str(exc)
        write(out / 'engine-receipt.json', receipt)
    print(json.dumps({k: receipt.get(k) for k in ('status', 'character', 'namespace', 'timings_s', 'error', 'import', 'render')}, indent=1))
    print(f'Receipt: {out / "engine-receipt.json"}')
    return 0 if receipt['status'] == 'pass' else 1


if __name__ == '__main__':
    raise SystemExit(main())
