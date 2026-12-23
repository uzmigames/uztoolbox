param([Parameter(Mandatory = $true)][string]$Exe)
# Rig operation family through the generic 'op' CLI and the HTTP job service: rig.validate_skeleton, rig.weights,
# rig.weights_masked, rig.weights_transfer and rig.rom on a generated two-bone tube, with JSON sources snapshotted by the service.

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Exe = (Resolve-Path -LiteralPath $Exe).Path
$workRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out/test-work'))
$work = Join-Path $workRoot ([Guid]::NewGuid().ToString('N'))
$ctx = @{ Count = 0; Token = [Guid]::NewGuid().ToString('N') + [Guid]::NewGuid().ToString('N');
    Exe = $Exe; Work = $work; Processes = [Collections.Generic.List[object]]::new();
    Root = (Join-Path $work 'assets'); Store = (Join-Path $work 'store');
    Client = [Net.Http.HttpClient]::new(); Port = 0; LastErr = '' }
$ctx.Client.Timeout = [TimeSpan]::FromSeconds(10)
$ctx.Client.DefaultRequestHeaders.ConnectionClose = $true   # a new connection per request: the server closes an idle one after 2 s, which can drop a POST sent at that moment

function Check($Condition, [string]$Message) {
    if (-not $Condition) { throw "Assertion failed: $Message $($ctx.LastErr)" }
    $ctx.Count++
}

function Free-Port {
    $listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
    $listener.Start()
    try { return $listener.LocalEndpoint.Port } finally { $listener.Stop() }
}

function Start-Owned([string[]]$Arguments, [hashtable]$Environment = @{}) {
    $info = [Diagnostics.ProcessStartInfo]::new()
    $info.FileName = $ctx.Exe
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    foreach ($arg in $Arguments) { $info.ArgumentList.Add($arg) }
    $null = $info.Environment.Remove('UZASSET_TOKEN')
    foreach ($key in $Environment.Keys) { $info.Environment[$key] = $Environment[$key] }
    $process = [Diagnostics.Process]::new()
    $process.StartInfo = $info
    if (-not $process.Start()) { throw 'Process did not start' }
    $record = @{ Process = $process; Err = $process.StandardError.ReadToEndAsync(); Out = $process.StandardOutput.ReadToEndAsync() }
    $ctx.Processes.Add($record)
    return $record
}

function Run-Cli([string[]]$Arguments) {
    $record = Start-Owned $Arguments
    Check ($record.Process.WaitForExit(120000)) "CLI $($Arguments[1]) finishes"
    $ctx.LastErr = $record.Err.GetAwaiter().GetResult()
    return $record.Process.ExitCode
}

function Request([string]$Method, [string]$Path, $Body = $null) {
    $message = [Net.Http.HttpRequestMessage]::new([Net.Http.HttpMethod]::new($Method), "http://127.0.0.1:$($ctx.Port)$Path")
    try {
        $message.Headers.Authorization = [Net.Http.Headers.AuthenticationHeaderValue]::new('Bearer', $ctx.Token)
        if ($null -ne $Body) {
            $text = $Body | ConvertTo-Json -Depth 20 -Compress
            $message.Content = [Net.Http.StringContent]::new($text, [Text.Encoding]::UTF8, 'application/json')
        }
        $response = $ctx.Client.SendAsync($message).GetAwaiter().GetResult()
        try {
            $text = $response.Content.ReadAsStringAsync().GetAwaiter().GetResult()
            return @{ Status = [int]$response.StatusCode; Json = ($text | ConvertFrom-Json -AsHashtable -Depth 64) }
        } finally { $response.Dispose() }
    } finally { $message.Dispose() }
}

function Start-Service {
    $ctx.Port = Free-Port
    $server = Start-Owned @('serve', '--root', $ctx.Root, '--store', $ctx.Store, '--port', "$($ctx.Port)") @{ UZASSET_TOKEN = $ctx.Token }
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while ($timer.Elapsed.TotalSeconds -lt 10) {
        if ($server.Process.HasExited) { throw 'Service exited at start' }
        try { if ((Request GET '/health').Status -eq 200) { return $server } } catch { }
        Start-Sleep -Milliseconds 30
    }
    throw 'Service readiness timed out'
}

function Wait-Job([string]$Id) {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while ($timer.Elapsed.TotalSeconds -lt 120) {
        $result = Request GET "/v1/jobs/$Id"
        if ($result.Json.state -in @('succeeded', 'failed', 'cancelled')) { return $result.Json }
        Start-Sleep -Milliseconds 20
    }
    throw "Job $Id did not reach a terminal state"
}

function Hash([string]$Path) { return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant() }

