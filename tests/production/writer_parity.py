"""Differential parity of the native production writer against run.py, on synthetic RunCase folders only.

For each scenario of make_fixtures.CASES (Pipeline/production/tests/test_run.py, run in a temporary folder with the
runner ROOT patched to it; never a creature history) the finished folder is copied twice. In the legacy copy run.py's
own Production.verify() runs at a frozen instant; in the native copy the writer is migrated explicitly (backup, then
migrate) and the native verify runs at the same instant, through production_writer_tests --cli, which is the product's
own `production` command line (production_cli). Twice per scenario: first unchanged, then after the same edit of the
earliest registered artifact and deletion of the latest one.

A scenario is in parity when both sides refuse, or both succeed and:
  - the two production logs are byte-identical (same events, event_hash, file text and newlines);
  - run.py accepts the native-appended log: Production() (check_chain) and verify() on the native copy report
    VERIFIED with nothing appended;
  - the native replay accepts the run.py-appended log without integrity errors;
  - run.py decide --quote (owner, 1 attempt and 2.0 hours) and the native owner decision append the same bytes, or
    refuse with the same class; an invented quote and a grant over the bounds are refused by both without a write;
  - run.py can for every stage (and the open lanes' right and wrong tokens) gives the same exit class;
  - run.py accept --quote (owner, slice checkpoint) and the native acceptance append the same bytes or refuse alike;
  - run.py init and the native init write identical logs or refuse alike (test_init_rules cases);
  - a run.py append behind the migrated native writer makes the next native write refuse (dual writer).

Transition scenarios (TRANSITIONS, 2026-11-02) drive both sides step by step from a fresh RunCase through run.py's
stage commands (next, submit, review, accept --panel, continuation, decide --panel, adoption, references --quote,
texture-sets, reopen, set-aside-orphan, resume-block) with the fake reviewer panel and stage tool of test_run.py. After
every step the exit class and run.py's message text must agree, the appended events must be equal after normalizing
what run.py itself makes non-reproducible (the open event's random token, tool and gate seconds), each side's chain
must load on the other side, and the creature folders must hold the same files with the same bytes (prompt.md,
panel answers, copied inputs, pruned binaries).
A scenario the native side refuses while run.py proceeds must be listed in KNOWN_GAPS with the refusal it gives
(fail-closed policy the replay does not reproduce); anything else fails.

Usage: python Toolbox/tests/production/writer_parity.py --exe <production_writer_tests.exe> [--report out.json]
"""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
from datetime import datetime, timedelta, timezone
from pathlib import Path
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import make_fixtures  # noqa: E402  (imports test_run and run with the same paths)
from make_fixtures import CASES, CREATURE, MUTATED_BYTES, PREFIX, run, test_run  # noqa: E402

LOG = CREATURE + '/Project/production.json'
SCRATCH = make_fixtures.REPO / '_tmp'


def scratch_dir(prefix):
    """A scratch folder inside the project (owner rule: temporary files stay in _tmp/); the caller removes it."""
    SCRATCH.mkdir(exist_ok=True)
    return Path(tempfile.mkdtemp(prefix=prefix, dir=str(SCRATCH)))
# Scenarios whose native write is refused on purpose (fail-closed policy the replay does not reproduce): none left.
KNOWN_GAPS = {}
FAILED_PREFIXES = ('FAILED', 'REVIEW FAILED', 'REFERENCES FAILED', 'CHANGED', 'CHECKPOINT REFUSED', 'DECISION REFUSED')


def native(exe, command, root, log, *args, utc=None):
    """One product command line: `production <command> ROOT LOG [--option value]...` through the test driver."""
    cmd = [exe, '--cli', command, str(root)] + ([log] if log is not None else []) + [str(a) for a in args]
    if utc is not None:
        cmd += ['--utc', utc.isoformat()]
    proc = subprocess.run(cmd, capture_output=True, text=True, encoding='utf8', timeout=600)
    if os.environ.get('UZ_PRODUCTION_TRACE') and proc.stderr:
        sys.stderr.write(proc.stderr)   # the native step trace, when asked for
    out = proc.stdout.strip()
    parsed = out
    if out.startswith('{'):
        try:
            parsed = json.loads(out)
        except json.JSONDecodeError:
            parsed = out
    return proc.returncode, parsed


def legacy_call(root, utc, call, production=True):
    """A run.py command in process at a frozen instant: (exit class as run.py main reports it, output or refusal).
    production=False calls a module-level command (restart) without loading the log first."""
    run.now = lambda: utc
    with patch.object(run, 'ROOT', root):
        try:
            out = call(run.Production(str(root / CREATURE)) if production else None)
        except run.Blocked as error:
            return 1, f'BLOCKED: {error}'
        except (run.Invalid, OSError, KeyError, StopIteration, ValueError, json.JSONDecodeError) as error:
            return 2, f'INVALID: {type(error).__name__}: {error}'
    failed = isinstance(out, str) and out.startswith(FAILED_PREFIXES)
    return (1 if failed else 0), out


def legacy_verify(root, utc):
    """run.py verify: 0 with its VERIFIED or CHANGED text (run.py main exits 1 on CHANGED; the rounds below classify
    on the refusal text, so a changed set on both sides is parity, not a refusal)."""
    code, out = legacy_call(root, utc, lambda p: p.verify())
    return (code if isinstance(out, str) and out.startswith(('BLOCKED', 'INVALID')) else 0), out


def registered(root, utc):
    run.now = lambda: utc
    with patch.object(run, 'ROOT', root):
        try:
            p = run.Production(str(root / CREATURE))
        except run.Invalid:
            return []
        return [f['path'] for piece, stage in p.order() for items in p.state(piece, stage)['artifacts'].values()
                for f in items]


YES = test_run.YES   # what opens a gate beside the owner's words: a clear yes and the question it answers
YES_ARGS = ['--answer', YES['answer'], '--question', YES['question']]
QUOTE = test_run.OWNER[1]   # an owner line of the RunCase transcripts


# Refusals both sides must give without writing: an invented quote (Blocked) and a grant over the bounds (Invalid).
DECIDE_REFUSALS = [('invented approval of the budget', 1, 0, 1), (QUOTE, 3, 0, 2)]


def transcripts():
    return os.environ['UZ_OWNER_TRANSCRIPTS']


def decide_refusals(exe, legacy_root, native_root, utc):
    before = (legacy_root / LOG).read_bytes(), (native_root / LOG).read_bytes()
    for quote, attempts, hours, expected in DECIDE_REFUSALS:
        l_code, _ = legacy_decide(legacy_root, utc, quote, attempts, hours)
        n_code, n_out = native(exe, 'decide', native_root, LOG, '--quote', quote, *YES_ARGS, '--attempts', attempts, '--hours',
                               json.dumps(hours), '--transcripts', transcripts(), utc=utc)
        # the same refusal class on both sides; the expected class holds unless an earlier rule refuses first (a
        # quote already spent on a resume block is Blocked before the bounds are checked)
        if l_code == 0 or l_code != n_code:
            return 'decide_refusal_differs', {'quote': quote, 'legacy_exit': l_code, 'native_exit': n_code, 'native': n_out,
                                              'expected': expected}
    if ((legacy_root / LOG).read_bytes(), (native_root / LOG).read_bytes()) != before:
        return 'decide_refusal_wrote', {}
    return 'decide_refusals', {'round': 'decide refusals', 'cases': len(DECIDE_REFUSALS)}


def legacy_decide(root, utc, quote, attempts, hours):
    return legacy_call(root, utc, lambda p: p.decide(quote, attempts=attempts, hours=hours, **YES))


ACCEPT_QUOTE = test_run.OWNER[0]


def accept_round(exe, legacy_root, native_root, utc):
    """run.py accept --quote ACCEPT_QUOTE against the native owner acceptance: same bytes, or the same refusal."""
    l_code, out = legacy_call(legacy_root, utc, lambda p: p.accept(ACCEPT_QUOTE, **YES))
    n_code, n_out = native(exe, 'accept', native_root, LOG, '--quote', ACCEPT_QUOTE, *YES_ARGS, '--transcripts', transcripts(), utc=utc)
    details = {'round': 'accept', 'legacy_exit': l_code, 'native_exit': n_code, 'legacy': str(out)[:200],
               'native': n_out if n_code else len(n_out['appended'])}
    if l_code != n_code:
        return 'accept_class_differs', details
    if (legacy_root / LOG).read_bytes() != (native_root / LOG).read_bytes():
        return 'accept_bytes_differ', details
    with patch.object(run, 'ROOT', native_root):
        run.Production(str(native_root / CREATURE))   # run.py's chain check of the native log
    return ('accept_parity' if l_code == 0 else 'accept_both_refuse'), details


def can_round(exe, legacy_root, native_root, utc, same_bytes=True):
    """run.py can for every recipe stage (no token; for an open lane also its token and a wrong one) against native_can:
    the same exit class each time and the same bytes after (inside a transition flow the logs differ by run.py's own
    random tokens and wall-clock seconds, so there only the classes are compared)."""
    run.now = lambda: utc
    with patch.object(run, 'ROOT', legacy_root):
        p = run.Production(str(legacy_root / CREATURE))
        calls = [(piece, stage, None) for piece, stage in p.order()]
        calls += [(piece, stage, token) for piece, stage, st in p.available() if st['status'] == 'open'
                  for token in (st['token'], 'not-the-token')]
    allowed = 0
    for piece, stage, token in calls:
        l_code, _ = legacy_call(legacy_root, utc, lambda p: p.can(piece, stage, token))
        n_code, n_out = native(exe, 'can', native_root, LOG, '--piece', piece, '--stage', stage,
                               *(['--token', token] if token else []), utc=utc)
        if l_code != n_code:
            return 'can_class_differs', {'call': [piece, stage, token], 'legacy_exit': l_code, 'native_exit': n_code,
                                         'native': n_out}
        allowed += l_code == 0
    if same_bytes and (legacy_root / LOG).read_bytes() != (native_root / LOG).read_bytes():
        return 'can_bytes_differ', {}
    return 'can_parity', {'round': 'can', 'calls': len(calls), 'allowed': allowed}


def decide_round(exe, legacy_root, native_root, utc):
    """run.py decide --quote QUOTE --attempts 1 --hours 2.0 against the native owner decision, same instant."""
    l_code, out = legacy_decide(legacy_root, utc, QUOTE, 1, 2.0)
    n_code, n_out = native(exe, 'decide', native_root, LOG, '--quote', QUOTE, *YES_ARGS, '--attempts', 1, '--hours', '2.0',
                           '--transcripts', transcripts(), utc=utc)
    details = {'round': 'decide', 'legacy_exit': l_code, 'native_exit': n_code, 'legacy': str(out)[:300],
               'native': n_out if n_code else len(n_out['appended'])}
    same_bytes = (legacy_root / LOG).read_bytes() == (native_root / LOG).read_bytes()
    if l_code != n_code:
        return 'decide_class_differs', details
    if not same_bytes:
        return 'decide_bytes_differ', details
    code, report = native(exe, 'inspect', legacy_root, LOG, utc=utc)
    if code or report['integrity_errors']:
        return 'native_rejects_legacy_log', details
    with patch.object(run, 'ROOT', native_root):
        run.Production(str(native_root / CREATURE))   # run.py's chain check of the native log
    return ('decide_parity' if l_code == 0 else 'decide_both_refuse'), details


def compare_round(exe, legacy_root, native_root, utc, label):
    """One verify on each side; returns (classification, details)."""
    l_code, l_out = legacy_verify(legacy_root, utc)
    n_code, n_out = native(exe, 'verify', native_root, LOG, utc=utc)
    if isinstance(n_out, dict):
        n_code = 0   # the product CLI exits 1 on CHANGED like run.py main; the rounds classify refusals by their text
    details = {'round': label, 'legacy_exit': l_code, 'native_exit': n_code,
               'legacy': l_out if l_code else l_out.splitlines()[:4], 'native': n_out if n_code else n_out['verdict']}
    if not l_code and not n_code and l_out != n_out['message']:
        details['messages'] = [l_out[:300], n_out['message'][:300]]
        return 'verify_message_differs', details
    if l_code and n_code:
        return ('both_refuse' if l_code == n_code else 'refusal_class_differs'), details
    if n_code and not l_code:
        return 'native_refuses', details
    if l_code and not n_code:
        return 'native_accepts_legacy_refusal', details
    legacy_bytes = (legacy_root / LOG).read_bytes()
    native_bytes = (native_root / LOG).read_bytes()
    details['appended'] = len(n_out['appended'])
    if legacy_bytes != native_bytes:
        return 'bytes_differ', details
    # run.py accepts the native-appended log: its chain loads and nothing is left to invalidate (read-only calls).
    run.now = lambda: utc
    with patch.object(run, 'ROOT', native_root):
        try:
            leftovers = [c[3] for c in run.Production(str(native_root / CREATURE)).changed_artifacts()]
        except (run.Invalid, run.Blocked) as error:
            details['reverse'] = str(error)
            return 'legacy_rejects_native_log', details
    if leftovers:
        details['reverse'] = leftovers
        return 'legacy_rejects_native_log', details
    # run.py's own writing commands on the migrated log: refused by the ownership guard (current run.py), or VERIFIED
    # with nothing appended (a run.py without the guard); never a write.
    code, out = legacy_verify(native_root, utc)
    guarded = code == 1 and 'ownership' in out
    if not (guarded or (code == 0 and out.startswith('VERIFIED'))) or (native_root / LOG).read_bytes() != native_bytes:
        details['reverse'] = out
        return 'legacy_rejects_native_log', details
    details['legacy_on_migrated'] = 'refused by the ownership guard' if guarded else 'verified, nothing written'
    # the native replay accepts the run.py-appended log.
    code, report = native(exe, 'inspect', legacy_root, LOG, utc=utc)
    if code or report['integrity_errors']:
        details['reverse'] = report
        return 'native_rejects_legacy_log', details
    return 'parity', details


def migrate_native(exe, native_root):
    code, out = native(exe, 'backup', native_root, LOG, '--backup', 'Backups/pre-cutover')
    if code == 0:
        code, out = native(exe, 'migrate', native_root, LOG, '--backup', 'Backups/pre-cutover')
    return code, out


def scenario(exe, name, method):
    case = test_run.RunCase(method if not method.startswith('scenario_') else 'test_init_rules')
    case.setUp()
    scratch = scratch_dir('writer-parity-')
    real_now = run.now
    try:
        with patch.object(run, 'ROOT', Path(case.dir)):
            if method.startswith('scenario_'):
                make_fixtures.SCENARIOS[name](case)
            else:
                getattr(case, method)()
        run.now = real_now
        legacy_root, native_root = scratch / 'legacy', scratch / 'native'
        shutil.copytree(case.dir, legacy_root)
        shutil.copytree(case.dir, native_root)
        events = json.loads((legacy_root / LOG).read_text(encoding='utf8'))['events']
        utc = datetime.fromisoformat(max(e['utc'] for e in events)) + timedelta(minutes=1)
        rounds = []
        code, out = migrate_native(exe, native_root)
        if code:
            # a log the native writer cannot even migrate: run.py must refuse it with the same class.
            l_code, l_out = legacy_verify(legacy_root, utc)
            same = l_code == code == 2 and str(out).startswith('INVALID') and l_out.startswith('INVALID')
            rounds.append(('both_refuse' if same else 'migration_refused', {'native': out, 'legacy': l_out}))
        else:
            rounds.append(compare_round(exe, legacy_root, native_root, utc, 'unchanged'))
            if rounds[-1][0] == 'parity':
                rounds.append(can_round(exe, legacy_root, native_root, utc))
                rounds.append(accept_round(exe, legacy_root, native_root, utc))
            paths = registered(legacy_root, utc)
            if paths:
                for root in (legacy_root, native_root):
                    (root / paths[0]).write_bytes(MUTATED_BYTES)
                    if len(paths) > 1:
                        (root / paths[-1]).unlink(missing_ok=True)
                rounds.append(compare_round(exe, legacy_root, native_root, utc, 'changed'))
            if all(r[0] in ('parity', 'can_parity', 'accept_parity', 'accept_both_refuse') for r in rounds):
                rounds.append(decide_refusals(exe, legacy_root, native_root, utc))
                rounds.append(decide_round(exe, legacy_root, native_root, utc))
            if all(r[0] in ('parity', 'can_parity', 'accept_parity', 'accept_both_refuse', 'decide_refusals', 'decide_parity',
                            'decide_both_refuse') for r in rounds):
                # run.py writing behind the migrated native writer. Before the root's legacy-writer guard the append
                # lands and the native writer must refuse next (dual writer); with the guard, run.py itself refuses
                # and the log stays untouched. Either outcome is checked exactly; a silent second writer fails.
                run.now = lambda: utc
                before = (native_root / LOG).read_bytes()
                with patch.object(run, 'ROOT', native_root):
                    try:
                        run.Production(str(native_root / CREATURE)).append('astra', None, None, note='legacy write')
                        legacy_refusal = None
                    except run.Blocked as error:
                        legacy_refusal = str(error)
                if legacy_refusal is not None:
                    untouched = (native_root / LOG).read_bytes() == before
                    rounds.append(('legacy_refuses_migrated' if untouched else 'legacy_refusal_wrote', {'legacy': legacy_refusal}))
                    code, out = native(exe, 'rollback', native_root, LOG, '--backup', 'Backups/pre-cutover')
                    rounds.append(('rollback' if code == 0 and not out['legacy_appended_after_native'] else 'rollback_failed',
                                   {'native': out}))
                else:
                    code, out = native(exe, 'verify', native_root, LOG, utc=utc)
                    rounds.append(('dual_writer_refused' if code == 1 and 'dual writers' in out else 'dual_writer_missed',
                                   {'native': out}))
                    code, out = native(exe, 'rollback', native_root, LOG, '--backup', 'Backups/pre-cutover')
                    rounds.append(('rollback' if code == 0 and out['legacy_appended_after_native'] else 'rollback_failed',
                                   {'native': out}))
        return rounds
    finally:
        run.now = real_now
        case.tearDown()
        shutil.rmtree(scratch, ignore_errors=True)


