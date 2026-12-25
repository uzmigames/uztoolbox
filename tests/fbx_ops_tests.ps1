param([Parameter(Mandatory = $true)][string]$Exe, [Parameter(Mandatory = $true)][string]$Fixture)
# export.fbx through the program: the 'op' command and the HTTP job service give the same files; the report names every
# file with its hash and what the reading back found; a broken scene and an existing output directory are refused and
# write nothing. The content of the files is the matter of fbx_tests.

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Exe = (Resolve-Path -LiteralPath $Exe).Path
$Fixture = (Resolve-Path -LiteralPath $Fixture).Path
$workRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out/test-work'))
$work = Join-Path $workRoot ([Guid]::NewGuid().ToString('N'))
$root = Join-Path $work 'assets'
$token = [Guid]::NewGuid().ToString('N') + [Guid]::NewGuid().ToString('N')
$count = 0
$server = $null

function Check($Condition, [string]$Message) {
    if (-not $Condition) { throw "Assertion failed: $Message" }
    $script:count++
}
function Hash([string]$Path) { return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant() }
function Export([string]$Scene, [string]$Out, [string[]]$Flags = @()) {
    $script:said = & $Exe op export.fbx (Join-Path $root $Scene) --output-dir (Join-Path $work $Out) @Flags 2>&1 | Out-String
    return $LASTEXITCODE
}
function Report([string]$Out) { return Get-Content -LiteralPath (Join-Path $work $Out 'report.json') -Raw | ConvertFrom-Json -AsHashtable -Depth 32 }

try {
    $null = New-Item -ItemType Directory -Path $root -Force
    & $Fixture --scene $root
    Check ($LASTEXITCODE -eq 0) 'the fixture writes its scenes'

    Check ((Export 'tube.uzscene' 'a') -eq 0) "the tube is exported: $said"
    $a = Report 'a'
    Check ($a.diagnostics_pass -and $a.verification.ok) 'the files read back as the scene'
    Check ((@($a.files) -join ',') -eq 'SKM_Tube.fbx,A_Tube_turn.fbx,A_Tube_still.fbx') 'one mesh file and one file per clip'
    foreach ($file in $a.verification.files) {
        Check ($file.sha256 -eq (Hash (Join-Path $work 'a' $file.file)) -and $file.ok) "the report names the bytes of $($file.file)"
    }
    Check (@(Get-ChildItem -LiteralPath (Join-Path $work 'a')).Count -eq 4) 'three files and the report, nothing else'
    Check ($a.summary.bones -eq 3 -and $a.summary.vertices -eq 20 -and $a.summary.clips -eq 2) 'the summary counts the scene'
    Check ($a.source_files[0].sha256 -eq (Hash (Join-Path $root 'tube.uzscene'))) 'the report names the bytes of the scene'

    Check ((Export 'tube.uzscene' 'b' @('--metres', '--tangents', '--keep-root')) -eq 0) "the tube is exported with every option: $said"
    $b = Report 'b'
    Check ($b.options.metres -and $b.options.tangents -and $b.options.keep_root) 'the options reach the operation'
    Check ($b.verification.files[0].largest_difference.ContainsKey('tangent_deg')) 'tangents are written and read back'
    Check ((Hash (Join-Path $work 'a/SKM_Tube.fbx')) -ne (Hash (Join-Path $work 'b/SKM_Tube.fbx'))) 'the options change the file'

    Check ((Export 'tube.uzscene' 'a') -ne 0 -and $said -match 'already exists') 'an existing directory is refused'
    Check ((Export 'cut.uzscene' 'c') -ne 0 -and $said -match 'runs out of the block') 'a broken scene is refused'
    Check (-not (Test-Path -LiteralPath (Join-Path $work 'c'))) 'a refused scene writes nothing'

    # The job service: a .uzscene is an input like any other.
    $listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0); $listener.Start()
    $port = $listener.LocalEndpoint.Port; $listener.Stop()
    $info = [Diagnostics.ProcessStartInfo]::new($Exe)
    $info.UseShellExecute = $false; $info.CreateNoWindow = $true
    foreach ($arg in @('serve', '--root', $root, '--store', (Join-Path $work 'store'), '--port', "$port")) { $info.ArgumentList.Add($arg) }
    $info.Environment['UZASSET_TOKEN'] = $token
    $server = [Diagnostics.Process]::Start($info)
    $call = @{ Headers = @{ Authorization = "Bearer $token" }; SkipHttpErrorCheck = $true; DisableKeepAlive = $true }
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while ($true) {
        try { $null = Invoke-RestMethod "http://127.0.0.1:$port/health" @call; break }
        catch { if ($timer.Elapsed.TotalSeconds -gt 10) { throw 'The service does not answer' }; Start-Sleep -Milliseconds 50 }
    }
    function Job([string]$Scene, [string]$Key) {
        $body = @{ schema_version = 1; operation = 'export.fbx'; operation_version = 1; idempotency_key = $Key; input = $Scene; source_sha256 = (Hash (Join-Path $root $Scene)) }
        $job = Invoke-RestMethod "http://127.0.0.1:$port/v1/jobs" -Method Post -ContentType 'application/json' -Body ($body | ConvertTo-Json) @call
        $timer = [Diagnostics.Stopwatch]::StartNew()
        while ($job.state -notin @('succeeded', 'failed', 'cancelled')) {
            if ($timer.Elapsed.TotalSeconds -gt 60) { throw "Job $Key does not end" }
            Start-Sleep -Milliseconds 50
            $job = Invoke-RestMethod "http://127.0.0.1:$port/v1/jobs/$($job.id)" @call
        }
        return $job
    }
    $job = Job 'tube.uzscene' 'tube-1'
    Check ($job.state -eq 'succeeded') 'the job succeeds'
    $want = @($a.verification.files | ForEach-Object { "$($_.file) $($_.sha256)" } | Sort-Object) -join ';'
    Check ((@($job.outputs | ForEach-Object { "$($_.name) $($_.sha256)" } | Sort-Object) -join ';') -eq $want) 'the job writes the bytes of the command'
    Check ((Job 'cut.uzscene' 'cut-1').state -eq 'failed') 'a broken scene fails its job'
    Write-Output "FBX operation checks passed: $count"
} finally {
    if ($server) {
        if (-not $server.HasExited) { $server.Kill($true); $null = $server.WaitForExit(5000) }
        $server.Dispose()
    }
    if ([IO.Path]::GetFileName($work) -notmatch '^[0-9a-f]{32}$') { throw 'Unsafe cleanup path' }
    if (Test-Path -LiteralPath $work) { Remove-Item -LiteralPath $work -Recurse -Force }
}
