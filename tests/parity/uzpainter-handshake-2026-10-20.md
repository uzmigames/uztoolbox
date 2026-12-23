# UzPainter public-MCP handshake qualification, 2026-10-20

Result: **refused. The installed build has no MCP mode**, so phase23 has no live handshake evidence yet.
All the client behaviour below comes from the mock (`tests/uzpainter_mock_server.cpp`). None of it is
UzPainter runtime evidence.

## Live attempt (read-only)

- Time: 2026-10-20T17:36:23Z. Before the attempt, `Get-Process UzPainter` returned 0 processes, and it
  returned 0 again afterwards. No project was opened and nothing was mutated. Scratch output root, ledger
  and crash dir were in the session scratchpad.
- Executable: `E:/UzmiGames/UzPainter/zig-out/bin/UzPainter.exe`, 44,187,136 bytes, modified
  2026-10-11 07:51 local, SHA-256 `83c3ac942b506674236400deba1f32882b9d7824d5f1ecf367110b49de96d6b4`
  (computed this session). Its `capabilities.json` was written 2026-10-11T10:50:31Z and reports
  `compat_profile` `painter-12.1-api-0.3.7`. The UzPainter source head is `6ed5642f` (2026-10-20), newer
  than this build.
- Command: `uzpainter_client_tests --live <exe> <scratch>`. This spawns
  `UzPainter.exe --mcp --output-root .. --crash-dir .. --ledger ..` inside a kill-on-close Job Object.
- Outcome: `{"handshake_error": "UzPainter closed its stdout"}`. The executable printed only its CLI usage
  on stderr and exited before answering `initialize`:
  ```
  usage: UzPainter.exe selftest [--out-dir <dir>] [--report <file>] [--no-gpu]
         UzPainter.exe inspect | export-bundle | store-census ... (src/store/cli.h)
  ```
  `UzPainter.exe --mcp < NUL` and `--help` both give the same usage, and cmd reports exit code 0.
- So this build has no recorded protocol version, server info, profile, tool list or capability resource.
  The public MCP supervisor described in `docs/architecture/11-mcp-server.md` is in the source but not in
  this installed package.

## What remains to qualify

Do this when a build that accepts `--mcp` is installed, and only if no UzPainter process is running.
Rerun the same read-only command and record:

- the negotiated protocol;
- `serverInfo`, the profile, and the `status`/`capabilities` results;
- each tool's availability (`available`, `pending-evidence`, `release-gap`);
- whether `uzpainter://capabilities` is readable.

Integration acceptance of real export, preview, colour and tangent parity stays open until then.
