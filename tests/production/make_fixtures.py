"""Generate the frozen production-inspection oracle fixtures.

Runs selected synthetic RunCase scenarios of Pipeline/production/tests/test_run.py in a temporary folder (never a
creature history), with the runner ROOT patched to that folder so every registered path is root-relative. For each
case it copies production.json, the pinned recipe and the registered artifacts into Toolbox/tests/production/<case>/,
then freezes run.now at fixed evaluation instants and records the legacy read-only outputs (state, accepted,
changed_artifacts and the stages verify() would invalidate) in expected.json. After the scenario it never calls
verify() or preflight(), and it writes only in the temporary folder and the fixture folder.

Positive invalidation: before any further runner call, a temporary copy of each captured fixture has its earliest
registered artifact edited and its latest one (another stage) deleted; the legacy changed_artifacts and invalidation
order of that copy are recorded under "mutation", so the native comparison exercises non-empty change sets.
A scenario that raises aborts generation: an oracle is never published from a scenario that did not run.

Usage: python Toolbox/tests/production/make_fixtures.py [CASE...] | --refresh [CASE...]
"""
import hashlib
import json
import os
import shutil
import sys
import tempfile
from contextlib import nullcontext
from datetime import datetime, timedelta
from pathlib import Path
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[2]
sys.path.insert(0, str(REPO / 'Pipeline/production/tests'))
sys.path.insert(0, str(REPO / 'Pipeline/production'))
import test_run  # noqa: E402
import run  # noqa: E402

CASES = {
    'sequence_review_checkpoint': 'test_sequence_review_and_checkpoint',
    'infrastructure_review': 'test_unanswered_reviewer_repeats_the_review_without_failing_the_attempt',
    'stale_artifact': 'test_stale_artifact_blocks_every_command_and_keeps_budget',
    'exact_acceptance': 'test_acceptance_is_bound_to_the_artifacts',
    'hand_edit': 'test_hand_edit_and_concurrent_writer',
    'recipe_adoption': 'test_recipe_change_needs_owner_and_reopens_changed_stages',
    'owner_deadline': 'test_verified_owner_resumes_expired_stage_and_slice_without_restoring_attempts',
    'nonrestart_grants': 'test_historical_and_panel_grants_do_not_restart_expired_clock',
    'late_result': 'test_time_box_and_late_result',
    'changed_assembly_input': 'test_changed_assembled_input_invalidates_approval_and_retains_budget',
    'owner_continuation': 'test_owner_continuation_preserves_exact_backup_without_overwriting_current',
    'assembled_pass': 'test_assembled_checkpoint_blocks_downstream_until_exact_review',
    'stale_assembly': 'test_stale_assembly_blocks_already_open_paint_and_submit',
    'lanes_open': 'test_lanes_open_after_the_checkpoint_with_requirements',
    'pre_slice_through': 'test_owner_pre_slice_through_keeps_review_order_and_stops_at_paint',
    'owner_continuation_live': 'test_owner_continuation_preserves_exact_backup_without_overwriting_current',
    # 2026-11-02 (phase27 catch-up with run.py at HEAD): format completion, the owner's format window, texture sets,
    # the panel's checkpoint and adoption, restored adoption invalidations, a split panel decision, an owner
    # continuation releasing the assembled checkpoint, and the resume blocks / owner reopen / orphan set-aside built
    # by the scenario functions below (SCENARIOS) with run.py's own commands.
    'format_completion': 'test_format_completion_reuses_valid_vote_and_preserves_attempt',
    'format_window': 'test_owner_can_resume_only_format_after_expired_stage',
    'texture_sets': 'test_owner_words_change_a_piece_texture_sets',
    'panel_checkpoint': 'test_panel_decides_the_checkpoint_and_reopenings',
    'adoption_restore': 'test_slice_change_without_lane_dependency_keeps_other_pieces_and_restore',
    'split_decision': 'test_split_decision_goes_to_one_cross_reading_round_then_majority',
    'continued_checkpoint': 'test_owner_continuation_releases_assembled_checkpoint',
    'owner_resume_block': 'scenario_owner_resume_block',
    'panel_resume_block': 'scenario_panel_resume_block',
    'owner_reopen': 'scenario_owner_reopen',
    'orphan_set_aside': 'scenario_orphan_set_aside',
    # 2026-11-03 (root seq 2056 item 3): an owner equipment extension whose new assembled-high checkpoint gates only
    # the added equipment, before and after that checkpoint passes (test_equipment_scope.py setUp + extend).
    'equipment_extension': 'scenario_equipment_extension',
    'equipment_checkpoint': 'scenario_equipment_checkpoint',
}
# A case captured as a prefix of its scenario's log, ending at the last event of that action: a prefix of a runner
# chain is the runner state of that moment (here the live owner continuation, before the test's final verify).
PREFIX = {'owner_continuation_live': 'owner_continue'}
CREATURE = 'Creatures/Undead/Ghoul'
MUTATED_BYTES = b'edited outside the runner'
SCRATCH = REPO / '_tmp'   # scratch copies stay inside the project (owner rule), as test_run.RunCase's own folders


