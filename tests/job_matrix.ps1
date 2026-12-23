param(
    [Parameter(Mandatory = $true)][string]$Exe,
    [int]$ThroughputJobs = 16,
    [string]$Report = '')
# phase28 1.4 job-service matrix with real, bounded measurements; writes a JSON report. Sections:
#   - direct: wall time and peak working set of asset.inspect and geometry.simplify on grids of increasing size;
#   - throughput: N asset.inspect jobs submitted at once to the loopback service (two workers), wall time to the
#     last terminal receipt, jobs per second and per-job latency (receipt updated_at_ms - created_at_ms);
#   - cancellation: a running heavy job is cancelled three times; latency to the cancelled receipt and to the worker
#     process exit, and the report stays unavailable;
#   - deadline: a 1 ms timeout ends failed/timeout;
#   - memory limit: an inspection over the 512 MiB per-worker limit ends failed/memory_limit;
#   - crash recovery: the server is killed with a job running; the worker must exit (kill-on-close job object), the
#     restarted service must mark the job failed/interrupted, keep the earlier report, accept new work, and every
#     source must be unchanged;
#   - GPU fallback: not applicable while the renderer is an optional external DLL; every measurement above runs
#     headless without it.
# Loopback only; no window opens. Measurements are of this machine and build, not guarantees.

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Exe = (Resolve-Path -LiteralPath $Exe).Path
$startedUtc = [DateTime]::UtcNow
$work = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot ('../out/test-work/matrix-' + [Guid]::NewGuid().ToString('N'))))
$root = Join-Path $work 'root'
$store = Join-Path $work 'store'
$token = [Convert]::ToHexString([Security.Cryptography.RandomNumberGenerator]::GetBytes(32))
$result = [ordered]@{ schema = 'uzasset.job_matrix/1'; started_utc = $startedUtc.ToString('o'); exe = $Exe
    exe_sha256 = (Get-FileHash -LiteralPath $Exe -Algorithm SHA256).Hash.ToLowerInvariant(); machine = $env:COMPUTERNAME
    logical_processors = [Environment]::ProcessorCount; os = [Environment]::OSVersion.VersionString; checks = [Collections.Generic.List[object]]::new() }
$failures = 0
$servers = [Collections.Generic.List[object]]::new()

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class UzMatrixPsapi {
    [StructLayout(LayoutKind.Sequential)]
    public struct Counters {
        public uint cb; public uint PageFaultCount; public UIntPtr PeakWorkingSetSize; public UIntPtr WorkingSetSize;
        public UIntPtr QuotaPeakPagedPoolUsage; public UIntPtr QuotaPagedPoolUsage; public UIntPtr QuotaPeakNonPagedPoolUsage;
        public UIntPtr QuotaNonPagedPoolUsage; public UIntPtr PagefileUsage; public UIntPtr PeakPagefileUsage;
    }
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool K32GetProcessMemoryInfo(IntPtr process, out Counters counters, uint size);
    public static long[] Peaks(IntPtr process) {
        Counters c;
        if (!K32GetProcessMemoryInfo(process, out c, (uint)Marshal.SizeOf(typeof(Counters))))
            throw new System.ComponentModel.Win32Exception();
        return new long[] { (long)c.PeakWorkingSetSize.ToUInt64(), (long)c.PeakPagefileUsage.ToUInt64() };
    }
}
'@

function Check([string]$Name, [bool]$Pass, $Detail = $null) {
    $result.checks.Add([ordered]@{ check = $Name; pass = $Pass; detail = $Detail })
    if (-not $Pass) { $script:failures++; Write-Host "FAIL: $Name $(if ($null -ne $Detail) { $Detail | ConvertTo-Json -Depth 8 -Compress })" }
}

function Hash([string]$Path) { return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant() }