INIT_CASES = [   # (pieces, refs, not_applicable): the accepted init and refusals of test_init_rules
    (['Eyes:separate_part:E', '00-Body:body:B'], ['canonical=Concept/front.png'], []),
    (['00-Body:body:B'], ['canonical=Concept/front.png'], ['eyes=painted eyes on a mask']),
    (['00-Body:body:B'], ['canonical=Concept/front.png'], ['eyes=short']),
    (['Eyes:separate_part:E'], ['canonical=Concept/front.png'], []),
    (['00-Body:body', 'Eyes:separate_part:E'], ['canonical=Concept/front.png'], []),
    (['00-Body:body:B', '00-body:separate_part:E', 'Eyes:separate_part:F'], ['canonical=Concept/front.png'], []),
    (['../x:body:B', 'Eyes:separate_part:E'], ['canonical=Concept/front.png'], []),
    (['00-Body:body:B', 'Eyes:separate_part:B'], ['canonical=Concept/front.png'], []),
    (['00-Body:body:B', 'Eyes:separate_part:E'], [], []),
]


def init_parity(exe):
    """run.py init and native_init on copies of one fresh RunCase folder at a frozen instant: same exit class, same
    log bytes; run.py accepts the native log."""
    case = test_run.RunCase('test_init_rules')
    case.setUp()
    scratch = scratch_dir('writer-parity-init-')
    utc = datetime(2026, 10, 21, 18, 0, 0, tzinfo=timezone.utc)
    results = []
    try:
        for index, (pieces, refs, na) in enumerate(INIT_CASES):
            legacy_root, native_root = scratch / f'l{index}', scratch / f'n{index}'
            shutil.copytree(case.dir, legacy_root)
            shutil.copytree(case.dir, native_root)
            run.now = lambda: utc
            with patch.object(run, 'ROOT', legacy_root), patch.object(run, 'RECIPES', legacy_root / 'recipes'):
                try:
                    run.init(str(legacy_root / CREATURE), 'humanoid', pieces, refs, na)
                    l_code = 0
                except run.Blocked:
                    l_code = 1
                except (run.Invalid, ValueError):
                    l_code = 2
            args = [a for flag, values in (('--piece', pieces), ('--ref', refs), ('--na', na)) for v in values
                    for a in (flag, v)]
            n_code, n_out = native(exe, 'init', native_root, None, '--creature', CREATURE, '--recipes', 'recipes',
                                   '--recipe', 'humanoid', *args, utc=utc)
            ok = l_code == n_code
            if ok and l_code == 0:
                ok = (legacy_root / LOG).read_bytes() == (native_root / LOG).read_bytes()
                with patch.object(run, 'ROOT', native_root):
                    run.Production(str(native_root / CREATURE))
            results.append((pieces, l_code, n_code, ok))
    finally:
        case.tearDown()
        shutil.rmtree(scratch, ignore_errors=True)
    return results


# ---- transition scenarios --------------------------------------------------------------------------------------------

def unroot(value, root):
    """Every string with this copy's root folder replaced: run.py's proxy records (review transport, reference
    proxies) name the absolute paths of their sources and proxies."""
    if isinstance(value, str):
        for form in (str(root), root.as_posix()):
            value = value.replace(form, '<root>')
        return value
    if isinstance(value, dict):
        return {k: unroot(v, root) for k, v in value.items()}
    if isinstance(value, list):
        return [unroot(v, root) for v in value]
    return value


def normalized_events(root):
    """The log's events as (action, piece, stage, data) with run.py's own non-reproducible values replaced: the open
    token (secrets.token_hex), the tool and gate seconds (wall clock), and every reference to another event's hash
    (result_hash, review_hash, invalidation, decision: the two chains differ once a token or a second differs); the
    copy's root folder in the absolute paths of the proxy records. No log (after a restart): no events."""
    if not (root / LOG).exists():
        return []
    events = json.loads((root / LOG).read_text(encoding='utf8'))['events']
    hashes = {e['hash'] for e in events}

    def unhash(value):
        if isinstance(value, str) and value in hashes:
            return '<event-hash>'
        if isinstance(value, dict):
            return {k: unhash(v) for k, v in value.items()}
        if isinstance(value, list):
            return [unhash(v) for v in value]
        return value
    out = []
    for e in events:
        data = unroot(unhash(json.loads(json.dumps(e['data']))), root)
        if e['action'] == 'open':
            data['token'] = '<token>'
        if e['action'] == 'result':
            if data.get('tool_seconds') is not None:
                data['tool_seconds'] = '<seconds>'
            for gate in data.get('gates', []):
                if 'seconds' in gate:
                    gate['seconds'] = '<seconds>'
        out.append((e['action'], e['piece'], e['stage'], e['utc'], data))
    return out


# The ledger and its writer files (the ownership lease is opened by the native side only until run.py takes it too).
EXCLUDED = {'production.json', 'production.lock', 'production.tmp', 'production.writer.json', '.production-ownership.lock'}


def tree_hashes(root):
    """Every file's sha256; in a proxy mapping.json (absolute paths under this copy's root, JSON-escaped) the root is
    replaced in the text, so its bytes, formatting and newlines are still compared."""
    out = {}
    for path in sorted((root / CREATURE).rglob('*')):
        if path.is_file() and path.name not in EXCLUDED and 'Backups' not in path.parts:
            data = path.read_bytes()
            if path.name == 'mapping.json':
                text = data.decode('utf8')
                for form in (str(root), root.as_posix()):
                    text = text.replace(json.dumps(form)[1:-1], '<root>')
                data = text.encode('utf8')
            out[path.relative_to(root).as_posix()] = hashlib.sha256(data).hexdigest()
    return out


def check_chains(exe, legacy_root, native_root, utc):
    """run.py loads the native log; the native replay loads the legacy log (both gone after a restart is parity)."""
    present = (legacy_root / LOG).exists(), (native_root / LOG).exists()
    if present != (True, True):
        return present == (False, False)
    with patch.object(run, 'ROOT', native_root):
        run.Production(str(native_root / CREATURE))
    code, report = native(exe, 'inspect', legacy_root, LOG, utc=utc)
    return not code and not report['integrity_errors']


class Flow:
    """One transition scenario: a fresh RunCase, copied to a legacy and a native root, driven step by step."""

    def __init__(self, exe, name, prepare):
        self.exe, self.name = exe, name
        self.case = test_run.RunCase('test_init_rules')
        self.case.setUp()
        self.scratch = scratch_dir('writer-parity-flow-')
        self.real_now = run.now
        self.utc = datetime(2026, 11, 2, 22, 0, 0, tzinfo=timezone.utc)
        self.steps = []
        with patch.object(run, 'ROOT', Path(self.case.dir)):
            run.now = lambda: self.utc
            prepare(self.case)
        run.now = self.real_now
        self.legacy, self.native = self.scratch / 'legacy', self.scratch / 'native'
        shutil.copytree(self.case.dir, self.legacy)
        shutil.copytree(self.case.dir, self.native)
        code, out = migrate_native(exe, self.native)
        if code:
            raise RuntimeError(f'{name}: migration refused: {out}')
        self.python = ['--python', test_run.PY]
        self.panel = ['--panel-script', str(Path(self.case.dir) / 'panel.py')]
        self.quotes = ['--transcripts', transcripts()]
        # the runner modules whose image code the native image helper runs (run.py's own, as the legacy side)
        self.pipeline = ['--pipeline', str(make_fixtures.REPO / 'Pipeline/production')]

    def config_for(self, command, args):
        """The configuration options the command reads, exactly (the command line refuses any other)."""
        if command in ('next', 'submit'):   # the pipeline: a gate's .npy normal maps go through run.py's own code
            return self.python + self.pipeline
        if command == 'review':   # the owner's format window also verifies the quote in the transcripts
            return self.python + self.panel + self.pipeline + (self.quotes if '--quote' in args else [])
        if command == 'accept':
            if '--panel' not in args:
                return self.quotes
            return self.python + self.panel + (self.pipeline if {'--continue-with-deviations', '--context-evidence'} & set(args) else [])
        if command == 'decide':
            return self.python + self.panel + self.pipeline if '--panel' in args else self.quotes
        if command == 'references' and 'no' in args:   # the owner's no reads no picture
            return self.quotes
        if command == 'references':   # the owner's form may validate a JPEG or 16-bit package through the image helper
            return self.quotes + self.python + self.pipeline if '--quote' in args else self.python + self.panel + self.pipeline
        if command == 'resume-block':
            return self.python + self.panel + self.pipeline if '--panel' in args else self.quotes
        if command == 'reopen':
            return self.python + self.panel + self.pipeline if '--panel' in args else self.quotes
        if command in ('texture-sets', 'restart', 'extend-equipment'):
            return self.quotes
        if command == 'count':   # both sides start Pipeline/qa/construction_counts.py of their own copy
            return self.python
        return []

    def refuse(self, label, command, *args):
        """A native command with an argument it does not take: exit 2 and nothing written (log, record, files)."""
        record = self.native / CREATURE / 'Project/production.writer.json'
        before = (self.native / LOG).read_bytes(), record.read_bytes(), tree_hashes(self.native)
        code, out = native(self.exe, command, self.native, LOG, *args, *self.config_for(command, args), utc=self.utc)
        after = (self.native / LOG).read_bytes(), record.read_bytes(), tree_hashes(self.native)
        problems = [] if code == 2 and after == before else ['refusal']
        self.steps.append({'step': label, 'native_exit': code, 'native': str(out)[:300], 'problems': problems})
        return not problems

    def amended(self, label, command, *args):
        """A path the scoped contract amendment of 2026-11-03 defers: the native side refuses it (exit 1 or 2) naming the
        amendment, and writes nothing (log, writer record, files)."""
        record = self.native / CREATURE / 'Project/production.writer.json'
        before = (self.native / LOG).read_bytes(), record.read_bytes(), tree_hashes(self.native)
        code, out = native(self.exe, command, self.native, LOG, *args, *self.config_for(command, args), utc=self.utc)
        after = (self.native / LOG).read_bytes(), record.read_bytes(), tree_hashes(self.native)
        ok = code in (1, 2) and 'scoped contract amendment of 2026-11-03' in str(out) and after == before
        self.steps.append({'step': label, 'native_exit': code, 'native': str(out)[:300], 'problems': [] if ok else ['amended refusal']})
        return ok

    def close(self):
        run.now = self.real_now
        self.case.tearDown()
        shutil.rmtree(self.scratch, ignore_errors=True)

    def both(self, action):
        """A file-system preparation applied identically to both roots (e.g. the interactive stage's outputs)."""
        for root in (self.legacy, self.native):
            action(root)

    def normalize_message(self, text, root):
        """run.py's text with this copy's root folder replaced (the OPEN instructions expand {out} to an absolute
        path) and the exception class run.py main prints before an INVALID message removed (Invalid vs WriterInvalid);
        trailing whitespace dropped (the native side's stdout line is read stripped, run.py's text is the raw message)."""
        text = str(text).rstrip()
        for form in (str(root).replace('\\', '\\\\'), str(root), root.as_posix()):   # repr() of a path (PIL) doubles '\'
            text = text.replace(form, '<root>')
        if text.startswith('INVALID: '):
            head, _, rest = text[len('INVALID: '):].partition(': ')
            if head.isidentifier():
                text = 'INVALID: ' + rest
        return text

    def step(self, label, legacy, command, *args, expect=None, production=True):
        """run.py (in process, frozen clock) against the native command; records the comparison."""
        l_code, l_out = legacy_call(self.legacy, self.utc, legacy, production)
        n_code, n_out = native(self.exe, command, self.native, LOG, *args, *self.config_for(command, args), utc=self.utc)
        n_message = n_out.get('message', json.dumps(n_out)) if isinstance(n_out, dict) else n_out
        record = {'step': label, 'legacy_exit': l_code, 'native_exit': n_code, 'legacy': str(l_out)[:400],
                  'native': str(n_message)[:400]}
        if isinstance(n_out, dict) and n_out.get('image_helper'):   # what the native image helper ran (outside the ledger)
            record['image_helper'] = [{'op': h['op'], 'python': h['runtime'].get('python'), 'pillow': h['runtime'].get('pillow'),
                                       'libjpeg_turbo': h['runtime'].get('libjpeg_turbo'), 'modules': h['modules']}
                                      for h in n_out['image_helper']]
        problems = []
        if l_code != n_code:
            problems.append('exit class')
        if self.normalize_message(l_out, self.legacy) != self.normalize_message(n_message, self.native):
            problems.append('message')
        legacy_events, native_events = normalized_events(self.legacy), normalized_events(self.native)
        if legacy_events != native_events:
            problems.append('events')
            first = next((i for i in range(max(len(legacy_events), len(native_events)))
                          if i >= len(legacy_events) or i >= len(native_events) or legacy_events[i] != native_events[i]), None)
            record['event_diff'] = {'index': first, 'counts': [len(legacy_events), len(native_events)],
                                    'legacy': str(legacy_events[first])[:700] if first is not None and first < len(legacy_events) else None,
                                    'native': str(native_events[first])[:700] if first is not None and first < len(native_events) else None}
        if tree_hashes(self.legacy) != tree_hashes(self.native):
            problems.append('files')
            record['files'] = sorted(set(tree_hashes(self.legacy).items()) ^ set(tree_hashes(self.native).items()))[:6]
        if not check_chains(self.exe, self.legacy, self.native, self.utc):
            problems.append('chains')
        if expect is not None and not str(l_out).startswith(expect):
            problems.append(f'expected {expect!r}')
        record['problems'] = problems
        self.steps.append(record)
        return not problems

    def expect_events(self, label, predicate):
        """A property of the native log that equality alone cannot show (that a path was really exercised)."""
        events = json.loads((self.native / LOG).read_text(encoding='utf8'))['events']
        self.steps.append({'step': label, 'problems': [] if predicate(events) else ['expected record missing']})

    def ok(self):
        return all(not s['problems'] for s in self.steps)


def write_board(piece, stage, attempt, name='review/board-front.png'):
    def action(root):
        with patch.object(run, 'ROOT', root):
            test_run.image(run.Production(str(root / CREATURE)).attempt_dir(piece, stage, attempt) / name)
    return action


