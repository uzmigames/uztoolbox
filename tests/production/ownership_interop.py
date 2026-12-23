"""Cross-language lease checks on disposable copies; never accepts a live fixture root."""
import argparse
from contextlib import contextmanager
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

HERE = Path(__file__).resolve().parent
ROOT = next(p for p in HERE.parents if (p / 'AGENTS.md').is_file())
sys.path.insert(0, str(ROOT))
from Pipeline.production import writer_ownership as ownership

LOG = 'Creatures/Undead/Ghoul/Project/production.json'


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


@contextmanager
def disposable_fixture(work_root):
    path = Path(tempfile.mkdtemp(prefix='fixture-', dir=work_root)).resolve()
    if path.parent != work_root:
        raise RuntimeError('fixture creation escaped work root')
    try:
        yield path
    finally:
        # Never recursively delete a changed alias or a caller-supplied directory.
        if path.resolve() != path or path.parent != work_root or path.is_symlink():
            raise RuntimeError('fixture identity changed; refusing cleanup')
        shutil.rmtree(path)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', required=True)
    parser.add_argument('--test-cli', action='store_true', help='production_writer_tests.exe --cli instead of UzAsset3D.exe production')
    parser.add_argument('--work-root', type=Path, required=True, help='build-local scratch directory inside repository _tmp')
    args = parser.parse_args()
    if os.name != 'nt':
        parser.error('native barrier interop currently requires Windows')
    exe = Path(args.exe).resolve(strict=True)
    exe_hash = digest(exe)
    work_root = args.work_root.resolve()
    scratch_root = (ROOT / '_tmp').resolve()
    if work_root == scratch_root or not work_root.is_relative_to(scratch_root):
        parser.error('--work-root must be a dedicated directory inside repository _tmp')
    for part in (args.work_root.absolute(), *args.work_root.absolute().parents):
        if part.is_symlink() or (hasattr(part, 'is_junction') and part.is_junction()):
            parser.error('--work-root cannot traverse a link or junction')
    work_root.mkdir(parents=True, exist_ok=True)
    report = work_root / 'result.json'
    if report.is_symlink() or (report.exists() and report.stat().st_nlink != 1):
        parser.error('report cannot be an alias')
    source = ROOT / 'Toolbox/tests/production/exact_acceptance'
    source_hash = digest(source / LOG)
    results = []
    with disposable_fixture(work_root) as temp:
        fixture = Path(temp) / 'root'
        shutil.copytree(source, fixture)
        creature = fixture / 'Creatures/Undead/Ghoul'
        marker = creature / 'Project/production.writer.json'
        baseline = digest(fixture / LOG)
        prefix = [str(exe), '--cli' if args.test_cli else 'production']

        def command(name, backup, env=None, expected=0):
            argv = prefix + [name, str(fixture), LOG, '--backup', backup]
            result = subprocess.run(argv, capture_output=True, text=True, timeout=20, env=env)
            if result.returncode != expected:
                raise AssertionError(f'{argv}: exit {result.returncode}, expected {expected}: {result.stdout} {result.stderr}')
            if expected == 1 and 'ownership' not in (result.stdout + result.stderr).lower():
                raise AssertionError(f'refusal was not ownership contention: {result.stdout} {result.stderr}')
            return result

        command('backup', 'backup')
        with ownership.lease(creature, fixture):
            command('backup', 'parallel-backup')
            results.append('Python shared and native shared coexist')
            command('migrate', 'backup', expected=1)
            assert not marker.exists() and digest(fixture / LOG) == baseline
            results.append('Python shared blocks native migration without ledger/marker effects')
        with ownership.lease(creature, fixture, exclusive=True):
            command('backup', 'blocked-backup', expected=1)
            assert not (fixture / 'blocked-backup').exists()
            results.append('Python exclusive blocks native ordinary command before side effects')

        # Native test hook pauses immediately after shared acquisition, before ownership/read/write work.
        barrier = fixture / 'barrier'
        barrier.mkdir()
        env = {**os.environ, 'UZ_PRODUCTION_TEST_BARRIER': str(barrier)}
        proc = subprocess.Popen(prefix + ['backup', str(fixture), LOG, '--backup', 'crashed-backup'],
                                env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        try:
            deadline = time.monotonic() + 10
            while not (barrier / 'entered').exists() and proc.poll() is None and time.monotonic() < deadline:
                time.sleep(.02)
            if not (barrier / 'entered').exists():
                raise AssertionError('native binary lacks working UZ_PRODUCTION_TEST_BARRIER hook')
            with ownership.lease(creature, fixture):
                pass
            try:
                with ownership.lease(creature, fixture, exclusive=True):
                    raise AssertionError('Python exclusive bypassed native shared lease')
            except ownership.OwnershipBlocked:
                pass
            results.append('Native shared permits Python shared and blocks Python exclusive')
            proc.kill()
            proc.communicate(timeout=5)
            with ownership.lease(creature, fixture, exclusive=True):
                pass
            assert not (fixture / 'crashed-backup').exists()
            results.append('Native launcher crash releases lease without stale deletion or side effects')
        finally:
            if proc.poll() is None:
                proc.kill()
            proc.communicate(timeout=5)

        # Hold the short ledger lock so migration deterministically pauses AFTER
        # acquiring its exclusive ownership lease, without a new native hook.
        ledger_lock = (fixture / LOG).with_suffix('.lock')
        ledger_lock.touch(exist_ok=False)
        migration = subprocess.Popen(prefix + ['migrate', str(fixture), LOG, '--backup', 'backup'],
                                     stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        try:
            exclusive_seen = False
            deadline = time.monotonic() + 5
            while migration.poll() is None and time.monotonic() < deadline:
                try:
                    with ownership.lease(creature, fixture):
                        pass
                except ownership.OwnershipBlocked:
                    exclusive_seen = True
                    break
                time.sleep(.01)
            assert exclusive_seen, 'native did not hold exclusive ownership while waiting on ledger lock'
            for exclusive in (False, True):
                try:
                    with ownership.lease(creature, fixture, exclusive=exclusive):
                        raise AssertionError('Python bypassed native exclusive lease')
                except ownership.OwnershipBlocked:
                    pass
            assert not marker.exists() and digest(fixture / LOG) == baseline
            results.append('Native exclusive blocks Python shared and exclusive before migration side effects')
            ledger_lock.unlink()
            stdout, stderr = migration.communicate(timeout=15)
            assert migration.returncode == 0, (stdout, stderr)
        finally:
            if migration.poll() is None:
                migration.kill()
            migration.communicate(timeout=5)
            ledger_lock.unlink(missing_ok=True)
        assert marker.is_file() and digest(fixture / LOG) == baseline
        try:
            with ownership.lease(creature, fixture):
                raise AssertionError('legacy mode accepted native marker')
        except ownership.OwnershipBlocked:
            pass
        results.append('Migration after release succeeds and Python refuses native mode')
        command('rollback', 'backup')
        assert not marker.exists() and digest(fixture / LOG) == baseline
        with ownership.lease(creature, fixture):
            pass
        results.append('Rollback restores legacy ownership without changing history')
        marker.write_text('{interrupted', encoding='utf8')
        try:
            with ownership.lease(creature, fixture):
                raise AssertionError('legacy accepted interrupted ownership marker')
        except ownership.OwnershipBlocked:
            pass
        results.append('Malformed marker fails closed on Python entry')
        snapshot = {str(p.relative_to(fixture)): digest(p) for p in fixture.rglob('*') if p.is_file()}
        utc = json.loads((source / 'expected.json').read_text())['runs'][0]['eval_utc']
        malformed = subprocess.run(prefix + ['verify', str(fixture), LOG, '--utc', utc],
                                   capture_output=True, text=True, timeout=20)
        assert malformed.returncode in (1, 2) and 'writer record' in (malformed.stdout + malformed.stderr).lower(), malformed
        assert snapshot == {str(p.relative_to(fixture)): digest(p) for p in fixture.rglob('*') if p.is_file()}
        results.append('Native verify refuses malformed marker without any fixture file changes')
        marker.unlink()
        alias = fixture / 'lease-alias'
        os.link(creature / '.production-ownership.lock', alias)
        try:
            command('backup', 'alias-backup', expected=1)
            assert not (fixture / 'alias-backup').exists()
            try:
                with ownership.lease(creature, fixture):
                    raise AssertionError('Python accepted hardlinked lease')
            except ownership.OwnershipBlocked:
                pass
            results.append('Both runtimes refuse hardlinked ownership lease before effects')
        finally:
            alias.unlink()
    assert digest(source / LOG) == source_hash
    assert digest(exe) == exe_hash, 'native executable changed during interop checks'
    report.write_text(json.dumps({'status': 'pass', 'exe': str(exe), 'exe_sha256': exe_hash,
                                 'source_log_sha256': source_hash, 'checks': results,
                                 'gaps': ['native child-tree death: inspect separate lane parity evidence',
                                          'junction/symlink race equivalence beyond hardlink alias check',
                                          'POSIX interop (native barrier hook is Windows-only)']}, indent=2), encoding='utf8')
    print(f'PASS: {len(results)} checks; {report}')


if __name__ == '__main__':
    main()
