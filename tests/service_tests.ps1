param([Parameter(Mandatory = $true)][string]$Exe)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Exe = (Resolve-Path -LiteralPath $Exe).Path
$workRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out/test-work'))
$work = Join-Path $workRoot ([Guid]::NewGuid().ToString('N'))
$ctx = @{ Count = 0; Token = [Guid]::NewGuid().ToString('N') + [Guid]::NewGuid().ToString('N');
    Exe = $Exe; Work = $work; Processes = [Collections.Generic.List[object]]::new();
    Root = (Join-Path $work 'assets'); Store = (Join-Path $work 'assets/store');
    Client = [Net.Http.HttpClient]::new(); Port = 0 }
$ctx.Client.Timeout = [TimeSpan]::FromSeconds(5)
$ctx.Client.DefaultRequestHeaders.ConnectionClose = $true   # a new connection per request: the server closes an idle one after 2 s, which can drop a POST sent at that moment
$junction = $null

function Check($Context, $Condition, [string]$Message) {
    if (-not $Condition) { throw "Assertion failed: $Message" }
    $Context.Count++
}

function Free-Port {
    $listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
    $listener.Start()
    try { return $listener.LocalEndpoint.Port } finally { $listener.Stop() }
}

function Start-ServiceProcess($Context, [int]$Port, [string]$Token) {
    $info = [Diagnostics.ProcessStartInfo]::new()
    $info.FileName = $Context.Exe
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    foreach ($arg in @('serve', '--root', $Context.Root, '--store', $Context.Store, '--port', "$Port")) {
        $info.ArgumentList.Add($arg)
    }
    $info.Environment['UZASSET_TOKEN'] = $Token
    $process = [Diagnostics.Process]::new()
    $process.StartInfo = $info
    if (-not $process.Start()) { throw 'Service process did not start' }
    $record = @{ Process = $process; Out = $process.StandardOutput.ReadToEndAsync(); Err = $process.StandardError.ReadToEndAsync() }
    $Context.Processes.Add($record)
    return $record
}

function Request($Context, [string]$Method, [string]$Path, $Body = $null,
                 [string]$Auth = 'valid', [string]$Origin = '', [string]$HostHeader = '') {
    $message = [Net.Http.HttpRequestMessage]::new([Net.Http.HttpMethod]::new($Method), "http://127.0.0.1:$($Context.Port)$Path")
    try {
        if ($Auth -ne 'absent') {
            $value = if ($Auth -eq 'valid') { $Context.Token } else { 'invalid-test-token' }
            $message.Headers.Authorization = [Net.Http.Headers.AuthenticationHeaderValue]::new('Bearer', $value)
        }
        if ($Origin) { $null = $message.Headers.TryAddWithoutValidation('Origin', $Origin) }
        if ($HostHeader) { $message.Headers.Host = $HostHeader }
        if ($null -ne $Body) {
            $text = if ($Body -is [string]) { $Body } else { $Body | ConvertTo-Json -Depth 20 -Compress }
            $message.Content = [Net.Http.StringContent]::new($text, [Text.Encoding]::UTF8, 'application/json')
        }
        $response = $Context.Client.SendAsync($message).GetAwaiter().GetResult()
        try {
            $text = $response.Content.ReadAsStringAsync().GetAwaiter().GetResult()
            Check $Context (-not $text.Contains($Context.Token)) 'API never reflects bearer secret'
            return @{ Status = [int]$response.StatusCode; Json = ($text | ConvertFrom-Json); Text = $text }
        } finally { $response.Dispose() }
    } finally { $message.Dispose() }
}

function Ready($Context, $Server) {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while ($timer.Elapsed.TotalSeconds -lt 10) {
        if ($Server.Process.HasExited) { throw 'Service exited before readiness' }
        try { if ((Request $Context GET '/health').Status -eq 200) { return } } catch { }
        Start-Sleep -Milliseconds 30
    }
    throw 'Service readiness timed out'
}

function Body([string]$InputName, [string]$Hash, [string]$Key, [int]$Timeout = 30000) {
    return @{ schema_version = 1; operation = 'asset.inspect'; operation_version = 1;
        input = $InputName; source_sha256 = $Hash; idempotency_key = $Key; timeout_ms = $Timeout }
}

