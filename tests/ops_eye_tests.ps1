param([Parameter(Mandatory = $true)][string]$Exe, [Parameter(Mandatory = $true)][string]$Fixture)
# eye.fit through the program: the 'op' command for two eyes in a head of four levels, the files and their slots, the numbers
# of the report, the same bytes twice, what it refuses, and the same FBX from the job service. The content of the meshes is
# the matter of eye_fit_tests.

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
function Request {
    return [ordered]@{
        schema = 'uzasset.eye-fit/1'; name = 'Head'
        levels = @('head0.fbx', 'head1.fbx', 'head2.fbx', 'head3.fbx')
        eyes = @(
            [ordered]@{ id = 'left'; middle = @(0.035, -0.08, 0.02); radius = 0.012; look = @(0, -1, 0) },
            [ordered]@{ id = 'right'; middle = @(-0.035, -0.08, 0.02); radius = 0.012; look = @(0, -1, 0); half_turn = $true })
        picture = [ordered]@{ share = 0.66; iris = 0.5; reach = 95 }
        materials = [ordered]@{ ball = 'EyeBall'; edge = 'EyeEdge'; knob = 'EyeKnob' }
        knob = @{}
    }
}
function Manifest([string]$Name, $Document) {
    $Document | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $root "$Name.json") -Encoding utf8
}
function Fit([string]$Name, [string]$Out) {
    $script:said = & $Exe op eye.fit --source "manifest=$(Join-Path $root "$Name.json")" --output-dir (Join-Path $work $Out) 2>&1 | Out-String
    return $LASTEXITCODE
}

try {
    $null = New-Item -ItemType Directory -Path $root -Force
    & $Fixture --fixture $root
    Check ($LASTEXITCODE -eq 0) 'the fixture writes its files'

    Manifest 'head' (Request)
    Check ((Fit 'head' 'a') -eq 0) "two eyes are put in: $said"
    $a = Get-Content -LiteralPath (Join-Path $work 'a' 'report.json') -Raw | ConvertFrom-Json -AsHashtable -Depth 32
    $files = @('Head.fbx', 'Head_LOD1.fbx', 'Head_LOD2.fbx', 'Head_LOD3.fbx')
    Check ($a.diagnostics_pass -and (@($a.files) -join ',') -eq ($files -join ',')) "a file for each level: $(@($a.files) -join ',')"
    Check (@($a.verification.files).Count -eq 4 -and @($a.verification.files | Where-Object { -not $_.ok }).Count -eq 0) 'every FBX was read back'
    foreach ($made in $a.verification.files) { Check ($made.sha256 -eq (Hash (Join-Path $work 'a' $made.file))) "the report names the bytes of $($made.file)" }
    Check (@($a.source_files).Count -eq 1 -and $a.source_files[0].sha256 -eq (Hash (Join-Path $root 'head.json'))) 'the report names the manifest'
    Check (@($a.tree_files).Count -eq 4) "and every file it was made from: $(@($a.tree_files).Count)"
    Check ((@($a.levels.triangles_before) -join ',') -eq '13696,13696,13696,13696') "the triangles of the source: $(@($a.levels.triangles_before) -join ',')"
    Check ((@($a.levels.triangles_taken_out) -join ',') -eq '1152,1152,1152,1152') "the two old balls are taken out: $(@($a.levels.triangles_taken_out) -join ',')"
    Check ((@($a.levels.triangles_added) -join ',') -eq '2344,976,224,120') "the triangles of the pieces: $(@($a.levels.triangles_added) -join ',')"
    Check ((@($a.levels.triangles) -join ',') -eq '14888,13520,12768,12664') "the triangles of the levels: $(@($a.levels.triangles) -join ',')"
    $slots = @($a.levels | ForEach-Object { @($_.materials) -join '+' })
    Check (($slots -join ',') -eq 'Skin+EyeBall+EyeEdge+EyeKnob,Skin+EyeBall+EyeEdge+EyeKnob,Skin+EyeBall,Skin+EyeBall') "the slots: $($slots -join ',')"
    Check ((@($a.levels[0].ranges.piece) -join ',') -eq 'ball,edge,knob,ball,edge,knob' -and (@($a.levels[3].ranges.piece) -join ',') -eq 'ball,ball') 'a range for each piece'
    Check ((@($a.eyes.id) -join ',') -eq 'left,right' -and $a.eyes[1].half_turn -and $a.eyes[0].iris_width_mm -eq 12 -and $a.size_from -eq 'the manifest') 'the eyes as they were used'

    # The same request gives the same bytes; the seconds are only in the report.
    Check ((Fit 'head' 'b') -eq 0) "a second run: $said"
    foreach ($file in $files) { Check ((Hash (Join-Path $work 'b' $file)) -eq (Hash (Join-Path $work 'a' $file))) "the same $file twice" }

    function Refused([string]$Name, $Document, [string]$Reason) {
        Manifest $Name $Document
        Check ((Fit $Name 'no') -ne 0 -and $said -match $Reason) "'$Name' is refused: $said"
        Check (-not (Test-Path -LiteralPath (Join-Path $work 'no'))) "'$Name' writes nothing"
    }
    $bad = Request; $bad.pupil = 1
    Refused 'key' $bad "unknown key 'pupil'"
    $bad = Request; $bad.eyes[0].middle = @(0.035, -0.08, 0.05)
    Refused 'ball' $bad 'no old ball found'
    $bad = Request; $bad.levels = @('model.glb')
    Refused 'glb' $bad 'is not a binary FBX'
    Check ((Fit 'head' 'a') -ne 0 -and $said -match 'already exists') 'an existing directory is refused'

    # The job service copies the files the manifest names.
    $leaves = Request; $leaves.levels = @('../head0.fbx')
    Manifest 'leaves' $leaves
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
        $body = @{ schema_version = 1; operation = 'eye.fit'; operation_version = 1; idempotency_key = $Name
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
    $entry = @((Invoke-RestMethod "http://127.0.0.1:$port/v1/operations" @call).operations | Where-Object { $_.name -eq 'eye.fit' })[0]
    Check ($null -ne $entry -and $entry.writes_outputs -and @($entry.capabilities) -contains 'requires_tree_snapshot') 'the registry of the service lists the operation'
    $done = Job 'head'
    Check ($done.state -eq 'succeeded') "the job succeeds: $($done | ConvertTo-Json -Depth 6 -Compress)"
    foreach ($file in $files) {
        $made = @($done.outputs | Where-Object { $_.name -eq $file })[0]
        Check ($null -ne $made -and $made.sha256 -eq (Hash (Join-Path $work 'a' $file))) "the job makes the same $file"
    }
    $left = Job 'leaves'
    Check ($left.state -ne 'succeeded') 'a job that leaves its root is refused'
    Write-Output "Eye operation checks passed: $count"
} finally {
    if ($server) {
        if (-not $server.HasExited) { $server.Kill($true); $null = $server.WaitForExit(5000) }
        $server.Dispose()
    }
    if ([IO.Path]::GetFileName($work) -notmatch '^[0-9a-f]{32}$') { throw 'Unsafe cleanup path' }
    if (Test-Path -LiteralPath $work) { Remove-Item -LiteralPath $work -Recurse -Force }
}