def flow_stages(exe):
    """next (auto pass, gate fail, repair + prune, interactive open), submit, review, accept --panel, a lane, can."""
    flow = Flow(exe, 'stages', lambda case: case.init())
    try:
        # the same writing transition with an argument it does not take is refused before anything is written
        flow.refuse('next --dry-run refused', 'next', '--dry-run', 'true')
        flow.refuse('next --panel refused', 'next', '--panel')
        flow.refuse('next repeated --piece refused', 'next', '--piece', '00-Body', '--piece', 'Eyes')
        flow.refuse('next --transcripts refused (not read by next)', 'next', '--transcripts', transcripts())
        flow.step('next high', lambda p: p.open_next(), 'next', expect='PASSED 00-Body/high')
        flow.step('next low_uv a1', lambda p: p.open_next(), 'next', expect='FAILED 00-Body/low_uv attempt 1')
        flow.step('next low_uv a2', lambda p: p.open_next(), 'next', expect='PASSED 00-Body/low_uv attempt 2')
        flow.step('next paint', lambda p: p.open_next(), 'next', expect='OPEN 00-Body/paint')
        flow.step('next while open', lambda p: p.open_next(), 'next')
        flow.both(write_board('00-Body', 'paint', 1))
        flow.step('submit', lambda p: p.submit(), 'submit', expect='PASSED 00-Body/paint attempt 1')
        flow.step('next awaiting review', lambda p: p.open_next(), 'next')
        flow.step('review', lambda p: p.review(), 'review', expect='REVIEW PASSED')
        flow.step('next awaiting owner', lambda p: p.open_next(), 'next')
        with patch.dict(os.environ, REVIEW_VERDICT='{"pass": false, "differences": ["the face is flat"]}'):
            flow.step('accept --panel refused', lambda p: p.accept(panel=True), 'accept', '--panel', expect='CHECKPOINT REFUSED')
            flow.both(context_files)
            flow.step('accept --panel with context refused', lambda p: p.accept(panel=True, context_evidence='Docs/context.json'), 'accept', '--panel',
                      '--context-evidence', 'Docs/context.json', expect='CHECKPOINT REFUSED')
        flow.step('accept --panel without its context', lambda p: p.accept(panel=True, context_evidence='Docs/none.json'), 'accept', '--panel',
                  '--context-evidence', 'Docs/none.json')
        flow.step('accept --panel', lambda p: p.accept(panel=True), 'accept', '--panel', expect='ACCEPTED 00-Body/paint by the panel')
        flow.step('next Eyes', lambda p: p.open_next('Eyes'), 'next', '--piece', 'Eyes', expect='PASSED Eyes/source')
        flow.step('next rig missing', lambda p: p.open_next(), 'next')
        flow.step('submit nothing', lambda p: p.submit(), 'submit')
        can = can_round(exe, flow.legacy, flow.native, flow.utc, same_bytes=False)
        flow.steps.append({'step': 'can', 'problems': [] if can[0] == 'can_parity' else [can[0]], **can[1]})
        return flow
    except Exception:
        flow.close()
        raise


def flow_checkpoint_context(exe):
    """accept --panel at the slice checkpoint with a coordinator context record: its images go to the reviewers and its identity into the event."""
    flow = Flow(exe, 'checkpoint_context', lambda case: case.init())
    try:
        for _ in range(4):
            flow.step('next', lambda p: p.open_next(), 'next')
        flow.both(write_board('00-Body', 'paint', 1))
        flow.step('submit', lambda p: p.submit(), 'submit', expect='PASSED 00-Body/paint attempt 1')
        flow.step('review', lambda p: p.review(), 'review', expect='REVIEW PASSED')
        flow.both(context_files)
        flow.step('accept --panel with context', lambda p: p.accept(panel=True, context_evidence='Docs/context.json'), 'accept', '--panel',
                  '--context-evidence', 'Docs/context.json', expect='ACCEPTED 00-Body/paint by the panel')
        flow.expect_events('the identity of the context is in the accept event',
                           lambda events: [e['data']['context_evidence']['path'] for e in events if e['action'] == 'accept'] != [])
        return flow
    except Exception:
        flow.close()
        raise


def flow_budget(exe):
    """two failed reviews block the paint; decide --panel grants an attempt (one round) and reopens it."""
    def prepare(case):
        case.init()
    flow = Flow(exe, 'budget', prepare)
    try:
        for label, expect in (('high', 'PASSED'), ('low a1', 'FAILED'), ('low a2', 'PASSED'), ('paint', 'OPEN')):
            flow.step('next ' + label, lambda p: p.open_next(), 'next', expect=expect)
        flow.both(write_board('00-Body', 'paint', 1))
        flow.step('submit', lambda p: p.submit(), 'submit', expect='PASSED')
        with patch.dict(os.environ, REVIEW_VERDICT='{"pass": false, "differences": ["1. cavities are flat"]}'):
            flow.step('review fail 1', lambda p: p.review(), 'review', expect='REVIEW FAILED')
        flow.step('next paint a2', lambda p: p.open_next(), 'next', expect='OPEN 00-Body/paint attempt 2')
        flow.both(write_board('00-Body', 'paint', 2))
        flow.step('submit a2', lambda p: p.submit(), 'submit', expect='PASSED')
        with patch.dict(os.environ, PANEL_EXIT='3'):
            flow.step('review infrastructure', lambda p: p.review(), 'review', expect='REVIEW NOT COMPLETED')
        with patch.dict(os.environ, REVIEW_VERDICT='{"pass": false, "differences": ["1. cavities are flat"]}'):
            flow.step('review fail 2', lambda p: p.review(), 'review', expect='REVIEW FAILED')
        flow.step('next blocked', lambda p: p.open_next(), 'next')
        with patch.dict(os.environ, REVIEW_VERDICT='{"pass": false, "differences": ["same method"]}'):
            flow.step('decide --panel refused', lambda p: p.decide(attempts=1, panel=True), 'decide', '--panel',
                      '--attempts', 1, expect='DECISION REFUSED')
        flow.step('decide --panel over bounds', lambda p: p.decide(attempts=3, panel=True), 'decide', '--panel', '--attempts', 3)
        # a time grant needs every available reviewer's PASS (owner: time extensions need unanimity)
        split = json.dumps({'a/one': '{"pass": true, "differences": []}', 'b/two.1': '{"pass": false, "differences": ["same method"]}'})
        with patch.dict(os.environ, REVIEW_BY_MODEL=split, REVIEW_CROSS_BY_MODEL=split):
            flow.step('decide --panel --hours split', lambda p: p.decide(hours=0.5, panel=True), 'decide', '--panel', '--hours', '0.5',
                      expect='DECISION REFUSED')
        with patch.dict(os.environ, PANEL_QUOTA='b/two.1'):
            flow.step('decide --panel --hours one reviewer left', lambda p: p.decide(hours=0.5, panel=True), 'decide', '--panel',
                      '--hours', '0.5', expect='DECISION REFUSED')
        flow.step('decide --panel --hours unanimous', lambda p: p.decide(hours=0.5, panel=True), 'decide', '--panel', '--hours', '0.5',
                  expect='DECISION recorded')
        flow.step('decide --panel', lambda p: p.decide(attempts=1, panel=True), 'decide', '--panel', '--attempts', 1,
                  expect='DECISION recorded')
        flow.step('decide --quote', lambda p: p.decide(QUOTE, hours=0.5, **YES), 'decide', '--quote', QUOTE, *YES_ARGS, '--hours', '0.5',
                  expect='DECISION recorded')
        flow.step('next paint a3', lambda p: p.open_next(), 'next', expect='OPEN 00-Body/paint attempt 3')
        return flow
    except Exception:
        flow.close()
        raise


def flow_split_decision(exe):
    """a split first round goes to one cross-reading round, then the majority; a malformed answer refuses."""
    def prepare(case):
        case.recipe['reviewers_default'] = ['a/one', 'b/two.1', 'c/three']
        case.write_recipe()
        case.init()
    flow = Flow(exe, 'split', prepare)
    try:
        flow.step('next high', lambda p: p.open_next(), 'next', expect='PASSED')
        flow.case.recipe['kinds']['body']['stages'][0]['argv'] += ['high/extra.txt']
        for root in (flow.legacy, flow.native):
            (root / 'recipes/humanoid.json').write_text(json.dumps(flow.case.recipe))
        flow.step('adopt --panel', lambda p: p.decide(adopt_recipe=True, panel=True), 'decide', '--panel', '--adopt-recipe',
                  expect='RECIPE ADOPTED by the panel')
        flow.step('next high a2', lambda p: p.open_next(), 'next', expect='PASSED 00-Body/high attempt 2')
        flow.step('next low a1', lambda p: p.open_next(), 'next', expect='FAILED')
        flow.step('next low a2', lambda p: p.open_next(), 'next', expect='PASSED')
        flow.step('next paint', lambda p: p.open_next(), 'next', expect='OPEN')
        flow.both(write_board('00-Body', 'paint', 1))
        flow.step('submit', lambda p: p.submit(), 'submit', expect='PASSED')
        with patch.dict(os.environ, REVIEW_VERDICT='{"pass": false, "differences": ["1. flat"]}'):
            flow.step('review fail', lambda p: p.review(), 'review', expect='REVIEW FAILED')
        flow.step('next paint a2', lambda p: p.open_next(), 'next', expect='OPEN')
        flow.both(write_board('00-Body', 'paint', 2))
        flow.step('submit a2', lambda p: p.submit(), 'submit', expect='PASSED')
        with patch.dict(os.environ, REVIEW_VERDICT='{"pass": false, "differences": ["1. flat"]}'):
            flow.step('review fail 2', lambda p: p.review(), 'review', expect='REVIEW FAILED')
        yes, no = '{"pass": true, "differences": []}', '{"pass": false, "differences": ["same method"]}'
        split = json.dumps({'a/one': yes, 'b/two.1': no, 'c/three': no})
        with patch.dict(os.environ, REVIEW_BY_MODEL=split, REVIEW_CROSS_BY_MODEL=split):
            flow.step('decide split 1/3', lambda p: p.decide(attempts=1, panel=True), 'decide', '--panel', '--attempts', 1,
                      expect='DECISION REFUSED')
        malformed = json.dumps({'a/one': yes, 'b/two.1': yes, 'c/three': 'not json'})
        with patch.dict(os.environ, REVIEW_BY_MODEL=split, REVIEW_CROSS_BY_MODEL=malformed):
            flow.step('decide malformed cross', lambda p: p.decide(attempts=1, panel=True), 'decide', '--panel', '--attempts', 1,
                      expect='DECISION REFUSED')
        majority = json.dumps({'a/one': yes, 'b/two.1': yes, 'c/three': no})
        with patch.dict(os.environ, REVIEW_BY_MODEL=split, REVIEW_CROSS_BY_MODEL=majority):
            # a time grant is not a majority decision: 2/3 refuses it
            flow.step('decide --hours majority 2/3 refused', lambda p: p.decide(hours=0.5, panel=True), 'decide', '--panel',
                      '--hours', '0.5', expect='DECISION REFUSED')
            flow.step('decide majority 2/3', lambda p: p.decide(attempts=1, panel=True), 'decide', '--panel', '--attempts', 1,
                      expect='DECISION recorded')
        with patch.dict(os.environ, PANEL_QUOTA='c/three'):   # a quota-excused reviewer leaves two unanimous votes
            flow.step('decide --hours unanimous with one excused', lambda p: p.decide(hours=0.5, panel=True), 'decide', '--panel',
                      '--hours', '0.5', expect='DECISION recorded')
        with patch.dict(os.environ, PANEL_QUOTA='c/three'):
            flow.step('next paint a3', lambda p: p.open_next(), 'next', expect='OPEN 00-Body/paint attempt 3')
            flow.both(write_board('00-Body', 'paint', 3))
            flow.step('submit a3', lambda p: p.submit(), 'submit', expect='PASSED')
            flow.step('review excused quota', lambda p: p.review(), 'review', expect='REVIEW PASSED')
        return flow
    except Exception:
        flow.close()
        raise


def flow_continuation(exe):
    """a technically passed, artistically failed source continues by the owner's words; a sibling copy by the panel."""
    def prepare(case):
        case.recipe['kinds']['body']['stages'][0]['review'] = {
            'images': ['ref:canonical', 'output:high'], 'reviewers': 'default', 'checklist': ['source detail']}
        case.write_recipe()
        case.init()
    flow = Flow(exe, 'continuation', prepare)
    try:
        flow.step('next high', lambda p: p.open_next(), 'next', expect='PASSED 00-Body/high')
        with patch.dict(os.environ, REVIEW_VERDICT='{"pass":false,"differences":["source cheek detail"]}'):
            flow.step('review fail', lambda p: p.review(), 'review', expect='REVIEW FAILED')
        flow.step('continue invented quote', lambda p: p.accept('invented approval', continue_with_deviations=True, **YES),
                  'accept', '--continue-with-deviations', '--quote', 'invented approval', *YES_ARGS)
        flow.step('continue --quote', lambda p: p.accept(ACCEPT_QUOTE, continue_with_deviations=True, **YES), 'accept',
                  '--continue-with-deviations', '--quote', ACCEPT_QUOTE, *YES_ARGS, expect='OWNER-AUTHORIZED CONTINUATION')
        flow.step('next low_uv', lambda p: p.open_next(), 'next', expect='FAILED 00-Body/low_uv attempt 1')
        flow.step('reopen high', lambda p: p.reopen('00-Body', 'high', QUOTE), 'reopen', '--piece', '00-Body', '--stage', 'high',
                  '--quote', QUOTE, expect='REOPENED by the owner')
        flow.step('next high again', lambda p: p.open_next(), 'next', expect='PASSED 00-Body/high attempt 2')
        with patch.dict(os.environ, REVIEW_VERDICT='{"pass":false,"differences":["the silhouette is wrong"]}'):
            flow.step('review fail 2', lambda p: p.review(), 'review', expect='REVIEW FAILED')
            flow.step('continue --panel refused', lambda p: p.accept(panel=True, continue_with_deviations=True), 'accept',
                      '--continue-with-deviations', '--panel', expect='CONTINUATION REFUSED')
        flow.step('continue --panel', lambda p: p.accept(panel=True, continue_with_deviations=True), 'accept',
                  '--continue-with-deviations', '--panel', expect='PANEL-AUTHORIZED CONTINUATION')
        flow.step('next low_uv again', lambda p: p.open_next(), 'next', expect='PASSED 00-Body/low_uv attempt 2')
        return flow
    except Exception:
        flow.close()
        raise


