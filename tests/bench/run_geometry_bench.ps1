param(
    [Parameter(Mandatory = $true)][string]$Exe,           # geometry_bench.exe
    [Parameter(Mandatory = $true)][string[]]$Asset,       # class=path to a GLB; read only, copied before any run
    [Parameter(Mandatory = $true)][string]$Work,          # temporary folder for the copies (created; must not exist)
    [Parameter(Mandatory = $true)][string]$Output,        # report JSON
    [string[]]$Run = @('simplify:0.5', 'simplify:0.25', 'simplify:0.1', 'simplify_lock:0.25', 'sloppy:0.25', 'sloppy:0.1'),
    [int]$TimeoutSeconds = 300,
    [int]$Samples = 20000
)
# phase20 1.1 representative decimation benchmark. Every asset is hashed, copied into $Work and only the copy is
# read; the original is hashed again at the end and must be unchanged. One candidate run per process (its own peak
# working set). A run past the timeout is killed and recorded as such. The copies are deleted at the end.

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Exe = (Resolve-Path -LiteralPath $Exe).Path
if (Test-Path -LiteralPath $Work) { throw "Work folder already exists: $Work" }
$null = New-Item -ItemType Directory -Path $Work

function Sha256([string]$Path) { (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant() }

$assets = @()
foreach ($entry in $Asset) {
    $class, $path = $entry -split '=', 2
    $full = (Resolve-Path -LiteralPath $path).Path
    $copy = Join-Path $Work ('{0:D2}-{1}' -f $assets.Count, (Split-Path -Leaf $full))
    $hash = Sha256 $full
    Copy-Item -LiteralPath $full -Destination $copy
    if ((Sha256 $copy) -ne $hash) { throw "Copy of $full does not match its hash" }
    $assets += [ordered]@{ class = $class; path = $path; sha256 = $hash; bytes = (Get-Item -LiteralPath $full).Length; copy = $copy; full = $full; runs = @() }
}

foreach ($a in $assets) {
    foreach ($spec in $Run) {
        $candidate, $ratio = $spec -split ':', 2
        $info = [Diagnostics.ProcessStartInfo]::new()
        $info.FileName = $Exe
        foreach ($arg in @($a.copy, $candidate, $ratio, "$Samples")) { $info.ArgumentList.Add($arg) }
        $info.UseShellExecute = $false
        $info.CreateNoWindow = $true
        $info.RedirectStandardOutput = $true
        $info.RedirectStandardError = $true
        $process = [Diagnostics.Process]::Start($info)
        $out = $process.StandardOutput.ReadToEndAsync()
        $err = $process.StandardError.ReadToEndAsync()
        $watch = [Diagnostics.Stopwatch]::StartNew()
        if (-not $process.WaitForExit($TimeoutSeconds * 1000)) {
            $process.Kill($true)
            $process.WaitForExit()
            $record = [ordered]@{ candidate = $candidate; ratio = [double]$ratio; timed_out = $true; timeout_s = $TimeoutSeconds; progress = $err.Result.Trim() -split "`r?`n" }
        } else {
            $process.WaitForExit()
            $text = $out.Result.Trim()
            $record = if ($text) { $text | ConvertFrom-Json -AsHashtable } else { [ordered]@{ error = 'no output' } }
            $record['candidate'] = $candidate
            $record['ratio'] = [double]$ratio
            $record['exit_code'] = $process.ExitCode
            $record['process_wall_s'] = [Math]::Round($watch.Elapsed.TotalSeconds, 3)
        }
        $a.runs += $record
        Write-Host ("{0} {1} {2}: {3:N1} s" -f (Split-Path -Leaf $a.path), $candidate, $ratio, $watch.Elapsed.TotalSeconds)
    }
}

$unchanged = $true
foreach ($a in $assets) {
    $a['original_unchanged'] = (Sha256 $a.full) -eq $a.sha256
    $unchanged = $unchanged -and $a.original_unchanged
    $a.Remove('copy'); $a.Remove('full')
}
Remove-Item -LiteralPath $Work -Recurse -Force

$cpu = (Get-CimInstance Win32_Processor | Select-Object -First 1).Name.Trim()
$report = [ordered]@{
    schema_version = 1
    benchmark = 'phase20 1.1 representative decimation'
    created_utc = (Get-Date).ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ssZ')
    machine = [ordered]@{ cpu = $cpu; logical_processors = [Environment]::ProcessorCount }
    library = 'meshoptimizer 0.21 (pinned sources: Toolbox/third_party/meshoptimizer)'
    samples_per_side = $Samples
    timeout_s = $TimeoutSeconds
    originals_unchanged = $unchanged
    assets = $assets
}
$report | ConvertTo-Json -Depth 12 | Set-Content -LiteralPath $Output -Encoding utf8NoBOM
if (-not $unchanged) { throw 'An original asset changed during the benchmark' }
