# UzPainter client

Library client of UzPainter's public MCP surface. UzPainter is an optional external program.

## UzPainter public-MCP client (phase23, library)

`include/uzasset/uzpainter_client.hpp` (in `uzasset_core`; tests `uzpainter_client_tests` against
`uzpainter_mock_server`). It talks only to UzPainter's public MCP surface, never the private uzp-ipc pipe.
- **Transports:** an owned stdio child (`UzPainter.exe --mcp` in a kill-on-close Job Object, assigned before resume,
  inheriting only its pipes) or loopback Streamable HTTP `/mcp` with `Mcp-Session-Id`. Frames, queues and HTTP bodies
  are bounded, and connect, write, read and close have deadlines.
- **Handshake:** the protocol version is negotiated from the supported list, never assumed. A tool without capability
  metadata is unavailable. Every reply is checked: JSON-RPC 2.0, a matching id, exactly one of result or error.
- **Mutations:** `call()` accepts read-only tools only. `mutate()` (including `project_create`) and `retry()` go
  through one admission path: capability, lease, open project and authored-source checks. Each mutation carries
  `expected_revision` and `idempotency_key` and is journaled. The journal has one writer (a second writer gets
  `journal_locked`), fails closed when unreadable or corrupt, and is bounded. A retry enforces the journaled project
  UUID; a `project_create` whose reply was lost becomes `outcome_unknown` and is never resent.
- **Exports:** a PNG is read once, and the same bytes are hashed and fully decoded with the pinned spng. `poll_job`
  gives each request only the time left before its deadline.
- **Typed transfers:** `set_mesh_maps` hashes and decodes inputs, then verifies each named texture set's usage
  binding in `set_list` and the used resource in `resource_list`. `reload_mesh` checks `mesh_certificate.mesh.sha256`.
  `sync_recipe` validates recipe inputs and reads back layer properties, parentage, visibility, masks and values by
  returned node UID. Names alone or a hash elsewhere in the response cannot prove the requested edit.
- **Cancellation:** `cancel` records intent; the job's terminal result determines whether a commit occurred.
- **Current live evidence:** the copied 2026-11-02 UzPainter package (executable SHA-256
  `5647ee2703f1c4b51a50efe52c1cac564a0d2bd5b0bbafaf0d09b1cc66e0c6f4`) passed all 20 synthetic workflow steps:
  map bindings, recipe readback, stale revisions from a second instance, cancellation, transport-loss recovery
  without resend, HTTP lease contention and exact 16-bit map values. Latest lane run left zero child processes.
  BaseColor capture matched the exported 16-bit texture exactly; the Blender BaseColor comparison also matched.
  These checks establish the unlit colour path. Lit Iray comparison remains unavailable (`PathTracerUnavailable`).
  The mock suite passed 270 checks. Final shared integration is pending. Old 2026-10-20 capability gaps describe
  the earlier binary. Evidence: `Assets3D/Archives/_tmp/toolbox-completion-20261102/painter-export/result.md`.
