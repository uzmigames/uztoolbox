param([Parameter(Mandatory = $true)][string]$Exe)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Exe = (Resolve-Path -LiteralPath $Exe).Path
$workRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out/test-work'))
$work = Join-Path $workRoot ('mcp-' + [Guid]::NewGuid().ToString('N'))
$ctx = @{ Count = 0; NextId = 100; Exe = $Exe; Root = (Join-Path $work 'assets');
    Store = (Join-Path $work 'store'); Processes = [Collections.Generic.List[object]]::new() }

function Check([bool]$Condition, [string]$Message) {
    if (-not $Condition) { throw "Assertion failed: $Message" }
    $ctx.Count++
}

function Start-Mcp {
    $info = [Diagnostics.ProcessStartInfo]::new()
    $info.FileName = $ctx.Exe
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardInput = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $info.StandardInputEncoding = [Text.UTF8Encoding]::new($false)
    $info.StandardOutputEncoding = [Text.UTF8Encoding]::new($false)
    foreach ($arg in @('mcp', '--root', $ctx.Root, '--store', $ctx.Store)) { $info.ArgumentList.Add($arg) }
    $null = $info.Environment.Remove('UZASSET_TOKEN')
    $process = [Diagnostics.Process]::new()
    $process.StartInfo = $info
    if (-not $process.Start()) { throw 'MCP process did not start' }
    $record = @{ Process = $process; Err = $process.StandardError.ReadToEndAsync() }
    $ctx.Processes.Add($record)
    return $record
}

function Send-Line($Server, [string]$Line) {
    $Server.Process.StandardInput.WriteLine($Line)
    $Server.Process.StandardInput.Flush()
}

function Read-Response($Server) {
    $read = $Server.Process.StandardOutput.ReadLineAsync()
    if (-not $read.Wait(10000)) { throw 'MCP response exceeded 10-second test deadline' }
    $line = $read.GetAwaiter().GetResult()
    Check ($null -ne $line -and $line.Length -gt 0) 'stdout contains a nonempty JSON-RPC line'
    try { $message = ConvertFrom-Json -InputObject $line -AsHashtable -Depth 64 }
    catch { throw "MCP stdout contains non-JSON protocol data: $line" }
    Check ($message -is [Collections.IDictionary]) 'response is a JSON object'
    Check ($message.ContainsKey('jsonrpc') -and $message.jsonrpc -eq '2.0') 'response declares JSON-RPC 2.0'
    Check ($message.ContainsKey('id')) 'response contains request id'
    Check ($message.ContainsKey('result') -xor $message.ContainsKey('error')) 'response has exactly result or error'
    return $message
}

function Rpc($Server, $Id, [string]$Method, $Parameters = @{}) {
    Send-Line $Server (@{ jsonrpc = '2.0'; id = $Id; method = $Method; params = $Parameters } |
        ConvertTo-Json -Depth 64 -Compress)
    $response = Read-Response $Server
    Check (($response.id | ConvertTo-Json -Compress) -ceq ($Id | ConvertTo-Json -Compress)) 'request id type and value preserved'
    return $response
}

function Tool($Server, [string]$Name, $ToolArguments = @{}, [bool]$ExpectError = $false) {
    $ctx.NextId++
    $response = Rpc $Server $ctx.NextId 'tools/call' @{ name = $Name; arguments = $ToolArguments }
    Check ($response.ContainsKey('result')) "tool $Name has MCP result envelope"
    $result = $response.result
    $isError = $result.ContainsKey('isError') -and $result.isError
    Check ($isError -eq $ExpectError) "tool $Name error flag matches outcome"
    Check ($result.content.Count -ge 1 -and $result.content[0].type -eq 'text') 'tool returns text content'
    $textValue = ConvertFrom-Json -InputObject $result.content[0].text -AsHashtable -Depth 64
    Check ($result.ContainsKey('structuredContent') -and
        $result.structuredContent -is [Collections.IDictionary]) 'tool structuredContent is object'
    Check ((ConvertTo-Json $textValue -Depth 64 -Compress) -ceq
        (ConvertTo-Json $result.structuredContent -Depth 64 -Compress)) 'text and structured tool results agree'
    return $result.structuredContent
}