function Run-Direct([string[]]$Arguments, [int]$TimeoutSeconds = 300) {
    $info = [Diagnostics.ProcessStartInfo]::new($Exe)
    foreach ($arg in $Arguments) { $info.ArgumentList.Add($arg) }
    $info.UseShellExecute = $false; $info.CreateNoWindow = $true; $info.RedirectStandardOutput = $true; $info.RedirectStandardError = $true
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $process = [Diagnostics.Process]::Start($info)
    $handle = $process.SafeHandle
    $out = $process.StandardOutput.ReadToEndAsync(); $err = $process.StandardError.ReadToEndAsync()
    if (-not $process.WaitForExit($TimeoutSeconds * 1000)) { $process.Kill($true); throw "direct run exceeded $TimeoutSeconds s: $($Arguments -join ' ')" }
    $process.WaitForExit(); $timer.Stop()
    $peaks = [UzMatrixPsapi]::Peaks($handle.DangerousGetHandle())
    $record = [ordered]@{ exit = $process.ExitCode; wall_ms = [Math]::Round($timer.Elapsed.TotalMilliseconds, 1)
        peak_working_set_mib = [Math]::Round($peaks[0] / 1MB, 1); peak_private_mib = [Math]::Round($peaks[1] / 1MB, 1)
        stderr = $err.GetAwaiter().GetResult().Trim() }
    $null = $out.GetAwaiter().GetResult()
    $process.Dispose()
    return $record
}

# N x N grid in the XY plane with UVs over the 0..1 tile (glTF v = 1 - v_udim), uint32 indices.
function Write-Grid([string]$Path, [int]$N) {
    $count = ($N + 1) * ($N + 1)
    $memory = [IO.MemoryStream]::new(); $w = [IO.BinaryWriter]::new($memory)
    for ($y = 0; $y -le $N; $y++) { for ($x = 0; $x -le $N; $x++) { $w.Write([single]($x / $N)); $w.Write([single]($y / $N)); $w.Write([single]0) } }
    for ($y = 0; $y -le $N; $y++) { for ($x = 0; $x -le $N; $x++) { $w.Write([single]($x / $N)); $w.Write([single](1.0 - $y / $N)) } }
    for ($y = 0; $y -lt $N; $y++) { for ($x = 0; $x -lt $N; $x++) {
        $a = [uint32]($y * ($N + 1) + $x); $b = $a + 1; $d = [uint32]($a + $N + 1); $c = $d + 1
        $w.Write($a); $w.Write($b); $w.Write($c); $w.Write($a); $w.Write($c); $w.Write($d) } }
    $w.Flush(); $bin = $memory.ToArray(); $w.Dispose(); $memory.Dispose()
    $indexCount = 6 * $N * $N
    $doc = @{ asset = @{ version = '2.0' }; scene = 0; scenes = @(@{ nodes = @(0) }); nodes = @(@{ mesh = 0 })
        meshes = @(@{ primitives = @(@{ attributes = @{ POSITION = 0; TEXCOORD_0 = 1 }; indices = 2; mode = 4 }) })
        buffers = @(@{ byteLength = $bin.Length })
        bufferViews = @(@{ buffer = 0; byteOffset = 0; byteLength = 12 * $count }, @{ buffer = 0; byteOffset = 12 * $count; byteLength = 8 * $count },
            @{ buffer = 0; byteOffset = 20 * $count; byteLength = 4 * $indexCount })
        accessors = @(@{ bufferView = 0; componentType = 5126; count = $count; type = 'VEC3'; min = @(0, 0, 0); max = @(1, 1, 0) },
            @{ bufferView = 1; componentType = 5126; count = $count; type = 'VEC2' }, @{ bufferView = 2; componentType = 5125; count = $indexCount; type = 'SCALAR' }) }
    Write-GlbFile $Path $doc $bin
}

# Repeated index triples of one triangle: small file, expensive overlap inspection (service_tests.ps1 fixture).
function Write-Heavy([string]$Path, [int]$Triangles) {
    $memory = [IO.MemoryStream]::new(); $w = [IO.BinaryWriter]::new($memory)
    foreach ($value in [single[]]@(0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 1, 1, 1, 0, 0)) { $w.Write($value) }
    for ($i = 0; $i -lt $Triangles; $i++) { $w.Write([uint16]0); $w.Write([uint16]1); $w.Write([uint16]2) }
    $w.Flush(); $bin = $memory.ToArray(); $w.Dispose(); $memory.Dispose()
    $doc = @{ asset = @{ version = '2.0' }; scene = 0; scenes = @(@{ nodes = @(0) }); nodes = @(@{ mesh = 0 })
        meshes = @(@{ primitives = @(@{ attributes = @{ POSITION = 0; TEXCOORD_0 = 1 }; indices = 2; mode = 4 }) })
        buffers = @(@{ byteLength = $bin.Length })
        bufferViews = @(@{ buffer = 0; byteOffset = 0; byteLength = 36 }, @{ buffer = 0; byteOffset = 36; byteLength = 24 },
            @{ buffer = 0; byteOffset = 60; byteLength = 6 * $Triangles })
        accessors = @(@{ bufferView = 0; componentType = 5126; count = 3; type = 'VEC3'; min = @(0, 0, 0); max = @(1, 1, 0) },
            @{ bufferView = 1; componentType = 5126; count = 3; type = 'VEC2' }, @{ bufferView = 2; componentType = 5123; count = 3 * $Triangles; type = 'SCALAR' }) }
    Write-GlbFile $Path $doc $bin
}