def scenario_owner_resume_block(case):
    """Pipeline/production/tests/test_resume_block.py setUp + register: one verified owner grant over three stages,
    registered a day after init at a frozen instant (owner_resume_block event)."""
    case.recipe['slice_visible_deadline_h'] = 1
    case.write_recipe()
    case.to_paint()
    start = datetime.fromisoformat(case.prod().events[0]['utc']) + timedelta(days=1)
    run.now = lambda: start + timedelta(minutes=10)
    run.resume_block.register(case.prod(), test_run.OWNER[1], start.isoformat(), (start + timedelta(hours=3)).isoformat(),
                              ['00-Body/low_uv', '00-Body/paint', 'Eyes/source'], 'fixture-block', run)


RESUME_STAGES = ['03-Head/source', '03-Head/fit', '03-Head/paint', 'Assembly/assembled_high']


def panel_resume_setup(case, reviewers=None):
    """Pipeline/production/tests/test_reconstruction.py setUp: an anatomy-part slice with the assembled checkpoint open
    and the coordinator's blocker record (Temp/coordination/resume.json with one hashed image). Returns the block's
    start and end (the caller's clock must lie between them) and the context record path."""
    if reviewers:
        case.recipe['reviewers_default'] = reviewers
    body = case.recipe['kinds'].pop('body')
    body['stages'][0]['id'] = 'source'
    body['stages'].insert(1, {'id': 'fit', 'mode': 'auto', 'time_box_h': 1,
                              'argv': [test_run.PY, str(case.dir / 'tool.py'), '{out}', 'fit.blend'],
                              'outputs': {'placed': 'fit.blend'}})
    case.recipe['kinds']['anatomy_part'] = body
    case.recipe['slice_kind'] = 'anatomy_part'
    case.recipe['piece_order'] = ['anatomy_part', 'separate_part', 'assembly']
    case.recipe['slice_visible_deadline_h'] = 1
    case.recipe['lanes']['requires'] = {}
    case.recipe['assembly_kind'] = 'assembly'
    eye_source = case.recipe['kinds']['separate_part']['stages'][0]
    eye_source['outputs'] = {'high': 'high/*.blend'}
    eye_source['argv'] = [test_run.PY, str(case.dir / 'tool.py'), '{out}', 'high/eye.blend']
    case.recipe['kinds']['separate_part']['stages'].append(json.loads(json.dumps(body['stages'][1])))
    case.recipe['kinds']['assembly'] = {'stages': [
        {'id': 'assembled_high', 'mode': 'interactive', 'time_box_h': 1,
         'outputs': {'scene': 'assembly.blend', 'board': 'board.png', 'report': 'report.json'},
         'gates': [{'id': 'fit', 'verdict': '{out}/report.json', 'pass': [{'key': 'status', 'equals': 'pass'}]}],
         'review': {'images': ['ref:canonical', 'output:board'], 'reviewers': 'default',
                    'checklist': ['All parts have correct proportions and fit']},
         'instructions': ['Review saved original highs'], 'tools': []},
        {'id': 'engine_check', 'mode': 'missing', 'time_box_h': 1, 'outputs': {}, 'build': 'engine'}]}
    case.recipe['assembled_high_checkpoint'] = {'stage': 'assembled_high',
                                               'prerequisites': {'anatomy_part': 'fit', 'separate_part': 'fit'}}
    case.write_recipe()
    case.init(('03-Head:anatomy_part:Head_Skin,Head_Hair', 'Eyes:separate_part:Eyes', 'Other:separate_part:Other'))
    for piece in ('03-Head', '03-Head', 'Eyes', 'Eyes', 'Other', 'Other', 'Assembly'):
        case.prod().open_next(piece)
    start = run.now() + timedelta(days=1)
    end = start + timedelta(hours=2)
    context = case.creature / 'Temp/coordination/resume.json'
    context.parent.mkdir(parents=True)
    evidence_image = context.parent / 'failure.png'
    test_run.image(evidence_image, (17, 28, 39))
    context.write_text(json.dumps({'images': [{'path': 'Temp/coordination/failure.png',
        'sha256': run.sha256(evidence_image), 'label': 'Current failed layout'}], 'blocker': {
        'id': 'OCC-0001', 'first_failure_utc': (start - timedelta(days=1)).isoformat(),
        'methods_spent': 3, 'diagnosis': 'Fused source cannot meet construction UV gate',
        'changed_input': 'Generate separate bald head and solid stylized hair',
        'stop_condition': 'One source attempt and fixed UTC deadline'}}))
    return start, end, context