function Initialize-Mcp($Server) {
    $response = Rpc $Server 'initialize-test' 'initialize' @{
        protocolVersion = '2025-06-18'; capabilities = @{}
        # The fields a current client sends (Claude Code: title, description, websiteUrl).
        clientInfo = @{ name = 'uzasset-tests'; version = '1.0'; title = 'Tests'; description = 'UzToolbox tests'
            websiteUrl = 'https://github.com/uzmigames/uztoolbox'; icons = @() }
    }
    Check ($response.ContainsKey('result')) 'initialize succeeds'
    Check ($response.result.protocolVersion -eq '2025-06-18') 'protocol version negotiated'
    Check ($response.result.serverInfo.name -eq 'UzAsset3D' -and
        $response.result.serverInfo.version -eq '0.1.0') 'server identity matches executable'
    Check ($response.result.capabilities.ContainsKey('tools')) 'tools capability advertised'
    Send-Line $Server '{"jsonrpc":"2.0","method":"notifications/initialized","params":[]}'
    $premature = Rpc $Server 'invalid-initialized-does-not-unlock' 'tools/list'
    Check ($premature.ContainsKey('error') -and $premature.error.code -eq -32002) 'invalid initialized params do not unlock tools'
    Send-Line $Server '{"jsonrpc":"2.0","method":"notifications/initialized"}'
    Send-Line $Server '{"jsonrpc":"2.0","method":"notifications/unknown"}'
    $ping = Rpc $Server 0 'ping'
    Check ($ping.ContainsKey('result') -and $ping.result.Count -eq 0) 'notifications emit no reply; ping returns empty object'
}