def flow_owner_records(exe):
    """references by the owner's words, texture sets, an orphan folder set aside, an owner resume block and the
    owner adoption of a changed recipe."""
    def prepare(case):
        case.recipe['slice_visible_deadline_h'] = 1
        case.write_recipe()
        run.init(str(case.creature), 'humanoid', ['00-Body:body:G_Body', 'Eyes:separate_part:G_Eyes'],
                 ['canonical=Concept/front.png'])
        package = {'schema': 'reference-package-v1', 'canonical': 'Concept/front.png',
                   'equipped': {'front': 'Concept/front.png'}, 'anatomy': {}, 'details': {}, 'pieces': {},
                   'contract': 'Concept/contract.json'}
        for index, (group, name) in enumerate([('anatomy', 'front'), ('anatomy', 'back'), ('anatomy', 'side'),
                                                ('details', 'face'), ('details', 'hand_front'), ('details', 'hand_back')], 1):
            path = f'Concept/{group}-{name}.png'
            test_run.image(case.creature / path, (index * 20, 0, 0))
            package[group][name] = path
        (case.creature / 'Concept/contract.json').write_text(json.dumps({'height_m': 1.8, 'construction': 'Test construction contract'}))
        (case.creature / 'Concept/reference-package.json').write_text(json.dumps(package))
    flow = Flow(exe, 'owner-records', prepare)
    try:
        flow.step('next before references', lambda p: p.open_next(), 'next')
        flow.refuse('references --reconstruct-piece refused', 'references', '--manifest', 'Concept/reference-package.json',
                    '--quote', ACCEPT_QUOTE, *YES_ARGS, '--reconstruct-piece', '00-Body')
        flow.refuse('references --quote twice refused', 'references', '--manifest', 'Concept/reference-package.json',
                    '--quote', ACCEPT_QUOTE, *YES_ARGS, '--quote', ACCEPT_QUOTE)
        flow.step('references invented quote', lambda p: p.references('Concept/reference-package.json', 'invented words', **YES),
                  'references', '--manifest', 'Concept/reference-package.json', '--quote', 'invented words', *YES_ARGS)
        flow.step('references --quote', lambda p: p.references('Concept/reference-package.json', ACCEPT_QUOTE, **YES),
                  'references', '--manifest', 'Concept/reference-package.json', '--quote', ACCEPT_QUOTE, *YES_ARGS,
                  expect='REFERENCES AUTHORIZED BY OWNER')
        flow.step('texture-sets used', lambda p: p.set_texture_sets('00-Body', ['G_Skin', 'G_Eyes'], ACCEPT_QUOTE),
                  'texture-sets', '--piece', '00-Body', '--sets', 'G_Skin,G_Eyes', '--quote', ACCEPT_QUOTE)
        flow.step('texture-sets', lambda p: p.set_texture_sets('00-Body', ['G_Skin', 'G_Hair'], ACCEPT_QUOTE),
                  'texture-sets', '--piece', '00-Body', '--sets', 'G_Skin,G_Hair', '--quote', ACCEPT_QUOTE, expect='TEXTURE SETS')

        def stray(root):
            with patch.object(run, 'ROOT', root):
                out = run.Production(str(root / CREATURE)).attempt_dir('00-Body', 'high', 1)
            out.mkdir(parents=True)
            (out / 'stray.txt').write_text('written before the lane opened')
        flow.both(stray)
        flow.step('next orphan', lambda p: p.open_next(), 'next')
        flow.step('set-aside-orphan', lambda p: p.set_aside_orphan(), 'set-aside-orphan', expect='SET ASIDE')
        flow.step('next high', lambda p: p.open_next(), 'next', expect='PASSED 00-Body/high')
        flow.step('next low a1', lambda p: p.open_next(), 'next', expect='FAILED')
        flow.step('next low a2', lambda p: p.open_next(), 'next', expect='PASSED')
        flow.step('next paint', lambda p: p.open_next(), 'next', expect='OPEN')
        flow.case.recipe['kinds']['body']['stages'][2]['instructions'] = ['paint in {out}, calmly']
        for root in (flow.legacy, flow.native):
            (root / 'recipes/humanoid.json').write_text(json.dumps(flow.case.recipe))
        flow.step('next recipe changed', lambda p: p.open_next(), 'next')
        flow.refuse('adopt --pilot-evidence refused', 'decide', '--adopt-recipe', '--quote', test_run.OWNER[2], *YES_ARGS, '--pilot-evidence',
                    'Docs/analysis/pilots/m.json')
        flow.refuse('adopt --context-evidence by the owner refused', 'decide', '--adopt-recipe', '--quote', test_run.OWNER[2], *YES_ARGS,
                    '--context-evidence', 'Docs/c.json')
        flow.step('adopt --quote', lambda p: p.decide(test_run.OWNER[2], adopt_recipe=True, **YES), 'decide', '--adopt-recipe',
                  '--quote', test_run.OWNER[2], *YES_ARGS, expect='RECIPE ADOPTED by the owner')
        start = flow.utc + timedelta(days=1)
        flow.utc = start + timedelta(minutes=10)
        stages = ['00-Body/low_uv', '00-Body/paint', 'Eyes/source']
        flow.step('resume-block', lambda p: run.resume_block.register(p, QUOTE, start.isoformat(), (start + timedelta(hours=3)).isoformat(),
                                                                     stages, 'fixture-block', run),
                  'resume-block', '--quote', QUOTE, '--started', start.isoformat(), '--deadline', (start + timedelta(hours=3)).isoformat(),
                  '--stage', stages[0], '--stage', stages[1], '--stage', stages[2], '--id', 'fixture-block', expect='BLOCK RESUMED')
        flow.step('decide spent quote', lambda p: p.decide(QUOTE, attempts=1, lane='00-Body', **YES), 'decide', '--quote', QUOTE, *YES_ARGS,
                  '--attempts', 1, '--piece', '00-Body')
        flow.step('resume-block again', lambda p: run.resume_block.register(p, QUOTE, start.isoformat(), (start + timedelta(hours=3)).isoformat(),
                                                                           stages, 'another-id', run),
                  'resume-block', '--quote', QUOTE, '--started', start.isoformat(), '--deadline', (start + timedelta(hours=3)).isoformat(),
                  '--stage', stages[0], '--id', 'another-id')
        flow.step('next paint resumed', lambda p: p.open_next(), 'next')
        return flow
    except Exception:
        flow.close()
        raise


def noise_png(path, seed, width=1024, height=1024, alpha=False):
    """A deterministic, incompressible test raster (its PNG exceeds the 2.5 MB transport budget at 1024 x 1024)."""
    import numpy as np
    from PIL import Image
    path.parent.mkdir(parents=True, exist_ok=True)
    pixels = np.random.RandomState(seed).randint(0, 256, (height, width, 4 if alpha else 3)).astype(np.uint8)
    Image.fromarray(pixels).save(path)


def noise_boards(piece, stage, attempt, seeds, size=(1024, 1024)):
    def action(root):
        with patch.object(run, 'ROOT', root):
            out = run.Production(str(root / CREATURE)).attempt_dir(piece, stage, attempt)
        for index, seed in enumerate(seeds):
            noise_png(out / f'review/board-{index}.png', seed, *size)
    return action


def context_files(root):
    """Coordinator context evidence with an RGBA raster over the transport budget and an EXIF-rotated progressive JPEG:
    the JPEG is verified by run.py's own load_context_images, both go through the transport proxies."""
    import numpy as np
    from PIL import Image
    creature = root / CREATURE
    noise_png(creature / 'Docs/context-big.png', 31, alpha=True)
    ramp = np.zeros((240, 320, 3), np.uint8)
    ramp[..., 0] = np.linspace(0, 255, 320, dtype=np.uint8)[None, :]
    ramp[..., 1] = np.linspace(0, 255, 240, dtype=np.uint8)[:, None]
    exif = Image.Exif()
    exif[0x0112] = 6   # rotate 90 degrees on display: exif_transpose turns the proxy
    Image.fromarray(ramp).save(creature / 'Docs/context.jpg', 'JPEG', quality=90, progressive=True, exif=exif)
    items = [{'path': name, 'sha256': hashlib.sha256((creature / name).read_bytes()).hexdigest(), 'label': label}
             for name, label in (('Docs/context-big.png', 'oversized RGBA diagnostic'), ('Docs/context.jpg', 'rotated JPEG diagnostic'))]
    (creature / 'Docs/context.json').write_text(json.dumps({'note': 'cavity bake diagnosed', 'images': items}))


def view_package(case, version, back=None):
    """Three views NAME-v<version> of one body and their package; back: (left, right) columns of another back view."""
    import numpy as np
    from PIL import Image
    package = {'schema': 'reference-package-v1', 'canonical': 'Concept/front.png', 'equipped': {'front': 'Concept/front.png'},
               'anatomy': {}, 'details': {}, 'pieces': {}, 'contract': 'Concept/contract.json'}
    for index, name in enumerate(('front', 'back', 'side'), 1):
        path = f'Concept/view-{name}-v{version}.png'
        test_run.image(case.creature / path, (index * 20, version, 0))
        if name == 'back' and back:
            picture = np.full((60, 60, 3), (index * 20, version, 0), np.uint8)
            picture[15:45, back[0]:back[1]] = 200
            Image.fromarray(picture).save(case.creature / path)
        package['anatomy'][name] = path
    for index, name in enumerate(('face', 'hand_front', 'hand_back'), 6):
        package['details'][name] = f'Concept/details-{name}.png'
        test_run.image(case.creature / package['details'][name], (index * 20, 0, 0))
    (case.creature / 'Concept/contract.json').write_text(json.dumps({'height_m': 1.8, 'construction': 'Test construction contract'}))
    return package


def no_yes(flow, command, call, quote, *rest):
    """A gate that is ready stays closed on the owner's words without an answer, with a no, and without the question."""
    question, only = YES['question'], 'BLOCKED: only a clear yes'
    flow.step(f'{command} without an answer', lambda p: call(p), command, '--quote', quote, *rest, expect=only)
    flow.step(f'{command} with a no', lambda p: call(p, answer='no', question=question), command, '--quote', quote, '--answer', 'no',
              '--question', question, *rest, expect=only)
    flow.step(f'{command} without the question', lambda p: call(p, answer='yes'), command, '--quote', quote, '--answer', 'yes', *rest,
              expect='BLOCKED: name the question')


def flow_owner_yes(exe):
    """what is no yes of the owner to these pictures: no answer, a no, a question, no question named, views of two bodies,
    the same yes for other pictures, a newer version beside the approved one; and the owner's no opens the gate again."""
    def prepare(case):
        line = {'type': 'user', 'message': {'content': 'is this picture ready to go on?'}}
        (Path(transcripts()) / 'question.jsonl').write_text(json.dumps(line), encoding='utf8')
        run.init(str(case.creature), 'humanoid', ['00-Body:body:G_Body', 'Eyes:separate_part:G_Eyes'], ['canonical=Concept/front.png'])
        for name, package in (('two-bodies', view_package(case, 9, back=(2, 58))), ('other', view_package(case, 3)), ('first', view_package(case, 1))):
            (case.creature / f'Concept/{name}.json').write_text(json.dumps(package))
        for name in ('front', 'back', 'side'):   # only the test of a newer version has one beside it
            (case.creature / f'Concept/view-{name}-v3.png').rename(case.creature / f'Concept/other-{name}-v3.png')
            (case.creature / f'Concept/view-{name}-v9.png').rename(case.creature / f'Concept/two-{name}-v9.png')
        for name, stem in (('two-bodies', 'two'), ('other', 'other')):
            path = case.creature / f'Concept/{name}.json'
            path.write_text(path.read_text().replace('Concept/view-', f'Concept/{stem}-'))
    flow = Flow(exe, 'owner-yes', prepare)
    first, other, two = 'Concept/first.json', 'Concept/other.json', 'Concept/two-bodies.json'
    only = 'BLOCKED: only a clear yes'
    try:
        def references(label, manifest, quote, answer, question, expect):
            args = (['--quote', quote] if quote else []) + (['--answer', answer] if answer else []) + (['--question', question] if question else [])
            flow.step(label, lambda p: p.references(manifest, quote, answer=answer, question=question), 'references', '--manifest', manifest, *args, expect=expect)
        question = YES['question']
        flow.refuse('--answer perhaps refused', 'references', '--manifest', first, '--quote', ACCEPT_QUOTE, '--answer', 'perhaps')
        flow.refuse('the panel form with a question refused', 'references', '--manifest', first, '--question', question)
        flow.refuse('accept --panel with --answer refused', 'accept', '--panel', '--answer', 'yes')
        references('a no before any yes', first, ACCEPT_QUOTE, 'no', None, 'BLOCKED: the references gate is not passed')
        references('views of two bodies', two, ACCEPT_QUOTE, 'yes', question, 'BLOCKED: the views do not show one body')
        flow.step('views of two bodies, panel', lambda p: p.references(two), 'references', '--manifest', two,
                  expect='BLOCKED: the views do not show one body')
        references('no answer', first, ACCEPT_QUOTE, None, question, only)
        references('a question of the owner', first, 'is this picture ready to go on?', 'yes', question, only)
        references('no question named', first, ACCEPT_QUOTE, 'yes', None, 'BLOCKED: name the question')
        references('a question of two words', first, ACCEPT_QUOTE, 'yes', '  this  one ', 'BLOCKED: name the question')
        references('a clear yes', first, ACCEPT_QUOTE, 'yes', question, 'REFERENCES AUTHORIZED BY OWNER')
        references('the same yes for other pictures', other, ACCEPT_QUOTE, 'yes', question, 'BLOCKED: that yes was said about other pictures')
        no_yes(flow, 'decide', lambda p, **k: p.decide(QUOTE, attempts=1, **k), QUOTE, '--attempts', 1)
        flow.step('continue without an answer', lambda p: p.accept(ACCEPT_QUOTE, continue_with_deviations=True), 'accept',
                  '--continue-with-deviations', '--quote', ACCEPT_QUOTE, expect=only)
        flow.both(lambda root: test_run.image(root / CREATURE / 'Concept/view-back-v02.png'))
        flow.step('a newer version beside the approved one', lambda p: p.open_next(), 'next',
                  expect='BLOCKED: references prerequisite: the owner said yes to view-back-v1.png; view-back-v02.png is newer')
        flow.both(lambda root: (root / CREATURE / 'Concept/view-back-v02.png').unlink())
        references('a no without words', first, None, 'no', None, 'BLOCKED: that quote is not in the owner')
        references('invented no', first, 'an invented refusal of it', 'no', None, 'BLOCKED: that quote is not in the owner')
        references('the owner says no', first, QUOTE, 'no', None, 'REFERENCES OPEN AGAIN')
        flow.step('next after the no', lambda p: p.open_next(), 'next', expect='BLOCKED: references prerequisite')
        references('a second no', first, QUOTE, 'no', question, 'BLOCKED: the references gate is not passed')
        return flow
    except Exception:
        flow.close()
        raise


def flow_mount_rider(exe):
    """a mount (its folder lies in Mounts) needs the picture of it saddled with the rider, for the owner and the panel."""
    creature = 'Creatures/Mounts/Mule'

    def prepare(case):
        (case.dir / 'Creatures/Mounts').mkdir(parents=True)
        case.creature = case.creature.rename(case.dir / creature)
        run.init(str(case.creature), 'humanoid', ['00-Body:body:G_Body', 'Eyes:separate_part:G_Eyes'], ['canonical=Concept/front.png'])
        package = view_package(case, 1)
        (case.creature / 'Concept/bare.json').write_text(json.dumps(package))
        package['equipped']['mounted'] = 'Concept/mounted.png'
        test_run.image(case.creature / 'Concept/mounted.png', (7, 7, 7))
        (case.creature / 'Concept/ridden.json').write_text(json.dumps(package))
    with patch.dict(globals(), CREATURE=creature, LOG=creature + '/Project/production.json'):
        flow = Flow(exe, 'mount-rider', prepare)
        try:
            for label, quote, yes, args in (('owner', [ACCEPT_QUOTE], YES, ['--quote', ACCEPT_QUOTE, *YES_ARGS]), ('panel', [], {}, [])):
                flow.step(f'a mount without its rider, {label}', lambda p: p.references('Concept/bare.json', *quote, **yes), 'references',
                          '--manifest', 'Concept/bare.json', *args, expect='BLOCKED: a mount is approved with its saddle')
            flow.step('a mount with its rider', lambda p: p.references('Concept/ridden.json', ACCEPT_QUOTE, **YES), 'references',
                      '--manifest', 'Concept/ridden.json', '--quote', ACCEPT_QUOTE, *YES_ARGS, expect='REFERENCES AUTHORIZED BY OWNER')
            return flow
        except Exception:
            flow.close()
            raise


def flow_transport(exe):
    """review images over the 2.5 MB raw budget go as run.py's 1024 px JPEG proxies (made by run.py's own code in the
    native image helper), a budget decision's JPEG and oversized context images too; proxies still over the budget are
    refused alike, with the same transport files."""
    def prepare(case):
        case.recipe['kinds']['body']['stages'][2]['review']['images'] = ['ref:canonical', 'output:board']
        case.write_recipe()
        case.init()
    flow = Flow(exe, 'transport', prepare)
    try:
        for label, expect in (('high', 'PASSED'), ('low a1', 'FAILED'), ('low a2', 'PASSED'), ('paint', 'OPEN')):
            flow.step('next ' + label, lambda p: p.open_next(), 'next', expect=expect)
        flow.both(noise_boards('00-Body', 'paint', 1, [11], size=(1300, 1000)))
        flow.step('submit', lambda p: p.submit(), 'submit', expect='PASSED')
        with patch.dict(os.environ, REVIEW_VERDICT='{"pass": false, "differences": ["1. cavities are flat"]}'):
            flow.step('review through proxies, fail 1', lambda p: p.review(), 'review', expect='REVIEW FAILED')

        def transported(events, action, count):
            started = [e for e in events if e['action'] == action and (e['data'].get('transport') or {}).get('schema') == 'stage-review-transport-v1']
            return started and len(started[-1]['data']['transport']['mapping']) == count
        flow.expect_events('review_started records 2 transport proxies', lambda events: transported(events, 'review_started', 2))
        flow.step('next paint a2', lambda p: p.open_next(), 'next', expect='OPEN 00-Body/paint attempt 2')
        flow.both(noise_boards('00-Body', 'paint', 2, [12]))
        flow.step('submit a2', lambda p: p.submit(), 'submit', expect='PASSED')
        with patch.dict(os.environ, REVIEW_VERDICT='{"pass": false, "differences": ["1. cavities are flat"]}'):
            flow.step('review through proxies, fail 2', lambda p: p.review(), 'review', expect='REVIEW FAILED')
        flow.both(context_files)
        flow.step('decide --panel with JPEG and oversized context', lambda p: p.decide(attempts=1, panel=True, context_evidence='Docs/context.json'),
                  'decide', '--panel', '--attempts', 1, '--context-evidence', 'Docs/context.json', expect='DECISION recorded')
        flow.expect_events('the decision panel records 2 context proxies', lambda events: transported(events, 'panel_started', 2))
        flow.step('next paint a3', lambda p: p.open_next(), 'next', expect='OPEN 00-Body/paint attempt 3')
        flow.both(noise_boards('00-Body', 'paint', 3, [13, 14, 15, 16]))
        flow.step('submit a3', lambda p: p.submit(), 'submit', expect='PASSED')
        flow.step('review over the transport budget', lambda p: p.review(), 'review', expect='BLOCKED: stage review images exceed')
        mapping = flow.native / CREATURE / 'Project/00-Body/Stages/03-paint/a3/review-1/transport/mapping.json'
        flow.steps.append({'step': 'refused transport keeps run.py mapping and 5 proxies',
                           'problems': [] if mapping.is_file() and len(list(mapping.parent.glob('*.jpg'))) == 5 else ['missing']})
        return flow
    except Exception:
        flow.close()
        raise