function Write-GlbFile([string]$Path, [hashtable]$Doc, [byte[]]$Bin) {
    $json = [Text.Encoding]::UTF8.GetBytes(($Doc | ConvertTo-Json -Depth 20 -Compress))
    $jsonSize = [int]([Math]::Ceiling($json.Length / 4.0) * 4); $binSize = [int]([Math]::Ceiling($Bin.Length / 4.0) * 4)
    $file = [IO.File]::Create($Path); $w = [IO.BinaryWriter]::new($file)
    try {
        foreach ($value in [uint32[]]@(0x46546C67, 2, (28 + $jsonSize + $binSize), $jsonSize, 0x4E4F534A)) { $w.Write($value) }
        $w.Write($json); for ($i = $json.Length; $i -lt $jsonSize; $i++) { $w.Write([byte]32) }
        $w.Write([uint32]$binSize); $w.Write([uint32]0x004E4942); $w.Write($Bin); for ($i = $Bin.Length; $i -lt $binSize; $i++) { $w.Write([byte]0) }
    } finally { $w.Dispose(); $file.Dispose() }
}

$client = [Net.Http.HttpClient]::new(); $client.Timeout = [TimeSpan]::FromSeconds(15)
$client.DefaultRequestHeaders.ConnectionClose = $true   # a new connection per request: the server closes an idle one after 2 s, which can drop a POST sent at that moment
$port = 0
function Send([string]$Method, [string]$Path, $Body = $null) {
    $message = [Net.Http.HttpRequestMessage]::new([Net.Http.HttpMethod]::new($Method), "http://127.0.0.1:$port$Path")
    try {
        $message.Headers.Authorization = [Net.Http.Headers.AuthenticationHeaderValue]::new('Bearer', $token)
        if ($null -ne $Body) { $message.Content = [Net.Http.StringContent]::new(($Body | ConvertTo-Json -Depth 20 -Compress), [Text.Encoding]::UTF8, 'application/json') }
        $response = $client.SendAsync($message).GetAwaiter().GetResult()
        try {
            $text = $response.Content.ReadAsStringAsync().GetAwaiter().GetResult()
            $json = $null; try { $json = $text | ConvertFrom-Json } catch { }
            return @{ Status = [int]$response.StatusCode; Json = $json; Text = $text }
        } finally { $response.Dispose() }
    } finally { $message.Dispose() }
}

function Start-Server {
    $listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0); $listener.Start(); $script:port = $listener.LocalEndpoint.Port; $listener.Stop()
    $info = [Diagnostics.ProcessStartInfo]::new($Exe)
    foreach ($arg in @('serve', '--root', $root, '--store', $store, '--port', "$port")) { $info.ArgumentList.Add($arg) }
    $info.UseShellExecute = $false; $info.CreateNoWindow = $true; $info.RedirectStandardOutput = $true; $info.RedirectStandardError = $true
    $info.Environment['UZASSET_TOKEN'] = $token
    $null = $info.Environment.Remove('UZASSET_TEST_FAULT')
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $process = [Diagnostics.Process]::Start($info)
    $servers.Add($process)
    $null = $process.StandardOutput.ReadToEndAsync(); $null = $process.StandardError.ReadToEndAsync()
    while ($timer.Elapsed.TotalSeconds -lt 20) {
        if ($process.HasExited) { throw "serve exited with $($process.ExitCode)" }
        try { if ((Send GET '/health').Status -eq 200) { return @{ Process = $process; ReadyMs = [Math]::Round($timer.Elapsed.TotalMilliseconds, 1) } } } catch { }
        $null = $process.WaitForExit(25)
    }
    throw 'serve did not become ready within 20 s'
}