function Write-Glb([string]$Path, [int]$Triangles = 1) {
    # TEXCOORD_0 holds Blender UVs (0,0) (1,0) (0,1) stored glTF-style (v_file = 1 - v): asset.inspect reads them back
    # in the UDIM convention, so the front-facing triangle is clean (positive UV area, UDIM 1001).
    $memory = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($memory)
    foreach ($value in [single[]]@(0,0,0, 1,0,0, 0,1,0, 0,1, 1,1, 0,0)) { $writer.Write($value) }
    for ($i = 0; $i -lt $Triangles; $i++) { $writer.Write([uint16]0); $writer.Write([uint16]1); $writer.Write([uint16]2) }
    $bytes = $memory.ToArray()
    $writer.Dispose(); $memory.Dispose()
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

function Submit-Body([string]$Name, [string]$Hash, [string]$Key) {
    return @{ schema_version = 1; operation = 'asset.inspect'; operation_version = 1;
        input = $Name; source_sha256 = $Hash; idempotency_key = $Key; timeout_ms = 30000 }
}

function Terminal($Server, [string]$Id) {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while ($timer.Elapsed.TotalSeconds -lt 15) {
        $job = Tool $Server 'jobs_get' @{ id = $Id }
        if ($job.state -in @('succeeded', 'failed', 'cancelled')) { return $job }
        Start-Sleep -Milliseconds 20
    }
    throw 'MCP job exceeded terminal-state test deadline'
}

function Close-Mcp($Server) {
    $Server.Process.StandardInput.Close()
    $tail = $Server.Process.StandardOutput.ReadToEndAsync()
    Check ($Server.Process.WaitForExit(10000)) 'EOF stops MCP and workers within deadline'
    Check ($Server.Process.ExitCode -eq 0) 'EOF exits cleanly'
    Check ($tail.GetAwaiter().GetResult() -eq '') 'stdout contains no trailing logs or unsolicited replies'
    Check ($Server.Err.GetAwaiter().GetResult() -notmatch 'UZASSET_TOKEN') 'stderr does not expose token environment'
}

function Observe-Worker($Server, [string]$Id) {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while ($timer.Elapsed.TotalSeconds -lt 8) {
        $running = Tool $Server 'jobs_get' @{ id = $Id }
        if ($running.state -eq 'running' -and $running.ContainsKey('worker_pid')) { return [int]$running.worker_pid }
        if ($running.state -in @('failed', 'succeeded', 'cancelled')) { throw 'Heavy fixture ended before observing worker' }
        Start-Sleep -Milliseconds 10
    }
    throw 'Heavy fixture worker was not observed within deadline'
}

function Worker-Gone([int]$WorkerId) {
    $child = Get-Process -Id $WorkerId -ErrorAction SilentlyContinue
    try { Check ($null -eq $child -or $child.HasExited) 'job leaves no owned worker process' }
    finally { if ($null -ne $child) { $child.Dispose() } }
}

try {
    [IO.Directory]::CreateDirectory($ctx.Root) | Out-Null
    $tinyPath = Join-Path $ctx.Root 'tiny fixture.glb'
    $tinyHash = Write-Glb $tinyPath
    $heavyHash = Write-Glb (Join-Path $ctx.Root 'heavy.glb') 6000
    $server = Start-Mcp
    Initialize-Mcp $server
    $tools = (Rpc $server 'list-tools' 'tools/list').result.tools
    $expected = @('asset_inspect_submit', 'uv_islands_submit', 'geometry_validate_submit', 'geometry_lod_submit',
        'bake_normal_ao_submit', 'operations_list', 'contracts_get', 'jobs_list', 'jobs_get', 'jobs_cancel', 'jobs_report')
    # Operation families add one <operation>_submit tool each: the inventory is the core plus every registered operation.
    $expected = @($expected) + @((Tool $server 'operations_list').operations | ForEach-Object { $_.name.Replace('.', '_') + '_submit' } | Where-Object { $expected -notcontains $_ })
    $mcpContracts = Tool $server 'contracts_get'
    Check ($mcpContracts.schema_version -eq 1 -and $mcpContracts.receipt.event_schema.schema -eq 'uzasset.job-event/1' -and
           (@($mcpContracts.publication.order) -join '|') -eq 'outputs directory (one rename)|report.json|succeeded receipt') 'MCP contracts_get returns the service contract'
    Check ($tools.Count -eq $expected.Count) 'exact supported tool inventory'
    foreach ($name in $expected) {
        $tool = @($tools | Where-Object { $_.name -eq $name })
        Check ($tool.Count -eq 1 -and $tool[0].inputSchema.type -eq 'object') "tool $name has object input schema"
    }
    $unknown = Rpc $server 'unknown-method' 'does/not/exist'
    Check ($unknown.error.code -eq -32601) 'unknown method rejected with method-not-found'
    $badParams = Rpc $server 'bad-params' 'tools/call' @{ name = 'jobs_get'; arguments = 'not-an-object' }
    Check ($badParams.error.code -eq -32602) 'invalid tool envelope rejected with invalid-params'
    Send-Line $server '{not valid JSON'
    $badJson = Read-Response $server
    Check ($badJson.error.code -eq -32700 -and $null -eq $badJson.id) 'malformed JSON gets parse error and null id'
    Send-Line $server '{"jsonrpc":"1.0","id":"wrong-version","method":"ping"}'
    Check ((Read-Response $server).error.code -eq -32600) 'invalid envelope rejected'
    $deep = '{"jsonrpc":"2.0","id":"deep","method":"ping","params":' + ('[' * 40) + '0' + (']' * 40) + '}'
    Send-Line $server $deep
    Check ((Read-Response $server).error.code -in @(-32700, -32600, -32602)) 'excessive nesting rejected'
    Send-Line $server ('{"jsonrpc":"2.0","id":"oversized","method":"ping","params":{"value":"' + ('x' * 65536) + '"}}')
    Check ((Read-Response $server).error.code -in @(-32700, -32600, -32602)) 'oversized line rejected'
    Check ((Rpc $server 'after-invalid-lines' 'ping').ContainsKey('result')) 'rejected lines do not desynchronize stream'

    $body = Submit-Body 'tiny fixture.glb' $tinyHash 'mcp-tiny'
    $submitted = Tool $server 'asset_inspect_submit' $body
    $duplicate = Tool $server 'asset_inspect_submit' $body
    Check ($submitted.id -eq $duplicate.id) 'idempotent retry returns same job'
    $conflict = $body.Clone(); $conflict.timeout_ms = 29999
    $null = Tool $server 'asset_inspect_submit' $conflict $true
    $null = Tool $server 'jobs_get' @{ id = ('0' * 32) } $true
    $finished = Terminal $server $submitted.id
    Check ($finished.state -eq 'succeeded') 'valid inspection succeeds through MCP'
    $report = Tool $server 'jobs_report' @{ id = $submitted.id }
    Check ($report.diagnostics_pass -and $report.source_files[0].sha256 -eq $tinyHash) 'MCP report matches exact source'
    $listing = Tool $server 'jobs_list'
    Check (@($listing.jobs | Where-Object { $_.id -eq $submitted.id }).Count -eq 1) 'jobs_list wraps jobs array in object'
    $cancelledDone = Tool $server 'jobs_cancel' @{ id = $submitted.id }
    Check ($cancelledDone.state -eq 'succeeded') 'cancelling terminal job preserves completed result'

    $cliPath = Join-Path $work 'cli-report.json'
    $cli = [Diagnostics.ProcessStartInfo]::new()
    $cli.FileName = $ctx.Exe; $cli.UseShellExecute = $false; $cli.CreateNoWindow = $true
    $cli.RedirectStandardOutput = $true; $cli.RedirectStandardError = $true
    foreach ($arg in @('inspect', $tinyPath, '--output', $cliPath)) { $cli.ArgumentList.Add($arg) }
    $cliProcess = [Diagnostics.Process]::Start($cli)
    $cliRecord = @{ Process = $cliProcess; Err = $cliProcess.StandardError.ReadToEndAsync() }
    $ctx.Processes.Add($cliRecord)
    $cliOut = $cliProcess.StandardOutput.ReadToEndAsync()
    Check ($cliProcess.WaitForExit(10000) -and $cliProcess.ExitCode -eq 0) 'CLI parity fixture succeeds'
    $cliReport = Get-Content -LiteralPath $cliPath -Raw | ConvertFrom-Json -AsHashtable
    foreach ($field in @('summary', 'uv', 'options', 'coordinate_contract', 'limitations', 'diagnostics_pass')) {
        Check ((ConvertTo-Json $cliReport[$field] -Depth 64 -Compress) -ceq
            (ConvertTo-Json $report[$field] -Depth 64 -Compress)) "CLI/MCP $field parity"
    }
    Check ((Get-FileHash -LiteralPath $tinyPath -Algorithm SHA256).Hash.ToLowerInvariant() -eq $tinyHash) 'source bytes preserved'

    $heavyBody = Submit-Body 'heavy.glb' $heavyHash 'mcp-cancel'
    $heavyBody.options = @{ max_overlap_candidates = 100000000 }
    $toCancel = Tool $server 'asset_inspect_submit' $heavyBody
    $cancelWorker = Observe-Worker $server $toCancel.id
    $null = Tool $server 'jobs_report' @{ id = $toCancel.id } $true
    $cancelReceipt = Tool $server 'jobs_cancel' @{ id = $toCancel.id }
    Check ($cancelReceipt.state -in @('cancel_requested', 'cancelled')) 'running cancellation acknowledged'
    Check ((Terminal $server $toCancel.id).state -eq 'cancelled') 'running cancellation reaches cancelled'
    Worker-Gone $cancelWorker

    $heavyBody.idempotency_key = 'mcp-eof'
    $heavy = Tool $server 'asset_inspect_submit' $heavyBody
    $workerId = Observe-Worker $server $heavy.id
    Check ($workerId -gt 0) 'EOF fixture has live owned worker'
    Close-Mcp $server
    Worker-Gone $workerId
    $restarted = Start-Mcp
    Initialize-Mcp $restarted
    $recovered = Tool $restarted 'jobs_get' @{ id = $heavy.id }
    Check ($recovered.state -in @('failed', 'cancelled')) 'EOF job has durable unsuccessful terminal receipt'
    $persisted = Tool $restarted 'jobs_report' @{ id = $submitted.id }
    Check ($persisted.source_files[0].sha256 -eq $tinyHash) 'completed report survives MCP restart'
    Close-Mcp $restarted
    Write-Output "mcp_tests: $($ctx.Count) assertions passed"
} finally {
    foreach ($record in $ctx.Processes) {
        if (-not $record.Process.HasExited) { $record.Process.Kill($true); $null = $record.Process.WaitForExit(5000) }
        $record.Process.Dispose()
    }
    $resolvedWork = [IO.Path]::GetFullPath($work)
    $allowedPrefix = $workRoot.TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar
    if (-not $resolvedWork.StartsWith($allowedPrefix, [StringComparison]::OrdinalIgnoreCase)) {
        throw 'Refusing cleanup outside owned test-work directory'
    }
    if (Test-Path -LiteralPath $resolvedWork) { Remove-Item -LiteralPath $resolvedWork -Recurse -Force }
}