def scenario_panel_resume_block(case):
    """Pipeline/production/tests/test_reconstruction.py setUp + resume: an anatomy-part slice with the assembled
    checkpoint open, then the panel's bounded block resumption (panel_resume_block event with its stricter boxes)."""
    start, end, context = panel_resume_setup(case)
    run.now = lambda: start + timedelta(minutes=1)
    run.reconstruction.resume(case.prod(), start.isoformat(), end.isoformat(), RESUME_STAGES, 'grant-1', str(context), run)


def scenario_owner_reopen(case):
    """Pipeline/production/tests/test_owner_reopen.py continued_source + reopen: an owner-continued separate source
    reopened by the owner's words (invalidated events with by/quote, the assembly reopened with it)."""
    case.recipe['kinds']['separate_part']['stages'][0]['review'] = {
        'images': ['ref:canonical', 'output:high'], 'reviewers': 'default', 'checklist': ['source detail']}
    case.assembled_recipe()
    case.prod().open_next('00-Body')
    case.prod().open_next('Eyes')
    with patch.dict(os.environ, REVIEW_VERDICT='{"pass":false,"differences":["overlaps other parts"]}'):
        case.prod().review('Eyes')
    case.prod().accept(test_run.OWNER[0], continue_with_deviations=True, piece='Eyes', **test_run.YES)
    case.prod().reopen('Eyes', 'source', test_run.OWNER[1])


def scenario_orphan_set_aside(case):
    """run.py set-aside-orphan: an unledgered next-attempt folder moved to Temp/orphan-attempts (orphan_set_aside)."""
    case.init()
    p = case.prod()
    out = p.attempt_dir('00-Body', 'high', 1)
    out.mkdir(parents=True)
    (out / 'stray.txt').write_text('written before the lane opened')
    p.set_aside_orphan()
    case.prod().open_next()


def equipment_extension(case, auto=False):
    """Pipeline/production/tests/test_equipment_scope.py setUp + extend + the owner's expanded references: a body-only
    creature with its high done; the owner's extension adds a saddle (hard_part) and introduces the assembled-high
    checkpoint, scoped to the saddle. auto: the saddle's source and fit run the fixture tool so its checkpoint can
    pass."""
    case.recipe['required_pieces'] = {}
    case.write_recipe()
    case.init(pieces=('00-Body:body:G_Body',))
    case.prod().open_next('00-Body')
    path = equipment_candidate(case, auto)
    run.equipment_scope.extend(case.prod(), str(path), ['Saddle:hard_part:Leather,Metal'], (), test_run.OWNER[2])
    case.prod().references(equipment_package(case), test_run.OWNER[2], **test_run.YES)


