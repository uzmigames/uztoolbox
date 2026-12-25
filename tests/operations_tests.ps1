param([Parameter(Mandatory = $true)][string]$Exe)
# Frontend parity of the shared operation dispatcher: CLI, HTTP jobs and MCP run uv.islands, geometry.validate,
# geometry.lod and bake.normal_ao with equal reports; bake outputs are published only with a succeeded receipt.

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Exe = (Resolve-Path -LiteralPath $Exe).Path
$workRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out/test-work'))
$work = Join-Path $workRoot ([Guid]::NewGuid().ToString('N'))
$ctx = @{ Count = 0; Token = [Guid]::NewGuid().ToString('N') + [Guid]::NewGuid().ToString('N');
    Exe = $Exe; Work = $work; Processes = [Collections.Generic.List[object]]::new();
    Root = (Join-Path $work 'assets'); Store = (Join-Path $work 'store'); McpStore = (Join-Path $work 'mcp-store');
    Client = [Net.Http.HttpClient]::new(); Port = 0; NextId = 1 }
$ctx.Client.Timeout = [TimeSpan]::FromSeconds(10)
$ctx.Client.DefaultRequestHeaders.ConnectionClose = $true   # a new connection per request: the server closes an idle one after 2 s, which can drop a POST sent at that moment

function Check($Condition, [string]$Message) {
    if (-not $Condition) { throw "Assertion failed: $Message" }
    $ctx.Count++
}

function Free-Port {
    $listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
    $listener.Start()
    try { return $listener.LocalEndpoint.Port } finally { $listener.Stop() }
}

function Start-Owned([string[]]$Arguments, [bool]$Stdin = $false, [hashtable]$Environment = @{}) {
    $info = [Diagnostics.ProcessStartInfo]::new()
    $info.FileName = $ctx.Exe
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardInput = $Stdin
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    if ($Stdin) {
        $info.StandardInputEncoding = [Text.UTF8Encoding]::new($false)
        $info.StandardOutputEncoding = [Text.UTF8Encoding]::new($false)
    }
    foreach ($arg in $Arguments) { $info.ArgumentList.Add($arg) }
    $null = $info.Environment.Remove('UZASSET_TOKEN')
    foreach ($key in $Environment.Keys) { $info.Environment[$key] = $Environment[$key] }
    $process = [Diagnostics.Process]::new()
    $process.StartInfo = $info
    if (-not $process.Start()) { throw 'Process did not start' }
    $record = @{ Process = $process; Err = $process.StandardError.ReadToEndAsync() }
    if (-not $Stdin) { $record.Out = $process.StandardOutput.ReadToEndAsync() }
    $ctx.Processes.Add($record)
    return $record
}

function Run-Cli([string[]]$Arguments) {
    $record = Start-Owned $Arguments
    Check ($record.Process.WaitForExit(60000)) "CLI $($Arguments[0]) finishes"
    return $record.Process.ExitCode
}

function Start-Service {
    $ctx.Port = Free-Port
    $server = Start-Owned @('serve', '--root', $ctx.Root, '--store', $ctx.Store, '--port', "$($ctx.Port)") $false @{ UZASSET_TOKEN = $ctx.Token }
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while ($timer.Elapsed.TotalSeconds -lt 10) {
        if ($server.Process.HasExited) { return $server }
        try { if ((Request GET '/health').Status -eq 200) { return $server } } catch { }
        Start-Sleep -Milliseconds 30
    }
    throw 'Service readiness timed out'
}

function Request([string]$Method, [string]$Path, $Body = $null) {
    $message = [Net.Http.HttpRequestMessage]::new([Net.Http.HttpMethod]::new($Method), "http://127.0.0.1:$($ctx.Port)$Path")
    try {
        $message.Headers.Authorization = [Net.Http.Headers.AuthenticationHeaderValue]::new('Bearer', $ctx.Token)
        if ($null -ne $Body) {
            $text = if ($Body -is [string]) { $Body } else { $Body | ConvertTo-Json -Depth 20 -Compress }
            $message.Content = [Net.Http.StringContent]::new($text, [Text.Encoding]::UTF8, 'application/json')
        }
        $response = $ctx.Client.SendAsync($message).GetAwaiter().GetResult()
        try {
            $text = $response.Content.ReadAsStringAsync().GetAwaiter().GetResult()
            return @{ Status = [int]$response.StatusCode; Json = ($text | ConvertFrom-Json -AsHashtable -Depth 64); Text = $text }
        } finally { $response.Dispose() }
    } finally { $message.Dispose() }
}