function Wait-Job($Context, [string]$Id, [int]$Seconds = 15) {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while ($timer.Elapsed.TotalSeconds -lt $Seconds) {
        $result = Request $Context GET "/v1/jobs/$Id"
        Check $Context ($result.Status -eq 200) 'job polling succeeds'
        if ($result.Json.state -in @('succeeded', 'failed', 'cancelled')) { return $result.Json }
        Start-Sleep -Milliseconds 20
    }
    throw 'Job did not reach terminal state within fixture deadline'
}

function Wait-Worker($Context, [string]$Id) {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while ($timer.Elapsed.TotalSeconds -lt 8) {
        $receipt = (Request $Context GET "/v1/jobs/$Id").Json
        if ($receipt.state -eq 'running' -and $receipt.PSObject.Properties.Name -contains 'worker_pid' -and $receipt.worker_pid) {
            return [int]$receipt.worker_pid
        }
        if ($receipt.state -in @('succeeded','failed','cancelled')) { throw 'Heavy fixture ended before worker observation' }
        Start-Sleep -Milliseconds 10
    }
    throw 'Running worker not observed'
}

function Check-WorkerGone($Context, [int]$WorkerId, [string]$Reason) {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while ($timer.Elapsed.TotalSeconds -lt 5) {
        $process = Get-Process -Id $WorkerId -ErrorAction SilentlyContinue
        if ($null -eq $process) { Check $Context $true 'owned worker stopped'; return }
        if ($process.HasExited) { $process.Dispose(); Check $Context $true 'owned worker exited'; return }
        $process.Dispose()
        Start-Sleep -Milliseconds 20
    }
    throw "Owned worker $WorkerId remains active after $Reason"
}

