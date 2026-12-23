# Superseded measurements

Measurements of earlier binaries, kept as a record. None of them describes the current build; the current qualification is in [RELEASE.md](../RELEASE.md).

## Initial inspection increment (2026-10-20 UTC, superseded binary)

- Release build completed with MSVC; CTest passed both registered suites.
- CLI integration made 128 checks against the build executable and again against
  the installed package executable; all passed.
- Packaged executable size: 587264 bytes. SHA-256:
  `a95765a1e6d2120904f537fd879ddacf8127fb6681bd1dd8103bcfb9902d6069`.
- Package contains one executable. PE dependency inspection found only Windows
  `bcrypt.dll` and `KERNEL32.dll`; this is not a clean-machine qualification.
- Independent review found and fixed unbounded rejected broad-phase pairs,
  nonfinite derived metrics and hierarchy validation occurring too late.
- Planning and native inspection are complete for this increment. The evidence
  above applies to the earlier inspection-only binary, not the current build.

## Workbench increment (superseded binary)

- Release CPU suites passed: UV core, UV view (24 assertions), CLI (156), service
  (125), MCP (364) and cook-preview (489); polling counts can vary.
- Native workbench integration passed 52 checks against both Release and installed
  binaries, with eight saved UI captures per run,
  Unicode paths, backend face-ID parity, filter/selection/reload, two window sizes,
  missing/empty assets, source preservation and natural exit for every test window.
- Installed package contains one executable, 1374720 bytes, SHA-256
  `4eb82e0e9cfc28dc268d19189e15ca4cdb64e6fbc46a7d231dfddf0ef769eaa9`.
- Direct PE imports: `bcrypt.dll`, `WS2_32.dll`, `USER32.dll`, `GDI32.dll`,
  `COMCTL32.dll`, `COMDLG32.dll`, `ole32.dll`, `KERNEL32.dll`.
- Preview-button failure integration passed 12 checks: explicit hidden native
  launch, failed renderer child, visible error status, reload recovery, unchanged
  sources and natural close. This tests failure handling, not successful GPU launch.
- Installed evidence: `out/test-work/workbench-de50a7ba2a1b4c02808935e979424642/report.json`.
  Native captures do not qualify DX12 output or the known runtime projection defect.

## Earlier cook/preview increment (2026-10-20T13:05Z, superseded binary)

- Release CTest: 5/5 suites passed: UV, CLI (148), service (125), MCP (364)
  and cook-preview (489 checks). Poll-dependent MCP counts may vary.
- Installed executable: `out/package/UzAsset3D.exe`, 1261568 bytes, SHA-256
  `2391d3e54643f5f329a875d18955c3ebfbf761e77134bd95fb40df5aeb473a8e`.
- Installed cooker passed 489 checks; installed GPU preview passed 12 checks,
  including missing-resident-resource rejection with no PNG/receipt publication.
- Static PE imports remain `bcrypt.dll`, `WS2_32.dll`, `USER32.dll`, `KERNEL32.dll`.
  Core package contains only the executable; the optional renderer stays external.
- Synthetic GLB cook/capture exited normally and matched its analytic projected
  silhouette. This verifies diagnostic geometry, not PBR or production readiness.

## Earlier jobs increment (2026-10-20 UTC, superseded binary)

- MSVC Release build passed; CTest passed all three suites: UV, CLI and service.
- CLI checks: 142, also passed against the installed executable. Packaged service
  tests passed 125 checks including cancellation, crash/restart, path containment
  and rejection of altered reports during reads and recovery. Polling contributes
  to the check count, so it can vary between successful runs.
- Earlier package: `out/package/UzAsset3D.exe`, 1150464 bytes, SHA-256
  `8b3828303094f4b72abf040191d5eff2ec5378b69285b92b52d1ab67742f27ee`.
- Direct PE imports: `bcrypt.dll`, `WS2_32.dll`, `USER32.dll`, `KERNEL32.dll`.
  Optional preview dynamically loads its separately supplied renderer package.
- No clean-machine, complete workbench, MCP or full pipeline qualification.

The 2026-11-02 preview lane reports passing cook, UV-view, capture and workbench
suites in its isolated build. Shared integration qualification is pending; the
historical package measurements below do not qualify the new executable.