REFERENCES = 'Concept/reference-package.json'


def flow_references_panel(exe):
    """the fixed reference panel natively: run.py's labelled proxies (image helper), canonical-anchored batches, the
    per-pair evidence; a PASS without evidence and a failing vote fail alike; a changed package passes again and reopens
    the stages it reaches."""
    def prepare(case):
        run.init(str(case.creature), 'humanoid', ['00-Body:body:G_Body', 'Eyes:separate_part:G_Eyes'], ['canonical=Concept/front.png'])
        package = {'schema': 'reference-package-v1', 'canonical': 'Concept/front.png',
                   'equipped': {'front': 'Concept/front.png'}, 'anatomy': {}, 'details': {}, 'pieces': {},
                   'contract': 'Concept/contract.json'}
        for index, name in enumerate(('front', 'back', 'side'), 1):
            test_run.image(case.creature / f'Concept/anatomy-{name}.png', (index * 20, 0, 0))
            package['anatomy'][name] = f'Concept/anatomy-{name}.png'
        for seed, name in enumerate(('face', 'hand_front', 'hand_back', 'extra'), 41):   # four ~0.8 MB proxies: two batches
            noise_png(case.creature / f'Concept/details-{name}.png', seed)
            package['details'][name] = f'Concept/details-{name}.png'
        (case.creature / 'Concept/contract.json').write_text(json.dumps({'height_m': 1.8, 'construction': 'Test construction contract'}))
        (case.creature / REFERENCES).write_text(json.dumps(package))
    flow = Flow(exe, 'references-panel', prepare)
    try:
        flow.refuse('references panel with --transcripts refused', 'references', '--manifest', REFERENCES, '--transcripts', transcripts())
        flow.step('next before references', lambda p: p.open_next(), 'next')
        with patch.dict(os.environ, REFERENCE_RAW_VERDICT='1'):
            flow.step('references PASS without evidence', lambda p: p.references(REFERENCES), 'references', '--manifest', REFERENCES,
                      expect='REFERENCES FAILED')
        with patch.dict(os.environ, REVIEW_VERDICT='{"pass": false, "differences": ["the hands are fused"]}'):
            flow.step('references failing vote', lambda p: p.references(REFERENCES), 'references', '--manifest', REFERENCES,
                      expect='REFERENCES FAILED')
        flow.step('references panel', lambda p: p.references(REFERENCES), 'references', '--manifest', REFERENCES, expect='REFERENCES PASSED')
        flow.expect_events('the references event records 9 proxies in 2 canonical-anchored batches', lambda events: (
            lambda proxies: len(proxies['mapping']) == 9 and len(proxies['batches']) == 2 and
            all(b['labels'][0] == 'canonical' for b in proxies['batches']))(
            [e for e in events if e['action'] == 'references'][-1]['data']['review_proxies']))
        flow.step('next high', lambda p: p.open_next(), 'next', expect='PASSED 00-Body/high')
        flow.both(lambda root: noise_png(root / CREATURE / 'Concept/details-face.png', 51))
        flow.step('references changed package', lambda p: p.references(REFERENCES), 'references', '--manifest', REFERENCES,
                  expect='REFERENCES PASSED')
        flow.step('next high reopened', lambda p: p.open_next(), 'next')
        return flow
    except Exception:
        flow.close()
        raise


def flow_panel_resume(exe):
    """the panel's bounded block resumption (reconstruction.resume) natively, a time grant: unanimous available votes
    (owner: time extensions need unanimity); a missing context record or id, a 2/3 majority, a repeated id and an
    unchanged diagnosis are refused alike."""
    times = {}

    def prepare(case):
        times['start'], times['end'], _ = make_fixtures.panel_resume_setup(case, ['a/one', 'b/two.1', 'c/three'])
    flow = Flow(exe, 'panel-resume', prepare)
    try:
        start, end = times['start'], times['end']
        flow.utc = start + timedelta(minutes=1)
        context = 'Temp/coordination/resume.json'
        window = ['--panel', '--started', start.isoformat(), '--deadline', end.isoformat()]
        for stage in make_fixtures.RESUME_STAGES:
            window += ['--stage', stage]

        def resume(block_id, evidence=context):
            return lambda p: run.reconstruction.resume(p, start.isoformat(), end.isoformat(), make_fixtures.RESUME_STAGES, block_id,
                                                       evidence, run)
        flow.refuse('resume-block --panel with --quote refused', 'resume-block', *window, '--id', 'grant-1', '--quote', QUOTE)
        flow.step('resume-block --panel without context', resume('grant-1', None), 'resume-block', *window, '--id', 'grant-1')
        flow.step('resume-block --panel without id', resume(None), 'resume-block', *window, '--context-evidence', context)
        yes, no = '{"pass": true, "differences": []}', '{"pass": false, "differences": ["same method"]}'
        majority = json.dumps({'a/one': yes, 'b/two.1': yes, 'c/three': no})
        with patch.dict(os.environ, REVIEW_BY_MODEL=majority, REVIEW_CROSS_BY_MODEL=majority):
            flow.step('resume-block --panel 2/3 majority refused', resume('grant-1'), 'resume-block', *window, '--id', 'grant-1',
                      '--context-evidence', context, expect='DECISION REFUSED')
        flow.step('resume-block --panel unanimous', resume('grant-1'), 'resume-block', *window, '--id', 'grant-1',
                  '--context-evidence', context, expect='BLOCK RESUMED BY PANEL grant-1')
        flow.step('resume-block --panel id again', resume('grant-1'), 'resume-block', *window, '--id', 'grant-1',
                  '--context-evidence', context)
        flow.step('resume-block --panel same diagnosis', resume('grant-2'), 'resume-block', *window, '--id', 'grant-2',
                  '--context-evidence', context)
        flow.step('next head resumed', lambda p: p.open_next('03-Head'), 'next', '--piece', '03-Head')
        return flow
    except Exception:
        flow.close()
        raise


def flow_format_window(exe):
    """the owner's review format window: a structurally incomplete PASS, the stage box expired, then one quoted
    completion inside an active UTC window of at most ten minutes; an 11-minute window, an invented quote, a partial
    request, malformed timestamps and a second use of the quote are refused alike."""
    flow = Flow(exe, 'format-window', lambda case: case.init())
    try:
        for label, expect in (('high', 'PASSED'), ('low a1', 'FAILED'), ('low a2', 'PASSED'), ('paint', 'OPEN')):
            flow.step('next ' + label, lambda p: p.open_next(), 'next', expect=expect)
        flow.both(write_board('00-Body', 'paint', 1))
        flow.step('submit', lambda p: p.submit(), 'submit', expect='PASSED')
        with patch.dict(os.environ, STAGE_RAW_VERDICT='1'):
            flow.step('review structurally incomplete', lambda p: p.review(), 'review', expect='REVIEW NOT COMPLETED')
        flow.utc = flow.utc + timedelta(days=1)
        start = flow.utc.isoformat()

        def until(minutes):
            return (flow.utc + timedelta(minutes=minutes)).isoformat()

        def window(quote, begin, end):
            return lambda p: p.review(None, quote, begin, end)
        flow.step('review after the box', lambda p: p.review(), 'review')
        flow.step('format window of 11 minutes', window(QUOTE, start, until(11)), 'review', '--quote', QUOTE, '--started', start,
                  '--deadline', until(11))
        flow.step('format window invented quote', window('invented approval', start, until(10)), 'review', '--quote', 'invented approval',
                  '--started', start, '--deadline', until(10))
        flow.step('format window without deadline', window(QUOTE, start, None), 'review', '--quote', QUOTE, '--started', start)
        flow.step('format window malformed start', window(QUOTE, 'yesterday', until(10)), 'review', '--quote', QUOTE, '--started',
                  'yesterday', '--deadline', until(10))
        flow.step('format window', window(QUOTE, start, until(10)), 'review', '--quote', QUOTE, '--started', start, '--deadline', until(10),
                  expect='REVIEW PASSED')
        flow.step('format window again', window(QUOTE, start, until(10)), 'review', '--quote', QUOTE, '--started', start,
                  '--deadline', until(10))
        return flow
    except Exception:
        flow.close()
        raise


def reopen_context(root):
    """A coordinator record for a panel reopen with one JPEG (verified by run.py's own load_context_images)."""
    import numpy as np
    from PIL import Image
    creature = root / CREATURE
    (creature / 'Docs').mkdir(parents=True, exist_ok=True)
    Image.fromarray(np.full((64, 96, 3), (90, 40, 20), np.uint8)).save(creature / 'Docs/reopen.jpg', 'JPEG', quality=90)
    image = {'path': 'Docs/reopen.jpg', 'sha256': hashlib.sha256((creature / 'Docs/reopen.jpg').read_bytes()).hexdigest(),
             'label': 'failed silhouette check'}
    (creature / 'Docs/reopen.json').write_text(json.dumps({'failed_checks': ['silhouette'], 'technique': 'regenerate the source',
                                                           'images': [image]}))


def flow_panel_reopen(exe):
    """a done stage reopened by the panel on the coordinator's record (its JPEG verified by run.py's own code): no
    authority, a missing record and a stage not done are refused alike, a failing panel refuses the reopen, a passing
    one reopens the stage and the next attempt runs."""
    flow = Flow(exe, 'panel-reopen', lambda case: case.init())
    try:
        flow.step('next high', lambda p: p.open_next(), 'next', expect='PASSED 00-Body/high')
        flow.step('reopen without authority', lambda p: p.reopen('00-Body', 'high'), 'reopen', '--piece', '00-Body', '--stage', 'high')
        flow.step('reopen --panel without context', lambda p: p.reopen('00-Body', 'high', panel=True), 'reopen', '--piece', '00-Body',
                  '--stage', 'high', '--panel')
        flow.both(reopen_context)
        flow.step('reopen --panel stage not done', lambda p: p.reopen('00-Body', 'paint', panel=True, context_evidence='Docs/reopen.json'),
                  'reopen', '--piece', '00-Body', '--stage', 'paint', '--panel', '--context-evidence', 'Docs/reopen.json')
        with patch.dict(os.environ, REVIEW_VERDICT='{"pass": false, "differences": ["the defect is not shown"]}'):
            flow.step('reopen --panel refused', lambda p: p.reopen('00-Body', 'high', panel=True, context_evidence='Docs/reopen.json'),
                      'reopen', '--piece', '00-Body', '--stage', 'high', '--panel', '--context-evidence', 'Docs/reopen.json',
                      expect='REOPEN REFUSED by the panel')
        flow.step('reopen --panel', lambda p: p.reopen('00-Body', 'high', panel=True, context_evidence='Docs/reopen.json'),
                  'reopen', '--piece', '00-Body', '--stage', 'high', '--panel', '--context-evidence', 'Docs/reopen.json',
                  expect='REOPENED by the panel')
        flow.step('next high again', lambda p: p.open_next(), 'next', expect='PASSED 00-Body/high attempt 2')
        return flow
    except Exception:
        flow.close()
        raise


def stand_in_count(exe, case):
    """Pipeline/qa/construction_counts.py of the copy of the project: takes two arguments, no more and no less, and lets the native test driver count."""
    script = Path(case.dir) / 'Pipeline/qa/construction_counts.py'
    script.parent.mkdir(parents=True)
    script.write_text(f'import subprocess, sys\nblend, out = sys.argv[1:]\nsys.exit(subprocess.run([{str(exe)!r}, "--count", blend, out]).returncode)\n')


def flow_count(exe):
    """construction counts through the guarded adapter: both runners start Pipeline/qa/construction_counts.py of their own
    copy of the project, with the file and the place of the result and nothing else; here it is a stand-in, since the
    .blend files of these fixtures hold text. No attempt, the counts of the latest high and low blends, and a failing
    count, alike."""
    def prepare(case):
        stand_in_count(exe, case)
        case.init()
    flow = Flow(exe, 'count', prepare)

    def count(piece, stage):
        return lambda p: p.count(piece, stage)
    try:
        flow.step('count without an attempt', count('00-Body', 'high'), 'count', '--piece', '00-Body', '--stage', 'high')
        flow.step('count an unknown stage', count('00-Body', 'nose'), 'count', '--piece', '00-Body', '--stage', 'nose')
        flow.step('next high', lambda p: p.open_next(), 'next', expect='PASSED 00-Body/high')
        flow.step('count high', count('00-Body', 'high'), 'count', '--piece', '00-Body', '--stage', 'high', expect='COUNTED')
        flow.step('next low a1', lambda p: p.open_next(), 'next', expect='FAILED')
        flow.step('count low', count('00-Body', 'low_uv'), 'count', '--piece', '00-Body', '--stage', 'low_uv', expect='COUNTED')

        def broken(root):
            with patch.object(run, 'ROOT', root):
                out = run.Production(str(root / CREATURE)).attempt_dir('00-Body', 'high', 1)
            (out / 'high/Broken.blend').write_text('FAIL')
        flow.both(broken)
        flow.step('count a failing blend', count('00-Body', 'high'), 'count', '--piece', '00-Body', '--stage', 'high')
        return flow
    except Exception:
        flow.close()
        raise


LOW_AFTER_FIT = [{'id': 'low_uv', 'mode': 'missing', 'time_box_h': 1, 'build': 'part low', 'outputs': {}}]
ADOPTION_REASON = ['recipe changed for this stage or an earlier one']


def flow_restore_assembly(exe):
    """test_adoption_after_checkpoint_prerequisites_keeps_assembly: an assembled-high invalidation an older rule made
    for an adoption that changed only a stage after the prerequisites is restored once (history kept), then refused."""
    def prepare(case):
        case.assembled_recipe(after_fit=LOW_AFTER_FIT)
        case.pass_assembled()
        case.recipe['kinds']['separate_part']['stages'][-1] = {'id': 'low_uv', 'mode': 'missing', 'time_box_h': 1.5,
                                                               'build': 'part low, route fixed', 'outputs': {}}
        case.write_recipe()
        case.prod().decide(None, panel=True, adopt_recipe=True)
        case.prod().append('invalidated', 'Assembly', 'assembled_high', reason=ADOPTION_REASON)
    flow = Flow(exe, 'restore-assembly', prepare)
    try:
        flow.step('restore-assembly', lambda p: p.restore_assembly(), 'restore-assembly', expect='RESTORED Assembly/assembled_high')
        flow.step('restore-assembly again', lambda p: p.restore_assembly(), 'restore-assembly')
        flow.step('next Eyes after the restore', lambda p: p.open_next('Eyes'), 'next', '--piece', 'Eyes')
        return flow
    except Exception:
        flow.close()
        raise


def flow_restore_reopen(exe):
    """an assembled-high invalidation an older rule made for an owner reopen: of a stage after the prerequisite it is
    restored; of the prerequisite itself it is refused."""
    def prepare(case):
        case.assembled_recipe(after_fit=LOW_AFTER_FIT)
        case.pass_assembled()
        case.prod().append('invalidated', 'Assembly', 'assembled_high', by='owner', quote=test_run.OWNER[1],
                           reason=['owner reopened Eyes/fit for a redo'])
    flow = Flow(exe, 'restore-reopen', prepare)
    try:
        flow.step('restore-assembly after a fit reopen', lambda p: p.restore_assembly(), 'restore-assembly')
        flow.step('restore-adoption without an adoption to restore', lambda p: p.restore_adoption(), 'restore-adoption')
        return flow
    except Exception:
        flow.close()
        raise


def flow_restore_reopen_after(exe):
    def prepare(case):
        case.assembled_recipe(after_fit=LOW_AFTER_FIT)
        case.pass_assembled()
        case.prod().append('invalidated', 'Assembly', 'assembled_high', by='panel', reason=['panel reopened Eyes/low_uv for a redo'])
    flow = Flow(exe, 'restore-reopen-after', prepare)
    try:
        flow.step('restore-assembly after a low_uv reopen', lambda p: p.restore_assembly(), 'restore-assembly',
                  expect='RESTORED Assembly/assembled_high: the reopen of Eyes/low_uv')
        return flow
    except Exception:
        flow.close()
        raise


