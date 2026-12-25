param([Parameter(Mandatory = $true)][string]$Exe, [Parameter(Mandatory = $true)][string]$Fixture)
# export.blend through the program: the 'op' command and the HTTP job service give the same file; the report names it with
# its hash, what was counted in it and the pictures that are not there; a broken scene, clips of two rates and an existing
# output directory are refused and write nothing. The content of the file is the matter of blend_tests.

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
    $script:said = & $Exe op export.blend (Join-Path $root $Scene) --output-dir (Join-Path $work $Out) @Flags 2>&1 | Out-String
    return $LASTEXITCODE
}
function Report([string]$Out) { return Get-Content -LiteralPath (Join-Path $work $Out 'report.json') -Raw | ConvertFrom-Json -AsHashtable -Depth 32 }

try {
    $null = New-Item -ItemType Directory -Path (Join-Path $root 'pictures') -Force
    & $Fixture --scene $root
    Check ($LASTEXITCODE -eq 0) 'the fixture writes its scenes'
    foreach ($picture in 'skin', 'net', 'orm', 'glow') { Set-Content -LiteralPath (Join-Path $root "pictures/$picture.png") -Value 'only the name counts here' }

    Check ((Export 'probe.uzsource' 'a') -eq 0) "the probe is exported: $said"
    $a = Report 'a'
    $file = Join-Path $work 'a/Probe.blend'
    Check ($a.diagnostics_pass -and $a.verification.ok -and $a.verification.mismatches.Count -eq 0) 'the file is counted as the document'
    Check ((@($a.files) -join ',') -eq 'Probe.blend' -and @(Get-ChildItem -LiteralPath (Join-Path $work 'a')).Count -eq 2) 'one .blend and the report, nothing else'
    Check ($a.verification.sha256 -eq (Hash $file) -and $a.summary.bytes -eq (Get-Item -LiteralPath $file).Length) 'the report names the bytes of the file'
    Check ($a.source_files[0].sha256 -eq (Hash (Join-Path $root 'probe.uzsource'))) 'the report names the bytes of the document'
    Check ($a.summary.meshes -eq 2 -and $a.summary.bones -eq 4 -and $a.summary.clips -eq 2 -and $a.summary.images -eq 5) 'the summary counts the document'
    Check ((@($a.missing_pictures) -join ',') -eq 'pictures/bumps.png') 'the one picture that is not there is named'

    Check ((Export 'probe.uzsource' 'b' @('--uncompressed', '--relative-pictures')) -eq 0) "the probe is exported with every option: $said"
    $b = Report 'b'
    Check ($b.options.uncompressed -and $b.options.relative_pictures) 'the options reach the operation'
    Check ($b.summary.bytes -eq $b.summary.bytes_unpacked -and $b.summary.bytes -gt $a.summary.bytes) 'the file is not packed'
    $text = [Text.Encoding]::Latin1.GetString([IO.File]::ReadAllBytes((Join-Path $work 'b/Probe.blend')))
    Check ($text.StartsWith('BLENDER') -and $text.Contains('//pictures/skin.png')) 'the pictures are named as in the document'

    Check ((Export 'probe.uzsource' 'a') -ne 0 -and $said -match 'already exists') 'an existing directory is refused'
    Check ((Export 'cut.uzsource' 'c') -ne 0 -and $said -match 'runs out of the block') 'a broken document is refused'
    Check ((Export 'rates.uzsource' 'c') -ne 0 -and $said -match 'one rate') 'clips of two rates are refused'
    Check (-not (Test-Path -LiteralPath (Join-Path $work 'c'))) 'a refused document writes nothing'

    # The job service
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
        $body = @{ schema_version = 1; operation = 'export.blend'; operation_version = 1; idempotency_key = $Key; input = $Scene; source_sha256 = (Hash (Join-Path $root $Scene)) }
        $job = Invoke-RestMethod "http://127.0.0.1:$port/v1/jobs" -Method Post -ContentType 'application/json' -Body ($body | ConvertTo-Json) @call
        $timer = [Diagnostics.Stopwatch]::StartNew()
        while ($job.state -notin @('succeeded', 'failed', 'cancelled')) {
            if ($timer.Elapsed.TotalSeconds -gt 60) { throw "Job $Key does not end" }
            Start-Sleep -Milliseconds 50
            $job = Invoke-RestMethod "http://127.0.0.1:$port/v1/jobs/$($job.id)" @call
        }
        return $job
    }
    # A job sees a copy of the document alone: its pictures keep the names of the document, as with --relative-pictures.
    Check ((Export 'probe.uzsource' 'r' @('--relative-pictures')) -eq 0) "the probe is exported with relative pictures: $said"
    $r = Report 'r'
    $job = Job 'probe.uzsource' 'probe-1'
    Check ($job.state -eq 'succeeded') 'the job succeeds'
    Check (@($job.outputs).Count -eq 1 -and $job.outputs[0].name -eq 'Probe.blend' -and $job.outputs[0].sha256 -eq $r.verification.sha256) 'the job writes the bytes of the command'
    Check ((Job 'cut.uzsource' 'cut-1').state -eq 'failed') 'a broken document fails its job'
    Write-Output "Blend operation checks passed: $count"
} finally {
    if ($server) {
        if (-not $server.HasExited) { $server.Kill($true); $null = $server.WaitForExit(5000) }
        $server.Dispose()
    }
    if ([IO.Path]::GetFileName($work) -notmatch '^[0-9a-f]{32}$') { throw 'Unsafe cleanup path' }
    if (Test-Path -LiteralPath $work) { Remove-Item -LiteralPath $work -Recurse -Force }
}