def equipment_candidate(case, auto=False):
    """recipes/equipment.json: the case's recipe plus a hard_part kind (source, fit, low_uv), the assembly kind with its
    assembled-high checkpoint and the hard part's pre-slice source authorization."""
    import copy
    candidate = copy.deepcopy(case.recipe)
    candidate['assembly_kind'] = 'assembly'
    candidate['assembled_high_checkpoint'] = {'stage': 'assembled_high', 'prerequisites': {'body': 'high', 'hard_part': 'fit'}}
    tool = [test_run.PY, str(case.dir / 'tool.py'), '{out}']
    source = {'id': 'source', 'mode': 'missing', 'time_box_h': 2, 'outputs': {'high': 'high/*.blend'}}
    fit = {'id': 'fit', 'mode': 'missing', 'time_box_h': 2, 'outputs': {'placed': 'fit/*.blend'}}
    if auto:
        source.update(mode='auto', argv=tool + ['high/saddle.blend'])
        fit.update(mode='auto', argv=tool + ['fit/saddle.blend'])
    candidate['kinds']['hard_part'] = {'stages': [
        source, fit, {'id': 'low_uv', 'mode': 'missing', 'time_box_h': 1.5, 'outputs': {'low': 'low/*.blend'}}]}
    candidate['kinds']['assembly'] = {'stages': [{
        'id': 'assembled_high', 'mode': 'interactive', 'time_box_h': 2,
        'instructions': ['Render the fitted saddle on the body'], 'tools': [],
        'outputs': {'scene': 'assembly.blend', 'board': 'board.png', 'report': 'report.json'},
        'gates': [{'id': 'fit', 'verdict': '{out}/report.json', 'pass': [{'key': 'status', 'equals': 'pass'}]}],
        'review': {'images': ['ref:canonical', 'output:board'], 'reviewers': 'default', 'checklist': ['Complete fitted high']}}]}
    candidate['owner_pre_slice_sources'] = {'hard_part': 'source'}
    path = case.recipes / 'equipment.json'
    path.write_text(json.dumps(candidate))
    return path


def equipment_package(case):
    """Concept/equipment-package.json: the registered package plus the saddle's isolated reference (additive)."""
    data = json.loads((case.creature / 'Concept/reference-package.json').read_text())
    test_run.image(case.creature / 'Concept/saddle.png', (10, 100, 30))
    data['pieces']['Saddle'] = {'image': 'Concept/saddle.png', 'side': 'paired', 'placement': 'on back'}
    (case.creature / 'Concept/equipment-package.json').write_text(json.dumps(data))
    return 'Concept/equipment-package.json'


def scenario_equipment_extension(case):
    """The scoped extension with its expanded references registered: the creature's lanes keep moving (00-Body
    low_uv) beside the saddle's source; the saddle's later stages wait for its own checkpoint."""
    equipment_extension(case)


def scenario_equipment_checkpoint(case):
    """The same extension carried through the saddle's own checkpoint: source and fit, the assembled high submitted
    and passed by the panel; the saddle's low_uv then moves while the creature keeps its slice route."""
    equipment_extension(case, auto=True)
    case.prod().open_next('Saddle')
    case.prod().open_next('Saddle')
    case.prod().open_next('Assembly')
    out = case.prod().attempt_dir('Assembly', 'assembled_high', 1)
    (out / 'assembly.blend').write_text('assembled fixture')
    (out / 'report.json').write_text('{"status":"pass"}')
    test_run.image(out / 'board.png')
    case.prod().submit('Assembly')
    case.prod().review('Assembly')


SCENARIOS = {name: globals()[method] for name, method in CASES.items() if method.startswith('scenario_')}