function Job([string]$InputName, [string]$Hash, [string]$Key, [int]$Timeout = 120000, $Options = $null) {
    $body = @{ schema_version = 1; operation = 'asset.inspect'; operation_version = 1; input = $InputName; source_sha256 = $Hash
        idempotency_key = $Key; timeout_ms = $Timeout }
    if ($null -ne $Options) { $body.options = $Options }
    $response = Send POST '/v1/jobs' $body
    if ($response.Status -ne 202) { throw "submission $Key returned $($response.Status): $($response.Text)" }
    return $response.Json.id
}

function Wait-Terminal([string]$Id, [int]$Seconds = 120) {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while ($timer.Elapsed.TotalSeconds -lt $Seconds) {
        $receipt = (Send GET "/v1/jobs/$Id").Json
        if ($receipt.state -in @('succeeded', 'failed', 'cancelled')) { return $receipt }
        $null = [Threading.Tasks.Task]::Delay(10).Wait(10)
    }
    throw "job $Id not terminal within $Seconds s"
}

function Wait-Running([string]$Id) {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while ($timer.Elapsed.TotalSeconds -lt 15) {
        $receipt = (Send GET "/v1/jobs/$Id").Json
        if ($receipt.state -eq 'running' -and $receipt.PSObject.Properties.Name -contains 'worker_pid' -and $receipt.worker_pid) { return [int]$receipt.worker_pid }
        if ($receipt.state -in @('succeeded', 'failed', 'cancelled')) { throw "job $Id ended before it was observed running" }
        $null = [Threading.Tasks.Task]::Delay(5).Wait(5)
    }
    throw "job $Id not observed running"
}

function Wait-Gone([int]$ProcessId, [int]$Seconds = 10) {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while ($timer.Elapsed.TotalSeconds -lt $Seconds) {
        $process = Get-Process -Id $ProcessId -ErrorAction SilentlyContinue
        if ($null -eq $process -or $process.HasExited) { return [Math]::Round($timer.Elapsed.TotalMilliseconds, 1) }
        $process.Dispose()
        $null = [Threading.Tasks.Task]::Delay(5).Wait(5)
    }
    return $null
}

function Merge($First, $Second) { foreach ($key in $Second.Keys) { $First[$key] = $Second[$key] }; return $First }

function Stat([double[]]$Values) {
    $sorted = @($Values | Sort-Object)
    $p = { param([double]$q) $sorted[[Math]::Min($sorted.Count - 1, [int][Math]::Floor($q * ($sorted.Count - 1) + 0.5))] }
    return [ordered]@{ n = $sorted.Count; min = $sorted[0]; p50 = (& $p 0.5); p90 = (& $p 0.9); max = $sorted[-1] }
}

