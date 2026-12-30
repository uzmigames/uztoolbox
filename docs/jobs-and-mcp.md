# Jobs API and MCP server

Both front ends share one job store, the same workers and the same receipts.

## Local jobs API

```powershell
$env:UZASSET_TOKEN = [Convert]::ToHexString([Security.Cryptography.RandomNumberGenerator]::GetBytes(32))
out/Release/UzAsset3D.exe serve --root E:/Assets --store E:/AssetJobs --port 48731
```

The token is supplied only through the environment. Keep it private; all routes,
including `/health`, require `Authorization: Bearer <token>`. The listener binds
only `127.0.0.1`; accepts Host `127.0.0.1:<port>` or `localhost:<port>`; rejects
all Origin headers, query strings and encoded request bodies. This is a local
application API, not a browser UI or a remotely exposed service.

`POST /v1/jobs` accepts JSON such as:

```json
{
  "schema_version": 1,
  "operation": "asset.inspect",
  "operation_version": 1,
  "input": "model.glb",
  "source_sha256": "<SHA-256 of exact input bytes, 64 hexadecimal characters>",
  "idempotency_key": "model-inspection-1",
  "timeout_ms": 30000,
  "options": { "texture_width": 4096, "texture_height": 4096 }
}
```

- `GET /v1/capabilities`, `GET /v1/jobs`, `GET /v1/jobs/{id}` expose supported
  operation and durable receipts. `POST /v1/jobs/{id}/cancel` takes an empty body.
  `GET /v1/jobs/{id}/report` exposes only successful, hash-verified reports.
- Async input is deliberately self-contained `.glb`, at most 64 MiB, except a
  source the registry declares `json` (`source_kinds`): a `.json` file of the same
  size bound, snapshotted as `<name>.json` and checked as strict UTF-8 JSON
  (nesting at most 32), and a source it declares `uzsource` (`export.fbx`, `export.blend`, `geometry.thickness`, `geometry.distance`, `geometry.clay`, `geometry.compare`, `geometry.smooth`, `geometry.carry`, `geometry.picture`, `geometry.lay_on`, `geometry.footing`, `geometry.cut`, `geometry.cut_with`, `geometry.tangents`, `geometry.subdivide`, `geometry.shell`, `geometry.crossings`, `geometry.visible`, `uv.audit`, `fit.ties`, `fit.shape`) or `fbx`
  (`import.fbx`) or `blend` (`import.blend`): a `.uzsource`, `.fbx` or `.blend` file of the same size bound, whose content the
  operation itself checks in the worker. Direct inspection still supports glTF. Inputs must remain inside the configured
  root and outside the store; reparse paths and external resources are rejected.
- Tree snapshots (phase17 1.2): an operation whose source references other files
  (capability `requires_tree_snapshot`) declares a tree enumerator in its registry
  entry, which lists the referenced files from the snapshotted source bytes and its
  tree root (references: the creature root, files inside `Concept/`; assembly: the
  document's folder). The service copies the source and those files into
  `<job>/tree/<source>/` with the input protections: canonical paths inside the tree
  and the root, outside the store, no reparse point on the way (422
  `source_tree_escape`), at most 512 files of 64 MiB each and 256 MiB together (422
  `source_tree_too_large`); content the enumerator cannot read is 422
  `invalid_source`. A referenced file that does not exist is recorded as `missing`
  and left for the operation to report. The receipt's `source_trees.<source>` holds
  `root`, `source`, `bytes` and every file's `path`, `bytes` and `sha256`. Before
  launching, the worker re-hashes the snapshot (exactly those files, nothing else)
  and fails the job with `snapshot_changed` otherwise; the operation reads only the
  snapshot. Replaying the same request/key after a referenced live file changed
  returns 409 `source_tree_changed`. An operation with that capability but no
  enumerator is still refused with 422 `unsupported_source_tree`.
- Two same-executable workers use Windows Job Objects with kill-on-close and
  512 MiB per-process memory limits. On Linux each worker is a process group that
  ends with the service, and the limit is on the data it allocates (`RLIMIT_DATA`).
  Timeout is 1..300000 ms including queue wait
  after acceptance. Shutdown/crash does not silently rerun interrupted jobs.
- Repeating an identical normalized request/key returns the same receipt; changed
  requests with the same key return 409. Store has an exclusive writer lease and
  retains at most 128 jobs, then returns 503 without evicting anything.
- Requests are capped at 64 KiB and nesting at 32. Report bytes are capped at
  64 MiB and verified against the hash stored in the successful receipt.
- A successful inspection job may report `diagnostics_pass: false`: completing
  diagnostics is not passing a production gate. No production ledger is written.

The store is trusted application data, not a filesystem security boundary against
other programs running as the same Windows user. Keep its directory private.

## Job and store contracts (phase17, tested by `jobs_contract_integration`)

The service publishes its contract at `GET /v1/contracts` and MCP `contracts_get` (schema_version 1, additive
changes only within a version).
- **Requests:** `expected_revision` is `pinned` (default: the job runs on its snapshot whatever happens to the live
  files) or `current`: before publication every live source and every file of its recorded tree is opened with
  read-only sharing, re-hashed and held until the succeeded receipt commits (on Linux by a read lease: a writer waits,
  and a file replaced or deleted after its check is not noticed); a difference fails with
  `stale_revision`, a dependency missing at submission with `unpinnable_dependency`. An asset revision is a SHA-256;
  the receipt's `revision` is its own rewrite counter.
- **Publication:** outputs folder (one rename), `report.json`, succeeded receipt. A failed receipt commit withdraws
  the published prefix at once (`withdrawal_failed` if that fails); a crash is withdrawn on the next start.
- **Retention:** at most `--max-jobs` jobs (default 128). A request is validated and snapshotted before any eviction;
  the oldest terminal job is renamed into `evicting/`, logged once in `retention.jsonl`, then deleted; recovery
  completes tombstones and repairs only a torn final log line. Unfinished jobs are never evicted (503
  `store_capacity`).
- **Events:** every receipt carries its current-state event `uzasset.job-event/1` (`accepted` or `state_changed`,
  from, to, revision, at_ms, error). No full transition history is kept.
- **Worker exit:** each worker runs in a job object with a 512 MiB per-process memory limit. A worker that ends
  without its report fails the job with `memory_limit` when the job object reported that limit, else with
  `exit_code_<n>`.
- **Test hooks:** `UZASSET_TEST_FAULT` = `succeeded_receipt`, `after_outputs`, `after_report`,
  `after_evict_rename`, `pause_before_publish` (tests only).

## Native MCP

```powershell
out/Release/UzAsset3D.exe mcp --root E:/Assets --store E:/AssetJobs
```

Private stdio implements MCP 2025-06-18 with newline-delimited JSON-RPC, using
the same native JobService as HTTP. No token, socket, Node or Python is needed.
The host owns the child process and its private pipes. Finish `initialize` and
`notifications/initialized` before calling `tools/list` or `tools/call`.
Available tools: one `<operation>_submit` per registered operation (dots become
underscores: `asset_inspect_submit`, `uv_islands_submit`, `geometry_validate_submit`,
`geometry_lod_submit`, `bake_normal_ao_submit`, `bake_maps_submit`) taking the same body as
`POST /v1/jobs`, plus `operations_list`, `jobs_list`, `jobs_get`, `jobs_cancel`
and `jobs_report`. The same input/store containment, workers and receipts apply.
Lines are bounded to 64 KiB, JSON depth to 32; duplicate keys are rejected.