function Write-Glb([string]$Path, [int]$Triangles = 1) {
    # Repeated index triples keep the cancellation fixture compact but expensive to inspect.
    # TEXCOORD_0 holds Blender UVs (0,0) (1,0) (0,1) stored glTF-style (v_file = 1 - v): asset.inspect reads them back
    # in the UDIM convention, so the front-facing triangle is clean (positive UV area, UDIM 1001).
    $stream = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($stream)
    foreach ($value in [single[]]@(0,0,0, 1,0,0, 0,1,0, 0,1, 1,1, 0,0)) { $writer.Write($value) }
    for ($i = 0; $i -lt $Triangles; $i++) { $writer.Write([uint16]0); $writer.Write([uint16]1); $writer.Write([uint16]2) }
    $bytes = $stream.ToArray()
    $writer.Dispose(); $stream.Dispose()
    $doc = @{
        asset = @{ version = '2.0' }; scene = 0; scenes = @(@{ nodes = @(0) }); nodes = @(@{ mesh = 0 })
        meshes = @(@{ primitives = @(@{ attributes = @{ POSITION = 0; TEXCOORD_0 = 1 }; indices = 2; mode = 4 }) })
        buffers = @(@{ byteLength = $bytes.Length })
        bufferViews = @(@{ buffer = 0; byteOffset = 0; byteLength = 36 }, @{ buffer = 0; byteOffset = 36; byteLength = 24 },
            @{ buffer = 0; byteOffset = 60; byteLength = 6 * $Triangles })
        accessors = @(@{ bufferView = 0; componentType = 5126; count = 3; type = 'VEC3'; min = @(0,0,0); max = @(1,1,0) },
            @{ bufferView = 1; componentType = 5126; count = 3; type = 'VEC2' },
            @{ bufferView = 2; componentType = 5123; count = 3 * $Triangles; type = 'SCALAR' })
    }
    $json = [Text.Encoding]::UTF8.GetBytes(($doc | ConvertTo-Json -Depth 20 -Compress))
    $jsonSize = [int]([Math]::Ceiling($json.Length / 4.0) * 4)
    $binSize = [int]([Math]::Ceiling($bytes.Length / 4.0) * 4)
    $stream = [IO.File]::Create($Path)
    $writer = [IO.BinaryWriter]::new($stream)
    try {
        $writer.Write([uint32]0x46546C67); $writer.Write([uint32]2)
        $writer.Write([uint32](12 + 8 + $jsonSize + 8 + $binSize))
        $writer.Write([uint32]$jsonSize); $writer.Write([uint32]0x4E4F534A); $writer.Write([byte[]]$json)
        for ($i = $json.Length; $i -lt $jsonSize; $i++) { $writer.Write([byte]32) }
        $writer.Write([uint32]$binSize); $writer.Write([uint32]0x004E4942); $writer.Write([byte[]]$bytes)
        for ($i = $bytes.Length; $i -lt $binSize; $i++) { $writer.Write([byte]0) }
    } finally { $writer.Dispose(); $stream.Dispose() }
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

try {
    [IO.Directory]::CreateDirectory($ctx.Root) | Out-Null
    [IO.Directory]::CreateDirectory($ctx.Store) | Out-Null
    $tinyPath = Join-Path $ctx.Root 'tiny fixture.glb'
    $tinyHash = Write-Glb $tinyPath
    $heavyHash = Write-Glb (Join-Path $ctx.Root 'heavy.glb') 6000
    $outside = Join-Path $work 'outside'
    [IO.Directory]::CreateDirectory($outside) | Out-Null
    $outsideHash = Write-Glb (Join-Path $outside 'outside.glb')
    $weak = Start-ServiceProcess $ctx (Free-Port) 'too-short'
    Check $ctx ($weak.Process.WaitForExit(5000)) 'weak token rejected without starting listener'
    Check $ctx ($weak.Process.ExitCode -ne 0) 'weak token exits nonzero'
    $ctx.Port = Free-Port
    $server = Start-ServiceProcess $ctx $ctx.Port $ctx.Token
    Ready $ctx $server
    foreach ($path in @('/health','/v1/capabilities','/v1/jobs','/v1/jobs/unknown','/v1/jobs/unknown/report')) {
        Check $ctx ((Request $ctx GET $path -Auth absent).Status -eq 401) 'endpoint requires authentication'
        Check $ctx ((Request $ctx GET $path -Auth wrong).Status -eq 401) 'wrong bearer rejected'
    }
    foreach ($origin in @('null','https://example.invalid',"http://127.0.0.1:$($ctx.Port)")) {
        Check $ctx ((Request $ctx GET '/health' -Origin $origin).Status -eq 403) 'all Origin headers rejected'
    }
    Check $ctx ((Request $ctx GET '/health' -HostHeader 'example.invalid').Status -eq 403) 'foreign Host rejected'
    Check $ctx ((Request $ctx GET '/health?token=ignored').Status -eq 400) 'queries rejected'
    Check $ctx ((Request $ctx GET '/health' -HostHeader "localhost:$($ctx.Port)").Status -eq 200) 'localhost Host allowed'

    $lease = Start-ServiceProcess $ctx (Free-Port) $ctx.Token
    Check $ctx ($lease.Process.WaitForExit(5000)) 'second store owner rejected'
    Check $ctx ($lease.Process.ExitCode -ne 0) 'store lease conflict exits nonzero'
    $request = Body 'tiny fixture.glb' $tinyHash 'clean-request'
    $accepted = Request $ctx POST '/v1/jobs' $request
    Check $ctx ($accepted.Status -eq 202) 'valid submit accepted'
    $id = $accepted.Json.id
    $same = Request $ctx POST '/v1/jobs' $request
    Check $ctx ($same.Status -eq 202 -and $same.Json.id -eq $id) 'same request reuses job'
    $changed = Body 'tiny fixture.glb' $tinyHash 'clean-request'
    $changed.options = @{ texture_width = 1024 }
    Check $ctx ((Request $ctx POST '/v1/jobs' $changed).Status -eq 409) 'changed request key conflicts'
    $done = Wait-Job $ctx $id
    Check $ctx ($done.state -eq 'succeeded') 'clean inspection succeeds'
    $report = Request $ctx GET "/v1/jobs/$id/report"
    Check $ctx ($report.Status -eq 200 -and $report.Json.diagnostics_pass) 'successful report available'
    Check $ctx ([Math]::Abs($report.Json.uv.faces[0].density_px_cm - 40.96) -lt 1e-8) 'worker density correct'
    $reportHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($report.Text)))
    $list = Request $ctx GET '/v1/jobs'
    Check $ctx ($list.Status -eq 200 -and @($list.Json | Where-Object id -EQ $id).Count -eq 1) 'job list contains one matching job'
    $storeInput = Request $ctx POST '/v1/jobs' (Body "STORE/jobs/$id/input.glb" $tinyHash 'store-case-escape')
    Check $ctx ($storeInput.Status -eq 422) 'mixed-case store path cannot become input'

    foreach ($bad in @(
        @{ schema_version = 1 },
        (Body '../outside/outside.glb' $outsideHash 'traversal'),
        (Body (Join-Path $outside 'outside.glb') $outsideHash 'absolute'),
        (Body 'tiny fixture.glb' ('0' * 64) 'wrong-hash')
    )) {
        $response = Request $ctx POST '/v1/jobs' $bad
        Check $ctx ($response.Status -ge 400 -and $response.Status -lt 500) 'invalid request rejected'
    }
    $unknown = Body 'tiny fixture.glb' $tinyHash 'unknown-field'
    $unknown.command = 'ignored-shell-must-not-exist'
    Check $ctx ((Request $ctx POST '/v1/jobs' $unknown).Status -eq 400) 'unknown request fields rejected'
    $boolean = Body 'tiny fixture.glb' $tinyHash 'boolean-number'
    $boolean.timeout_ms = $true
    Check $ctx ((Request $ctx POST '/v1/jobs' $boolean).Status -eq 400) 'boolean numeric field rejected'
    $zero = Body 'tiny fixture.glb' $tinyHash 'zero-deadline'
    $zero.timeout_ms = 0
    Check $ctx ((Request $ctx POST '/v1/jobs' $zero).Status -eq 422) 'unsigned zero deadline rejected'
    $zeroOption = Body 'tiny fixture.glb' $tinyHash 'zero-width'
    $zeroOption.options = @{ texture_width = 0 }
    Check $ctx ((Request $ctx POST '/v1/jobs' $zeroOption).Status -eq 422) 'unsigned zero dimension rejected'
    Check $ctx ((Request $ctx POST '/v1/jobs' '{malformed').Status -eq 400) 'malformed JSON rejected'
    $junction = Join-Path $ctx.Root 'escape'
    New-Item -ItemType Junction -Path $junction -Target $outside | Out-Null
    $escape = Request $ctx POST '/v1/jobs' (Body 'escape/outside.glb' $outsideHash 'junction-escape')
    Check $ctx ($escape.Status -ge 400 -and $escape.Status -lt 500) 'junction escape rejected'

    $defect = Body 'tiny fixture.glb' $tinyHash 'diagnostic-defect'
    $defect.options = @{ density_floor_px_cm = 50 }
    $defectId = (Request $ctx POST '/v1/jobs' $defect).Json.id
    Check $ctx ((Wait-Job $ctx $defectId).state -eq 'succeeded') 'CLI defect exit is completed job'
    Check $ctx (-not (Request $ctx GET "/v1/jobs/$defectId/report").Json.diagnostics_pass) 'defect report not approved'
    $cancel = Body 'heavy.glb' $heavyHash 'cancel-request'
    $cancel.options = @{ max_overlap_candidates = 100000000 }
    $cancelId = (Request $ctx POST '/v1/jobs' $cancel).Json.id
    $worker = Wait-Worker $ctx $cancelId
    Check $ctx ((Request $ctx POST "/v1/jobs/$cancelId/cancel").Status -eq 200) 'cancel accepted'
    Check $ctx ((Wait-Job $ctx $cancelId).state -eq 'cancelled') 'cancellation durable terminal state'
    Check-WorkerGone $ctx $worker 'cancelled receipt'
    Check $ctx ((Request $ctx GET "/v1/jobs/$cancelId/report").Status -eq 409) 'cancelled report unavailable'
    $deadline = Body 'heavy.glb' $heavyHash 'deadline-request' 1
    $deadline.options = @{ max_overlap_candidates = 100000000 }
    $deadlineId = (Request $ctx POST '/v1/jobs' $deadline).Json.id
    $expired = Wait-Job $ctx $deadlineId
    Check $ctx ($expired.state -eq 'failed' -and $expired.error -eq 'timeout') 'one millisecond deadline fails bounded heavy job'

    $crash = Body 'heavy.glb' $heavyHash 'crash-request'
    $crash.options = @{ max_overlap_candidates = 100000000 }
    $crashId = (Request $ctx POST '/v1/jobs' $crash).Json.id
    $crashWorker = Wait-Worker $ctx $crashId
    # Kill only the server: worker death must come from its kill-on-close Job Object.
    $server.Process.Kill()
    Check $ctx ($server.Process.WaitForExit(5000)) 'owned server stopped'
    Check-WorkerGone $ctx $crashWorker 'server crash'
    $ctx.Port = Free-Port
    $server = Start-ServiceProcess $ctx $ctx.Port $ctx.Token
    Ready $ctx $server
    $interrupted = (Request $ctx GET "/v1/jobs/$crashId").Json
    Check $ctx ($interrupted.state -eq 'failed' -and $interrupted.error -eq 'interrupted') 'restart marks interrupted job failed'
    $retry = Request $ctx POST '/v1/jobs' $request
    Check $ctx ($retry.Status -eq 202 -and $retry.Json.id -eq $id) 'idempotency survives restart'
    $recovered = Request $ctx GET "/v1/jobs/$id/report"
    $recoveredHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($recovered.Text)))
    Check $ctx ($recoveredHash -eq $reportHash) 'completed report immutable across restart'
    Check $ctx ((Get-FileHash -LiteralPath $tinyPath).Hash.ToLowerInvariant() -eq $tinyHash) 'source preserved'
    Check $ctx ((Get-FileHash -LiteralPath (Join-Path $outside 'outside.glb')).Hash.ToLowerInvariant() -eq $outsideHash) 'outside source preserved'
    $persisted = Join-Path $ctx.Store "jobs/$id/report.json"
    $tampered = Get-Content -LiteralPath $persisted -Raw | ConvertFrom-Json -AsHashtable
    $tampered.diagnostics_pass = $false
    [IO.File]::WriteAllText($persisted, ($tampered | ConvertTo-Json -Depth 30), [Text.UTF8Encoding]::new($false))
    $tamperResponse = Request $ctx GET "/v1/jobs/$id/report"
    Check $ctx ($tamperResponse.Status -ge 400) 'modified persisted report rejected'
    $server.Process.Kill()
    Check $ctx ($server.Process.WaitForExit(5000)) 'owned server stopped before corrupt recovery'
    $ctx.Port = Free-Port
    $corruptRecovery = Start-ServiceProcess $ctx $ctx.Port $ctx.Token
    Check $ctx ($corruptRecovery.Process.WaitForExit(5000)) 'tampered successful report prevents startup promptly'
    Check $ctx ($corruptRecovery.Process.ExitCode -ne 0) 'corrupt recovery exits nonzero'
    Write-Output "Service integration checks passed: $($ctx.Count)"
} finally {
    $secretLogged = $false
    foreach ($record in $ctx.Processes) {
        try {
            if (-not $record.Process.HasExited) { $record.Process.Kill($true); $null = $record.Process.WaitForExit(5000) }
            if ($record.Process.HasExited) {
                foreach ($text in @($record.Out.GetAwaiter().GetResult(), $record.Err.GetAwaiter().GetResult())) {
                    if ($text.Contains($ctx.Token)) { $secretLogged = $true }
                }
            }
        } finally { $record.Process.Dispose() }
    }
    $ctx.Client.Dispose()
    $resolved = [IO.Path]::GetFullPath($work)
    $prefix = $workRoot.TrimEnd([IO.Path]::DirectorySeparatorChar) + [IO.Path]::DirectorySeparatorChar
    if (-not $resolved.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase) -or
        [IO.Path]::GetFileName($resolved) -notmatch '^[0-9a-f]{32}$') { throw 'Unsafe owned-fixture cleanup path' }
    if ($junction -and (Test-Path -LiteralPath $junction)) { [IO.Directory]::Delete($junction) }
    if (Test-Path -LiteralPath $resolved) { Remove-Item -LiteralPath $resolved -Recurse -Force }
    if ($secretLogged) { throw 'Service logged bearer secret' }
}
