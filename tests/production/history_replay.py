"""States-only replay of frozen real production histories: run.py's state() and accepted() against the native replay,
stage by stage, on isolated copies (one ROOT per creature holding the ledger and the recipe files it pins; no
artifacts, no reference package, no migration). Read-only on both sides: run.py is only loaded (Production(), state(),
accepted(), order()), never verify() or preflight(); the native side runs `inspect`. Missing artifacts and references
are expected and qualify nothing; the comparison is the recorded state and acceptance of every stage at two instants.
Every ledger's bytes are hashed before and after: a copy that changed fails.

Usage: python Toolbox/tests/production/history_replay.py --exe <production_writer_tests.exe> --inputs <folder>
       [--report out.json]
"""
import argparse
import hashlib
import json
import subprocess
import sys
from datetime import datetime, timedelta
from pathlib import Path
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from make_fixtures import run  # noqa: E402  (Pipeline/production/run.py, imported read-only)


def legacy_states(root, creature, utc):
    run.now = lambda: utc
    with patch.object(run, 'ROOT', root):
        try:
            p = run.Production(str(root / creature))
        except (run.Invalid, run.Blocked) as error:
            return None, f'{type(error).__name__}: {error}'
        return [{'piece': piece, 'stage': stage, 'state': p.state(piece, stage), 'accepted': p.accepted(piece, stage)}
                for piece, stage in p.order()], None


def native_report(exe, root, log, utc):
    proc = subprocess.run([exe, '--cli', 'inspect', str(root), log, '--utc', utc.isoformat()], capture_output=True,
                          text=True, encoding='utf8', timeout=900)
    if proc.returncode:
        return None, proc.stdout.strip()[:500]
    return json.loads(proc.stdout), None


def replay(exe, folder):
    ledgers = sorted(folder.glob('Creatures/*/*/Project/production.json'))
    if len(ledgers) != 1:
        return {'error': f'expected one ledger under {folder}, found {len(ledgers)}'}
    log = ledgers[0].relative_to(folder).as_posix()
    creature = ledgers[0].parent.parent.relative_to(folder).as_posix()
    before = hashlib.sha256(ledgers[0].read_bytes()).hexdigest()
    events = json.loads(ledgers[0].read_text(encoding='utf8'))['events']
    last = datetime.fromisoformat(max(e['utc'] for e in events))
    out = {'creature': creature, 'events': len(events), 'ledger_sha256': before, 'runs': []}
    for utc in (last + timedelta(minutes=1), last + timedelta(days=3)):
        legacy, legacy_error = legacy_states(folder, creature, utc)
        report, native_error = native_report(exe, folder, log, utc)
        run_out = {'utc': utc.isoformat(), 'legacy_error': legacy_error, 'native_error': native_error}
        if legacy is None or report is None:
            run_out['same_refusal'] = legacy is None and (report is None or report['verdict'] == 'invalid')
            out['runs'].append(run_out)
            continue
        native_states = report['recorded_state'] or []
        differing = []
        if len(native_states) != len(legacy):
            differing.append({'stage_count': [len(legacy), len(native_states)]})
        for want, got in zip(legacy, native_states):
            if (want['piece'], want['stage']) != (got['piece'], got['stage']) or want['state'] != got['state'] or \
                    want['accepted'] != got['accepted']:
                differing.append({'stage': f"{want['piece']}/{want['stage']}", 'legacy': want, 'native': got})
        run_out.update(stages=len(legacy), differing=len(differing), differences=differing[:5], verdict=report['verdict'],
                       integrity_errors=report['integrity_errors'], unsupported=report['unsupported_policy'],
                       missing_artifacts=len(report['would_invalidate']['changed']) if report['would_invalidate'] else None)
        out['runs'].append(run_out)
    out['ledger_untouched'] = hashlib.sha256(ledgers[0].read_bytes()).hexdigest() == before
    return out


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--inputs', required=True)
    parser.add_argument('--report')
    args = parser.parse_args()
    results, failed, total_stages, total_differing = {}, [], 0, 0
    for folder in sorted(p for p in Path(args.inputs).resolve().iterdir() if p.is_dir()):
        result = replay(args.exe, folder)
        results[folder.name] = result
        runs = result.get('runs', [])
        stages = sum(r.get('stages', 0) for r in runs)
        differing = sum(r.get('differing', 0) for r in runs)
        refused_alike = all(r.get('same_refusal', True) for r in runs if 'stages' not in r)
        ok = 'error' not in result and result.get('ledger_untouched') and differing == 0 and refused_alike and runs
        total_stages += stages
        total_differing += differing
        verdicts = [r.get('verdict', r.get('legacy_error') or r.get('native_error')) for r in runs]
        print(f'{"ok  " if ok else "FAIL"} {folder.name}: {result.get("events")} events, {stages} stage states compared at '
              f'{len(runs)} instants, {differing} differing, verdicts {verdicts}')
        if not ok:
            failed.append(folder.name)
            for r in runs:
                for d in r.get('differences', [])[:3]:
                    print('   ', json.dumps(d)[:600])
    if args.report:
        Path(args.report).write_text(json.dumps(results, indent=1, ensure_ascii=False) + '\n', encoding='utf8')
    print(f'histories: {len(results)}, stage states compared {total_stages}, differing {total_differing}')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
