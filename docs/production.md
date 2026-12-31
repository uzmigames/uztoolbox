# Production log and native runner

Reads and, on explicitly migrated ledgers only, writes the production log of the Assets3D pipeline. The parity suites need `Pipeline/production/run.py` of that repository and are registered only when this checkout sits inside it.

## Production log inspection and native runner (phase27)

`production.inspect` (source `log`, the `production.json` of `<root>/Creatures/<Family>/<Name>/Project/`; required
`--evaluation-unix-s`) replays a frozen `production-v1` log and its `production-recipe-v1` recipes without writing
anything. Existing creatures remain on `Pipeline/production/run.py`; native cutover is not qualified. The inspector never takes the runner's lock and
never calls `verify()` or `preflight()`.
- **Hash chain:** the event hash is rebuilt like Python `json.dumps(sort_keys=True, ensure_ascii=False)`, with
  `", "`/`": "` separators, Python float formatting and raw Unicode. A value it cannot reproduce is refused.
- **Report:** `recorded_state`, pieces, `integrity_errors`, `would_invalidate` (changed or missing artifacts and the stages
  they reopen), `unsupported_policy`, `evaluation_utc` and the recipe pin. The verdict is `invalid`, `unsupported`
  or `replayed`; it is never a pass, and `diagnostics_pass` is always false.
- **Invalid logs:** empty logs, a missing init, a broken seq/prev/hash, malformed values and out-of-root evidence
  paths. An unknown action counts as unsupported rather than invalid.
- **Replay:** includes adoption/restoration, assembled checkpoints, continuation, resume-block budgets,
  texture-set events and review format completion. Unsupported policies remain explicit refusals.
- **Tests:** `production_inspect_tests` compares native replay with frozen Python RunCase results at two instants,
  plus Unicode and float hash vectors, and checks source preservation. `ops_production_integration` drives the
  read-only operation. Historical snapshots exercise states separately from unavailable artifacts.

`UzAsset3D production <command> ROOT LOG [--option value]...` is the separate native runner command line,
sharing `production_cli()` with the parity driver. It is not a jobs operation: ledger mutations cannot use the
jobs API's immutable input snapshot model. Mutations require explicit writer ownership; backup/migrate/rollback
are the cutover lifecycle. **Do not migrate a live creature until both runtimes' ownership leases and cutover
qualification pass.** The current implementation is tested on isolated fixtures.

Supported commands include `init`, `inspect`, `verify`, `can`, `next`, `submit`, `review`, `accept`, `decide`,
`references` (owner quote or panel), `texture-sets`, `reopen` (owner quote or panel), `set-aside-orphan`,
`resume-block` (owner quote or panel), `count`, `restore-assembly`, `restore-adoption`, `restart`, and
`extend-equipment`.
`init` takes `ROOT --creature C --recipes R --recipe NAME`; other commands take `ROOT LOG`.
Owner-quote commands require an explicit `--transcripts` folder. Panel commands require `--python` and
`--panel-script`; `accept` supports panel/owner continuation and `decide` supports recipe adoption. Repeated
arguments are command-specific. `accept`, `decide` and `references` by owner quote also need `--answer yes` and
`--question "what was asked"`; `references --answer no` takes the package back. An owner quote for `references` reads the
views, so it needs `--python` (and `--pipeline`) too. Exit codes: 0 success, 1 blocked/failed, 2 invalid; results are JSON and refusals
use `BLOCKED:` / `INVALID:` text.

`count --piece P --stage S --python PATH` runs the construction-count adapter of the project
(`Pipeline/qa/construction_counts.py`) in a guarded process, as `run.py count` does. `accept --panel` takes `--context-evidence`
(with `--pipeline`) at the slice checkpoint too. `review --quote Q --started UTC --deadline UTC` records the bounded format-completion
window. `restart --quote Q --transcripts PATH` archives the current Project history under an exclusive lease;
it is not an implicit retry. These paths were tested in the native lane on disposable fixtures; the integrated
release and real-artifact cutover checks remain separate.

Reference-panel, pilot evidence and JPEG/proxy paths use the configured external Python 3.11+ with Pillow's JPEG
support; `.npy` normal-detail maps additionally require numpy in that runtime.
The isolated helper (`python -I -B -c`, JSON on stdin, no shell) calls the project's existing image functions;
`--pipeline` selects their directory, default `<root>/Pipeline/production`. Native code retains budget checks and
ledger writes. Missing runtimes, exceeded limits or mismatched files fail before a grant. The command result's
`image_helper` records runtime versions and module hashes. Python, Pillow and numpy are not bundled with the executable.
New time/deadline grants require unanimous available reviewers (at least two); historical grants replay as recorded.

The final native lane boundary implements pilot evidence (E3), `.npy` normal-detail maps (E5), reference-package
JPEG/16-bit PNG validation (E7), and terminal Final adoption/acceptance parity, including failed publication and retry.
Still refused under the scoped amendments: hidden-donor/support-only checkpoint paths (E1), equipment sharing and
`{shared:...}` inputs/bindings (E2), `references --reconstruct-piece` (E4), and owner-quote inputs outside Latin-1
(E6). Shared-input next/submit refusal precedes preflight writes; Latin-1 quote keys use Python-equivalent casefold.
These exclusions remain capability gaps. Python remains the production writer; native cutover is not qualified.
Both runtimes now hold `<creature>/.production-ownership.lock` for the complete mutating command,
before the short ledger lock: shared for ordinary commands, exclusive for ownership transitions. The file
persists across crashes and Project moves. Marker checks fail closed; children run in kill-on-close Windows
Jobs assigned before they start. The parser rejects unknown, repeated or inapplicable flags before effects.

Windows fixture qualification on 2026-11-02 passed 11 cross-language checks, including shared coexistence,
exclusive contention in both directions, crash release, migration/rollback without history changes, malformed
markers and hardlinked leases. The native lane's final 2026-11-03 boundary reports 248 transition steps and direct-tool launcher-death
coverage; four real historical snapshots produced 310 matching stage states. These tests do not qualify live
cutover, POSIX interoperability or every possible filesystem alias race. Full cutover also requires resolving
the explicit capability gaps above and exercising real stage tools on a disposable creature copy.