def flow_restore_adoption(exe):
    """test_slice_change_without_lane_dependency_keeps_other_pieces_and_restore: an old-rule invalidation of a part
    stage the latest adoption did not change is restored once; a second call finds nothing."""
    def prepare(case):
        case.through_paint_recipe()
        case.recipe['lanes']['requires'] = {}
        case.write_recipe()
        case.init()
        case.recipe['owner_pre_slice_through'] = {'separate_part': 'paint'}
        case.write_recipe()
        case.prod().decide(test_run.OWNER[0], adopt_recipe=True, **YES)
        case.prod().open_next('Eyes')
        case.prod().review('Eyes')
        case.recipe['kinds']['body']['stages'][-1]['build'] = 'a ROM tool, route fixed'
        case.write_recipe()
        case.prod().decide(test_run.OWNER[2], adopt_recipe=True, **YES)
        case.prod().append('invalidated', 'Eyes', 'source', reason=ADOPTION_REASON)
    flow = Flow(exe, 'restore-adoption', prepare)
    try:
        flow.step('restore-adoption', lambda p: p.restore_adoption(), 'restore-adoption', expect='RESTORED Eyes/source')
        flow.step('restore-adoption again', lambda p: p.restore_adoption(), 'restore-adoption', expect='RESTORED no part stage')
        return flow
    except Exception:
        flow.close()
        raise


def flow_restart(exe):
    """the owner's restart under the exclusive lease: an invented quote is refused, the whole Project/ (with the native
    writer's record) moves to Archive/Project-restart-<utc>/ with restart.json, a second restart finds no log."""
    flow = Flow(exe, 'restart', lambda case: case.init())
    try:
        flow.step('restart invented quote', lambda p: run.restart(str(flow.legacy / CREATURE), 'invented words'), 'restart',
                  '--quote', 'invented words', production=False)
        flow.step('restart', lambda p: run.restart(str(flow.legacy / CREATURE), QUOTE), 'restart', '--quote', QUOTE,
                  expect='RESTARTED Creatures/Undead/Ghoul', production=False)
        flow.step('restart again', lambda p: run.restart(str(flow.legacy / CREATURE), QUOTE), 'restart', '--quote', QUOTE,
                  production=False)
        flow.step('next after the restart', lambda p: p.open_next(), 'next')
        return flow
    except Exception:
        flow.close()
        raise


def flow_equipment(exe):
    """the owner's equipment extension (equipment_scope.extend) natively: no owner words and a candidate that changes an
    existing stage are refused alike; the extension adds the saddle with an assembled-high checkpoint scoped to it; the
    additive expanded references keep the body's evidence; the creature's lanes and the saddle's source move side by
    side and the saddle's later stages wait for its checkpoint."""
    def prepare(case):
        case.recipe['required_pieces'] = {}
        case.write_recipe()
        case.init(pieces=('00-Body:body:G_Body',))
        case.prod().open_next('00-Body')
        path = make_fixtures.equipment_candidate(case)
        bad = json.loads(path.read_text())
        bad['kinds']['body']['stages'][0]['time_box_h'] = 9
        (case.recipes / 'equipment-bad.json').write_text(json.dumps(bad))
        make_fixtures.equipment_package(case)
    flow = Flow(exe, 'equipment', prepare)

    def extend(recipe, quote):
        def call(p):
            with patch.object(run, 'RECIPES', flow.legacy / 'recipes'):
                return run.equipment_scope.extend(p, recipe, ['Saddle:hard_part:Leather,Metal'], (), quote)
        return call
    try:
        common = ['--recipes', 'recipes', '--piece', 'Saddle:hard_part:Leather,Metal']
        flow.refuse('extend-equipment without --recipes', 'extend-equipment', '--recipe', 'recipes/equipment.json', '--piece',
                    'Saddle:hard_part:Leather,Metal', '--quote', test_run.OWNER[2])
        flow.step('extend-equipment invented quote', extend('recipes/equipment.json', 'invented words'), 'extend-equipment',
                  '--recipe', 'recipes/equipment.json', *common, '--quote', 'invented words')
        flow.step('extend-equipment changed stage', extend('recipes/equipment-bad.json', test_run.OWNER[2]), 'extend-equipment',
                  '--recipe', 'recipes/equipment-bad.json', *common, '--quote', test_run.OWNER[2])
        flow.step('extend-equipment', extend('recipes/equipment.json', test_run.OWNER[2]), 'extend-equipment', '--recipe',
                  'recipes/equipment.json', *common, '--quote', test_run.OWNER[2], expect='EQUIPMENT SCOPE EXTENDED')
        flow.step('next Saddle before references', lambda p: p.open_next('Saddle'), 'next', '--piece', 'Saddle')
        flow.step('references additive', lambda p: p.references('Concept/equipment-package.json', test_run.OWNER[2], **YES), 'references',
                  '--manifest', 'Concept/equipment-package.json', '--quote', test_run.OWNER[2], *YES_ARGS, expect='REFERENCES AUTHORIZED BY OWNER')
        flow.step('next 00-Body beside the equipment', lambda p: p.open_next('00-Body'), 'next', '--piece', '00-Body')
        flow.step('next Saddle source (missing tool)', lambda p: p.open_next('Saddle'), 'next', '--piece', 'Saddle')
        flow.step('can Saddle low_uv before its checkpoint', lambda p: p.can('Saddle', 'low_uv'), 'can', '--piece', 'Saddle',
                  '--stage', 'low_uv')
        return flow
    except Exception:
        flow.close()
        raise


def png16(path, seed, width=48, height=40):
    """A 16-bit RGB PNG (PIL reads it, the native decoder refuses it), written with zlib."""
    import struct
    import zlib
    import numpy as np
    pixels = np.random.RandomState(seed).randint(0, 65536, (height, width, 3)).astype('>u2')
    raw = b''.join(b'\x00' + pixels[y].tobytes() for y in range(height))

    def chunk(kind, body):
        return struct.pack('>I', len(body)) + kind + body + struct.pack('>I', zlib.crc32(kind + body) & 0xffffffff)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 16, 2, 0, 0, 0)) +
                     chunk(b'IDAT', zlib.compress(raw)) + chunk(b'IEND', b''))