function Write-Json([string]$Name, $Value) {
    $path = Join-Path $ctx.Root $Name
    [IO.File]::WriteAllText($path, ($Value | ConvertTo-Json -Depth 20), [Text.UTF8Encoding]::new($false))
    return $path
}

function Read-Json([string]$Path) { return Get-Content -LiteralPath $Path -Raw | ConvertFrom-Json -AsHashtable -Depth 64 }

# Open tube along +Y from 0 to 1 m, radius 0.1 m: 21 rings every 5 cm, 12 segments, outward winding, no UVs.
function Write-Tube([string]$Path) {
    $rings = 21; $segments = 12; $radius = 0.1
    $memory = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($memory)
    for ($r = 0; $r -lt $rings; $r++) { for ($s = 0; $s -lt $segments; $s++) {
        $angle = 2.0 * [Math]::PI * $s / $segments
        $writer.Write([single]($radius * [Math]::Cos($angle))); $writer.Write([single]($r * 0.05))
        $writer.Write([single]($radius * [Math]::Sin($angle))) } }
    $count = $rings * $segments
    $indexCount = 0
    for ($r = 0; $r -lt $rings - 1; $r++) { for ($s = 0; $s -lt $segments; $s++) {
        $a = [uint32]($r * $segments + $s); $b = [uint32]($r * $segments + ($s + 1) % $segments)
        $c = [uint32]($b + $segments); $d = [uint32]($a + $segments)
        foreach ($i in @($a, $c, $b, $a, $d, $c)) { $writer.Write([uint32]$i) }
        $indexCount += 6 } }
    $bytes = $memory.ToArray()
    $writer.Dispose(); $memory.Dispose()
    $positions = 12 * $count
    $doc = @{
        asset = @{ version = '2.0' }; scene = 0; scenes = @(@{ nodes = @(0) }); nodes = @(@{ mesh = 0 })
        meshes = @(@{ primitives = @(@{ attributes = @{ POSITION = 0 }; indices = 1; mode = 4 }) })
        buffers = @(@{ byteLength = $bytes.Length })
        bufferViews = @(@{ buffer = 0; byteOffset = 0; byteLength = $positions },
            @{ buffer = 0; byteOffset = $positions; byteLength = 4 * $indexCount })
        accessors = @(@{ bufferView = 0; componentType = 5126; count = $count; type = 'VEC3'; min = @(-$radius, 0, -$radius); max = @($radius, 1, $radius) },
            @{ bufferView = 1; componentType = 5125; count = $indexCount; type = 'SCALAR' })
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
}

function Bone([string]$Name, [int]$Parent, [double]$HeadY, [double]$TailY) {
    return [ordered]@{ name = $Name; parent = $Parent; head = @(0, $HeadY, 0); tail = @(0, $TailY, 0);
        bind = @(1, 0, 0, 0, 0, 1, 0, $HeadY, 0, 0, 1, 0, 0, 0, 0, 1); deform = $true }
}

function Pose-Set([string[]]$Required, $Poses) {
    return [ordered]@{ schema = 'uzasset.rom/1'; archetype = 'tube'; required = $Required; poses = $Poses }
}

function Rotation([double]$Degrees) { return ,@(@{ bone = 'upper'; space = 'local'; euler_xyz_deg = @($Degrees, 0, 0) }) }

# Reports compare equal except for the absolute path of each read source (CLI file vs job snapshot).
function Comparable($Report) {
    $copy = $Report | ConvertTo-Json -Depth 64 | ConvertFrom-Json -AsHashtable -Depth 64
    foreach ($field in @($copy.Keys)) {
        if ($field -like '*source_files') { foreach ($file in $copy[$field]) { $file.path = '' } }
    }
    return ($copy | ConvertTo-Json -Depth 64 -Compress)
}

function Source-Body([string]$Operation, [string]$Key, [hashtable]$Sources, $Options = @{}) {
    $named = @{}
    foreach ($name in $Sources.Keys) {
        $named[$name] = @{ input = $Sources[$name]; source_sha256 = (Hash (Join-Path $ctx.Root $Sources[$name])) }
    }
    return @{ schema_version = 1; operation = $Operation; operation_version = 1; idempotency_key = $Key;
        timeout_ms = 120000; options = $Options; sources = $named }
}

function Op([string]$Operation, [hashtable]$Sources, [string[]]$Rest) {
    $arguments = @('op', $Operation)
    foreach ($name in $Sources.Keys) { $arguments += @('--source', "$name=$(Join-Path $ctx.Root $Sources[$name])") }
    return Run-Cli ($arguments + $Rest)
}

try {
    [IO.Directory]::CreateDirectory($ctx.Root) | Out-Null
    Write-Tube (Join-Path $ctx.Root 'tube.glb')
    $null = Write-Json 'skeleton.json' ([ordered]@{ schema = 'uzasset.skeleton/1'; units = 'm'; bones = @(
        (Bone 'lower' -1 0.0 0.5), (Bone 'upper' 0 0.5 1.0)) })
    $null = Write-Json 'bad-skeleton.json' ([ordered]@{ schema = 'uzasset.skeleton/1'; units = 'm'; bones = @(
        (Bone 'lower' -1 0.0 0.5), (Bone 'upper' 5 0.5 1.0)) })
    $null = Write-Json 'regions.json' ([ordered]@{ schema = 'uzasset.weight-regions/1'; regions = @{
        upper = @{ boxes = @(@{ min = @(-1, 0.575, -1); max = @(1, 2, 1) }) } } })
    $null = Write-Json 'poses-identity.json' (Pose-Set @('rest', 'still') @(@{ name = 'rest'; rotations = @() },
        @{ name = 'still'; rotations = (Rotation 0) }))
    $null = Write-Json 'poses-fold.json' (Pose-Set @('rest', 'fold') @(@{ name = 'rest'; rotations = @() },
        @{ name = 'fold'; rotations = (Rotation 150) }))
    $null = Write-Json 'poses-missing.json' (Pose-Set @('rest', 'bend') @(@{ name = 'rest'; rotations = @() }))
    $weightFlags = @('--seed-radius', '0.15', '--blend-width', '0.1')
    $weightOptions = @{ seed_radius_m = 0.15; blend_width_m = 0.1 }

    # Skeleton validation: valid passes, a bad parent fails with its issue named.
    $validDir = Join-Path $work 'validate.json'
    Check ((Op 'rig.validate_skeleton' @{ skeleton = 'skeleton.json' } @('--output', $validDir)) -eq 0) 'valid skeleton passes'
    $valid = Read-Json $validDir
    Check ($valid.summary.bones -eq 2 -and $valid.summary.issues -eq 0 -and $valid.summary.roots -eq 1) 'valid skeleton summary'
    $badPath = Join-Path $work 'validate-bad.json'
    Check ((Op 'rig.validate_skeleton' @{ skeleton = 'bad-skeleton.json' } @('--output', $badPath)) -eq 2) 'invalid skeleton fails'
    $bad = Read-Json $badPath
    Check (-not $bad.diagnostics_pass -and @($bad.issues | Where-Object { $_.code -eq 'bad_parent' }).Count -eq 1) 'bad_parent issue named'

    # Weights: <= 4 influences per vertex, each vertex sums to 1, a blend across the joint.
    $weightsDir = Join-Path $work 'weights'
    Check ((Op 'rig.weights' @{ mesh = 'tube.glb'; skeleton = 'skeleton.json' } (@('--output-dir', $weightsDir) + $weightFlags)) -eq 0) 'rig.weights passes'
    $weightsReport = Read-Json (Join-Path $weightsDir 'report.json')
    $weights = Read-Json (Join-Path $weightsDir 'weights.json')
    Check ($weights.schema -eq 'uzasset.skin-weights/1' -and $weights.vertex_count -eq 252 -and @($weights.influences).Count -eq 252) 'weights cover every vertex'
    Check ($weights.mesh_sha256 -eq (Hash (Join-Path $ctx.Root 'tube.glb')) -and $weights.mesh_frame -eq 'gltf_y_up') 'weights bound to the mesh and frame'
    $blended = 0
    foreach ($vertex in $weights.influences) {
        $list = @($vertex)
        $sum = 0.0
        foreach ($pair in $list) { $sum += [double]$pair[1] }
        if ($list.Count -lt 1 -or $list.Count -gt 4 -or [Math]::Abs($sum - 1.0) -gt 1e-9) { throw "Assertion failed: vertex weights $($list | ConvertTo-Json -Compress)" }
        if ($list.Count -gt 1) { $blended++ }
    }
    $ctx.Count++
    Check ($blended -gt 0) "joint vertices blend two bones ($blended)"
    Check ($weightsReport.summary.zero_weight -eq 0 -and $weightsReport.summary.fallback -eq 0 -and
        $weightsReport.summary.unreachable -eq 0 -and $weightsReport.summary.outside_region -eq 0) 'weights diagnostics clean'
    Check ($weightsReport.weights_sha256 -eq (Hash (Join-Path $weightsDir 'weights.json'))) 'report names the weights hash'
    $null = Copy-Item -LiteralPath (Join-Path $weightsDir 'weights.json') -Destination (Join-Path $ctx.Root 'weights.json')
    Check ((Op 'rig.weights' @{ mesh = 'tube.glb'; skeleton = 'bad-skeleton.json' } (@('--output-dir', (Join-Path $work 'weights-bad')) + $weightFlags)) -eq 1) 'rig.weights refuses an invalid skeleton'
    Check (-not (Test-Path -LiteralPath (Join-Path $work 'weights-bad'))) 'refused weights write nothing'

    # Masked weights: the upper bone takes no vertex below its region.
    $maskedDir = Join-Path $work 'masked'
    Check ((Op 'rig.weights_masked' @{ mesh = 'tube.glb'; skeleton = 'skeleton.json'; regions = 'regions.json' } (@('--output-dir', $maskedDir) + $weightFlags)) -eq 0) 'rig.weights_masked passes'
    $masked = Read-Json (Join-Path $maskedDir 'report.json')
    $upper = @($masked.bones | Where-Object { $_.bone -eq 'upper' })[0]
    Check ($upper.region_vertices -eq 108 -and $masked.summary.outside_region -eq 0) 'upper region holds the 9 top rings'
    $maskedWeights = Read-Json (Join-Path $maskedDir 'weights.json')
    $upperIndex = [array]::IndexOf([string[]]$maskedWeights.bones, 'upper')
    $withUpper = @($maskedWeights.influences | Where-Object { @($_ | Where-Object { $_[0] -eq $upperIndex }).Count -gt 0 }).Count
    Check ($withUpper -gt 0 -and $withUpper -le 108) "masked upper influences stay inside its region ($withUpper)"

    # Weight transfer: tube onto itself inside one region reproduces the source weights; sources stay byte-identical.
    $null = Write-Json 'transfer-all.json' ([ordered]@{ schema = 'uzasset.transfer-regions/1'; regions = @(
        [ordered]@{ name = 'tube'; source_boxes = @(@{ min = @(-1, -1, -1); max = @(1, 2, 1) })
            target_boxes = @(@{ min = @(-1, -1, -1); max = @(1, 2, 1) }) }) })
    $null = Write-Json 'transfer-lower.json' ([ordered]@{ schema = 'uzasset.transfer-regions/1'; regions = @(
        [ordered]@{ name = 'lower'; source_boxes = @(@{ min = @(-1, -1, -1); max = @(1, 0.5, 1) })
            target_boxes = @(@{ min = @(-1, -1, -1); max = @(1, 0.45, 1) }) }) })
    $transferSources = @{ mesh = 'tube.glb'; source_mesh = 'tube.glb'; skeleton = 'skeleton.json'; source_weights = 'weights.json'; regions = 'transfer-all.json' }
    $before = @{}
    foreach ($name in @('tube.glb', 'skeleton.json', 'weights.json', 'transfer-all.json')) { $before[$name] = Hash (Join-Path $ctx.Root $name) }
    $transferDir = Join-Path $work 'transfer'
    Check ((Op 'rig.weights_transfer' $transferSources @('--output-dir', $transferDir)) -eq 0) 'rig.weights_transfer passes'
    $transferReport = Read-Json (Join-Path $transferDir 'report.json')
    $transferred = Read-Json (Join-Path $transferDir 'weights.json')
    Check ($transferReport.summary.unmapped -eq 0 -and $transferReport.summary.too_distant -eq 0 -and $transferReport.summary.invalid -eq 0 -and
        $transferReport.summary.weighted -eq 252 -and $transferReport.summary.max_weighted_distance_m -eq 0) 'self transfer maps every vertex at distance 0'
    Check ($transferred.mesh_sha256 -eq $before['tube.glb'] -and $transferred.vertex_count -eq 252 -and
        (@($transferred.bones) -join ',') -eq (@($weights.bones) -join ',')) 'transferred weights bound to the target mesh'
    $worst = 0.0
    for ($v = 0; $v -lt 252; $v++) {
        $expected = @{}; foreach ($pair in @($weights.influences[$v])) { $expected[[int]$pair[0]] = [double]$pair[1] }
        $actual = @{}; foreach ($pair in @($transferred.influences[$v])) { $actual[[int]$pair[0]] = [double]$pair[1] }
        foreach ($bone in @($expected.Keys) + @($actual.Keys)) {
            $e = if ($expected.ContainsKey($bone)) { $expected[$bone] } else { 0.0 }
            $a = if ($actual.ContainsKey($bone)) { $actual[$bone] } else { 0.0 }
            $worst = [Math]::Max($worst, [Math]::Abs($e - $a))
        }
    }
    Check ($worst -le 1e-9) "self transfer reproduces the source weights (max deviation $worst)"
    foreach ($name in $before.Keys) { Check ((Hash (Join-Path $ctx.Root $name)) -eq $before[$name]) "$name unchanged by the transfer" }
    Check ($transferReport.weights_sha256 -eq (Hash (Join-Path $transferDir 'weights.json'))) 'transfer report names the weights hash'
    Check ($transferReport.options.skip_degenerate_source -eq $false -and $transferReport.summary.skipped_degenerate_source_triangles -eq 0 -and
        $transferReport.transfer_contract.degenerate_source_policy -match 'refuses the whole input') 'default degenerate policy is refusal, stated in the report'
    # Reversible candidates: each run writes a new directory; an existing one is never overwritten.
    $skipDir = Join-Path $work 'transfer-skip'
    Check ((Op 'rig.weights_transfer' $transferSources @('--output-dir', $skipDir, '--skip-degenerate-source')) -eq 0) 'transfer with the skip policy passes'
    $skipReport = Read-Json (Join-Path $skipDir 'report.json')
    Check ($skipReport.options.skip_degenerate_source -eq $true -and $skipReport.summary.skipped_degenerate_source_triangles -eq 0 -and
        $skipReport.weights_sha256 -eq $transferReport.weights_sha256) 'skip policy on a clean source gives the same candidate bytes'
    $firstHash = Hash (Join-Path $transferDir 'weights.json')
    Check ((Op 'rig.weights_transfer' $transferSources @('--output-dir', $transferDir)) -eq 1 -and $ctx.LastErr -match 'never overwritten') 'a second run into an existing candidate is refused'
    Check ((Hash (Join-Path $transferDir 'weights.json')) -eq $firstHash) 'the earlier candidate is untouched'
    $lowerSources = $transferSources.Clone(); $lowerSources.regions = 'transfer-lower.json'
    $lowerDir = Join-Path $work 'transfer-lower'
    Check ((Op 'rig.weights_transfer' $lowerSources @('--output-dir', $lowerDir)) -eq 2) 'transfer with target vertices outside every region fails'
    $lower = Read-Json (Join-Path $lowerDir 'report.json')
    $lowerWeights = Read-Json (Join-Path $lowerDir 'weights.json')
    Check ($lower.summary.unmapped -eq 132 -and $lower.summary.weighted -eq 120 -and $lower.regions[0].target_vertices -eq 120) 'the 11 rings above the region are named unmapped'
    Check (@($lowerWeights.influences[251]).Count -eq 0 -and @($lowerWeights.influences[0]).Count -gt 0) 'unmapped vertices stay unweighted, never borrowed'
    Check ((Op 'rig.weights_transfer' $transferSources @('--output-dir', (Join-Path $work 'transfer-zup'), '--z-up')) -eq 1) 'transfer refuses source weights from another frame'
    Check (-not (Test-Path -LiteralPath (Join-Path $work 'transfer-zup'))) 'refused transfer writes nothing'

    # Weights bind to the hash of one self-contained file: a .gltf whose geometry lives in an external .bin is refused,
    # even when the weights name the .gltf's hash and only the .bin changed (same byteLength, same vertex count).
    $glb = [IO.File]::ReadAllBytes((Join-Path $ctx.Root 'tube.glb'))
    $jsonLength = [BitConverter]::ToInt32($glb, 12)
    $gltf = [Text.Encoding]::UTF8.GetString($glb, 20, $jsonLength).TrimEnd() | ConvertFrom-Json
    $binLength = [BitConverter]::ToInt32($glb, 20 + $jsonLength)
    $bin = [byte[]]::new($binLength); [Array]::Copy($glb, 28 + $jsonLength, $bin, 0, $binLength)
    $gltf.buffers[0] | Add-Member -NotePropertyName uri -NotePropertyValue 'tube.bin'
    [IO.File]::WriteAllText((Join-Path $ctx.Root 'tube.gltf'), ($gltf | ConvertTo-Json -Depth 20 -Compress))
    [IO.File]::WriteAllBytes((Join-Path $ctx.Root 'tube.bin'), $bin)
    Check ((Op 'rig.weights' @{ mesh = 'tube.gltf'; skeleton = 'skeleton.json' } (@('--output-dir', (Join-Path $work 'weights-gltf')) + $weightFlags)) -eq 1 -and $ctx.LastErr -match 'self-contained mesh') 'rig.weights refuses a mesh with an external buffer'
    $gltfWeights = Read-Json (Join-Path $ctx.Root 'weights.json')
    $gltfWeights.mesh_sha256 = Hash (Join-Path $ctx.Root 'tube.gltf')
    $null = Write-Json 'weights-gltf.json' $gltfWeights
    [BitConverter]::GetBytes([single]0.05).CopyTo($bin, 0)  # move vertex 0 inside the .bin only
    [IO.File]::WriteAllBytes((Join-Path $ctx.Root 'tube.bin'), $bin)
    $gltfSources = $transferSources.Clone(); $gltfSources.source_mesh = 'tube.gltf'; $gltfSources.source_weights = 'weights-gltf.json'
    Check ((Op 'rig.weights_transfer' $gltfSources @('--output-dir', (Join-Path $work 'transfer-gltf-source'))) -eq 1 -and $ctx.LastErr -match 'self-contained mesh') 'transfer refuses source weights on a mesh with an external buffer'
    $gltfTarget = $transferSources.Clone(); $gltfTarget.mesh = 'tube.gltf'
    Check ((Op 'rig.weights_transfer' $gltfTarget @('--output-dir', (Join-Path $work 'transfer-gltf-target'))) -eq 1 -and $ctx.LastErr -match 'self-contained mesh') 'transfer refuses a target mesh with an external buffer'
    $gltfRom = @{ mesh = 'tube.gltf'; skeleton = 'skeleton.json'; weights = 'weights-gltf.json'; poses = 'poses-identity.json' }
    Check ((Op 'rig.rom' $gltfRom @('--output', (Join-Path $work 'rom-gltf.json'))) -eq 1 -and $ctx.LastErr -match 'self-contained mesh') 'ROM refuses weights on a mesh with an external buffer'
    Check (-not ((Test-Path -LiteralPath (Join-Path $work 'weights-gltf')) -or (Test-Path -LiteralPath (Join-Path $work 'transfer-gltf-source')) -or
        (Test-Path -LiteralPath (Join-Path $work 'transfer-gltf-target')) -or (Test-Path -LiteralPath (Join-Path $work 'rom-gltf.json')))) 'refused external-buffer runs write nothing'

    # ROM: the identity pose passes; a fold fails with evidence; a missing required pose is named.
    $romSources = @{ mesh = 'tube.glb'; skeleton = 'skeleton.json'; weights = 'weights.json'; poses = 'poses-identity.json' }
    $identityPath = Join-Path $work 'rom-identity.json'
    Check ((Op 'rig.rom' $romSources @('--output', $identityPath)) -eq 0) 'identity ROM passes'
    $identity = Read-Json $identityPath
    Check ($identity.summary.status -eq 'pass' -and (@($identity.summary.executed) -join ',') -eq 'rest,still') 'identity ROM executes both poses'
    $foldSources = $romSources.Clone(); $foldSources.poses = 'poses-fold.json'
    $foldPath = Join-Path $work 'rom-fold.json'
    Check ((Op 'rig.rom' $foldSources @('--output', $foldPath)) -eq 2) 'folding ROM fails'
    $fold = Read-Json $foldPath
    $foldPose = @($fold.summary.poses | Where-Object { $_.name -eq 'fold' })[0]
    Check ($foldPose.status -eq 'fail' -and @($foldPose.failed_checks).Count -gt 0) "fold pose fails ($(@($foldPose.failed_checks) -join ','))"
    Check (($foldPose.new_contacts + $foldPose.self_intersections + $foldPose.inverted_triangles) -gt 0) "fold pose shows contacts/crossings/inversions ($($foldPose.new_contacts)/$($foldPose.self_intersections)/$($foldPose.inverted_triangles))"
    Write-Output "Fold evidence: failed $(@($foldPose.failed_checks) -join ','); contacts $($foldPose.new_contacts), self-intersections $($foldPose.self_intersections), inversions $($foldPose.inverted_triangles), stretched edges $($foldPose.stretched_edges)"
    $missingSources = $romSources.Clone(); $missingSources.poses = 'poses-missing.json'
    $missingPath = Join-Path $work 'rom-missing.json'
    Check ((Op 'rig.rom' $missingSources @('--output', $missingPath)) -eq 2) 'ROM with a missing pose fails'
    $missing = Read-Json $missingPath
    Check ($missing.summary.status -eq 'incomplete' -and (@($missing.summary.missing) -join ',') -eq 'bend') 'missing required pose named'
    $quadPath = Join-Path $work 'rom-quadruped.json'
    Check ((Op 'rig.rom' $romSources @('--output', $quadPath, '--quadruped')) -eq 2) 'quadruped inventory on a tube is incomplete'
    $quad = Read-Json $quadPath
    Check (@($quad.summary.missing) -contains 'neck_down' -and @($quad.summary.missing).Count -eq @($quad.summary.required).Count - 1) 'quadruped poses named as missing'
    Check ((Op 'rig.rom' $romSources @('--output', (Join-Path $work 'rom-zup.json'), '--z-up')) -eq 1) 'ROM refuses weights from another frame'

    # ROM evidence: per-pose coverage/follow, silhouettes, posed GLBs and capability labels in a new directory.
    $null = Write-Json 'layers.json' ([ordered]@{ schema = 'uzasset.rom-layers/1'; layers = @([ordered]@{ name = 'tube'; materials = @(0) })
        follow = @([ordered]@{ layer = 'tube'; bone = 'lower'; kind = 'equipment' }) })
    $null = Write-Json 'layers-bad.json' ([ordered]@{ schema = 'uzasset.rom-layers/1'; layers = @([ordered]@{ name = 'tube'; materials = @(0) })
        cover = @([ordered]@{ outer = 'robe'; inner = 'tube' }) })
    $evidenceSources = $romSources.Clone(); $evidenceSources.layers = 'layers.json'
    $evidenceBefore = @{}
    foreach ($name in @('tube.glb', 'skeleton.json', 'weights.json', 'poses-identity.json', 'layers.json')) { $evidenceBefore[$name] = Hash (Join-Path $ctx.Root $name) }
    $evidenceDir = Join-Path $work 'rom-evidence'
    Check ((Op 'rig.rom_evidence' $evidenceSources @('--output-dir', $evidenceDir, '--resolution', '64')) -eq 0) 'identity ROM evidence passes'
    $evidence = Read-Json (Join-Path $evidenceDir 'report.json')
    Check ($evidence.summary.status -eq 'pass' -and $evidence.summary.pose_files -eq 2 -and @($evidence.coverage).Count -eq 2 -and
        $evidence.coverage[1].follow[0].max_deviation_m -eq 0) 'evidence covers both poses; the rigid follow is exact at identity'
    foreach ($file in @($evidence.files)) { Check (Test-Path -LiteralPath (Join-Path $evidenceDir $file)) "evidence file $file written" }
    Check (@($evidence.files).Count -eq 7 -and @($evidence.files) -contains '00_rest_front.png' -and @($evidence.files) -contains '01_still.glb' -and
        @($evidence.files) -contains 'capabilities.json') 'two views and one GLB per pose plus the capability labels'
    $image = $evidence.pose_files[0].images[0]
    Check ($image.height -eq 64 -and $image.sha256 -eq (Hash (Join-Path $evidenceDir $image.file))) 'silhouette size and hash recorded'
    $png = [IO.File]::ReadAllBytes((Join-Path $evidenceDir $image.file))
    Check ($png[1] -eq 0x50 -and $png[2] -eq 0x4E -and $png[3] -eq 0x47 -and $png[24] -eq 8 -and $png[25] -eq 0) 'silhouette is an 8-bit greyscale PNG'
    Check ((Hash (Join-Path $evidenceDir '00_rest_front.png')) -eq (Hash (Join-Path $evidenceDir '01_still_front.png'))) 'identical poses render identical bytes'
    Check ($evidence.pose_files[0].glb_round_trip_ok -eq $true) 'posed GLB reload-verified'
    $caps = Read-Json (Join-Path $evidenceDir 'capabilities.json')
    $animation = @($caps.capabilities | Where-Object { $_.name -eq 'animation_glb' })[0]
    Check ($caps.schema -eq 'uzasset.rig-capabilities/1' -and $animation.status -eq 'unsupported') 'capability labels state the unsupported animation GLB'
    foreach ($name in $evidenceBefore.Keys) { Check ((Hash (Join-Path $ctx.Root $name)) -eq $evidenceBefore[$name]) "$name unchanged by the evidence run" }
    Check ((Op 'rig.rom_evidence' $evidenceSources @('--output-dir', $evidenceDir)) -eq 1 -and $ctx.LastErr -match 'never overwritten') 'evidence never overwrites a directory'
    $foldEvidence = $foldSources.Clone(); $foldEvidence.layers = 'layers.json'
    $foldEvidenceDir = Join-Path $work 'rom-evidence-fold'
    Check ((Op 'rig.rom_evidence' $foldEvidence @('--output-dir', $foldEvidenceDir, '--resolution', '64')) -eq 2) 'folding ROM evidence fails'
    $foldReport = Read-Json (Join-Path $foldEvidenceDir 'report.json')
    $foldCoverage = @($foldReport.coverage | Where-Object { $_.name -eq 'fold' })[0]
    Check ($foldCoverage.status -eq 'fail' -and (@($foldCoverage.failed_checks) -join ',') -eq 'follow_deviation' -and $foldCoverage.follow[0].max_deviation_m -gt 0.01) "a tube not rigid on 'lower' fails the follow check in the fold ($($foldCoverage.follow[0].max_deviation_m) m)"
    Check ((Hash (Join-Path $foldEvidenceDir '00_rest_front.png')) -ne (Hash (Join-Path $foldEvidenceDir '01_fold_front.png'))) 'the fold silhouette differs from rest'
    $missingEvidence = $missingSources.Clone(); $missingEvidence.layers = 'layers.json'
    $missingEvidenceDir = Join-Path $work 'rom-evidence-missing'
    Check ((Op 'rig.rom_evidence' $missingEvidence @('--output-dir', $missingEvidenceDir)) -eq 2) 'evidence with a missing pose fails'
    $missingReport = Read-Json (Join-Path $missingEvidenceDir 'report.json')
    Check ($missingReport.summary.status -eq 'incomplete' -and (@($missingReport.summary.missing) -join ',') -eq 'bend') 'evidence names the missing pose, never pass'
    $badLayers = $romSources.Clone(); $badLayers.layers = 'layers-bad.json'
    Check ((Op 'rig.rom_evidence' $badLayers @('--output-dir', (Join-Path $work 'rom-evidence-bad'))) -eq 1 -and $ctx.LastErr -match 'declared layer') 'a cover pair naming an undeclared layer is refused'
    Check (-not (Test-Path -LiteralPath (Join-Path $work 'rom-evidence-bad'))) 'refused evidence writes nothing'

    # Job service: the same reports, JSON sources snapshotted and hash-checked, weights.json published.
    $server = Start-Service
    $registry = (Request GET '/v1/operations').Json.operations
    $romEntry = @($registry | Where-Object { $_.name -eq 'rig.rom' })[0]
    Check ((@($romEntry.source_kinds) -join ',') -eq 'glb,json,json,json') 'registry declares rig.rom source kinds'
    $transferEntry = @($registry | Where-Object { $_.name -eq 'rig.weights_transfer' })[0]
    Check ((@($transferEntry.source_kinds) -join ',') -eq 'glb,glb,json,json,json') 'registry declares rig.weights_transfer source kinds'
    $jobs = @(
        @{ Op = 'rig.validate_skeleton'; Sources = @{ skeleton = 'skeleton.json' }; Options = @{}; Cli = $valid },
        @{ Op = 'rig.rom'; Sources = $romSources; Options = @{}; Cli = $identity },
        @{ Op = 'rig.rom'; Sources = $foldSources; Options = @{}; Cli = $fold },
        @{ Op = 'rig.rom'; Sources = $missingSources; Options = @{}; Cli = $missing },
        @{ Op = 'rig.weights'; Sources = @{ mesh = 'tube.glb'; skeleton = 'skeleton.json' }; Options = $weightOptions; Cli = $weightsReport; Weights = $weightsDir },
        @{ Op = 'rig.weights_transfer'; Sources = $transferSources; Options = @{}; Cli = $transferReport; Weights = $transferDir },
        @{ Op = 'rig.rom_evidence'; Sources = $evidenceSources; Options = @{ resolution = 64 }; Cli = $evidence })
    $index = 0
    foreach ($case in $jobs) {
        $index++
        $accepted = Request POST '/v1/jobs' (Source-Body $case.Op "rig-$index" $case.Sources $case.Options)
        Check ($accepted.Status -eq 202) "$($case.Op) job $index accepted"
        $done = Wait-Job $accepted.Json.id
        Check ($done.state -eq 'succeeded') "$($case.Op) job $index succeeds"
        $jobReport = (Request GET "/v1/jobs/$($accepted.Json.id)/report").Json
        Check ((Comparable $jobReport) -ceq (Comparable $case.Cli)) "$($case.Op) job $index report equals the CLI report"
        if ($case.ContainsKey('Weights')) {
            $output = @($done.outputs | Where-Object { $_.name -eq 'weights.json' })[0]
            Check ($output.sha256 -eq (Hash (Join-Path $case.Weights 'weights.json'))) "$($case.Op) job weights.json equals the CLI bytes"
        }
    }
    $badJob = Request POST '/v1/jobs' (Source-Body 'rig.weights' 'rig-bad' @{ mesh = 'tube.glb'; skeleton = 'bad-skeleton.json' } $weightOptions)
    Check ((Wait-Job $badJob.Json.id).state -eq 'failed') 'weights job with an invalid skeleton fails'
    $wrongKind = Source-Body 'rig.validate_skeleton' 'rig-kind' @{ skeleton = 'skeleton.json' }
    $wrongKind.sources.skeleton.input = 'tube.glb'
    Check ((Request POST '/v1/jobs' $wrongKind).Status -eq 422) 'glb input for a json source rejected'
    $null = Copy-Item -LiteralPath (Join-Path $ctx.Root 'tube.glb') -Destination (Join-Path $ctx.Root 'not-json.json')
    $notJson = Source-Body 'rig.validate_skeleton' 'rig-notjson' @{ skeleton = 'not-json.json' }
    Check ((Request POST '/v1/jobs' $notJson).Status -eq 422) 'non-JSON bytes in a json source rejected'
    Write-Output "Rig operation checks passed: $($ctx.Count)"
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