def legacy(case_dir, eval_utc):
    """Legacy read-only outputs at a frozen instant, or the runner's exception class on refusal."""
    run.now = lambda: eval_utc
    try:
        with patch.object(run, 'ROOT', case_dir):
            p = run.Production(str(case_dir / CREATURE))
            states = [{'piece': piece, 'stage': stage, 'state': p.state(piece, stage),
                       'accepted': p.accepted(piece, stage)} for piece, stage in p.order()]
            changed = p.changed_artifacts()
            invalidate = []
            if changed:
                first = min(c[0] for c in changed)
                invalidate = [[pc, sg] for pc, sg in p.order()[first:] if p.history(pc, sg)]
        out = {'eval_utc': eval_utc.isoformat(), 'error': None, 'states': states,
               'changed': [[c[1], c[2], c[3]] for c in changed], 'would_invalidate': invalidate}
    except (run.Invalid, run.Blocked) as error:
        return {'eval_utc': eval_utc.isoformat(), 'error': type(error).__name__, 'states': [], 'changed': [],
                'would_invalidate': []}
    out.update(availability(case_dir))
    return out


def availability(case_dir):
    """Production.available() and the writes Production.preflight() would make, read-only, at the frozen run.now.

    preflight runs with append replaced by a recorder (nothing is written) and require_references by a no-op: a
    fixture keeps the registered evidence, not the reference package, and the references prerequisite is outside this
    oracle. Everything else (guard_recipe, verify, the assembled-input invalidation) is the runner's own code."""
    out = {}
    with patch.object(run, 'ROOT', case_dir):
        p = run.Production(str(case_dir / CREATURE))
        try:
            out['available'] = [[pc, sg, st] for pc, sg, st in p.available()]
            out['available_error'] = None
        except (run.Invalid, run.Blocked) as error:
            out['available'], out['available_error'] = [], type(error).__name__
        try:
            out['assembled_ready'] = p.assembled_ready() if p.recipe.get('assembled_high_checkpoint') is not None else None
        except (run.Invalid, run.Blocked) as error:
            out['assembled_ready'] = type(error).__name__
        writes = []

        def record(action, piece=None, stage=None, **data):
            writes.append({'action': action, 'piece': piece, 'stage': stage, 'data': data})

        # preflight is an ownership-guarded mutator in run.py: the oracle records its writes without taking the lease,
        # so a frozen fixture folder never receives a lease file
        no_lease = (patch.object(run.writer_ownership, 'lease', lambda *a, **k: nullcontext())
                    if hasattr(run, 'writer_ownership') else nullcontext())
        with patch.object(p, 'append', record), patch.object(p, 'require_references', lambda: None), no_lease:
            try:
                p.preflight()
                out['preflight_error'] = None
            except (run.Invalid, run.Blocked) as error:
                out['preflight_error'] = type(error).__name__
        out['preflight_writes'] = writes
    return out


