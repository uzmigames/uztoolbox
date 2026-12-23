param(
    [Parameter(Mandatory = $true)][string]$Exe,
    [Parameter(Mandatory = $true)][string]$Fixtures)
# Production operation family (src/ops_production.cpp) through the generic CLI `op`: production.inspect on a copy of
# the frozen oracle fixtures (Toolbox/tests/production, made by make_fixtures.py), compared with the legacy outputs
# in expected.json; the explicit evaluation instant is required and the copy stays byte-identical.

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Exe = (Resolve-Path -LiteralPath $Exe).Path
$workRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out/test-work'))
$work = Join-Path $workRoot ([Guid]::NewGuid().ToString('N'))
$ctx = @{ Count = 0 }

function Check($Condition, [string]$Message) {
    if (-not $Condition) { throw "Assertion failed: $Message" }
    $ctx.Count++
}

# Runs a program to completion; returns its exit code and standard error.
function Op([string[]]$Arguments, [string]$WorkDir = '') {
    $info = [Diagnostics.ProcessStartInfo]::new()
    $info.FileName = $Exe
    if ($WorkDir) { $info.WorkingDirectory = $WorkDir }
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    foreach ($arg in @('op') + $Arguments) { $info.ArgumentList.Add($arg) }
    $process = [Diagnostics.Process]::Start($info)
    $out = $process.StandardOutput.ReadToEndAsync(); $err = $process.StandardError.ReadToEndAsync()
    if (-not $process.WaitForExit(60000)) { $process.Kill($true); throw 'op did not finish' }
    return @{ Code = $process.ExitCode; Out = $out.GetAwaiter().GetResult(); Err = $err.GetAwaiter().GetResult() }
}

function Read-Json([string]$Path) { return Get-Content -LiteralPath $Path -Raw | ConvertFrom-Json -AsHashtable -Depth 64 }

function Tree-Hashes([string]$Dir) {
    $out = @{}
    foreach ($file in Get-ChildItem -LiteralPath $Dir -Recurse -File) {
        $out[$file.FullName.Substring($Dir.Length)] = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash
    }
    return $out
}

try {
    $null = New-Item -ItemType Directory -Path $work
    foreach ($name in @('sequence_review_checkpoint', 'stale_artifact', 'owner_deadline', 'recipe_adoption')) {
        $case = Join-Path $work $name
        Copy-Item -LiteralPath (Join-Path $Fixtures $name) -Destination $case -Recurse
        $log = Join-Path $case 'Creatures/Undead/Ghoul/Project/production.json'
        $expected = Read-Json (Join-Path $case 'expected.json')
        $before = Tree-Hashes $case
        foreach ($run in $expected.runs) {
            $unix = [DateTimeOffset]::Parse($run.eval_utc, [Globalization.CultureInfo]::InvariantCulture).ToUnixTimeSeconds()
            $report = Join-Path $work "$name-$unix.json"
            $result = Op @('production.inspect', '--source', "log=$log", '--evaluation-unix-s', "$unix", '--output', $report)
            Check ($result.Code -ne 1 -and (Test-Path -LiteralPath $report)) "$name runs: $($result.Err)"
            $r = Read-Json $report
            Check ($r.evaluation_utc -eq $run.eval_utc) "$name echoes the evaluation instant"
            Check ($r.verdict -eq 'replayed') "$name verdict $($r.verdict)"
            Check ($r.recorded_state.Count -eq $run.states.Count) "$name stage count"
            for ($i = 0; $i -lt $run.states.Count; $i++) {
                $want = $run.states[$i]; $got = $r.recorded_state[$i]
                Check ($got.state.status -eq $want.state.status -and $got.state.attempts_used -eq $want.state.attempts_used -and
                    $got.state.attempts_max -eq $want.state.attempts_max -and $got.state.deadline -eq $want.state.deadline -and
                    $got.accepted -eq $want.accepted) "$name $($want.piece)/$($want.stage) matches the legacy state"
            }
        }
        $after = Tree-Hashes $case
        Check ((@($before.Keys | Where-Object { $after[$_] -ne $before[$_] }).Count -eq 0) -and $before.Count -eq $after.Count) "$name stays byte-identical"
    }
    $log = Join-Path $work 'sequence_review_checkpoint/Creatures/Undead/Ghoul/Project/production.json'
    $missing = Op @('production.inspect', '--source', "log=$log", '--output', (Join-Path $work 'no-instant.json'))
    Check ($missing.Code -ne 0 -and -not (Test-Path -LiteralPath (Join-Path $work 'no-instant.json'))) 'the evaluation instant is required'
    $loose = Join-Path $work 'loose.json'
    Copy-Item -LiteralPath $log -Destination $loose
    $layout = Op @('production.inspect', '--source', "log=$loose", '--evaluation-unix-s', '1792000000', '--output', (Join-Path $work 'loose-report.json'))
    Check ($layout.Code -ne 0) 'a log outside the runner layout is refused'
    # A log given relative to the working directory: the derived root is empty and stands for that directory.
    $relativeReport = Join-Path $work 'relative-report.json'
    $relative = Op @('production.inspect', '--source', 'log=Creatures/Undead/Ghoul/Project/production.json', '--evaluation-unix-s',
        '1792000000', '--output', $relativeReport) (Join-Path $work 'sequence_review_checkpoint')
    Check ($relative.Code -ne 1 -and (Test-Path -LiteralPath $relativeReport) -and (Read-Json $relativeReport).verdict -eq 'replayed') "a relative log replays: $($relative.Err)"
    # The unchanged recipe reached through a junction leaving the root is refused on the direct CLI path.
    $linked = Join-Path $work 'linked'
    Copy-Item -LiteralPath (Join-Path $Fixtures 'sequence_review_checkpoint') -Destination $linked -Recurse
    $outside = Join-Path $work 'outside-recipes'
    Move-Item -LiteralPath (Join-Path $linked 'recipes') -Destination $outside
    $null = New-Item -ItemType Junction -Path (Join-Path $linked 'recipes') -Target $outside
    $linkedReport = Join-Path $work 'linked-report.json'
    $escape = Op @('production.inspect', '--source', "log=$(Join-Path $linked 'Creatures/Undead/Ghoul/Project/production.json')",
        '--evaluation-unix-s', '1792000000', '--output', $linkedReport)
    $refusedLink = (-not (Test-Path -LiteralPath $linkedReport)) -or ((Read-Json $linkedReport).verdict -eq 'invalid' -and
        ((Read-Json $linkedReport).integrity_errors -join ' ') -match 'outside the root')
    Check ($escape.Code -ne 0 -or $refusedLink) "a recipes junction leaving the root is refused: $($escape.Err)"
    Check $refusedLink 'the junction escape is never replayed'
    [IO.Directory]::Delete((Join-Path $linked 'recipes'))
    Write-Output "Production operation checks passed: $($ctx.Count)"
}
finally {
    if (Test-Path -LiteralPath $work) { Remove-Item -LiteralPath $work -Recurse -Force }
}