def flow_references_formats(exe):
    """reference packages with a JPEG and a 16-bit PNG view: run.py's own reference_gate.validate (PIL) in the image
    helper decides, for the owner's authorization and for the panel (whose proxies convert both); a truncated JPEG, a
    truncated 8-bit PNG (the native decoder hands it to the helper) and a .jpg that is no image are refused alike with
    run.py's own PIL errors, nothing written."""
    def prepare(case):
        from PIL import Image
        import numpy as np
        run.init(str(case.creature), 'humanoid', ['00-Body:body:G_Body', 'Eyes:separate_part:G_Eyes'], ['canonical=Concept/front.png'])
        package = {'schema': 'reference-package-v1', 'canonical': 'Concept/front.png', 'equipped': {'front': 'Concept/front.png'},
                   'anatomy': {}, 'details': {}, 'pieces': {}, 'contract': 'Concept/contract.json'}
        for index, name in enumerate(('front', 'back', 'side'), 1):
            test_run.image(case.creature / f'Concept/anatomy-{name}.png', (index * 20, 0, 0))
            package['anatomy'][name] = f'Concept/anatomy-{name}.png'
        ramp = np.zeros((60, 80, 3), np.uint8)
        ramp[..., 2] = np.linspace(0, 255, 80, dtype=np.uint8)[None, :]
        Image.fromarray(ramp).save(case.creature / 'Concept/details-face.jpg', 'JPEG', quality=92)
        png16(case.creature / 'Concept/details-hand_front.png', 3)
        test_run.image(case.creature / 'Concept/details-hand_back.png', (0, 90, 0))
        package['details'] = {'face': 'Concept/details-face.jpg', 'hand_front': 'Concept/details-hand_front.png',
                              'hand_back': 'Concept/details-hand_back.png'}
        (case.creature / 'Concept/contract.json').write_text(json.dumps({'height_m': 1.8, 'construction': 'Test construction contract'}))
        (case.creature / REFERENCES).write_text(json.dumps(package))
        duplicate = dict(package, details=dict(package['details'], hand_back='Concept/details-hand_front.png'))
        (case.creature / 'Concept/duplicate-package.json').write_text(json.dumps(duplicate))
        # corrupt rasters (panel condition for E7): run.py's own PIL refusals, the same on both sides
        jpeg = (case.creature / 'Concept/details-face.jpg').read_bytes()
        (case.creature / 'Concept/corrupt-face.jpg').write_bytes(jpeg[:len(jpeg) // 2])
        Image.fromarray(ramp).save(case.creature / 'Concept/whole-hand.png')
        png = (case.creature / 'Concept/whole-hand.png').read_bytes()
        (case.creature / 'Concept/corrupt-hand.png').write_bytes(png[:len(png) // 2])
        (case.creature / 'Concept/not-an-image.jpg').write_bytes(b'not an image at all')
        for name, details in (('corrupt-jpeg', dict(package['details'], face='Concept/corrupt-face.jpg')),
                              ('corrupt-png', dict(package['details'], hand_back='Concept/corrupt-hand.png')),
                              ('not-an-image', dict(package['details'], face='Concept/not-an-image.jpg'))):
            (case.creature / f'Concept/{name}-package.json').write_text(json.dumps(dict(package, details=details)))
    flow = Flow(exe, 'references-formats', prepare)
    try:
        flow.step('references --quote truncated JPEG', lambda p: p.references('Concept/corrupt-jpeg-package.json', ACCEPT_QUOTE, **YES),
                  'references', '--manifest', 'Concept/corrupt-jpeg-package.json', '--quote', ACCEPT_QUOTE, *YES_ARGS, expect='INVALID')
        flow.step('references --quote truncated 8-bit PNG', lambda p: p.references('Concept/corrupt-png-package.json', ACCEPT_QUOTE, **YES),
                  'references', '--manifest', 'Concept/corrupt-png-package.json', '--quote', ACCEPT_QUOTE, *YES_ARGS, expect='INVALID')
        flow.step('references panel, a .jpg that is no image', lambda p: p.references('Concept/not-an-image-package.json'),
                  'references', '--manifest', 'Concept/not-an-image-package.json', expect='INVALID')
        flow.step('references duplicate 16-bit view', lambda p: p.references('Concept/duplicate-package.json', ACCEPT_QUOTE, **YES), 'references',
                  '--manifest', 'Concept/duplicate-package.json', '--quote', ACCEPT_QUOTE, *YES_ARGS)
        flow.step('references --quote JPEG and 16-bit', lambda p: p.references(REFERENCES, ACCEPT_QUOTE, **YES), 'references', '--manifest',
                  REFERENCES, '--quote', ACCEPT_QUOTE, *YES_ARGS, expect='REFERENCES AUTHORIZED BY OWNER')
        flow.step('references panel JPEG and 16-bit', lambda p: p.references(REFERENCES), 'references', '--manifest', REFERENCES,
                  expect='REFERENCES PASSED')
        flow.step('next high', lambda p: p.open_next(), 'next', expect='PASSED 00-Body/high')
        return flow
    except Exception:
        flow.close()
        raise


def npy_maps(attempt, flat):
    """Three registered normal maps as .npy: signed <f4, [0, 1] <f8 and |u1 (flat when asked: the gate fails)."""
    def action(root):
        import numpy as np
        with patch.object(run, 'ROOT', root):
            out = run.Production(str(root / CREATURE)).attempt_dir('00-Body', 'paint', attempt)
        (out / 'maps').mkdir(parents=True, exist_ok=True)
        rng = np.random.RandomState(attempt)
        np.save(out / 'maps/a.npy', rng.uniform(-1, 1, (24, 24, 3)).astype(np.float32))
        np.save(out / 'maps/b.npy', rng.uniform(0, 1, (24, 24, 3)))
        u1 = np.full((24, 24, 3), (128, 128, 255), np.uint8) if flat else rng.randint(0, 256, (24, 24, 3)).astype(np.uint8)
        np.save(out / 'maps/c.npy', u1)
    return action


def bad_maps(attempt, kind):
    """The attempt's maps replaced by one malformed .npy (run.py's numpy raises ValueError) or, for 'unsupported', by
    maps run.py still measures: a 2-D array, a complex array (cast with a warning) and a flat uint8 map."""
    def action(root):
        import numpy as np
        with patch.object(run, 'ROOT', root):
            maps = run.Production(str(root / CREATURE)).attempt_dir('00-Body', 'paint', attempt) / 'maps'
        maps.mkdir(parents=True, exist_ok=True)
        for old in maps.glob('*.npy'):
            old.unlink()
        if kind == 'not a .npy':
            (maps / 'a.npy').write_bytes(b'this is not a numpy file at all')
        elif kind == 'object array':
            np.save(maps / 'a.npy', np.array([{'a': 1}, None], dtype=object), allow_pickle=True)
        elif kind == 'text array':
            np.save(maps / 'a.npy', np.array([['abc', 'def', 'ghi']]))
        elif kind == 'truncated header':
            np.save(maps / 'whole.npy', np.zeros((4, 4, 3), np.float32))
            (maps / 'a.npy').write_bytes((maps / 'whole.npy').read_bytes()[:40])
            (maps / 'whole.npy').unlink()
        elif kind == 'empty array':
            np.save(maps / 'a.npy', np.zeros((0, 4, 3), np.float32))
        else:
            np.save(maps / 'a.npy', np.full((8, 8), 0.5, np.float64))
            np.save(maps / 'b.npy', np.full((4, 4, 3), 1 + 2j))
            np.save(maps / 'c.npy', np.full((24, 24, 3), (128, 128, 255), np.uint8))
    return action


def flow_npy_maps(exe):
    """the builtin normal_detail gate on .npy maps (signed float32, float64, uint8): run.py's own surface_detail_fraction
    (numpy) in the image helper gives the fractions the native gate records. Malformed maps (not a .npy, an object
    array, a text array, a truncated header, an empty array) are refused alike with run.py's own ValueError and nothing
    written; maps run.py measures although nothing makes them a normal map (2-D, complex, flat uint8) fail alike; a
    registered map changed afterwards invalidates the stage alike (panel conditions for E5: reject and invalidate)."""
    def prepare(case):
        paint = case.recipe['kinds']['body']['stages'][2]
        paint['outputs']['maps'] = 'maps/*.npy'
        paint['gates'] = [{'id': 'nd', 'builtin': 'normal_detail', 'maps': 'maps', 'min_fraction': 0.3}]
        case.write_recipe()
        case.init()
    flow = Flow(exe, 'npy-maps', prepare)

    def change_map(root):
        import numpy as np
        with patch.object(run, 'ROOT', root):
            out = run.Production(str(root / CREATURE)).attempt_dir('00-Body', 'paint', 2)
        np.save(out / 'maps/a.npy', np.zeros((24, 24, 3), np.float32))
    try:
        for label, expect in (('high', 'PASSED'), ('low a1', 'FAILED'), ('low a2', 'PASSED'), ('paint', 'OPEN')):
            flow.step('next ' + label, lambda p: p.open_next(), 'next', expect=expect)
        flow.both(write_board('00-Body', 'paint', 1))
        for kind in ('not a .npy', 'object array', 'text array', 'truncated header', 'empty array'):
            flow.both(bad_maps(1, kind))
            flow.step(f'submit with a map that is {kind}', lambda p: p.submit(), 'submit', expect='INVALID')
        flow.both(bad_maps(1, 'unsupported'))
        flow.step('submit with 2-D, complex and flat uint8 maps', lambda p: p.submit(), 'submit', expect='FAILED 00-Body/paint attempt 1')
        flow.step('next paint a2', lambda p: p.open_next(), 'next', expect='OPEN 00-Body/paint attempt 2')
        flow.both(write_board('00-Body', 'paint', 2))
        flow.both(npy_maps(2, flat=False))
        flow.step('submit with detailed maps', lambda p: p.submit(), 'submit', expect='PASSED 00-Body/paint attempt 2')
        flow.both(change_map)
        flow.step('next after a registered map changed', lambda p: p.open_next(), 'next')
        flow.expect_events('the changed map invalidated the paint stage', lambda events: any(
            e['action'] == 'invalidated' and e['stage'] == 'paint' for e in events))
        return flow
    except Exception:
        flow.close()
        raise


def pilot_files(root, piece='00-Body', stage='low_uv'):
    """Docs/analysis/pilots/: a pilot manifest for the current lane with a PNG and a JPEG (PIL verifies both)."""
    from PIL import Image
    import numpy as np
    folder = root / 'Docs/analysis/pilots'
    folder.mkdir(parents=True, exist_ok=True)
    test_run.image(folder / 'pilot-a.png', (200, 10, 10))
    Image.fromarray(np.full((20, 30, 3), (10, 200, 10), np.uint8)).save(folder / 'pilot-b.jpg', 'JPEG', quality=90)
    images = [{'path': f'Docs/analysis/pilots/{name}', 'sha256': hashlib.sha256((folder / name).read_bytes()).hexdigest(),
               'label': label, 'provenance': 'synthetic pilot for the parity harness'}
              for name, label in (('pilot-a.png', 'pilot render'), ('pilot-b.jpg', 'pilot close'))]
    for name, lane in (('m.json', (piece, stage)), ('other.json', (piece, 'paint'))):
        (folder / name).write_text(json.dumps({'schema': 'production-decision-pilot-v1', 'piece': lane[0], 'stage': lane[1], 'images': images}))


def flow_pilot_evidence(exe):
    """decide --adopt-recipe --panel --pilot-evidence: run.py's own load_pilot_evidence (PIL) in the image helper; a
    manifest of another stage and the owner form are refused alike; the adoption records the pilot evidence."""
    flow = Flow(exe, 'pilot-evidence', lambda case: case.init())
    try:
        flow.step('next high', lambda p: p.open_next(), 'next', expect='PASSED')
        flow.case.recipe['kinds']['body']['stages'][0]['argv'] += ['high/extra.txt']
        for root in (flow.legacy, flow.native):
            (root / 'recipes/humanoid.json').write_text(json.dumps(flow.case.recipe))
        flow.both(pilot_files)
        flow.step('adopt --quote with --pilot-evidence', lambda p: p.decide(test_run.OWNER[2], adopt_recipe=True,
                                                                             pilot_evidence='Docs/analysis/pilots/m.json', **YES),
                  'decide', '--adopt-recipe', '--quote', test_run.OWNER[2], *YES_ARGS, '--pilot-evidence', 'Docs/analysis/pilots/m.json')
        flow.step('adopt --panel pilot of another stage', lambda p: p.decide(adopt_recipe=True, panel=True,
                                                                              pilot_evidence='Docs/analysis/pilots/other.json'),
                  'decide', '--panel', '--adopt-recipe', '--pilot-evidence', 'Docs/analysis/pilots/other.json')
        flow.step('adopt --panel --pilot-evidence', lambda p: p.decide(adopt_recipe=True, panel=True, pilot_evidence='Docs/analysis/pilots/m.json'),
                  'decide', '--panel', '--adopt-recipe', '--pilot-evidence', 'Docs/analysis/pilots/m.json', expect='RECIPE ADOPTED by the panel')
        flow.expect_events('the adoption records the pilot evidence', lambda events: (
            [e for e in events if e['action'] == 'decision'][-1]['data'].get('pilot_evidence', {}).get('manifest') == 'Docs/analysis/pilots/m.json'))
        return flow
    except Exception:
        flow.close()
        raise


def flow_whole_character(exe):
    """root seq 2105: a whole-character recipe with an explicit empty reference_details requires no detail views (the
    humanoid set applies only when the key is absent or null): references, the preflight of next and count pass alike."""
    def prepare(case):
        stand_in_count(exe, case)
        case.recipe['reference_details'] = []
        case.recipe['reference_whole_character'] = True
        case.write_recipe()
        run.init(str(case.creature), 'humanoid', ['00-Body:body:G_Body', 'Eyes:separate_part:G_Eyes'], ['canonical=Concept/front.png'])
        package = {'schema': 'reference-package-v1', 'canonical': 'Concept/front.png', 'equipped': {'front': 'Concept/front.png'},
                   'anatomy': {}, 'details': {}, 'pieces': {}, 'contract': 'Concept/contract.json'}
        for index, name in enumerate(('front', 'back', 'side'), 1):
            test_run.image(case.creature / f'Concept/anatomy-{name}.png', (index * 20, 0, 0))
            package['anatomy'][name] = f'Concept/anatomy-{name}.png'
        (case.creature / 'Concept/contract.json').write_text(json.dumps({'height_m': 1.8, 'construction': 'Test construction contract'}))
        (case.creature / REFERENCES).write_text(json.dumps(package))
    flow = Flow(exe, 'whole-character', prepare)

    def count(piece, stage):
        return lambda p: p.count(piece, stage)
    try:
        flow.step('references --quote without detail views', lambda p: p.references(REFERENCES, ACCEPT_QUOTE, **YES), 'references',
                  '--manifest', REFERENCES, '--quote', ACCEPT_QUOTE, *YES_ARGS, expect='REFERENCES AUTHORIZED BY OWNER')
        flow.step('next high (preflight with empty reference_details)', lambda p: p.open_next(), 'next', expect='PASSED 00-Body/high')
        flow.step('count high', count('00-Body', 'high'), 'count', '--piece', '00-Body', '--stage', 'high', expect='COUNTED')
        return flow
    except Exception:
        flow.close()
        raise


FINAL = {'id': 'final', 'mode': 'interactive', 'time_box_h': 0.25,
         'instructions': ['publish accepted delivery and write final-manifest.json'], 'outputs': {'manifest': 'final-manifest.json'}}


def final_stage_prepare(case):
    """test_final_stage_adoption setUp: a body slice high / low_uv / engine_check with the owner checkpoint after
    engine_check; high passed and low_uv open."""
    case.recipe['owner_checkpoint_after'] = 'engine_check'
    case.recipe['required_pieces'] = {}
    case.recipe['lanes']['requires'] = {}
    high = case.recipe['kinds']['body']['stages'][0]
    case.recipe['kinds']['body']['stages'] = [high,
        {'id': 'low_uv', 'mode': 'interactive', 'time_box_h': 1, 'instructions': ['write low.blend'], 'outputs': {'low': 'low.blend'}},
        {'id': 'engine_check', 'mode': 'auto', 'time_box_h': 1, 'argv': [test_run.PY, str(case.dir / 'tool.py'), '{out}', 'engine.json'],
         'outputs': {'receipt': 'engine.json'}}]
    case.write_recipe()
    case.init(('00-Body:body:Body',))
    case.prod().open_next()
    case.prod().open_next()


def final_candidates(root, recipe):
    """Pipeline/production/recipes/: the terminal final append and the prefix mutations the exception must refuse."""
    import copy
    folder = root / 'Pipeline/production/recipes'
    folder.mkdir(parents=True, exist_ok=True)
    good = copy.deepcopy(recipe)
    good['kinds']['body']['stages'].append(copy.deepcopy(FINAL))
    (folder / 'with-final.json').write_text(json.dumps(good))
    edited = copy.deepcopy(good)
    edited['kinds']['body']['stages'][1]['time_box_h'] = 2
    (folder / 'final-edited.json').write_text(json.dumps(edited))
    extra = copy.deepcopy(good)
    extra['kinds']['body']['stages'].append(dict(copy.deepcopy(FINAL), id='extra'))
    (folder / 'final-extra.json').write_text(json.dumps(extra))
    moved = copy.deepcopy(good)
    moved['owner_checkpoint_after'] = 'low_uv'
    (folder / 'final-checkpoint.json').write_text(json.dumps(moved))


def flow_final_stage(exe):
    """root seq 2100 (test_final_stage_adoption): the panel adopts the terminal `final` append (alternate path) without
    touching the open prefix, prefix edits / extra stages / a moved checkpoint are refused alike; final waits for the
    owner's engine_check acceptance in next, can and finish; a publication without its manifest fails (no artifact), the
    retry opens attempt 2 and registers the manifest, the engine acceptance and history unchanged."""
    flow = Flow(exe, 'final-stage', final_stage_prepare)

    def adopt(name):
        def call(p):
            with patch.object(run, 'RECIPES', flow.legacy / 'Pipeline/production/recipes'):
                return p.decide(panel=True, adopt_recipe=True, recipe=f'Pipeline/production/recipes/{name}')
        return call
    try:
        flow.both(lambda root: final_candidates(root, flow.case.recipe))
        for name in ('final-edited.json', 'final-extra.json', 'final-checkpoint.json'):
            flow.step(f'adopt {name} refused', adopt(name), 'decide', '--panel', '--adopt-recipe', '--recipe',
                      f'Pipeline/production/recipes/{name}')
        flow.step('adopt the terminal final append', adopt('with-final.json'), 'decide', '--panel', '--adopt-recipe', '--recipe',
                  'Pipeline/production/recipes/with-final.json', expect='RECIPE ADOPTED by the panel')

        def low(root):   # the attempt folders by the recipe order (02-low_uv, 04-final), whatever a side adopted
            folder = root / CREATURE / 'Project/00-Body/Stages/02-low_uv/a1'
            folder.mkdir(parents=True, exist_ok=True)
            (folder / 'low.blend').write_text('unchanged-prefix fixture')
        flow.both(low)
        flow.step('submit low_uv', lambda p: p.submit(), 'submit', expect='PASSED')
        flow.step('next engine_check', lambda p: p.open_next(), 'next', expect='PASSED 00-Body/engine_check')
        flow.step('next final before the engine acceptance', lambda p: p.open_next(), 'next')
        flow.step('can final before the engine acceptance', lambda p: p.can('00-Body', 'final'), 'can', '--piece', '00-Body', '--stage', 'final')
        no_yes(flow, 'accept', lambda p, **k: p.accept(test_run.OWNER[0], **k), test_run.OWNER[0])
        flow.step('accept engine_check', lambda p: p.accept(test_run.OWNER[0], **YES), 'accept', '--quote', test_run.OWNER[0], *YES_ARGS, expect='ACCEPTED')
        flow.step('next final', lambda p: p.open_next(), 'next', expect='OPEN 00-Body/final')
        flow.step('can final', lambda p: p.can('00-Body', 'final'), 'can', '--piece', '00-Body', '--stage', 'final', expect='ALLOWED')
        flow.step('submit final without its manifest', lambda p: p.submit(), 'submit', expect='FAILED 00-Body/final attempt 1')
        flow.step('next final a2', lambda p: p.open_next(), 'next', expect='OPEN 00-Body/final attempt 2')

        def manifest(root):
            folder = root / CREATURE / 'Project/00-Body/Stages/04-final/a2'
            folder.mkdir(parents=True, exist_ok=True)
            (folder / 'final-manifest.json').write_text('{"published":true}')
        flow.both(manifest)
        flow.step('submit final with its manifest', lambda p: p.submit(), 'submit', expect='PASSED 00-Body/final attempt 2')
        return flow
    except Exception:
        flow.close()
        raise


def flow_amendments(exe):
    """the paths the scoped contract amendment of 2026-11-03 defers are refused natively before any write, naming the
    amendment and its reopening trigger: adopting a hidden-donor / post-checkpoint-hair recipe (E1), share-equipment
    (E2), references --reconstruct-piece (E4)."""
    flow = Flow(exe, 'amendments', lambda case: case.init())
    try:
        donor = json.loads(json.dumps(flow.case.recipe))
        donor['assembled_high_checkpoint'] = {'stage': 'assembled_high', 'prerequisites': {'body': 'base'}, 'slice_end': 'base',
                                              'support_only_slice': True, 'after_checkpoint_kinds': ['hair']}
        flow.both(lambda root: (root / 'recipes/humanoid.json').write_text(json.dumps(donor)))
        flow.amended('E1 adopt a hidden-donor recipe', 'decide', '--adopt-recipe', '--quote', test_run.OWNER[2], *YES_ARGS)
        flow.amended('E2 share-equipment', 'share-equipment', '--piece', 'Eyes', '--stage', 'source', '--name', 'cape')
        flow.amended('E4 references --reconstruct-piece', 'references', '--manifest', REFERENCES, '--reconstruct-piece', '00-Body')
        return flow
    except Exception:
        flow.close()
        raise


SHARED_INPUT = '{shared:cape.high}'


def shared_paint(case):
    """The RunCase recipe whose interactive paint stage's instructions read {shared:NAME.output} (run.py supports shared
    equipment; the native runner defers it, E2)."""
    stages = case.recipe['kinds']['body']['stages']
    stages[2]['instructions'] = stages[2]['instructions'] + [f'match the shared cape {SHARED_INPUT}']
    case.write_recipe()


def flow_shared_inputs(exe):
    """root seq 2137 (E2): a stage that reads {shared:NAME.output} is refused natively before its attempt folder, copies
    or open event exist: the interactive paint stage's instructions here, the automatic high stage's argv in
    shared-auto. The ledger, the writer record and every creature file stay as they were (lock and lease files aside);
    the stages before it run in parity."""
    def prepare(case):
        shared_paint(case)
        case.init()
    flow = Flow(exe, 'shared-inputs', prepare)
    try:
        flow.step('next high', lambda p: p.open_next(), 'next', expect='PASSED 00-Body/high')
        flow.step('next low a1', lambda p: p.open_next(), 'next', expect='FAILED')
        flow.step('next low a2', lambda p: p.open_next(), 'next', expect='PASSED')
        flow.amended('E2 next paint: interactive instructions with a shared input', 'next')
        flow.amended('E2 next --piece 00-Body paint', 'next', '--piece', '00-Body')
        flow.expect_events('no paint attempt was opened natively', lambda events: not any(
            e['action'] == 'open' and (e['piece'], e['stage']) == ('00-Body', 'paint') for e in events))
        # root seq 2151: a changed registered input makes preflight invalidate; under a shared-input recipe the
        # refusal comes first, so not even the invalidation is written (a recipe without {shared:} keeps run.py's
        # preflight: npy-maps, next after a registered map changed)
        flow.both(change_high)
        flow.amended('E2 next after a registered input changed', 'next')
        flow.expect_events('nothing invalidated natively', lambda events: not any(e['action'] == 'invalidated' for e in events))
        return flow
    except Exception:
        flow.close()
        raise


def change_high(root):
    """The high stage's registered .blend changed outside the runner (preflight would invalidate from there on)."""
    path = root / CREATURE / 'Project/00-Body/Stages/01-high/a1/high/h.blend'
    path.write_bytes(path.read_bytes() + b' changed outside the runner')


def flow_shared_auto(exe):
    """E2 on an automatic stage: the first stage's argv reads {shared:NAME.output}; the native next refuses before the
    attempt folder, the open event or the tool exist (run.py would open the attempt and fail it, consuming it)."""
    def prepare(case):
        stages = case.recipe['kinds']['body']['stages']
        stages[0]['argv'] = stages[0]['argv'] + [SHARED_INPUT]
        case.write_recipe()
        case.init()
    flow = Flow(exe, 'shared-auto', prepare)
    try:
        flow.amended('E2 next high: automatic argv with a shared input', 'next')
        flow.amended('E2 next --piece 00-Body high', 'next', '--piece', '00-Body')
        flow.expect_events('no attempt was opened natively', lambda events: not any(e['action'] == 'open' for e in events))
        return flow
    except Exception:
        flow.close()
        raise


def flow_shared_open(exe):
    """E2 on an attempt run.py opened: run.py appends the paint open event and then fails to expand the shared input
    (no binding); the native submit and next refuse that stage by the amendment before any gate, result or write."""
    def prepare(case):
        shared_paint(case)
        case.init()
        for _ in range(3):   # high, low a1, low a2
            case.prod().open_next()
        try:
            case.prod().open_next()
        except run.Invalid:   # run.py: the open event is written, then {shared:cape.high} has no binding
            pass
        test_run.image(case.prod().attempt_dir('00-Body', 'paint', 1) / 'review/board-front.png')
    flow = Flow(exe, 'shared-open', prepare)
    try:
        flow.expect_events('run.py opened the shared-input paint attempt', lambda events: any(
            e['action'] == 'open' and (e['piece'], e['stage']) == ('00-Body', 'paint') for e in events))
        flow.amended('E2 submit of the open shared-input attempt', 'submit')
        flow.amended('E2 next on the open shared-input attempt', 'next')
        flow.both(change_high)
        flow.amended('E2 submit after a registered input changed', 'submit')
        flow.amended('E2 next after a registered input changed', 'next')
        flow.expect_events('nothing invalidated natively', lambda events: not any(e['action'] == 'invalidated' for e in events))
        return flow
    except Exception:
        flow.close()
        raise


# Owner quotes for the E6 fixtures (root seq 2138, 2140): the sharp s folds to "ss", the micro sign to U+03BC (a Latin-1
# quote keyed outside Latin-1); transcript code points above U+00FF that str.lower() maps into Latin-1; quotes beyond.
Q_SHARP = 'grant straße extra attempt'
Q_SS = 'grant STRASSE extra attempt'
Q_MICRO = 'resume the µ-scale paint block now'
Q_KELVIN = 'grant the kelvin-scale attempt now'
Q_DOTTED = 'one more attempt on this, i'
Q_WIDE = 'grant the Ωmega extra attempt'
E6_TRANSCRIPT = [Q_SHARP, 'grant strasse extra attempt', Q_MICRO, 'grant the Kelvin-scale attempt now',
                 'one more attempt on this, İ', Q_WIDE]


def e6_transcripts(case):
    folder = Path(os.environ['UZ_OWNER_TRANSCRIPTS'])
    (folder / 'e6.jsonl').write_text('\n'.join(json.dumps({'type': 'user', 'message': {'content': q}}) for q in E6_TRANSCRIPT) + '\n',
                                     encoding='utf8')


def block_window(flow):
    start = flow.utc - timedelta(minutes=10)
    return start.isoformat(), (start + timedelta(hours=3)).isoformat()


def flow_quote_casefold(exe):
    """E6 inside Latin-1 (root seq 2138): resume_block.quote_key is str.casefold(), so 'straße' and 'STRASSE' are one
    consumed quote for resume-block and decide, and a resume block without --id is named by the casefold key (the
    sharp s and the micro sign, whose key leaves Latin-1); transcripts holding the Kelvin sign or U+0130 verify ASCII
    quotes as str.lower() does. A quote beyond Latin-1 is refused natively before anything is read or written, on every
    owner-quote command (E6)."""
    def prepare(case):
        case.init()
        e6_transcripts(case)
    flow = Flow(exe, 'quote-casefold', prepare)
    start, end = block_window(flow)
    window = ('--started', start, '--deadline', end)

    def resume(quote, stage):   # run.py resume-block without --id
        return lambda p: run.resume_block.register(p, quote, start, end, [stage], None, run)
    try:
        flow.step('resume-block with the sharp s, default id', resume(Q_SHARP, '00-Body/low_uv'), 'resume-block', '--quote', Q_SHARP,
                  *window, '--stage', '00-Body/low_uv', expect='BLOCK RESUMED')
        flow.step('resume-block with STRASSE: the same consumed quote', resume(Q_SS, '00-Body/paint'), 'resume-block', '--quote', Q_SS,
                  *window, '--stage', '00-Body/paint')
        flow.step('decide with STRASSE: the quote funded a block', lambda p: p.decide(Q_SS, attempts=1, **YES), 'decide', '--quote', Q_SS, *YES_ARGS,
                  '--attempts', 1)
        flow.step('resume-block with the micro sign, default id', resume(Q_MICRO, '00-Body/paint'), 'resume-block', '--quote', Q_MICRO,
                  *window, '--stage', '00-Body/paint', expect='BLOCK RESUMED')
        flow.step('decide verified through a Kelvin sign', lambda p: p.decide(Q_KELVIN, attempts=1, **YES), 'decide', '--quote', Q_KELVIN, *YES_ARGS,
                  '--attempts', 1, expect='DECISION')
        flow.step('decide verified through U+0130', lambda p: p.decide(Q_DOTTED, attempts=1, **YES), 'decide', '--quote', Q_DOTTED, *YES_ARGS,
                  '--attempts', 1, expect='DECISION')

        def default_ids(events):
            ids = [e['data']['id'] for e in events if e['action'] == 'owner_resume_block']
            return ids == [hashlib.sha256(run.resume_block.quote_key(q).encode('utf8')).hexdigest()[:20] for q in (Q_SHARP, Q_MICRO)]
        flow.expect_events('the default block ids are the casefold keys', default_ids)
        flow.amended('E6 resume-block beyond Latin-1', 'resume-block', '--quote', Q_WIDE, *window, '--stage', '00-Body/paint')
        flow.amended('E6 decide beyond Latin-1', 'decide', '--quote', Q_WIDE, *YES_ARGS, '--attempts', 1)
        flow.amended('E6 accept beyond Latin-1', 'accept', '--quote', Q_WIDE, *YES_ARGS)
        flow.amended('E6 references beyond Latin-1', 'references', '--manifest', 'Concept/reference-package.json', '--quote', Q_WIDE, *YES_ARGS)
        flow.amended('E6 adoption beyond Latin-1', 'decide', '--adopt-recipe', '--quote', Q_WIDE, *YES_ARGS)
        return flow
    except Exception:
        flow.close()
        raise


def flow_quote_history(exe):
    """E6 on a ledger quote: run.py registered a resume block with an owner quote beyond Latin-1; comparing a new quote
    with it is outside the native runner, so decide and resume-block with any other quote refuse before any write,
    while commands that compare no quotes stay in parity."""
    def prepare(case):
        case.init()
        e6_transcripts(case)
        start = run.now() - timedelta(minutes=10)
        run.resume_block.register(case.prod(), Q_WIDE, start.isoformat(), (start + timedelta(hours=3)).isoformat(),
                                  ['00-Body/low_uv'], None, run)
    flow = Flow(exe, 'quote-history', prepare)
    start, end = block_window(flow)
    try:
        flow.amended('E6 decide against a ledger quote beyond Latin-1', 'decide', '--quote', Q_SS, *YES_ARGS, '--attempts', 1)
        flow.amended('E6 resume-block against a ledger quote beyond Latin-1', 'resume-block', '--quote', Q_SS, '--started', start,
                     '--deadline', end, '--stage', '00-Body/paint')
        flow.step('next high', lambda p: p.open_next(), 'next', expect='PASSED 00-Body/high')
        return flow
    except Exception:
        flow.close()
        raise


# Code points above U+00FF a quote may not hold (E6), among them the ones whose lowercase or casefold lands in Latin-1.
BEYOND_LATIN1 = (0x100, 0x130, 0x131, 0x178, 0x17F, 0x39C, 0x3A9, 0x3BC, 0x1680, 0x1E9E, 0x2003, 0x2028, 0x212A, 0x212B,
                 0xFB00, 0xFB06, 0xFFFD, 0x1F600)
TRANSCRIPT_SPECIALS = (0x130, 0x178, 0x1E9E, 0x212A, 0x212B)   # str.lower() maps these into Latin-1


def quote_key_range(exe):
    """E6 over the whole promised range (root seq 2140): for a quote holding each of the 256 Latin-1 code points the
    native key equals resume_block.quote_key (U+00B5 and U+00DF fold past their lowercase, U+00B5 out of Latin-1) and
    native owner_said equals run.py's against a transcript of each code point's uppercase form, of the five code points
    above U+00FF that lowercase into Latin-1 and of system notices behind Unicode whitespace; every quote holding a code
    point above U+00FF is refused on the quote as given (E6), never decided by folding first."""
    scratch = scratch_dir('writer-parity-quotes-')
    try:
        folder = scratch / 'transcripts'
        folder.mkdir()
        lines, said = [], []
        for c in range(256):
            ch = chr(c)
            upper = ch.upper() if all(ord(x) <= 0xFF for x in ch.upper()) else ch
            lines.append(f'the owner wrote [{upper}] here')
            said.append(f'wrote [{ch}] here')
        for c in TRANSCRIPT_SPECIALS:
            lines.append(f'special form [{chr(c)}] end')
            said.append('special form [' + ''.join(x for x in chr(c).lower() if ord(x) <= 0xFF))
        lines += ['\x85<system-reminder> hidden words zz', '\xa0This session is being continued hidden yy']
        said += ['hidden words zz', 'hidden yy']
        said += [f'wrote [{chr(c)}] here' for c in BEYOND_LATIN1]
        keys = [f'grant {chr(c)} key' for c in range(256)] + ['  Grant\tSTRAßE\n extra\x85attempt\xa0', 'µßÿ×']
        keys += [f'grant {chr(c)} key' for c in BEYOND_LATIN1]
        (folder / 'owner.jsonl').write_text('\n'.join(json.dumps({'type': 'user', 'message': {'content': t}}) for t in lines) + '\n',
                                            encoding='utf8')
        request = scratch / 'request.json'
        request.write_text(json.dumps({'keys': keys, 'said': said, 'transcripts': str(folder)}), encoding='utf8')
        proc = subprocess.run([exe, '--quote-keys', str(request)], capture_output=True, text=True, encoding='utf8', timeout=120)
        result = json.loads(proc.stdout)
        problems = []

        def beyond(text):
            return any(ord(x) > 0xFF for x in text)

        def refused(value):
            return isinstance(value, dict) and '(E6)' in value.get('refused', '')
        for quote, value in zip(keys, result['keys']):
            expected = run.resume_block.quote_key(quote)
            if (beyond(quote) and not refused(value)) or (not beyond(quote) and value != expected):
                problems.append({'key': ascii(quote), 'native': ascii(value), 'python': ascii(expected)})
        with patch.dict(os.environ, {'UZ_OWNER_TRANSCRIPTS': str(folder)}):
            for quote, value in zip(said, result['said']):
                expected = run.owner_said(quote)
                if (beyond(quote) and not refused(value)) or (not beyond(quote) and value is not expected):
                    problems.append({'said': ascii(quote), 'native': value, 'python': expected})
        return {'keys': len(keys), 'said': len(said), 'said_true': sum(1 for v in result['said'] if v is True),
                'refused': sum(1 for v in result['keys'] + result['said'] if refused(v)), 'problems': problems[:12],
                'complete': len(result['keys']) == len(keys) and len(result['said']) == len(said)}
    finally:
        shutil.rmtree(scratch, ignore_errors=True)


TRANSITIONS = {'stages': flow_stages, 'checkpoint-context': flow_checkpoint_context, 'budget': flow_budget, 'split': flow_split_decision, 'continuation': flow_continuation,
               'owner-yes': flow_owner_yes, 'mount-rider': flow_mount_rider,
               'owner-records': flow_owner_records, 'transport': flow_transport, 'references-panel': flow_references_panel,
               'panel-resume': flow_panel_resume, 'format-window': flow_format_window, 'panel-reopen': flow_panel_reopen,
               'count': flow_count, 'restore-assembly': flow_restore_assembly, 'restore-reopen': flow_restore_reopen,
               'restore-reopen-after': flow_restore_reopen_after, 'restore-adoption': flow_restore_adoption, 'restart': flow_restart,
               'equipment': flow_equipment, 'references-formats': flow_references_formats, 'npy-maps': flow_npy_maps,
               'pilot-evidence': flow_pilot_evidence, 'amendments': flow_amendments, 'whole-character': flow_whole_character,
               'final-stage': flow_final_stage, 'shared-inputs': flow_shared_inputs, 'shared-auto': flow_shared_auto,
               'shared-open': flow_shared_open,
               'quote-casefold': flow_quote_casefold, 'quote-history': flow_quote_history}

# A stage tool that records its process id and outlives any reasonable test unless something kills it.
SLEEPER = r'''
import os, pathlib, sys, time
out = pathlib.Path(sys.argv[1])
out.mkdir(parents=True, exist_ok=True)
(out / 'pid.txt').write_text(str(os.getpid()))
time.sleep(300)
'''


def process_exited(pid, timeout_s):
    """True when the process is gone within timeout_s (Windows; a process that cannot be opened is gone)."""
    import ctypes
    kernel32 = ctypes.windll.kernel32
    handle = kernel32.OpenProcess(0x00100000 | 0x1000, False, pid)   # SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION
    if not handle:
        return True
    try:
        return kernel32.WaitForSingleObject(handle, int(timeout_s * 1000)) == 0
    finally:
        kernel32.CloseHandle(handle)


def launcher_death(exe):
    """The native launcher killed while its automatic stage tool runs (ownership lease shared, ledger lock released):
    the tool's whole process tree dies with it (kill-on-close job), the lease is released (an exclusive rollback runs
    right after), and the ledger keeps the open attempt without a result (run.py's next records it as interrupted)."""
    case = test_run.RunCase('test_init_rules')
    case.setUp()
    scratch = scratch_dir('writer-parity-death-')
    real_now = run.now
    checks = {}
    try:
        (Path(case.dir) / 'sleeper.py').write_text(SLEEPER)
        case.recipe['kinds']['body']['stages'][0]['argv'] = [test_run.PY, str(Path(case.dir) / 'sleeper.py'), '{out}']
        case.write_recipe()
        with patch.object(run, 'ROOT', Path(case.dir)):
            case.init()
        run.now = real_now
        root = scratch / 'native'
        shutil.copytree(case.dir, root)
        code, out = migrate_native(exe, root)
        if code:
            return {'migration': out}
        utc = datetime.now(timezone.utc)
        launcher = subprocess.Popen([exe, '--cli', 'next', str(root), LOG, '--python', test_run.PY, '--utc', utc.isoformat()],
                                    stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        pid_file = root / CREATURE / 'Project/00-Body/Stages/01-high/a1/pid.txt'
        for _ in range(600):
            if pid_file.is_file() and pid_file.read_text().strip():
                break
            if launcher.poll() is not None:
                break
            time.sleep(0.1)
        checks['tool_started'] = pid_file.is_file()
        if not checks['tool_started']:
            launcher.kill()
            return checks
        pid = int(pid_file.read_text().strip())
        checks['tool_alive_before_kill'] = not process_exited(pid, 0)
        launcher.kill()
        launcher.communicate(timeout=30)
        checks['tool_killed_with_launcher'] = process_exited(pid, 15)
        events = json.loads((root / LOG).read_text(encoding='utf8'))['events']
        high = [e['action'] for e in events if (e['piece'], e['stage']) == ('00-Body', 'high')]
        checks['open_without_result'] = high == ['open']
        code, out = native(exe, 'rollback', root, LOG, '--backup', 'Backups/pre-cutover')
        checks['lease_released'] = code == 0
        checks['lock_released'] = not (root / CREATURE / 'Project/production.lock').exists()
        return checks
    finally:
        run.now = real_now
        case.tearDown()
        shutil.rmtree(scratch, ignore_errors=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True)
    parser.add_argument('--report')
    parser.add_argument('--only', nargs='*', help='scenario names to run (default: all)')
    args = parser.parse_args()
    results, failed = {}, []
    only = set(args.only or [])
    if not only or 'init' in only:
        init_results = init_parity(args.exe)
        results['init'] = [{'pieces': p, 'legacy_exit': l, 'native_exit': n, 'ok': ok} for p, l, n, ok in init_results]
        accepted = sum(1 for _, l, _, ok in init_results if ok and l == 0)
        print(f'{"ok  " if all(r[3] for r in init_results) else "FAIL"} init: {len(init_results)} cases, {accepted} written '
              f'byte-identical, {[(l, n) for _, l, n, _ in init_results]}')
        if not all(r[3] for r in init_results):
            failed.append('init')
    scenarios = 0
    for name, method in CASES.items():
        if name in PREFIX or (only and name not in only):   # the same scenario as its full case
            continue
        rounds = scenario(args.exe, name, method)
        scenarios += 1
        results[name] = [{'class': c, **d} for c, d in rounds]
        classes = [c for c, _ in rounds]
        gap = KNOWN_GAPS.get(name)
        if gap:
            ok = classes and all(c == 'native_refuses' for c in classes) and \
                all(gap in str(d['native']) for c, d in rounds)
        else:
            ok = classes and all(c in ('parity', 'both_refuse', 'can_parity', 'accept_parity', 'accept_both_refuse',
                                       'decide_refusals',
                                       'decide_parity', 'decide_both_refuse',
                                       'dual_writer_refused', 'legacy_refuses_migrated', 'rollback') for c in classes)
        print(f'{"ok  " if ok else "FAIL"} {name}: {classes}')
        if not ok:
            failed.append(name)
    if not only or 'launcher-death' in only:
        death = launcher_death(args.exe)
        results['launcher-death'] = death
        ok = bool(death) and all(death.get(k) is True for k in ('tool_started', 'tool_alive_before_kill', 'tool_killed_with_launcher',
                                                                 'open_without_result', 'lease_released', 'lock_released'))
        print(f'{"ok  " if ok else "FAIL"} launcher-death: {death}')
        if not ok:
            failed.append('launcher-death')
    if not only or 'quote-keys' in only:
        keys = quote_key_range(args.exe)
        results['quote-keys'] = keys
        ok = keys['complete'] and not keys['problems']
        print(f'{"ok  " if ok else "FAIL"} quote-keys: {json.dumps(keys)[:1500]}')
        if not ok:
            failed.append('quote-keys')
    steps_total = 0
    for name, build in TRANSITIONS.items():
        if only and name not in only:
            continue
        flow = build(args.exe)
        try:
            ok = flow.ok()
            results['transition:' + name] = flow.steps
            steps_total += len(flow.steps)
            print(f'{"ok  " if ok else "FAIL"} transition {name}: {len(flow.steps)} steps' +
                  ('' if ok else ' ' + json.dumps([s for s in flow.steps if s['problems']][:3])[:1500]))
            if not ok:
                failed.append('transition:' + name)
        finally:
            flow.close()
    if args.report:
        Path(args.report).write_text(json.dumps(results, indent=1, ensure_ascii=False) + '\n', encoding='utf8')
    if failed:
        print('parity failures:', failed)
        return 1
    print(f'writer parity passed on {scenarios} synthetic scenarios and {steps_total} transition steps')
    return 0


if __name__ == '__main__':
    sys.exit(main())