def capture(case, name):
    source = Path(case.dir)
    target = HERE / name
    if target.exists():
        shutil.rmtree(target)
    state = source / CREATURE / 'Project/production.json'
    data = json.loads(state.read_text(encoding='utf8'))
    if name in PREFIX:
        last_index = max(i for i, e in enumerate(data['events']) if e['action'] == PREFIX[name])
        data['events'] = data['events'][:last_index + 1]
    files = {state.relative_to(source).as_posix()}
    for e in data['events']:
        if e['action'] == 'init' or (e['action'] == 'decision' and e['data'].get('recipe')):
            files.add(e['data']['recipe'])
        if e['action'] in ('result', 'accept', 'owner_continue'):
            for items in (e['data'].get('artifacts') or {}).values():
                files.update(f['path'] for f in items)
    for rel in sorted(files):
        if (source / rel).is_file():
            (target / rel).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source / rel, target / rel)
    if name in PREFIX:   # written as Production.append writes the log
        (target / state.relative_to(source)).write_text(json.dumps(data, indent=1, ensure_ascii=False) + '\n',
                                                        encoding='utf8')
    last = datetime.fromisoformat(max(e['utc'] for e in data['events']))
    instants = [last + timedelta(minutes=1), last + timedelta(days=3)]
    expected = {'case': name, 'source_test': CASES[name], 'creature': CREATURE,
                'runner_sha256': hashlib.sha256((REPO / 'Pipeline/production/run.py').read_bytes()).hexdigest(),
                'runs': [legacy(target, t) for t in instants]}
    registered = []  # (order index, path) of every registered artifact, in runner order
    for index, state in enumerate(expected['runs'][0]['states']):
        for items in state['state']['artifacts'].values():
            registered.extend((index, f['path']) for f in items)
    if registered:
        edit = registered[0][1]
        later = [path for index, path in registered if index > registered[0][0]]
        delete = [later[-1]] if later else []
        scratch = Path(tempfile.mkdtemp(prefix='prodinspect-mutation-', dir=str(SCRATCH)))
        try:
            copy = scratch / name
            shutil.copytree(target, copy)
            (copy / edit).write_bytes(MUTATED_BYTES)
            for path in delete:
                (copy / path).unlink()
            expected['mutation'] = {'edit': [edit], 'delete': delete, 'bytes': MUTATED_BYTES.decode(),
                                    'runs': [legacy(copy, t) for t in instants]}
        finally:
            shutil.rmtree(scratch)
    (target / 'expected.json').write_text(json.dumps(expected, indent=1, ensure_ascii=False) + '\n', encoding='utf8')
    print(name, len(data['events']), 'events,', [r['error'] or 'ok' for r in expected['runs']],
          'mutation changed', [len(r['changed']) for r in expected.get('mutation', {}).get('runs', [])])


def vectors():
    """Unicode and numeric serialization vectors: the exact text and SHA-256 of run.event_hash's serialization."""
    values = [
        {'seq': 0, 'utc': '2026-10-20T18:00:00+00:00', 'action': 'init', 'piece': None, 'stage': None, 'prev': None,
         'data': {'quote': 'ficou bom pode seguir, ação, 骨, 🐴', 'z': 1, 'é': 2, 'Z': 3, 'a': [], 'b': {}}},
        {'floats': [0.1, 1.0, -0.0, 1e-05, 0.0001, 1e16, 1e15, 123456789.123, 5e-324, 1.7976931348623157e308,
                    1e22, 100.0, 0.5, 2.5e-7, 1234567890123456.7]},
        {'ints': [0, -1, 2 ** 63 - 1, -(2 ** 63), 2 ** 64 - 1], 'bools': [True, False], 'none': None},
        {'escapes': 'quote " backslash \\ slash / nl \n cr \r tab \t bs \b ff \f ctl \x01 \x1f del \x7f ls  '},
        {'keys': {'b': 1, 'B': 2, 'á': 3, '\U0001F434': 4, 'aa': 5, 'a': 6}},
    ]
    out = []
    for value in values:
        text = json.dumps(value, sort_keys=True, ensure_ascii=False)
        out.append({'value': value, 'text': text, 'sha256': hashlib.sha256(text.encode()).hexdigest()})
    (HERE / 'vectors.json').write_text(json.dumps(out, indent=1, ensure_ascii=False) + '\n', encoding='utf8')


def refresh_expected(name):
    """Recompute expected.json of an existing fixture from its frozen folder (no scenario runs again)."""
    target = HERE / name
    expected = json.loads((target / 'expected.json').read_text(encoding='utf8'))
    instants = [datetime.fromisoformat(r['eval_utc']) for r in expected['runs']]
    expected['runner_sha256'] = hashlib.sha256((REPO / 'Pipeline/production/run.py').read_bytes()).hexdigest()
    expected['runs'] = [legacy(target, t) for t in instants]
    if 'mutation' in expected:
        m = expected['mutation']
        scratch = Path(tempfile.mkdtemp(prefix='prodinspect-mutation-', dir=str(SCRATCH)))
        try:
            copy = scratch / name
            shutil.copytree(target, copy)
            for path in m['edit']:
                (copy / path).write_bytes(MUTATED_BYTES)
            for path in m['delete']:
                (copy / path).unlink()
            m['runs'] = [legacy(copy, t) for t in instants]
        finally:
            shutil.rmtree(scratch)
    (target / 'expected.json').write_text(json.dumps(expected, indent=1, ensure_ascii=False) + '\n', encoding='utf8')
    print(name, 'expected refreshed')