function Wait-Job([string]$Id, [int]$Seconds = 60) {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while ($timer.Elapsed.TotalSeconds -lt $Seconds) {
        $result = Request GET "/v1/jobs/$Id"
        if ($result.Json.state -in @('succeeded', 'failed', 'cancelled')) { return $result.Json }
        Start-Sleep -Milliseconds 20
    }
    throw "Job $Id did not reach a terminal state"
}

function Wait-Worker([string]$Id) {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while ($timer.Elapsed.TotalSeconds -lt 10) {
        $receipt = (Request GET "/v1/jobs/$Id").Json
        if ($receipt.state -eq 'running' -and $receipt.ContainsKey('worker_pid')) { return [int]$receipt.worker_pid }
        if ($receipt.state -in @('succeeded', 'failed', 'cancelled')) { throw 'Heavy bake ended before worker observation' }
        Start-Sleep -Milliseconds 10
    }
    throw 'Running bake worker not observed'
}

# Square grid in the XY plane at height Z, normal +Z, UVs spanning the 0..1 tile; N x N cells.
function Write-Grid([string]$Path, [int]$N, [double]$Z = 0.0) {
    $memory = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($memory)
    $count = ($N + 1) * ($N + 1)
    for ($y = 0; $y -le $N; $y++) { for ($x = 0; $x -le $N; $x++) {
        $writer.Write([single]($x / $N)); $writer.Write([single]($y / $N)); $writer.Write([single]$Z) } }
    for ($y = 0; $y -le $N; $y++) { for ($x = 0; $x -le $N; $x++) {
        $writer.Write([single]($x / $N)); $writer.Write([single](1.0 - $y / $N)) } }
    for ($y = 0; $y -lt $N; $y++) { for ($x = 0; $x -lt $N; $x++) {
        $a = [uint32]($y * ($N + 1) + $x); $b = $a + 1; $d = [uint32]($a + $N + 1); $c = $d + 1
        foreach ($i in @($a, $b, $c, $a, $c, $d)) { $writer.Write([uint32]$i) } } }
    $bytes = $memory.ToArray()
    $writer.Dispose(); $memory.Dispose()
    $positions = 12 * $count; $uvs = 8 * $count; $indices = 24 * $N * $N
    $doc = @{
        asset = @{ version = '2.0' }; scene = 0; scenes = @(@{ nodes = @(0) }); nodes = @(@{ mesh = 0 })
        meshes = @(@{ primitives = @(@{ attributes = @{ POSITION = 0; TEXCOORD_0 = 1 }; indices = 2; mode = 4 }) })
        buffers = @(@{ byteLength = $bytes.Length })
        bufferViews = @(@{ buffer = 0; byteOffset = 0; byteLength = $positions },
            @{ buffer = 0; byteOffset = $positions; byteLength = $uvs },
            @{ buffer = 0; byteOffset = $positions + $uvs; byteLength = $indices })
        accessors = @(@{ bufferView = 0; componentType = 5126; count = $count; type = 'VEC3'; min = @(0, 0, $Z); max = @(1, 1, $Z) },
            @{ bufferView = 1; componentType = 5126; count = $count; type = 'VEC2' },
            @{ bufferView = 2; componentType = 5125; count = 6 * $N * $N; type = 'SCALAR' })
    }
    $json = [Text.Encoding]::UTF8.GetBytes(($doc | ConvertTo-Json -Depth 20 -Compress))
    $jsonSize = [int]([Math]::Ceiling($json.Length / 4.0) * 4)
    $binSize = [int]([Math]::Ceiling($bytes.Length / 4.0) * 4)
    $file = [IO.File]::Create($Path)
    $writer = [IO.BinaryWriter]::new($file)
    try {
        foreach ($value in [uint32[]]@(0x46546C67, 2, (28 + $jsonSize + $binSize), $jsonSize, 0x4E4F534A)) { $writer.Write($value) }
        $writer.Write([byte[]]$json)
        for ($i = $json.Length; $i -lt $jsonSize; $i++) { $writer.Write([byte]32) }
        $writer.Write([uint32]$binSize); $writer.Write([uint32]0x004E4942); $writer.Write([byte[]]$bytes)
        for ($i = $bytes.Length; $i -lt $binSize; $i++) { $writer.Write([byte]0) }
    } finally { $writer.Dispose(); $file.Dispose() }
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

function Single-Body([string]$Operation, [string]$InputName, [string]$Hash, [string]$Key, $Options = @{}) {
    return @{ schema_version = 1; operation = $Operation; operation_version = 1; input = $InputName;
        source_sha256 = $Hash; idempotency_key = $Key; timeout_ms = 120000; options = $Options }
}

function Bake-Body([string]$Low, [string]$LowHash, [string]$High, [string]$HighHash, [string]$Key, $Options) {
    return @{ schema_version = 1; operation = 'bake.normal_ao'; operation_version = 1; idempotency_key = $Key;
        timeout_ms = 300000; options = $Options;
        sources = @{ low = @{ input = $Low; source_sha256 = $LowHash }; high = @{ input = $High; source_sha256 = $HighHash } } }
}

# Reports compare equal except for timing and the absolute path of the read source (CLI file vs job snapshot).
function Comparable($Report) {
    $copy = $Report | ConvertTo-Json -Depth 64 | ConvertFrom-Json -AsHashtable -Depth 64
    foreach ($field in @('source_files', 'high_source_files')) {
        if ($copy.ContainsKey($field)) { foreach ($file in $copy[$field]) { $file.path = '' } }
    }
    if ($copy.ContainsKey('summary') -and $copy.summary.ContainsKey('seconds')) { $copy.summary.seconds = 0 }
    return ($copy | ConvertTo-Json -Depth 64 -Compress)
}

function Mcp-Line($Server, $Message) {
    $Server.Process.StandardInput.WriteLine(($Message | ConvertTo-Json -Depth 64 -Compress))
    $Server.Process.StandardInput.Flush()
}

function Mcp-Rpc($Server, [string]$Method, $Parameters) {
    $ctx.NextId++
    Mcp-Line $Server @{ jsonrpc = '2.0'; id = $ctx.NextId; method = $Method; params = $Parameters }
    $read = $Server.Process.StandardOutput.ReadLineAsync()
    if (-not $read.Wait(20000)) { throw 'MCP response deadline exceeded' }
    $response = ConvertFrom-Json -InputObject $read.GetAwaiter().GetResult() -AsHashtable -Depth 64
    Check ($response.id -eq $ctx.NextId) 'MCP response id matches'
    return $response
}

function Mcp-Tool($Server, [string]$Name, $Arguments) {
    $response = Mcp-Rpc $Server 'tools/call' @{ name = $Name; arguments = $Arguments }
    Check ($response.ContainsKey('result')) "MCP tool $Name returns a result"
    return $response.result
}

function Mcp-Wait($Server, [string]$Id) {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while ($timer.Elapsed.TotalSeconds -lt 60) {
        $job = (Mcp-Tool $Server 'jobs_get' @{ id = $Id }).structuredContent
        if ($job.state -in @('succeeded', 'failed', 'cancelled')) { return $job }
        Start-Sleep -Milliseconds 20
    }
    throw 'MCP job did not reach a terminal state'
}

try {
    [IO.Directory]::CreateDirectory($ctx.Root) | Out-Null
    $outside = Join-Path $work 'outside'
    [IO.Directory]::CreateDirectory($outside) | Out-Null
    $low = Join-Path $ctx.Root 'quad low.glb'
    $lowHash = Write-Grid $low 1
    $highHash = Write-Grid (Join-Path $ctx.Root 'high.glb') 8
    $farHash = Write-Grid (Join-Path $ctx.Root 'far.glb') 8 1.0
    $heavyHash = Write-Grid (Join-Path $ctx.Root 'heavy.glb') 160
    $outsideHash = Write-Grid (Join-Path $outside 'outside.glb') 1

    $server = Start-Service
    Check (-not $server.Process.HasExited) 'service starts'
    $registry = Request GET '/v1/operations'
    Check ($registry.Status -eq 200) 'operation registry served'
    $names = @($registry.Json.operations | ForEach-Object { $_.name })
    foreach ($name in @('asset.inspect', 'uv.islands', 'geometry.validate', 'geometry.lod', 'bake.normal_ao')) {
        Check ($names -contains $name) "registry lists $name"
    }
    foreach ($operation in $registry.Json.operations) {
        Check ($operation.version -eq 1 -and $operation.parameters_schema.type -eq 'object' -and
            -not $operation.parameters_schema.additionalProperties -and @($operation.capabilities).Count -ge 2) "registry entry $($operation.name) complete"
        $kinds = @($operation.source_kinds)
        Check ($kinds.Count -eq @($operation.sources).Count -and @($kinds | Where-Object { $_ -notin @('glb', 'json', 'uzsource', 'fbx') }).Count -eq 0) "registry entry $($operation.name) declares one kind per source"
    }
    foreach ($name in @('asset.inspect', 'uv.islands', 'geometry.validate', 'geometry.lod', 'bake.normal_ao')) {
        $entry = @($registry.Json.operations | Where-Object { $_.name -eq $name })[0]
        Check (@($entry.source_kinds | Where-Object { $_ -ne 'glb' }).Count -eq 0) "$name sources are glb"
    }
    $bakeEntry = @($registry.Json.operations | Where-Object { $_.name -eq 'bake.normal_ao' })[0]
    Check ($bakeEntry.writes_outputs -and (@($bakeEntry.sources) -join ',') -eq 'low,high') 'bake declares two sources and outputs'
    $capabilities = (Request GET '/v1/capabilities').Json
    Check (@($capabilities.operations).Count -eq @($registry.Json.operations).Count -and @($capabilities.operations).Count -ge 5) 'capabilities list every registered operation'

    # Single-source operations: CLI and job reports are equal.
    $cases = @(
        @{ Operation = 'uv.islands'; Command = 'uv-islands'; Options = @{ texture_width = 2048; padding_px = 4.0 };
           Flags = @('--width', '2048', '--padding', '4') },
        @{ Operation = 'geometry.validate'; Command = 'validate'; Options = @{ self_intersections = $true };
           Flags = @('--self-intersections') },
        @{ Operation = 'geometry.lod'; Command = 'lod'; Options = @{ ratios = @(1.0, 0.5); samples = 500 };
           Flags = @('--ratios', '1,0.5', '--samples', '500') })
    foreach ($case in $cases) {
        $accepted = Request POST '/v1/jobs' (Single-Body $case.Operation 'quad low.glb' $lowHash "parity-$($case.Command)" $case.Options)
        Check ($accepted.Status -eq 202) "$($case.Operation) job accepted"
        $done = Wait-Job $accepted.Json.id
        Check ($done.state -eq 'succeeded') "$($case.Operation) job succeeds"
        Check (-not $done.ContainsKey('outputs')) "$($case.Operation) publishes no output files"
        $jobReport = (Request GET "/v1/jobs/$($accepted.Json.id)/report").Json
        Check ($jobReport.operation -eq $case.Operation -and $jobReport.source_files[0].sha256 -eq $lowHash) "$($case.Operation) report names the exact source"
        $cliPath = Join-Path $work "$($case.Command).json"
        $code = Run-Cli (@($case.Command, $low) + $case.Flags + @('--output', $cliPath))
        Check ($code -eq 0 -or $code -eq 2) "$($case.Command) CLI completes"
        $cliReport = Get-Content -LiteralPath $cliPath -Raw | ConvertFrom-Json -AsHashtable -Depth 64
        Check ((Comparable $cliReport) -ceq (Comparable $jobReport)) "$($case.Operation) CLI and job reports are equal"
        Check (($code -eq 0) -eq $jobReport.diagnostics_pass) "$($case.Operation) exit code matches diagnostics"
    }

    # Bake: the job publishes the maps with its receipt; the CLI writes the same maps and report.
    $bakeOptions = @{ resolution = 64; ao_samples = 8; padding_px = 2; threads = 2 }
    $bakeBody = Bake-Body 'quad low.glb' $lowHash 'high.glb' $highHash 'parity-bake' $bakeOptions
    $bake = Request POST '/v1/jobs' $bakeBody
    Check ($bake.Status -eq 202) 'bake job accepted'
    $bakeId = $bake.Json.id
    Check ((Request POST '/v1/jobs' $bakeBody).Json.id -eq $bakeId) 'bake idempotent retry reuses job'
    $bakeDone = Wait-Job $bakeId
    Check ($bakeDone.state -eq 'succeeded') 'bake job succeeds'
    $jobDir = Join-Path $ctx.Store "jobs/$bakeId"
    Check (-not (Test-Path -LiteralPath (Join-Path $jobDir 'staging'))) 'bake staging removed after publication'
    $published = @($bakeDone.outputs)
    Check ($published.Count -eq 2) 'bake receipt lists normal and AO maps'
    foreach ($output in $published) {
        $file = Join-Path $jobDir "outputs/$($output.name)"
        Check ((Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash.ToLowerInvariant() -eq $output.sha256) "published $($output.name) matches receipt"
    }
    $bakeReport = (Request GET "/v1/jobs/$bakeId/report").Json
    Check ($bakeReport.high_source_files[0].sha256 -eq $highHash) 'bake report names the exact high source'
    $cliBake = Join-Path $work 'cli-bake'
    $code = Run-Cli @('bake', '--low', $low, '--high', (Join-Path $ctx.Root 'high.glb'), '--output-dir', $cliBake,
        '--resolution', '64', '--ao-samples', '8', '--padding', '2', '--threads', '1')
    Check ($code -eq 0) 'bake CLI passes'
    $cliBakeReport = Get-Content -LiteralPath (Join-Path $cliBake 'bake-report.json') -Raw | ConvertFrom-Json -AsHashtable -Depth 64
    $bakeView = (Comparable $bakeReport) | ConvertFrom-Json -AsHashtable -Depth 64
    $cliView = (Comparable $cliBakeReport) | ConvertFrom-Json -AsHashtable -Depth 64
    Check ((Comparable $cliView) -ceq (Comparable $bakeView)) 'bake CLI and job reports are equal (thread count differs)'
    foreach ($output in $published) {
        Check ((Get-FileHash -LiteralPath (Join-Path $cliBake $output.name) -Algorithm SHA256).Hash.ToLowerInvariant() -eq
            $output.sha256) "CLI and job $($output.name) bytes are equal"
    }

    # A bake that fails its coverage floor publishes nothing.
    $farId = (Request POST '/v1/jobs' (Bake-Body 'quad low.glb' $lowHash 'far.glb' $farHash 'failed-bake' $bakeOptions)).Json.id
    $farDone = Wait-Job $farId
    Check ($farDone.state -eq 'failed' -and -not $farDone.ContainsKey('outputs')) 'failed bake has no published outputs'
    Check (-not (Test-Path -LiteralPath (Join-Path $ctx.Store "jobs/$farId/outputs"))) 'failed bake leaves no output folder'
    Check ((Request GET "/v1/jobs/$farId/report").Status -eq 409) 'failed bake has no report'

    # A cancelled bake publishes nothing and leaves no worker.
    $heavyOptions = @{ resolution = 4096; ao_samples = 4096 }
    $heavyId = (Request POST '/v1/jobs' (Bake-Body 'quad low.glb' $lowHash 'heavy.glb' $heavyHash 'cancel-bake' $heavyOptions)).Json.id
    $worker = Wait-Worker $heavyId
    Check ((Request POST "/v1/jobs/$heavyId/cancel").Status -eq 200) 'bake cancel accepted'
    $cancelled = Wait-Job $heavyId
    Check ($cancelled.state -eq 'cancelled' -and -not $cancelled.ContainsKey('outputs')) 'cancelled bake receipt has no outputs'
    foreach ($leaf in @('outputs', 'staging', 'report.json')) {
        Check (-not (Test-Path -LiteralPath (Join-Path $ctx.Store "jobs/$heavyId/$leaf"))) "cancelled bake leaves no $leaf"
    }
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $gone = $false
    while (-not $gone -and $timer.Elapsed.TotalSeconds -lt 5) {
        $process = Get-Process -Id $worker -ErrorAction SilentlyContinue
        $gone = $null -eq $process -or $process.HasExited
        if ($null -ne $process) { $process.Dispose() }
        if (-not $gone) { Start-Sleep -Milliseconds 20 }
    }
    Check $gone 'cancelled bake worker stopped'

    # Traversal and unknown or invalid parameters are rejected before any job exists.
    $rejections = @(
        @{ Body = (Bake-Body 'quad low.glb' $lowHash '../outside/outside.glb' $outsideHash 'traversal-high' $bakeOptions); Status = 422; Why = 'bake source traversal' },
        @{ Body = (Bake-Body (Join-Path $outside 'outside.glb') $outsideHash 'high.glb' $highHash 'absolute-low' $bakeOptions); Status = 422; Why = 'absolute bake source' },
        @{ Body = (Single-Body 'uv.islands' '../outside/outside.glb' $outsideHash 'traversal-uv'); Status = 422; Why = 'uv.islands traversal' },
        @{ Body = (Single-Body 'uv.islands' 'quad low.json' $lowHash 'json-for-glb'); Status = 422; Why = 'json input for a glb source' },
        @{ Body = (Single-Body 'geometry.validate' 'sub/../quad low.glb' $lowHash 'dotdot-validate'); Status = 422; Why = 'dot-dot component' },
        @{ Body = (Single-Body 'uv.islands' 'quad low.glb' $lowHash 'unknown-uv' @{ bogus = 1 }); Status = 400; Why = 'unknown uv.islands parameter' },
        @{ Body = (Bake-Body 'quad low.glb' $lowHash 'high.glb' $highHash 'unknown-bake' @{ output_dir = 'C:/x' }); Status = 400; Why = 'unknown bake parameter' },
        @{ Body = (Single-Body 'geometry.lod' 'quad low.glb' $lowHash 'string-lod' @{ samples = '5' }); Status = 400; Why = 'wrong parameter type' },
        @{ Body = (Single-Body 'geometry.lod' 'quad low.glb' $lowHash 'ratio-lod' @{ ratios = @(0.5, 1.0) }); Status = 422; Why = 'increasing LOD ratios' },
        @{ Body = (Bake-Body 'quad low.glb' $lowHash 'high.glb' $highHash 'range-bake' @{ resolution = 4 }); Status = 422; Why = 'bake resolution out of range' },
        @{ Body = (Single-Body 'mesh.delete' 'quad low.glb' $lowHash 'unknown-op'); Status = 422; Why = 'unregistered operation' },
        @{ Body = (Single-Body 'bake.normal_ao' 'quad low.glb' $lowHash 'bake-single'); Status = 400; Why = 'bake without named sources' })
    foreach ($case in $rejections) {
        Check ((Request POST '/v1/jobs' $case.Body).Status -eq $case.Status) "$($case.Why) rejected with $($case.Status)"
    }
    $extraSource = Bake-Body 'quad low.glb' $lowHash 'high.glb' $highHash 'extra-source' $bakeOptions
    $extraSource.sources.cage = @{ input = 'high.glb'; source_sha256 = $highHash }
    Check ((Request POST '/v1/jobs' $extraSource).Status -eq 400) 'undeclared bake source rejected'
    $version = Single-Body 'uv.islands' 'quad low.glb' $lowHash 'version-two'
    $version.operation_version = 2
    Check ((Request POST '/v1/jobs' $version).Status -eq 422) 'unsupported operation version rejected'
    Check ((Get-FileHash -LiteralPath $low -Algorithm SHA256).Hash.ToLowerInvariant() -eq $lowHash) 'source preserved'

    # Restart: published outputs are verified; a modified output blocks recovery.
    $server.Process.Kill()
    Check ($server.Process.WaitForExit(5000)) 'service stopped'
    $server = Start-Service
    Check (-not $server.Process.HasExited) 'service restarts with verified outputs'
    $again = (Request GET "/v1/jobs/$bakeId").Json
    Check ($again.state -eq 'succeeded' -and @($again.outputs).Count -eq 2) 'bake receipt survives restart'
    $server.Process.Kill()
    Check ($server.Process.WaitForExit(5000)) 'service stopped before tamper'
    [IO.File]::AppendAllText((Join-Path $jobDir "outputs/$($published[0].name)"), 'x')
    $corrupt = Start-Service
    Check ($corrupt.Process.WaitForExit(5000) -and $corrupt.Process.ExitCode -ne 0) 'modified published output blocks recovery'

    # MCP: the same operations as tools, with reports equal to the HTTP jobs.
    $mcp = Start-Owned @('mcp', '--root', $ctx.Root, '--store', $ctx.McpStore) $true
    $init = Mcp-Rpc $mcp 'initialize' @{ protocolVersion = '2025-06-18'; capabilities = @{}; clientInfo = @{ name = 'ops-tests'; version = '1' } }
    Check ($init.ContainsKey('result')) 'MCP initializes'
    Mcp-Line $mcp @{ jsonrpc = '2.0'; method = 'notifications/initialized' }
    $listed = (Mcp-Tool $mcp 'operations_list' @{}).structuredContent
    Check (@($listed.operations).Count -eq @($registry.Json.operations).Count) 'MCP operations_list returns the registry'
    $mcpTools = (Mcp-Rpc $mcp 'tools/list' @{}).result.tools
    $bakeTool = @($mcpTools | Where-Object { $_.name -eq 'bake_normal_ao_submit' })[0]
    Check ($bakeTool.inputSchema.properties.options.properties.ContainsKey('resolution')) 'MCP bake tool exposes registry parameters'
    $mcpBake = (Mcp-Tool $mcp 'bake_normal_ao_submit' $bakeBody).structuredContent
    Check ((Mcp-Wait $mcp $mcpBake.id).state -eq 'succeeded') 'MCP bake succeeds'
    $mcpReport = (Mcp-Tool $mcp 'jobs_report' @{ id = $mcpBake.id }).structuredContent
    Check ((Comparable $mcpReport) -ceq (Comparable $bakeReport)) 'MCP and HTTP bake reports are equal'
    $mcpUv = (Mcp-Tool $mcp 'uv_islands_submit' (Single-Body 'uv.islands' 'quad low.glb' $lowHash 'mcp-uv' @{ texture_width = 2048; padding_px = 4.0 })).structuredContent
    Check ((Mcp-Wait $mcp $mcpUv.id).state -eq 'succeeded') 'MCP uv.islands succeeds'
    $unknownParameter = Mcp-Rpc $mcp 'tools/call' @{ name = 'bake_normal_ao_submit';
        arguments = (Bake-Body 'quad low.glb' $lowHash 'high.glb' $highHash 'mcp-unknown' @{ bogus = 1 }) }
    Check ($unknownParameter.ContainsKey('error') -and $unknownParameter.error.code -eq -32602) 'MCP rejects unknown parameters'
    $wrongTool = Mcp-Rpc $mcp 'tools/call' @{ name = 'geometry_lod_submit'; arguments = (Single-Body 'uv.islands' 'quad low.glb' $lowHash 'mcp-wrong') }
    Check ($wrongTool.ContainsKey('error') -and $wrongTool.error.code -eq -32602) 'MCP tool refuses another operation'
    $traversal = Mcp-Tool $mcp 'bake_normal_ao_submit' (Bake-Body 'quad low.glb' $lowHash '../outside/outside.glb' $outsideHash 'mcp-traversal' $bakeOptions)
    Check ($traversal.isError) 'MCP rejects source traversal'
    $mcp.Process.StandardInput.Close()
    Check ($mcp.Process.WaitForExit(10000) -and $mcp.Process.ExitCode -eq 0) 'MCP exits on EOF'
    Write-Output "Operation parity checks passed: $($ctx.Count)"
} finally {
    foreach ($record in $ctx.Processes) {
        try {
            if (-not $record.Process.HasExited) { $record.Process.Kill($true); $null = $record.Process.WaitForExit(5000) }
        } finally { $record.Process.Dispose() }
    }
    $ctx.Client.Dispose()
    $resolved = [IO.Path]::GetFullPath($work)
    $prefix = $workRoot.TrimEnd([IO.Path]::DirectorySeparatorChar) + [IO.Path]::DirectorySeparatorChar
    if (-not $resolved.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase) -or
        [IO.Path]::GetFileName($resolved) -notmatch '^[0-9a-f]{32}$') { throw 'Unsafe owned-fixture cleanup path' }
    if (Test-Path -LiteralPath $resolved) { Remove-Item -LiteralPath $resolved -Recurse -Force }
}
