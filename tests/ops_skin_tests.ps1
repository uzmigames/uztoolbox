param([Parameter(Mandatory = $true)][string]$Exe, [Parameter(Mandatory = $true)][string]$Fixture)
# skin.trim through the program: the 'op' command for one piece with two levels and for an outfit, what it refuses, the
# warning near the limit of UzEngine, and the same bytes from the job service. The content of the GLBs is the matter of
# skin_trim_tests.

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
function Manifest([string]$Name, $Pieces) {
    @{ schema = 'uzasset.skin-trim/1'; name = $Name; pieces = @($Pieces) } | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $root "$Name.json") -Encoding utf8
}
function Trim([string]$Name, [string]$Out, [string[]]$Flags = @()) {
    $script:said = & $Exe op skin.trim --source "manifest=$(Join-Path $root "$Name.json")" --output-dir (Join-Path $work $Out) @Flags 2>&1 | Out-String
    return $LASTEXITCODE
}
function Report([string]$Out) { return Get-Content -LiteralPath (Join-Path $work $Out 'report.json') -Raw | ConvertFrom-Json -AsHashtable -Depth 32 }

try {
    $null = New-Item -ItemType Directory -Path $root -Force
    & $Fixture --fixture $root
    Check ($LASTEXITCODE -eq 0) 'the fixture writes its files'
    $strap = @{ name = 'Strap'; levels = @('figure.glb', 'figure-LOD1.glb'); nodes = @('Strap') }
    $glove = @{ name = 'Glove'; levels = @('figure.glb'); nodes = @('Glove'); keep = @('jaw') }

    Manifest 'strap' @($strap)
    Check ((Trim 'strap' 'a') -eq 0) "one piece is trimmed: $said"
    $a = Report 'a'
    Check ($a.diagnostics_pass -and (@($a.files) -join ',') -eq 'Strap.glb,Strap-LOD1.glb,strap.skeleton.json') 'a file for each level and the skeleton'
    Check ($a.pieces[0].bones_before -eq 7 -and $a.pieces[0].bones_after -eq 4 -and (@($a.pieces[0].bones) -join ',') -eq 'root,spine,head,arm') 'the bones before and after'
    foreach ($level in $a.pieces[0].levels) { Check ($level.sha256 -eq (Hash (Join-Path $work 'a' $level.file))) "the report names the bytes of $($level.file)" }
    Check (@($a.source_files).Count -eq 1 -and @($a.tree_files).Count -eq 2 -and $a.tree_files[0].sha256 -eq (Hash (Join-Path $root 'figure.glb'))) 'the report names the bytes of the sources'

    Manifest 'outfit' @($strap, $glove)
    Check ((Trim 'outfit' 'b') -eq 0) "an outfit is trimmed: $said"
    $b = Report 'b'
    $skeleton = Get-Content -LiteralPath (Join-Path $work 'b/outfit.skeleton.json') -Raw | ConvertFrom-Json
    Check ($b.together.bones -eq 6 -and (@($skeleton.bones.name) -join ',') -eq 'root,spine,head,arm,jaw,hand') "one skeleton by name: $(@($skeleton.bones.name) -join ',')"
    Check ($skeleton.bones[4].parent -eq 'head' -and @($b.warnings).Count -gt 0) 'with parents'

    foreach ($case in @(@('other-parent', "'head' has another parent"), @('other-rest', "'head' has another rest pose"))) {
        Manifest $case[0] @($strap, @{ name = 'Hat'; levels = @("$($case[0]).glb"); nodes = @('Strap') })
        Check ((Trim $case[0] 'no') -ne 0 -and $said -match $case[1]) "refused with the name of the bone: $said"
        Check (-not (Test-Path -LiteralPath (Join-Path $work 'no'))) 'a refused outfit writes nothing'
    }

    $spare = @(0..251 | ForEach-Object { "spare$_" })
    Manifest 'near' @(@{ name = 'Near'; levels = @('crowd.glb'); nodes = @('Strap'); keep = $spare[0..236] })
    Check ((Trim 'near' 'near' @('--uzengine')) -eq 0 -and (Report 'near').warnings -match '240 bones together, near the 256') "a warning from 240 bones: $said"
    Manifest 'full' @(@{ name = 'Full'; levels = @('crowd.glb'); nodes = @('Strap', 'Glove'); keep = $spare })
    Check ((Trim 'full' 'no' @('--uzengine')) -ne 0 -and $said -match '257 bones together; UzEngine takes 256') "more than 256 are refused for UzEngine: $said"
    Check ((Trim 'full' 'full') -eq 0 -and (Report 'full').warnings -match '257 bones together; UzEngine takes 256') "and only told otherwise: $said"

    Set-Content -LiteralPath (Join-Path $root 'bad.json') -Value '{"schema":"uzasset.skin-trim/1","pieces":[{"name":"A","levels":["figure.glb"],"bones":[]}]}'
    Check ((Trim 'bad' 'no') -ne 0 -and $said -match "unknown key 'bones'") 'an unknown key is refused'
    Check ((Trim 'strap' 'a') -ne 0 -and $said -match 'already exists') 'an existing directory is refused'

    # The job service copies the files the manifest names.
    Manifest 'leaves' @(@{ name = 'Out'; levels = @('../figure.glb') })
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
    function Job([string]$Name) {
        $body = @{ schema_version = 1; operation = 'skin.trim'; operation_version = 1; idempotency_key = $Name
            sources = @{ manifest = @{ input = "$Name.json"; source_sha256 = (Hash (Join-Path $root "$Name.json")) } } }
        $job = Invoke-RestMethod "http://127.0.0.1:$port/v1/jobs" -Method Post -ContentType 'application/json' -Body ($body | ConvertTo-Json -Depth 6) @call
        $timer = [Diagnostics.Stopwatch]::StartNew()
        while ($job.PSObject.Properties['id'] -and $job.state -notin @('succeeded', 'failed', 'cancelled')) {
            if ($timer.Elapsed.TotalSeconds -gt 60) { throw "Job $Name does not end" }
            Start-Sleep -Milliseconds 50
            $job = Invoke-RestMethod "http://127.0.0.1:$port/v1/jobs/$($job.id)" @call
        }
        if (-not $job.PSObject.Properties['state']) { return [pscustomobject]@{ state = 'refused'; answer = $job } }
        return $job
    }
    $entry = @((Invoke-RestMethod "http://127.0.0.1:$port/v1/operations" @call).operations | Where-Object { $_.name -eq 'skin.trim' })[0]
    Check ($null -ne $entry -and $entry.writes_outputs -and @($entry.capabilities) -contains 'requires_tree_snapshot') 'the registry of the service lists the operation'
    $done = Job 'strap'
    Check ($done.state -eq 'succeeded') "the job succeeds: $($done | ConvertTo-Json -Depth 6 -Compress)"
    foreach ($file in $a.files) {
        $made = @($done.outputs | Where-Object { $_.name -eq $file })[0]
        Check ($null -ne $made -and $made.sha256 -eq (Hash (Join-Path $work 'a' $file))) "the job makes the same $file"
    }
    $left = Job 'leaves'
    Check ($left.state -ne 'succeeded') 'a job that leaves its root is refused'
    Write-Output "Skin operation checks passed: $count"
} finally {
    if ($server) {
        if (-not $server.HasExited) { $server.Kill($true); $null = $server.WaitForExit(5000) }
        $server.Dispose()
    }
    if ([IO.Path]::GetFileName($work) -notmatch '^[0-9a-f]{32}$') { throw 'Unsafe cleanup path' }
    if (Test-Path -LiteralPath $work) { Remove-Item -LiteralPath $work -Recurse -Force }
}