def history_oracle(root, creature, eval_utc):
    """States, acceptance and changed artifacts of a frozen real ledger copied under <root> (never the creature folder
    itself): availability is recorded when run.py can compute it without the creature's files, else the exception
    class, because a history fixture holds the ledger and its recipes only (artifacts and references are absent, so
    every registered artifact reads as missing on both sides)."""
    run.now = lambda: eval_utc
    with patch.object(run, 'ROOT', root):
        try:
            p = run.Production(str(root / creature))
            states = [{'piece': piece, 'stage': stage, 'state': p.state(piece, stage), 'accepted': p.accepted(piece, stage)}
                      for piece, stage in p.order()]
            changed = p.changed_artifacts()
            out = {'eval_utc': eval_utc.isoformat(), 'error': None, 'states': states,
                   'changed': [[c[1], c[2], c[3]] for c in changed]}
        except (run.Invalid, run.Blocked) as error:
            return {'eval_utc': eval_utc.isoformat(), 'error': type(error).__name__, 'states': [], 'changed': []}
        try:
            out['available'] = [[pc, sg, st] for pc, sg, st in p.available()]
            out['available_error'] = None
        except Exception as error:   # noqa: BLE001 - a real history may need files the fixture does not hold
            out['available'], out['available_error'] = [], type(error).__name__
    return out


def history(name):
    """expected.json for a frozen real ledger the root copied read-only into history/<name>/<creature>/Project/
    production.json beside the recipe files it pins (Pipeline/production/recipes/...). The ledger is never written."""
    target = HERE / 'history' / name
    ledgers = list(target.glob('Creatures/*/*/Project/production.json'))
    if len(ledgers) != 1:
        raise SystemExit(f'{target}: expected exactly one Creatures/<Family>/<Name>/Project/production.json copy')
    creature = ledgers[0].parent.parent.relative_to(target).as_posix()
    data = json.loads(ledgers[0].read_text(encoding='utf8'))
    last = datetime.fromisoformat(max(e['utc'] for e in data['events']))
    instants = [last + timedelta(minutes=1), last + timedelta(days=3)]
    expected = {'case': name, 'history': True, 'creature': creature, 'events': len(data['events']),
                'ledger_sha256': hashlib.sha256(ledgers[0].read_bytes()).hexdigest(),
                'runner_sha256': hashlib.sha256((REPO / 'Pipeline/production/run.py').read_bytes()).hexdigest(),
                'runs': [history_oracle(target, creature, t) for t in instants]}
    (target / 'expected.json').write_text(json.dumps(expected, indent=1, ensure_ascii=False) + '\n', encoding='utf8')
    print(name, len(data['events']), 'events,', [r['error'] or 'ok' for r in expected['runs']],
          'available', [r.get('available_error') or len(r.get('available', [])) for r in expected['runs']])


def main(argv=None):
    """No argument: every case. Names: only those cases. --refresh [NAME...]: recompute expected.json in place.
    --history NAME: the oracle of a frozen real ledger copied under history/NAME (see history())."""
    argv = sys.argv[1:] if argv is None else argv
    if argv[:1] == ['--history']:
        for name in argv[1:]:
            history(name)
        return
    if argv[:1] == ['--refresh']:
        for name in argv[1:] or [n for n in CASES if (HERE / n).is_dir()]:
            refresh_expected(name)
        return
    if not argv:
        vectors()
    real_now = run.now
    for name, method in CASES.items():
        if argv and name not in argv:
            continue
        case = test_run.RunCase(method if not method.startswith('scenario_') else 'test_init_rules')
        case.setUp()
        try:
            with patch.object(run, 'ROOT', Path(case.dir)):
                if method.startswith('scenario_'):
                    SCENARIOS[name](case)
                else:
                    getattr(case, method)()
            run.now = real_now
            capture(case, name)
        finally:
            run.now = real_now
            case.tearDown()


if __name__ == '__main__':
    main()
