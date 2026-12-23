param([Parameter(Mandatory = $true)][string]$Exe)

# Phase17 job/store contracts through the HTTP frontend of the shared dispatcher: publication without partial results
# (receipt commit failure, crash after the outputs rename, crash after the report write), expected asset revisions,
# bounded retention with its log, idempotency at full capacity, unfinished-store capacity and the contract document.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Exe = (Resolve-Path -LiteralPath $Exe).Path
$work = Join-Path ([IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out/test-work'))) ([Guid]::NewGuid().ToString('N'))
$token = [Guid]::NewGuid().ToString('N') + [Guid]::NewGuid().ToString('N')
$client = [Net.Http.HttpClient]::new()
$client.Timeout = [TimeSpan]::FromSeconds(10)
$client.DefaultRequestHeaders.ConnectionClose = $true   # a new connection per request: the server closes an idle one after 2 s, which can drop a POST sent at that moment
$processes = [Collections.Generic.List[object]]::new()
$script:count = 0
$script:port = 0

function Check($Condition, [string]$Message) {
    if (-not $Condition) { throw "Assertion failed: $Message" }
    $script:count++
}

function Free-Port {
    $listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
    $listener.Start()
    try { return $listener.LocalEndpoint.Port } finally { $listener.Stop() }
}

function Start-Service([string]$Root, [string]$Store, [string]$Fault = '', [int]$MaxJobs = 0) {
    $script:port = Free-Port
    $info = [Diagnostics.ProcessStartInfo]::new()
    $info.FileName = $Exe
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $arguments = @('serve', '--root', $Root, '--store', $Store, '--port', "$($script:port)")
    if ($MaxJobs -gt 0) { $arguments += @('--max-jobs', "$MaxJobs") }
    foreach ($a in $arguments) { $info.ArgumentList.Add($a) }
    $info.Environment['UZASSET_TOKEN'] = $token
    if ($Fault) { $info.Environment['UZASSET_TEST_FAULT'] = $Fault } else { $null = $info.Environment.Remove('UZASSET_TEST_FAULT') }
    $process = [Diagnostics.Process]::new()
    $process.StartInfo = $info
    if (-not $process.Start()) { throw 'Service process did not start' }
    $record = @{ Process = $process; Out = $process.StandardOutput.ReadToEndAsync(); Err = $process.StandardError.ReadToEndAsync() }
    $processes.Add($record)
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while ($timer.Elapsed.TotalSeconds -lt 10) {
        if ($process.HasExited) { throw "Service exited before readiness: $($record.Err.Result)" }
        try { if ((Request GET '/health').Status -eq 200) { return $record } } catch { }
        Start-Sleep -Milliseconds 30
    }
    throw 'Service readiness timed out'
}

function Stop-Service($Record) {
    if (-not $Record.Process.HasExited) { $Record.Process.Kill($true); $null = $Record.Process.WaitForExit(5000) }
}

function Request([string]$Method, [string]$Path, $Body = $null) {
    $message = [Net.Http.HttpRequestMessage]::new([Net.Http.HttpMethod]::new($Method), "http://127.0.0.1:$($script:port)$Path")
    try {
        $message.Headers.Authorization = [Net.Http.Headers.AuthenticationHeaderValue]::new('Bearer', $token)
        if ($null -ne $Body) {
            $message.Content = [Net.Http.StringContent]::new(($Body | ConvertTo-Json -Depth 20 -Compress), [Text.Encoding]::UTF8, 'application/json')
        }
        $response = $client.SendAsync($message).GetAwaiter().GetResult()
        try {
            $text = $response.Content.ReadAsStringAsync().GetAwaiter().GetResult()
            return @{ Status = [int]$response.StatusCode; Json = ($text | ConvertFrom-Json); Text = $text }
        } finally { $response.Dispose() }
    } finally { $message.Dispose() }
}

function Wait-Job([string]$Id, [int]$Seconds = 30) {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while ($timer.Elapsed.TotalSeconds -lt $Seconds) {
        $result = Request GET "/v1/jobs/$Id"
        if ($result.Status -eq 200 -and $result.Json.state -in @('succeeded', 'failed', 'cancelled')) { return $result.Json }
        Start-Sleep -Milliseconds 25
    }
    throw "Job $Id did not reach a terminal state"
}

function Wait-Running([string]$Id) {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while ($timer.Elapsed.TotalSeconds -lt 10) {
        $receipt = (Request GET "/v1/jobs/$Id").Json
        if ($receipt.state -eq 'running') { return }
        if ($receipt.state -in @('succeeded', 'failed', 'cancelled')) { throw 'Heavy fixture ended before it was observed running' }
        Start-Sleep -Milliseconds 10
    }
    throw 'Running job not observed'
}

# One triangle (or the same triangle repeated, which keeps the file small and makes inspection slow); Blender UVs
# (0,0) (1,0) (0,1) stored glTF-style (v_file = 1 - v).
function Write-Glb([string]$Path, [int]$Triangles = 1) {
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
    $file = [IO.File]::Create($Path)
    $writer = [IO.BinaryWriter]::new($file)
    try {
        $writer.Write([uint32]0x46546C67); $writer.Write([uint32]2)
        $writer.Write([uint32](12 + 8 + $jsonSize + 8 + $binSize))
        $writer.Write([uint32]$jsonSize); $writer.Write([uint32]0x4E4F534A); $writer.Write([byte[]]$json)
        for ($i = $json.Length; $i -lt $jsonSize; $i++) { $writer.Write([byte]32) }
        $writer.Write([uint32]$binSize); $writer.Write([uint32]0x004E4942); $writer.Write([byte[]]$bytes)
        for ($i = $bytes.Length; $i -lt $binSize; $i++) { $writer.Write([byte]0) }
    } finally { $writer.Dispose(); $file.Dispose() }
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

function Inspect([string]$Source, [string]$Hash, [string]$Key, [string]$Revision = '') {
    $body = @{ schema_version = 1; operation = 'asset.inspect'; operation_version = 1; input = $Source
        source_sha256 = $Hash; idempotency_key = $Key; timeout_ms = 60000 }
    if ($Revision) { $body.expected_revision = $Revision }
    return $body
}

function Charts([string]$Source, [string]$Hash, [string]$Key) {
    return @{ schema_version = 1; operation = 'uv.charts'; operation_version = 1; input = $Source; source_sha256 = $Hash
        idempotency_key = $Key; timeout_ms = 60000 }
}

function Store-Layout([string]$Store, [string]$Id) {
    $dir = Join-Path $Store "jobs/$Id"
    return @{ Report = (Test-Path -LiteralPath (Join-Path $dir 'report.json')); Outputs = (Test-Path -LiteralPath (Join-Path $dir 'outputs')) }
}

try {
    $root = Join-Path $work 'assets'
    [IO.Directory]::CreateDirectory($root) | Out-Null
    $tinyHash = Write-Glb (Join-Path $root 'tiny.glb')

    # ---- Contract document and the receipt revision counter (not an asset revision) ----
    [Console]::Error.WriteLine('SECTION Contract document and the receipt revisi')
    $store = Join-Path $root 'store-contract'
    $server = Start-Service $root $store
    $contracts = Request GET '/v1/contracts'
    Check ($contracts.Status -eq 200 -and $contracts.Json.schema_version -eq 1) 'GET /v1/contracts answers schema_version 1'
    Check ((@($contracts.Json.publication.order) -join '|') -eq 'outputs directory (one rename)|report.json|succeeded receipt') 'publication order outputs, report, receipt'
    Check (@($contracts.Json.request.expected_revision.values) -contains 'current') 'expected_revision values declared'
    Check ($contracts.Json.retention.log -eq 'retention.jsonl') 'retention log declared'
    $job = (Request POST '/v1/jobs' (Inspect 'tiny.glb' $tinyHash 'rev-counter')).Json
    $done = Wait-Job $job.id
    Check ($done.state -eq 'succeeded' -and $done.revision -eq 3) 'succeeded receipt revision counts queued, running, succeeded (3)'
    Check ($done.request.PSObject.Properties.Name -notcontains 'expected_revision') 'pinned default is omitted from the normalized request'
    Check ($done.event.schema -eq 'uzasset.job-event/1' -and $done.event.type -eq 'state_changed' -and $done.event.from -eq 'running' -and
           $done.event.to -eq 'succeeded' -and $done.event.revision -eq $done.revision -and $null -eq $done.event.error) 'receipt carries its current-state event'
    Check ($job.event.type -eq 'accepted' -and $job.event.to -eq 'queued' -and $job.event.revision -eq 1 -and $null -eq $job.event.from) 'accepted event on the queued receipt'
    Check (@($contracts.Json.receipt.event_schema.required) -contains 'revision') 'event schema declared in the contract'
    Check ((Request POST '/v1/jobs' (Inspect 'tiny.glb' $tinyHash 'rev-bad' 'latest')).Status -eq 422) 'unknown expected_revision refused with 422'
    # Without a fault the same uv.charts request publishes outputs: the withdrawal checks below are not vacuous.
    $job = (Request POST '/v1/jobs' (Charts 'tiny.glb' $tinyHash 'charts-clean')).Json
    $done = Wait-Job $job.id
    $layout = Store-Layout $store $job.id
    Check ($done.state -eq 'succeeded' -and $layout.Report -and $layout.Outputs) 'uv.charts fixture publishes report and outputs'
    Stop-Service $server

    # ---- Receipt commit failure: the published prefix is withdrawn at once, without a restart ----
    [Console]::Error.WriteLine('SECTION Receipt commit failure: the published pr')
    $store = Join-Path $root 'store-receipt'
    $server = Start-Service $root $store 'succeeded_receipt'
    foreach ($case in @(@{ Body = (Charts 'tiny.glb' $tinyHash 'commit-charts'); Name = 'uv.charts (outputs)' },
                        @{ Body = (Inspect 'tiny.glb' $tinyHash 'commit-inspect'); Name = 'asset.inspect (report only)' })) {
        $job = (Request POST '/v1/jobs' $case.Body).Json
        $done = Wait-Job $job.id
        Check ($done.state -eq 'failed' -and $done.error -eq 'internal_error') "$($case.Name): failed receipt commit ends failed/internal_error"
        $layout = Store-Layout $store $job.id
        Check (-not $layout.Report -and -not $layout.Outputs) "$($case.Name): no report or outputs remain published"
        Check ((Request GET "/v1/jobs/$($job.id)/report").Status -eq 409) "$($case.Name): report endpoint refuses the failed job"
    }
    Stop-Service $server

    # ---- Crash after the outputs rename and after the report write: recovery withdraws the prefix ----
    [Console]::Error.WriteLine('SECTION Crash after the outputs rename and after')
    foreach ($fault in @('after_outputs', 'after_report')) {
        $store = Join-Path $root "store-$fault"
        $server = Start-Service $root $store $fault
        $job = (Request POST '/v1/jobs' (Charts 'tiny.glb' $tinyHash "crash-$fault")).Json
        Check ($server.Process.WaitForExit(30000)) "$fault`: service process ends at the fault point"
        Check ($server.Process.ExitCode -eq 86) "$fault`: injected termination code"
        $layout = Store-Layout $store $job.id
        Check ($layout.Outputs) "$fault`: outputs were published before the crash"
        if ($fault -eq 'after_report') { Check ($layout.Report) 'after_report: report was published before the crash' }
        $server = Start-Service $root $store
        $receipt = (Request GET "/v1/jobs/$($job.id)").Json
        Check ($receipt.state -eq 'failed' -and $receipt.error -eq 'interrupted') "$fault`: restart records failed/interrupted"
        $layout = Store-Layout $store $job.id
        Check (-not $layout.Report -and -not $layout.Outputs) "$fault`: restart withdraws the published prefix"
        Stop-Service $server
    }

    # ---- Expected asset revision (pause before publication): top-level source and tree dependency ----
    [Console]::Error.WriteLine('SECTION Expected asset revision (pause before pu')
    $store = Join-Path $root 'store-revision'
    $server = Start-Service $root $store 'pause_before_publish'
    foreach ($mode in @('current', 'pinned')) {
        $name = "live-$mode.glb"
        $hash = Write-Glb (Join-Path $root $name)
        $job = (Request POST '/v1/jobs' (Inspect $name $hash "revision-$mode" $mode)).Json
        Start-Sleep -Milliseconds 1500                 # the worker has finished and waits in the publication pause
        $null = Write-Glb (Join-Path $root $name) 2    # the live asset changes before publication
        $done = Wait-Job $job.id 30
        $layout = Store-Layout $store $job.id
        if ($mode -eq 'current') {
            Check ($done.state -eq 'failed' -and $done.error -eq 'stale_revision') "current: changed live source ends failed/stale_revision (got $($done.state))"
            Check (-not $layout.Report) 'current: stale job publishes nothing'
        } else {
            Check ($done.state -eq 'succeeded' -and $layout.Report) "pinned: the snapshot result is published (got $($done.state))"
        }
    }
    # A referenced part of an assembly changes while the assembly document itself stays the same.
    $fixture = Join-Path (Split-Path -Parent $Exe) 'ops_assets_fixture.exe'
    & $fixture (Join-Path $root 'asm') | Out-Null
    Check ($LASTEXITCODE -eq 0) 'assembly fixture written'
    $assembly = Join-Path $root 'asm/set/assembly.json'
    $asmHash = (Get-FileHash -LiteralPath $assembly -Algorithm SHA256).Hash.ToLowerInvariant()
    $body = @{ schema_version = 1; operation = 'assembly.measure'; operation_version = 1; idempotency_key = 'revision-tree'
        timeout_ms = 60000; expected_revision = 'current'; sources = @{ assembly = @{ input = 'asm/set/assembly.json'; source_sha256 = $asmHash } } }
    $submitted = Request POST '/v1/jobs' $body
    Check ($submitted.Status -in @(200, 201, 202)) "assembly job accepted ($($submitted.Text))"
    Start-Sleep -Milliseconds 1500
    [IO.File]::AppendAllText((Join-Path $root 'asm/set/body.glb'), ' ')   # dependency changes, manifest does not
    $done = Wait-Job $submitted.Json.id 30
    Check ($done.state -eq 'failed' -and $done.error -eq 'stale_revision') "current: changed tree dependency ends failed/stale_revision (got $($done.state))"
    Check ((Get-FileHash -LiteralPath $assembly -Algorithm SHA256).Hash.ToLowerInvariant() -eq $asmHash) 'the assembly document itself is unchanged'
    Stop-Service $server

    # ---- Bounded retention, its log, idempotency at full capacity, released keys ----
    [Console]::Error.WriteLine('SECTION Bounded retention, its log, idempotency ')
    $store = Join-Path $root 'store-retention'
    $server = Start-Service $root $store '' 2
    $ids = @()
    foreach ($key in @('keep-1', 'keep-2', 'keep-3')) {
        $job = (Request POST '/v1/jobs' (Inspect 'tiny.glb' $tinyHash $key)).Json
        $null = Wait-Job $job.id
        $ids += $job.id
        if ($key -eq 'keep-2') {
            $replay = Request POST '/v1/jobs' (Inspect 'tiny.glb' $tinyHash 'keep-1')
            Check ($replay.Status -in @(200, 201, 202) -and $replay.Json.id -eq $ids[0]) "replay at full capacity returns the same job, no eviction ($($replay.Status) $($replay.Text))"
        }
    }
    # Full store of terminal jobs: invalid requests are refused before any eviction.
    $full = @((Request GET '/v1/jobs').Json | ForEach-Object { $_.id })
    $missing = Request POST '/v1/jobs' (Inspect 'missing.glb' $tinyHash 'bad-missing')
    $wrong = Request POST '/v1/jobs' (Inspect 'tiny.glb' ('0' * 64) 'bad-hash')
    Check ($missing.Status -eq 422 -and $wrong.Status -ge 400) 'nonexistent source and wrong hash refused'
    $after = @((Request GET '/v1/jobs').Json | ForEach-Object { $_.id })
    Check ((@($full) -join ',') -eq (@($after) -join ',')) 'refused requests evict nothing'
    foreach ($id in $after) { Check ((Request GET "/v1/jobs/$id/report").Status -eq 200) 'prior report still readable' }
    $listed = @((Request GET '/v1/jobs').Json | ForEach-Object { $_.id })
    Check ($listed.Count -eq 2 -and $listed -notcontains $ids[0]) 'store keeps max_jobs jobs, oldest terminal evicted'
    Check (-not (Test-Path -LiteralPath (Join-Path $store "jobs/$($ids[0])"))) 'evicted job folder removed'
    $log = @(Get-Content -LiteralPath (Join-Path $store 'retention.jsonl') | ForEach-Object { $_ | ConvertFrom-Json })
    Check ($log.Count -eq 1 -and $log[0].event -eq 'evicted' -and $log[0].id -eq $ids[0] -and $log[0].idempotency_key -eq 'keep-1') 'eviction appended to retention.jsonl'
    $again = Request POST '/v1/jobs' (Inspect 'tiny.glb' $tinyHash 'keep-1')
    Check ($again.Json.id -ne $ids[0]) 'evicted idempotency key is released for a new job'
    $null = Wait-Job $again.Json.id
    Stop-Service $server

    # ---- A store full of unfinished jobs answers 503 store_capacity ----
    [Console]::Error.WriteLine('SECTION A store full of unfinished jobs answers ')
    $store = Join-Path $root 'store-full'
    $server = Start-Service $root $store '' 2
    $heavyHash = Write-Glb (Join-Path $root 'heavy-full.glb') 6000
    $a = (Request POST '/v1/jobs' (Inspect 'heavy-full.glb' $heavyHash 'full-a')).Json
    $b = (Request POST '/v1/jobs' (Inspect 'heavy-full.glb' $heavyHash 'full-b')).Json
    $c = Request POST '/v1/jobs' (Inspect 'tiny.glb' $tinyHash 'full-c')
    Check ($c.Status -eq 503 -and $c.Json.error.code -eq 'store_capacity') 'unfinished jobs are never evicted: 503 store_capacity'
    $null = Request POST "/v1/jobs/$($a.id)/cancel"
    $null = Request POST "/v1/jobs/$($b.id)/cancel"
    Stop-Service $server

    # ---- A worker killed by the per-process memory limit fails with memory_limit, not an opaque exit code ----
    [Console]::Error.WriteLine('SECTION A worker killed by the memory limit')
    $store = Join-Path $root 'store-memory'
    $server = Start-Service $root $store
    $heavy = (Request POST '/v1/jobs' (Inspect 'heavy-full.glb' $heavyHash 'memory-heavy')).Json
    $done = Wait-Job $heavy.id 90
    Check ($done.state -eq 'failed' -and $done.error -eq 'memory_limit') "worker over the memory limit fails with memory_limit (got $($done.state)/$($done.PSObject.Properties['error'].Value))"
    Check (@((Request GET '/v1/contracts').Json.receipt.errors) -contains 'memory_limit') 'memory_limit declared in the contract'
    Stop-Service $server

    # ---- Report reads race evictions: each read answers 200 or 404, never an internal error ----
    [Console]::Error.WriteLine('SECTION Report reads race evictions: each read a')
    $store = Join-Path $root 'store-race'
    $server = Start-Service $root $store '' 1
    $first = (Request POST '/v1/jobs' (Inspect 'tiny.glb' $tinyHash 'race-0')).Json
    $null = Wait-Job $first.id
    $statuses = [Collections.Generic.List[int]]::new()
    $transport = [Collections.Generic.List[string]]::new()
    $previous = $first.id
    foreach ($i in 1..6) {
        $reads = @(1..6 | ForEach-Object {   # within the server pool and its bounded queue
            $m = [Net.Http.HttpRequestMessage]::new([Net.Http.HttpMethod]::Get, "http://127.0.0.1:$($script:port)/v1/jobs/$previous/report")
            $m.Headers.Authorization = [Net.Http.Headers.AuthenticationHeaderValue]::new('Bearer', $token)
            $m.Headers.ConnectionClose = $true
            $client.SendAsync($m) })
        try { $next = (Request POST '/v1/jobs' (Inspect 'tiny.glb' $tinyHash "race-$i")).Json }   # evicts the previous job
        catch { throw "race submit $i failed; service exited=$($server.Process.HasExited) code=$(if ($server.Process.HasExited) { $server.Process.ExitCode }) stderr=$($server.Err.Result)" }
        foreach ($task in $reads) {
            try { $response = $task.GetAwaiter().GetResult(); $statuses.Add([int]$response.StatusCode); $response.Dispose() }
            catch { $inner = $_.Exception; while ($inner.InnerException) { $inner = $inner.InnerException }; $transport.Add($inner.Message) }
        }
        $null = Wait-Job $next.id
        $previous = $next.id
    }
    Check ($transport.Count -eq 0) "concurrent report reads reach the server ($(@($transport | Sort-Object -Unique) -join ' | '))"
    Check (@($statuses | Where-Object { $_ -notin @(200, 404) }).Count -eq 0) "concurrent report reads answer 200 or 404 ($((@($statuses) | Sort-Object -Unique) -join ','))"
    Stop-Service $server

    # ---- Crash between the eviction rename and its log line: recovery completes it once ----
    [Console]::Error.WriteLine('SECTION Crash between the eviction rename and it')
    $store = Join-Path $root 'store-evict-crash'
    $server = Start-Service $root $store '' 1
    $old = (Request POST '/v1/jobs' (Inspect 'tiny.glb' $tinyHash 'evict-old')).Json
    $null = Wait-Job $old.id
    Stop-Service $server
    $server = Start-Service $root $store 'after_evict_rename' 1
    # The service terminates inside this request (exit 86), so only that transport disconnect is expected here.
    try { $null = Request POST '/v1/jobs' (Inspect 'tiny.glb' $tinyHash 'evict-new') }
    catch [Net.Http.HttpRequestException] { }
    catch { if ($_.Exception.InnerException -isnot [Net.Http.HttpRequestException]) { throw } }
    Check ($server.Process.WaitForExit(10000) -and $server.Process.ExitCode -eq 86) 'service ends between eviction rename and log'
    # A torn append: a truncated JSON record without its newline at the end of the log, next to the tombstone.
    [IO.File]::AppendAllText((Join-Path $store 'retention.jsonl'), '{"schema_version":1,"event":"evic')
    foreach ($round in 1..2) {
        $server = Start-Service $root $store '' 1
        $log = @(Get-Content -LiteralPath (Join-Path $store 'retention.jsonl') -ErrorAction SilentlyContinue | ForEach-Object { $_ | ConvertFrom-Json })
        Check ($log.Count -eq 1 -and $log[0].id -eq $old.id -and $log[0].idempotency_key -eq 'evict-old') "restart $round`: eviction logged exactly once"
        Check (@(Get-ChildItem -LiteralPath (Join-Path $store 'evicting')).Count -eq 0) "restart $round`: no tombstone left"
        Check (@((Request GET '/v1/jobs').Json).Count -eq 0) "restart $round`: the unaccepted new job left no receipt"
        Stop-Service $server
    }
    $logText = [IO.File]::ReadAllText((Join-Path $store 'retention.jsonl'))
    Check ($logText.EndsWith("`n") -and -not $logText.Contains('"evic{')) 'torn tail dropped, log ends with a complete record'
    [IO.File]::WriteAllText((Join-Path $store 'retention.jsonl'), "not json`n" + $logText)
    $refused = $false
    try { $server = Start-Service $root $store '' 1; Stop-Service $server } catch { $refused = $true }
    Check $refused 'a malformed complete record stops the service (integrity error)'

    # ---- Strict current publication refuses a dependency that was missing at submission ----
    [Console]::Error.WriteLine('SECTION Strict current publication refuses a dep')
    $store = Join-Path $root 'store-missing'
    $server = Start-Service $root $store
    $references = Join-Path (Split-Path -Parent $Exe) 'references_tests.exe'
    & $references --write-fixture (Join-Path $root 'Creature') | Out-Null
    Check ($LASTEXITCODE -eq 0) 'reference package fixture written'
    $image = Get-ChildItem -LiteralPath (Join-Path $root 'Creature/Concept') -Filter '*.png' | Select-Object -First 1
    Remove-Item -LiteralPath $image.FullName
    [IO.File]::WriteAllText((Join-Path $root 'recipe.json'), '{"archetype":"humanoid"}')
    $manifest = Join-Path $root 'Creature/Concept/reference-package.json'
    foreach ($mode in @('current', 'pinned')) {
        $body = @{ schema_version = 1; operation = 'references.readiness'; operation_version = 1; idempotency_key = "missing-$mode"
            timeout_ms = 60000; expected_revision = $mode
            sources = @{ manifest = @{ input = 'Creature/Concept/reference-package.json'; source_sha256 = (Get-FileHash -LiteralPath $manifest -Algorithm SHA256).Hash.ToLowerInvariant() }
                         recipe = @{ input = 'recipe.json'; source_sha256 = (Get-FileHash -LiteralPath (Join-Path $root 'recipe.json') -Algorithm SHA256).Hash.ToLowerInvariant() } } }
        $submitted = Request POST '/v1/jobs' $body
        Check ($submitted.Status -in @(200, 201, 202)) "$mode`: readiness job accepted ($($submitted.Text))"
        $done = Wait-Job $submitted.Json.id 30
        if ($mode -eq 'current') {
            Check ($done.state -eq 'failed' -and $done.error -eq 'unpinnable_dependency') "current: missing dependency refused (got $($done.state)/$($done.PSObject.Properties['error'].Value))"
        } else {
            Check ($done.state -eq 'succeeded') "pinned: snapshot diagnostics still published (got $($done.state))"
        }
    }
    Stop-Service $server

    Write-Output "jobs contract tests passed: $($script:count) checks"
} catch {
    [Console]::Error.WriteLine("FAILED: $($_.Exception.Message)`n$($_.ScriptStackTrace)")
    throw
} finally {
    foreach ($record in $processes) {
        try { Stop-Service $record } catch { }
        $record.Process.Dispose()
    }
    $client.Dispose()
    if (Test-Path -LiteralPath $work) { Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue }
}