try {
    [IO.Directory]::CreateDirectory($root) | Out-Null
    [IO.Directory]::CreateDirectory($store) | Out-Null
    $sizes = @(32, 128, 256)
    foreach ($n in $sizes) { Write-Grid (Join-Path $root "grid-$n.glb") $n }
    Write-Heavy (Join-Path $root 'heavy.glb') 6000
    $sources = [ordered]@{}
    Get-ChildItem -LiteralPath $root -File | Sort-Object Name | ForEach-Object { $sources[$_.Name] = Hash $_.FullName }
    $result.sources = $sources

    # ---- Direct runs ----
    $direct = [Collections.Generic.List[object]]::new()
    foreach ($n in $sizes) {
        $grid = Join-Path $root "grid-$n.glb"
        $run = Run-Direct @('op', 'asset.inspect', $grid, '--output', (Join-Path $work "inspect-$n.json"))
        $direct.Add((Merge ([ordered]@{ operation = 'asset.inspect'; triangles = 2 * $n * $n }) $run))
        Check "direct.asset.inspect.$n" ($run.exit -in @(0, 2)) $run
        $run = Run-Direct @('op', 'geometry.simplify', $grid, '--ratio', '0.5', '--output-dir', (Join-Path $work "simplify-$n"))
        $direct.Add((Merge ([ordered]@{ operation = 'geometry.simplify ratio 0.5'; triangles = 2 * $n * $n }) $run))
        Check "direct.geometry.simplify.$n" ($run.exit -in @(0, 2)) $run
    }
    $result.direct = $direct

    # ---- Throughput ----
    $server = Start-Server
    $result.service_ready_ms = $server.ReadyMs
    $gridHash = $sources['grid-128.glb']
    # Service overhead: one job alone, bracketed by direct runs of the same operation on the same input.
    $before = Run-Direct @('op', 'asset.inspect', (Join-Path $root 'grid-128.glb'), '--output', (Join-Path $work 'overhead-before.json'))
    $single = Wait-Terminal (Job 'grid-128.glb' $gridHash 'single') 300
    $afterDirect = Run-Direct @('op', 'asset.inspect', (Join-Path $root 'grid-128.glb'), '--output', (Join-Path $work 'overhead-after.json'))
    $result.service_overhead = [ordered]@{ source = 'grid-128.glb'; direct_before_ms = $before.wall_ms; single_job_receipt_latency_ms = ($single.updated_at_ms - $single.created_at_ms)
        direct_after_ms = $afterDirect.wall_ms; single_job_state = $single.state }
    Check 'overhead.single_job_succeeded' ($single.state -eq 'succeeded') $result.service_overhead
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $ids = @(for ($i = 0; $i -lt $ThroughputJobs; $i++) { Job 'grid-128.glb' $gridHash "throughput-$i" })
    $receipts = @($ids | ForEach-Object { Wait-Terminal $_ 300 })
    $timer.Stop()
    $latencies = @($receipts | ForEach-Object { [double]($_.updated_at_ms - $_.created_at_ms) })
    $succeeded = @($receipts | Where-Object { $_.state -eq 'succeeded' }).Count
    $result.throughput = [ordered]@{ operation = 'asset.inspect'; source = 'grid-128.glb'; triangles = 32768; jobs = $ThroughputJobs
        succeeded = $succeeded; wall_ms = [Math]::Round($timer.Elapsed.TotalMilliseconds, 1)
        jobs_per_second = [Math]::Round($ThroughputJobs / $timer.Elapsed.TotalSeconds, 2); receipt_latency_ms = (Stat $latencies) }
    Check 'throughput.all_succeeded' ($succeeded -eq $ThroughputJobs) $result.throughput
    $reportHash = Hash (Join-Path $store "jobs/$($ids[0])/report.json")

    # ---- Cancellation ----
    $heavyHash = $sources['heavy.glb']
    $cancels = [Collections.Generic.List[object]]::new()
    for ($i = 0; $i -lt 3; $i++) {
        $id = Job 'heavy.glb' $heavyHash "cancel-$i" 120000 @{ max_overlap_candidates = 100000000 }
        $worker = Wait-Running $id
        $timer = [Diagnostics.Stopwatch]::StartNew()
        $accepted = (Send POST "/v1/jobs/$id/cancel").Status
        $receipt = Wait-Terminal $id 30
        $toReceipt = [Math]::Round($timer.Elapsed.TotalMilliseconds, 1)
        $gone = Wait-Gone $worker
        $reportStatus = (Send GET "/v1/jobs/$id/report").Status
        $cancels.Add([ordered]@{ cancel_status = $accepted; state = $receipt.state; ms_to_cancelled_receipt = $toReceipt; ms_to_worker_exit_after_receipt = $gone; report_status = $reportStatus })
        Check "cancel.$i" ($accepted -eq 200 -and $receipt.state -eq 'cancelled' -and $null -ne $gone -and $reportStatus -eq 409) $cancels[$i]
    }
    $result.cancellation = [ordered]@{ runs = $cancels; ms_to_cancelled_receipt = (Stat @($cancels | ForEach-Object { $_.ms_to_cancelled_receipt })) }

    # ---- Deadline ----
    $id = Job 'heavy.glb' $heavyHash 'deadline' 1 @{ max_overlap_candidates = 100000000 }
    $receipt = Wait-Terminal $id 30
    $result.deadline = [ordered]@{ timeout_ms = 1; state = $receipt.state; error = $receipt.PSObject.Properties['error']?.Value
        receipt_latency_ms = ($receipt.updated_at_ms - $receipt.created_at_ms) }
    Check 'deadline.failed_timeout' ($receipt.state -eq 'failed' -and $result.deadline.error -eq 'timeout') $result.deadline

    # ---- Memory limit (512 MiB per worker) ----
    $id = Job 'heavy.glb' $heavyHash 'memory-limit' 120000
    $receipt = Wait-Terminal $id 120
    $result.memory_limit = [ordered]@{ limit_mib = 512; state = $receipt.state; error = $receipt.PSObject.Properties['error']?.Value
        receipt_latency_ms = ($receipt.updated_at_ms - $receipt.created_at_ms) }
    Check 'memory_limit.failed_memory_limit' ($receipt.state -eq 'failed' -and $result.memory_limit.error -eq 'memory_limit') $result.memory_limit

    # ---- Crash recovery ----
    $id = Job 'heavy.glb' $heavyHash 'crash' 120000 @{ max_overlap_candidates = 100000000 }
    $worker = Wait-Running $id
    $server.Process.Kill()
    $serverStopped = $server.Process.WaitForExit(5000)
    $workerGone = Wait-Gone $worker
    $restart = Start-Server
    $receipt = (Send GET "/v1/jobs/$id").Json
    $earlier = Send GET "/v1/jobs/$($ids[0])/report"
    $earlierHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($earlier.Text))).ToLowerInvariant()
    $after = Job 'grid-32.glb' $sources['grid-32.glb'] 'after-restart'
    $afterReceipt = Wait-Terminal $after 60
    $result.crash_recovery = [ordered]@{ server_stopped = $serverStopped; ms_worker_exit_after_server_kill = $workerGone; restart_ready_ms = $restart.ReadyMs
        interrupted_state = $receipt.state; interrupted_error = $receipt.PSObject.Properties['error']?.Value; earlier_report_status = $earlier.Status
        earlier_report_on_disk_sha256 = $reportHash; new_job_state = $afterReceipt.state }
    Check 'crash.worker_exits_with_server' ($serverStopped -and $null -ne $workerGone) $result.crash_recovery
    Check 'crash.interrupted_job_failed' ($receipt.state -eq 'failed' -and $result.crash_recovery.interrupted_error -eq 'interrupted') $result.crash_recovery
    Check 'crash.earlier_report_served' ($earlier.Status -eq 200 -and $reportHash -eq (Hash (Join-Path $store "jobs/$($ids[0])/report.json"))) @{ status = $earlier.Status }
    Check 'crash.new_job_succeeds' ($afterReceipt.state -eq 'succeeded') @{ state = $afterReceipt.state }
    $restart.Process.Kill($true); $null = $restart.Process.WaitForExit(5000)

    # ---- Sources and GPU ----
    $changed = @($sources.Keys | Where-Object { (Hash (Join-Path $root $_)) -ne $sources[$_] })
    Check 'sources.unchanged' ($changed.Count -eq 0) @{ changed = $changed }
    $result.gpu_fallback = [ordered]@{ status = 'not_applicable'
        reason = 'The GPU renderer is an optional external DLL (preview/workbench --renderer); the package ships none and every operation measured here ran headless without it.' }
} catch {
    Check 'matrix.completed' $false @{ error = $_.Exception.Message; at = $_.InvocationInfo.PositionMessage }
} finally {
    foreach ($process in $servers) { try { if (-not $process.HasExited) { $process.Kill($true); $null = $process.WaitForExit(5000) } } catch { } }
    $result.finished_utc = [DateTime]::UtcNow.ToString('o')
    $result.failed_checks = $failures
    $result.passed = ($failures -eq 0)
    if (-not $Report) {
        $Report = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot ('../out/release-qualification/job-matrix-' + $startedUtc.ToString('yyyyMMddTHHmmssZ') + '.json')))
    }
    [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($Report)) | Out-Null
    [IO.File]::WriteAllText($Report, ($result | ConvertTo-Json -Depth 12), [Text.UTF8Encoding]::new($false))
    if (Test-Path -LiteralPath $work) { Remove-Item -LiteralPath $work -Recurse -Force }
}
Write-Host "job matrix: $($result.checks.Count - $failures)/$($result.checks.Count) checks passed; result $Report"
if ($failures) { exit 1 }
