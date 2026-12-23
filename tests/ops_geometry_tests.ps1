param([Parameter(Mandatory = $true)][string]$Exe)
# geometry_mesh family (geometry.simplify, geometry.layers, geometry.layer_search) through the generic CLI 'op' and
# the HTTP job service: written GLBs validate, layer crossings are found and avoided, refusals, CLI/job parity.

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Exe = (Resolve-Path -LiteralPath $Exe).Path
$workRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out/test-work'))
$work = Join-Path $workRoot ([Guid]::NewGuid().ToString('N'))
$ctx = @{ Count = 0; Token = [Guid]::NewGuid().ToString('N') + [Guid]::NewGuid().ToString('N');
    Exe = $Exe; Work = $work; Processes = [Collections.Generic.List[object]]::new();
    Root = (Join-Path $work 'assets'); Store = (Join-Path $work 'store');
    Client = [Net.Http.HttpClient]::new(); Port = 0 }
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
    Check ($record.Process.WaitForExit(120000)) "CLI $($Arguments[0]) $($Arguments[1]) finishes"
    return $record.Process.ExitCode
}

function Read-Json([string]$Path) { return Get-Content -LiteralPath $Path -Raw | ConvertFrom-Json -AsHashtable -Depth 64 }

function Start-Service {
    $ctx.Port = Free-Port
    $server = Start-Owned @('serve', '--root', $ctx.Root, '--store', $ctx.Store, '--port', "$($ctx.Port)") @{ UZASSET_TOKEN = $ctx.Token }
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

function Wait-Job([string]$Id) {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while ($timer.Elapsed.TotalSeconds -lt 120) {
        $result = Request GET "/v1/jobs/$Id"
        if ($result.Json.state -in @('succeeded', 'failed', 'cancelled')) { return $result.Json }
        Start-Sleep -Milliseconds 20
    }
    throw "Job $Id did not reach a terminal state"
}

# Little-endian GLB with one triangle primitive: POSITION, optional TEXCOORD_0, uint32 indices.
function Write-Glb([string]$Path, [double[]]$Positions, [uint32[]]$Indices, [double[]]$Uvs = $null) {
    $memory = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($memory)
    $count = $Positions.Length / 3
    $min = @([double]::MaxValue, [double]::MaxValue, [double]::MaxValue)
    $max = @([double]::MinValue, [double]::MinValue, [double]::MinValue)
    for ($i = 0; $i -lt $Positions.Length; $i++) {
        $value = [single]$Positions[$i]
        $writer.Write($value)
        $axis = $i % 3
        $min[$axis] = [Math]::Min($min[$axis], [double]$value); $max[$axis] = [Math]::Max($max[$axis], [double]$value)
    }
    $positionBytes = 12 * $count
    $uvBytes = 0
    if ($null -ne $Uvs) { foreach ($value in $Uvs) { $writer.Write([single]$value) }; $uvBytes = 8 * $count }
    foreach ($index in $Indices) { $writer.Write([uint32]$index) }
    $bytes = $memory.ToArray()
    $writer.Dispose(); $memory.Dispose()
    $attributes = @{ POSITION = 0 }
    $views = @(@{ buffer = 0; byteOffset = 0; byteLength = $positionBytes })
    $accessors = @(@{ bufferView = 0; componentType = 5126; count = $count; type = 'VEC3'; min = $min; max = $max })
    if ($null -ne $Uvs) {
        $attributes.TEXCOORD_0 = 1
        $views += @{ buffer = 0; byteOffset = $positionBytes; byteLength = $uvBytes }
        $accessors += @{ bufferView = 1; componentType = 5126; count = $count; type = 'VEC2' }
    }
    $views += @{ buffer = 0; byteOffset = $positionBytes + $uvBytes; byteLength = 4 * $Indices.Length }
    $accessors += @{ bufferView = $views.Count - 1; componentType = 5125; count = $Indices.Length; type = 'SCALAR' }
    $doc = @{
        asset = @{ version = '2.0' }; scene = 0; scenes = @(@{ nodes = @(0) }); nodes = @(@{ mesh = 0 })
        meshes = @(@{ primitives = @(@{ attributes = $attributes; indices = $accessors.Count - 1; mode = 4 }) })
        buffers = @(@{ byteLength = $bytes.Length }); bufferViews = $views; accessors = $accessors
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

# Closed UV sphere (poles as single vertices), outward counter-clockwise winding, appended to the lists.
function Add-Sphere([Collections.Generic.List[double]]$Positions, [Collections.Generic.List[uint32]]$Indices,
                    [double]$Radius, [int]$Segments, [int]$Rings) {
    $base = [uint32]($Positions.Count / 3)
    $Positions.AddRange([double[]]@(0.0, $Radius, 0.0))
    for ($i = 1; $i -lt $Rings; $i++) {
        $theta = [Math]::PI * $i / $Rings
        for ($j = 0; $j -lt $Segments; $j++) {
            $phi = 2.0 * [Math]::PI * $j / $Segments
            $Positions.AddRange([double[]]@(($Radius * [Math]::Sin($theta) * [Math]::Cos($phi)),
                ($Radius * [Math]::Cos($theta)), ($Radius * [Math]::Sin($theta) * [Math]::Sin($phi))))
        }
    }
    $Positions.AddRange([double[]]@(0.0, -$Radius, 0.0))
    $south = [uint32]($base + 1 + ($Rings - 1) * $Segments)
    function Ring([int]$i, [int]$j) { return [uint32]($base + 1 + ($i - 1) * $Segments + ($j % $Segments)) }
    for ($j = 0; $j -lt $Segments; $j++) {
        $Indices.AddRange([uint32[]]@($base, (Ring 1 ($j + 1)), (Ring 1 $j)))
        for ($i = 1; $i -lt $Rings - 1; $i++) {
            $a = Ring $i $j; $b = Ring $i ($j + 1); $c = Ring ($i + 1) $j; $d = Ring ($i + 1) ($j + 1)
            $Indices.AddRange([uint32[]]@($a, $b, $d, $a, $d, $c))
        }
        $Indices.AddRange([uint32[]]@($south, (Ring ($Rings - 1) $j), (Ring ($Rings - 1) ($j + 1))))
    }
}

# Square grid in the XZ plane facing +Y with UVs spanning the 0..1 tile; N x N cells.
function Write-Grid([string]$Path, [int]$N) {
    $positions = [Collections.Generic.List[double]]::new(); $uvs = [Collections.Generic.List[double]]::new()
    $indices = [Collections.Generic.List[uint32]]::new()
    for ($y = 0; $y -le $N; $y++) { for ($x = 0; $x -le $N; $x++) {
        $positions.AddRange([double[]]@(($x / $N), 0.0, (-$y / $N))); $uvs.AddRange([double[]]@(($x / $N), (1.0 - $y / $N))) } }
    for ($y = 0; $y -lt $N; $y++) { for ($x = 0; $x -lt $N; $x++) {
        $a = [uint32]($y * ($N + 1) + $x); $b = $a + 1; $d = [uint32]($a + $N + 1); $c = $d + 1
        $indices.AddRange([uint32[]]@($a, $b, $c, $a, $c, $d)) } }
    return Write-Glb $Path $positions.ToArray() $indices.ToArray() $uvs.ToArray()
}

# Flat 1 m x 0.1 m strip in the XZ plane (facing +Y, like Write-Grid), N x M cells, whose UVs are bent into a half
# annulus (u = 0.5 + 0.5 r cos(pi x), v = 0.5 + 0.5 r sin(pi x), r = 0.6 + 2 y): an orientation-preserving, injective
# layout once loaded (v' = 1 - v), so the source has no flipped or overlapping UV triangle. The strip is flat, so an
# aggressive collapse passes meshoptimizer's 3D flip check, while its long triangles cut across the bend in UV: the
# UV-defect gate of geometry.simplify must report the flips and overlaps it creates (measured: 5 flipped, 44 overlap
# pairs at target 25 with free borders and no UV weight, UV legality guard off); with the guard (the default) no
# rebuilt triangle may turn against its chart, lose its UV area or fall under the density floor.
function Write-BentStrip([string]$Path, [int]$N, [int]$M) {
    $positions = [Collections.Generic.List[double]]::new(); $uvs = [Collections.Generic.List[double]]::new()
    $indices = [Collections.Generic.List[uint32]]::new()
    for ($y = 0; $y -le $M; $y++) { for ($x = 0; $x -le $N; $x++) {
        $px = $x / $N; $py = 0.1 * $y / $M
        $positions.AddRange([double[]]@($px, 0.0, (-$py)))
        $theta = [Math]::PI * $px; $r = 0.6 + 2.0 * $py
        $uvs.AddRange([double[]]@((0.5 + 0.5 * $r * [Math]::Cos($theta)), (0.5 + 0.5 * $r * [Math]::Sin($theta)))) } }
    for ($y = 0; $y -lt $M; $y++) { for ($x = 0; $x -lt $N; $x++) {
        $a = [uint32]($y * ($N + 1) + $x); $b = $a + 1; $d = [uint32]($a + $N + 1); $c = $d + 1
        $indices.AddRange([uint32[]]@($a, $b, $c, $a, $c, $d)) } }
    return Write-Glb $Path $positions.ToArray() $indices.ToArray() $uvs.ToArray()
}

function Hash([string]$Path) { return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant() }

# Reports compare equal except for the absolute paths of the read sources (CLI file vs job snapshot).
function Comparable($Report) {
    $copy = $Report | ConvertTo-Json -Depth 64 | ConvertFrom-Json -AsHashtable -Depth 64
    foreach ($field in @('source_files', 'low_source_files')) {
        if ($copy.ContainsKey($field)) { foreach ($file in $copy[$field]) { $file.path = '' } }
    }
    if ($copy.ContainsKey('summary') -and $copy.summary.ContainsKey('seconds')) { $copy.summary.seconds = 0 }  # remesh timing differs per run
    return ($copy | ConvertTo-Json -Depth 64 -Compress)
}

function Single-Body([string]$Operation, [string]$Name, [string]$SourceHash, [string]$Key, $Options) {
    return @{ schema_version = 1; operation = $Operation; operation_version = 1; input = $Name; source_sha256 = $SourceHash;
        idempotency_key = $Key; timeout_ms = 120000; options = $Options }
}

function Layers-Body([string]$High, [string]$HighHash, [string]$Low, [string]$LowHash, [string]$Key, $Options) {
    return @{ schema_version = 1; operation = 'geometry.layers'; operation_version = 1; idempotency_key = $Key;
        timeout_ms = 120000; options = $Options;
        sources = @{ high = @{ input = $High; source_sha256 = $HighHash }; low = @{ input = $Low; source_sha256 = $LowHash } } }
}

try {
    [IO.Directory]::CreateDirectory($ctx.Root) | Out-Null
    # Two concentric closed spheres 10 mm apart: two layers (connected components) of 960 triangles each.
    $positions = [Collections.Generic.List[double]]::new(); $indices = [Collections.Generic.List[uint32]]::new()
    Add-Sphere $positions $indices 1.0 32 16
    Add-Sphere $positions $indices 1.01 32 16
    $spheres = Join-Path $ctx.Root 'two spheres.glb'
    $spheresHash = Write-Glb $spheres $positions.ToArray() $indices.ToArray()
    $grid = Join-Path $ctx.Root 'grid.glb'
    $gridHash = Write-Grid $grid 16

    $source = Join-Path $work 'source-check.json'
    Check ((Run-Cli @('op', 'geometry.validate', $spheres, '--output', $source)) -eq 0) 'sphere fixture validates'
    Check ((Read-Json $source).summary.components -eq 2) 'sphere fixture has two layers'

    # geometry.simplify keeps its target and writes a GLB that geometry.validate passes.
    $simple = Join-Path $work 'simplify'
    Check ((Run-Cli @('op', 'geometry.simplify', $spheres, '--output-dir', $simple, '--target', '960')) -eq 0) 'simplify CLI passes'
    $simpleReport = Read-Json (Join-Path $simple 'report.json')
    Check ($simpleReport.summary.source_triangles -eq 1920 -and $simpleReport.summary.target_met -and
        $simpleReport.summary.result_triangles -le 960 -and $simpleReport.summary.result_triangles -gt 0) 'simplify meets its target'
    Check ($simpleReport.surface_distance.samples -gt 0 -and $simpleReport.surface_distance.max_m -ge $simpleReport.surface_distance.p95_m) 'simplify measures surface distance'
    Check ($simpleReport.result_topology_clean -and $simpleReport.written.round_trip_ok) 'simplified mesh clean and reload-verified'
    $previewNames = @(0..6 | ForEach-Object { "silhouette_$_.png" })
    Check ((@($simpleReport.files) -join ',') -eq ((@('simplified.glb') + $previewNames) -join ',')) 'simplify lists its GLB and seven previews'
    $views = @($simpleReport.silhouette.views)
    Check ($views.Count -eq 7 -and (@($views | ForEach-Object { $_.preview }) -join ',') -eq ($previewNames -join ',')) 'simplify reports one silhouette view per preview'
    foreach ($view in $views) {
        $bytes = [IO.File]::ReadAllBytes((Join-Path $simple $view.preview))
        $signature = [BitConverter]::ToString($bytes, 0, 8)
        $width = ([int]$bytes[16] -shl 24) -bor ([int]$bytes[17] -shl 16) -bor ([int]$bytes[18] -shl 8) -bor [int]$bytes[19]
        $height = ([int]$bytes[20] -shl 24) -bor ([int]$bytes[21] -shl 16) -bor ([int]$bytes[22] -shl 8) -bor [int]$bytes[23]
        Check ($signature -eq '89-50-4E-47-0D-0A-1A-0A' -and $width -eq $view.width -and $height -eq $view.height -and $bytes[24] -eq 8 -and $bytes[25] -eq 2) "$($view.preview) is an 8-bit RGB PNG of the view size"
        Check ($view.difference_pixels -ge 0 -and $view.source_pixels -gt 0 -and [Math]::Max($view.width, $view.height) -eq 256) "$($view.preview) has measured counts at the default resolution"
    }
    $simpleCheck = Join-Path $work 'simple-check.json'
    Check ((Run-Cli @('op', 'geometry.validate', (Join-Path $simple 'simplified.glb'), '--output', $simpleCheck)) -eq 0) 'simplified GLB validates'
    Check ((Read-Json $simpleCheck).summary.triangles -eq $simpleReport.summary.result_triangles) 'written GLB holds the reported triangles'

    $gridOut = Join-Path $work 'grid-simplify'
    Check ((Run-Cli @('op', 'geometry.simplify', $grid, '--output-dir', $gridOut, '--ratio', '0.5', '--lock-seams')) -eq 0) 'UV grid simplify passes'
    $gridReport = Read-Json (Join-Path $gridOut 'report.json')
    Check ($gridReport.options.seams -eq 'lock' -and $gridReport.options.lock_borders) 'simplify records its seam and border policy'
    Check ((Run-Cli @('op', 'geometry.validate', (Join-Path $gridOut 'simplified.glb'))) -eq 0) 'simplified UV GLB validates'
    $gridIslands = Join-Path $work 'grid-islands.json'
    $null = Run-Cli @('op', 'uv.islands', (Join-Path $gridOut 'simplified.glb'), '--output', $gridIslands)
    Check ((Read-Json $gridIslands).summary.flipped_triangles -eq 0) 'simplified UVs keep their orientation'
    # UV defects of source and result are reported and gated (adoption defect D3); an unbounded run says so (D4).
    Check ($gridReport.summary.no_new_uv_defects -and $gridReport.uv_defects.source.flipped_triangles -eq 0 -and
        $gridReport.uv_defects.result.flipped_triangles -eq 0 -and $gridReport.uv_defects.result.overlap_pairs -eq 0 -and
        $gridReport.uv_defects.result.overlap_complete) 'simplify reports the UV defects of source and result (none on the grid)'
    Check (-not $gridReport.summary.error_bound_given -and ((@($gridReport.notes) -join ' ') -match 'No max_error_m')) 'an unbounded simplify says its distance is not gated'
    Check ($null -eq $simpleReport.uv_defects.result -and $simpleReport.summary.no_new_uv_defects) 'a mesh without UVs is not UV-checked and passes the UV gate'

    $strip = Join-Path $ctx.Root 'bent strip.glb'
    $stripHash = Write-BentStrip $strip 64 4
    $stripOut = Join-Path $work 'strip-simplify'
    $stripCode = Run-Cli @('op', 'geometry.simplify', $strip, '--output-dir', $stripOut, '--target', '25', '--unlock-borders', '--uv-weight', '0', '--uv-texture', '0')
    $stripReport = Read-Json (Join-Path $stripOut 'report.json')
    Check ($stripReport.options.uv_texture_px -eq 0 -and $null -eq $stripReport.uv_defects.result.under_floor_triangles -and
        $stripReport.summary.uv_illegal_candidates -eq 0 -and $stripReport.summary.uv_guard_clean) 'with --uv-texture 0 the guard and the density count are off'
    Check ($stripReport.uv_defects.source.flipped_triangles -eq 0 -and $stripReport.uv_defects.source.overlap_pairs -eq 0 -and
        $stripReport.uv_defects.source.overlap_complete) 'bent strip source has no flipped or overlapping UV triangle'
    $newFlips = [int]$stripReport.uv_defects.result.flipped_triangles; $newOverlaps = [int]$stripReport.uv_defects.result.overlap_pairs
    Write-Output "bent strip at target 25: result flipped $newFlips, folded $($stripReport.uv_defects.result.folded_triangles), overlap pairs $newOverlaps, pass $($stripReport.diagnostics_pass), exit $stripCode"
    Check ($stripReport.summary.target_met -and $stripReport.summary.no_new_topology_defects -and $stripReport.result_topology_clean) 'bent strip collapse is clean in 3D (flat strip)'
    Check ($newFlips -gt 0 -and $newOverlaps -gt 0 -and $stripReport.uv_defects.result.overlap_complete -and -not $stripReport.summary.no_new_uv_defects) 'the collapse created flipped and overlapping UV triangles, counted completely'
    Check (-not $stripReport.diagnostics_pass -and $stripCode -eq 2 -and (Test-Path -LiteralPath (Join-Path $stripOut 'simplified.glb'))) 'UV defects created by the collapse fail the gate (exit 2); the mesh is still written for inspection'
    $stripIslands = Join-Path $work 'strip-islands.json'
    $null = Run-Cli @('op', 'uv.islands', (Join-Path $stripOut 'simplified.glb'), '--output', $stripIslands)
    Check ((Read-Json $stripIslands).summary.flipped_triangles -eq $newFlips) 'uv.islands on the written mesh counts the same flipped triangles'
    # The same collapse under the UV legality guard (the default: 4096 px at 1 px/cm): every rebuilt triangle that would
    # turn against its chart, lose its UV area or fall under the density floor is locked away and the simplifier reruns.
    $guardedStrip = Join-Path $work 'strip-guarded'
    $guardedCode = Run-Cli @('op', 'geometry.simplify', $strip, '--output-dir', $guardedStrip, '--target', '25', '--unlock-borders', '--uv-weight', '0')
    $guardedReport = Read-Json (Join-Path $guardedStrip 'report.json')
    $guardedUv = $guardedReport.uv_defects.result
    Write-Output "bent strip guarded at target 25: $($guardedReport.summary.result_triangles) triangles, target met $($guardedReport.summary.target_met), rejected $($guardedReport.summary.uv_illegal_candidates), passes $($guardedReport.summary.passes), overlap pairs $($guardedUv.overlap_pairs), exit $guardedCode"
    Check ($guardedReport.options.uv_texture_px -eq 4096 -and $guardedReport.options.uv_density_floor_px_cm -eq 1 -and
        $guardedReport.summary.uv_illegal_candidates -gt 0 -and $guardedReport.summary.uv_illegal_in_result -eq 0 -and $guardedReport.summary.uv_guard_clean) 'the guard rejected rebuilt strip triangles and none is left'
    Check ($guardedUv.flipped_triangles -eq 0 -and $guardedUv.folded_triangles -eq 0 -and $guardedUv.degenerate_uv_triangles -eq 0 -and
        $guardedUv.under_floor_triangles -eq 0) 'the guarded strip has no flipped, folded, degenerate or under-floor UV triangle'
    Check ($guardedReport.summary.target_met -eq ($guardedReport.summary.result_triangles -le 25) -and $guardedReport.diagnostics_pass -eq ($guardedCode -eq 0)) 'the guarded target and pass are reported as measured'

    # Inconclusive checks never pass (root review 2026-11-02): a capped UV overlap search is a lower bound.
    $capped = Join-Path $work 'capped-overlap'
    Check ((Run-Cli @('op', 'geometry.simplify', $grid, '--output-dir', $capped, '--ratio', '0.5', '--max-overlap-candidates', '1')) -eq 2) 'a one-candidate overlap budget fails the simplify as inconclusive'
    $cappedReport = Read-Json (Join-Path $capped 'report.json')
    Check (-not $cappedReport.diagnostics_pass -and -not $cappedReport.summary.uv_check_conclusive -and -not $cappedReport.summary.no_new_uv_defects -and
        $cappedReport.summary.target_met -and $cappedReport.summary.no_new_topology_defects -and -not $cappedReport.uv_defects.result.overlap_complete -and
        $cappedReport.uv_defects.result.overlap_pairs -eq 0 -and ((@($cappedReport.notes) -join ' ') -match 'inconclusive')) 'the capped overlap search is reported as a lower bound and the UV gate is inconclusive'
    Check ($gridReport.summary.uv_check_conclusive -and $gridReport.summary.topology_check_conclusive) 'the uncapped grid run is conclusive'

    $bounded = Join-Path $work 'bounded'
    Check ((Run-Cli @('op', 'geometry.simplify', $spheres, '--output-dir', $bounded, '--target', '64', '--max-error', '0.0001')) -eq 2) 'error-bounded simplify reports its unmet target'
    $boundedReport = Read-Json (Join-Path $bounded 'report.json')
    Check (-not $boundedReport.summary.target_met -and $boundedReport.summary.error_bound_given) 'error bound stops the simplifier and is recorded as given'

    # geometry.lod_chain writes every level below ratio 1 with its checks; the source level is reported only.
    $chain = Join-Path $work 'lod-chain'
    Check ((Run-Cli @('op', 'geometry.lod_chain', $grid, '--output-dir', $chain, '--ratios', '1,0.5,0.25', '--self-intersections')) -eq 0) 'lod_chain CLI passes'
    $chainReport = Read-Json (Join-Path $chain 'report.json')
    Check ($chainReport.summary.levels -eq 3 -and $chainReport.summary.written_levels -eq 2 -and $chainReport.summary.error_non_decreasing -and
        $chainReport.summary.all_levels_pass -and $chainReport.diagnostics_pass) 'lod_chain reports three levels, two written, all passing'
    Check ((@($chainReport.files) -join ',') -eq 'lod1.glb,lod2.glb') 'lod_chain lists lod1 and lod2'
    $levels = @($chainReport.levels)
    Check ($levels[0].source_level -and $null -eq $levels[0].file -and $levels[0].result_triangles -eq 512 -and $levels[0].pass) 'level 0 is the 512-triangle source, reported and not written'
    foreach ($i in 1, 2) {
        $level = $levels[$i]
        Check (-not $level.source_level -and $level.file -eq "lod$i.glb" -and $level.target_met -and $level.pass -and $level.written.round_trip_ok) "level $i written, reload-verified and passing"
        Check ($level.no_new_uv_defects -and $level.uv_defects.flipped_triangles -eq 0 -and $level.uv_defects.overlap_pairs -eq 0 -and
            $level.self_intersections.pairs -eq 0 -and $level.no_new_topology_defects) "level $i keeps its UVs clean and has no self-intersection"
        $levelCheck = Join-Path $work "lod$i-check.json"
        Check ((Run-Cli @('op', 'geometry.validate', (Join-Path $chain "lod$i.glb"), '--output', $levelCheck)) -eq 0) "lod$i.glb validates"
        Check ((Read-Json $levelCheck).summary.triangles -eq $level.result_triangles) "lod$i.glb holds the reported triangles"
    }
    Check ($levels[2].result_triangles -lt $levels[1].result_triangles -and $levels[1].result_triangles -lt 512 -and
        $levels[2].surface_distance.max_m -ge $levels[1].surface_distance.max_m) 'levels cascade with a non-decreasing measured error'
    Check ($chainReport.source_self_intersections.pairs -eq 0 -and -not $chainReport.source_self_intersections.incomplete -and
        $chainReport.summary.checks_conclusive -and -not $chainReport.summary.error_bound_given) 'source self-intersections counted completely; unbounded run recorded'
    foreach ($i in 1, 2) { Check ((@($chainReport.levels)[$i]).topology_check_conclusive -and (@($chainReport.levels)[$i]).uv_check_conclusive) "level $i checks are conclusive" }
    # An interrupted self-intersection search (one-pair budget) makes the level inconclusive: never a pass.
    $cappedChain = Join-Path $work 'lod-chain-capped'
    Check ((Run-Cli @('op', 'geometry.lod_chain', $spheres, '--output-dir', $cappedChain, '--ratios', '1,0.5', '--self-intersections', '--max-intersection-pairs', '1')) -eq 2) 'a one-pair self-intersection budget fails the chain as inconclusive'
    $cappedChainReport = Read-Json (Join-Path $cappedChain 'report.json')
    $cappedLevel = @($cappedChainReport.levels)[1]
    Check (-not $cappedChainReport.diagnostics_pass -and -not $cappedChainReport.summary.checks_conclusive -and $cappedLevel.target_met -and
        -not $cappedLevel.topology_check_conclusive -and -not $cappedLevel.no_new_topology_defects -and $cappedLevel.self_intersections.incomplete -and
        $cappedChainReport.source_self_intersections.incomplete -and -not $cappedLevel.pass -and
        ((@($cappedChainReport.notes) -join ' ') -match 'inconclusive')) 'the interrupted search is reported incomplete on both sides and the level fails as inconclusive'
    Check ((Test-Path -LiteralPath (Join-Path $cappedChain 'lod1.glb')) -and $cappedLevel.written.round_trip_ok) 'the inconclusive level is still written for inspection'
    $chainBounded = Join-Path $work 'lod-chain-bounded'
    Check ((Run-Cli @('op', 'geometry.lod_chain', $spheres, '--output-dir', $chainBounded, '--ratios', '1,0.5', '--max-error', '0.000001')) -eq 2) 'a bound the chain cannot meet fails it'
    $boundedChain = Read-Json (Join-Path $chainBounded 'report.json')
    Check (-not $boundedChain.diagnostics_pass -and $boundedChain.summary.error_bound_given -and -not (@($boundedChain.levels)[1]).target_met -and
        (Test-Path -LiteralPath (Join-Path $chainBounded 'lod1.glb'))) 'the failed level is still written and marked'

    # LOD UV legality (root review 2026-11-03, seq 2122/2125): the frozen polar fixture (Blender UV sphere, 3968
    # triangles) through the actual simplifier with the pipeline's LOD calls (engine_export_stage.py lod_levels:
    # --ratio R --uv-weight 10 --max-error E), then uv.islands as the pipeline runs it (--padding 40 --gap-search 128
    # --density-floor 1, 4096 px). Unguarded (--uv-texture 0) the root's failures come back: LOD2 a near-zero positive UV
    # triangle under the floor, LOD3 zero-area UV triangles and an unmet target. Guarded (the default) every level passes
    # uv.islands with source corner UVs; a legal level is left byte-identical; LOD3's unmet target stays an explicit
    # failure (exit 2), never relaxed; an unreachable floor locks every position and keeps the source.
    $frozen = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot 'fixtures/lod-root-20261103/lod0-static.glb'))
    Check ((Test-Path -LiteralPath $frozen) -and (Hash $frozen) -eq 'c68395587b5efcf5b1c2a84da0f784af29f1d75d27811af53b3a4cd03ae8b932') 'the frozen LOD fixture of the root review is present and unchanged'
    $polar = Join-Path $ctx.Root 'polar.glb'
    Copy-Item -LiteralPath $frozen -Destination $polar
    $polarRuns = @{}
    foreach ($spec in @(@{ Level = 1; Ratio = '0.5'; Error = '0.012' }, @{ Level = 2; Ratio = '0.25'; Error = '0.024' }, @{ Level = 3; Ratio = '0.125'; Error = '0.048' })) {
        foreach ($guard in @('unguarded', 'guarded')) {
            $dir = Join-Path $work "polar-lod$($spec.Level)-$guard"
            $arguments = @('op', 'geometry.simplify', '--source', "input=$polar", '--output-dir', $dir, '--ratio', $spec.Ratio, '--uv-weight', '10', '--max-error', $spec.Error)
            if ($guard -eq 'unguarded') { $arguments += @('--uv-texture', '0') }
            $code = Run-Cli $arguments
            $islandsPath = Join-Path $work "polar-lod$($spec.Level)-$guard-islands.json"
            $islandsCode = Run-Cli @('op', 'uv.islands', '--source', "input=$(Join-Path $dir 'simplified.glb')", '--output', $islandsPath, '--padding', '40', '--gap-search', '128', '--density-floor', '1')
            $polarRuns["$($spec.Level)-$guard"] = @{ Code = $code; Report = (Read-Json (Join-Path $dir 'report.json')); IslandsCode = $islandsCode;
                Islands = (Read-Json $islandsPath); Hash = (Hash (Join-Path $dir 'simplified.glb')) }
            $run = $polarRuns["$($spec.Level)-$guard"]
            Write-Output "polar LOD$($spec.Level) $($guard): exit $code, $($run.Report.summary.result_triangles)/$($run.Report.summary.target_triangles) triangles, rejected $($run.Report.summary.uv_illegal_candidates), passes $($run.Report.summary.passes); uv.islands exit $islandsCode, flagged $($run.Islands.summary.flagged_triangles), min density $($run.Islands.summary.min_local_density_px_cm) px/cm"
        }
    }
    $off2 = $polarRuns['2-unguarded']; $off3 = $polarRuns['3-unguarded']
    $nearZero = @($off2.Islands.flagged_triangles | Where-Object { $_.under_floor -and -not $_.degenerate_uv -and -not $_.flipped })
    Check ($off2.Code -eq 0 -and $off2.IslandsCode -eq 2 -and $nearZero.Count -ge 1 -and $off2.Islands.summary.min_local_density_px_cm -lt 1) 'unguarded LOD2 reproduces the near-zero positive UV triangle under the floor (uv.islands fails)'
    Check ($off3.Code -eq 2 -and -not $off3.Report.summary.target_met -and $off3.IslandsCode -eq 2 -and
        @($off3.Islands.flagged_triangles | Where-Object { $_.degenerate_uv }).Count -ge 1) 'unguarded LOD3 reproduces the zero-area UV triangles and the unmet target'
    foreach ($level in 1, 2, 3) {
        $on = $polarRuns["$level-guarded"]
        Check ($on.IslandsCode -eq 0 -and $on.Islands.diagnostics_pass -and $on.Islands.summary.flagged_triangles -eq 0 -and $on.Islands.summary.islands_crossing_tiles -eq 0) "guarded LOD$level passes uv.islands as the pipeline runs it"
        Check ($on.Report.options.uv_texture_px -eq 4096 -and $on.Report.summary.uv_guard_clean -and $on.Report.summary.uv_illegal_in_result -eq 0 -and
            $on.Report.uv_defects.result.under_floor_triangles -eq 0 -and $on.Report.uv_defects.result.degenerate_uv_triangles -eq 0) "guarded LOD$level leaves no rejected, under-floor or degenerate UV triangle"
        Check ($on.Report.summary.target_met -eq ($on.Report.summary.result_triangles -le $on.Report.summary.target_triangles) -and
            $on.Report.diagnostics_pass -eq ($on.Code -eq 0)) "guarded LOD$level reports its target and pass as measured"
    }
    Check ($polarRuns['1-guarded'].Hash -eq $polarRuns['1-unguarded'].Hash -and $polarRuns['1-guarded'].Report.summary.uv_illegal_candidates -eq 0) 'a legal level (LOD1) is left byte-identical by the guard'
    Check ($polarRuns['2-guarded'].Code -eq 0 -and $polarRuns['2-guarded'].Report.summary.target_met -and $polarRuns['2-guarded'].Report.summary.uv_illegal_candidates -ge 1 -and
        $polarRuns['2-guarded'].Report.summary.passes -ge 2) 'guarded LOD2 locks the rejected collapse, reruns and still meets its target'
    Check ($polarRuns['3-guarded'].Code -eq 2 -and -not $polarRuns['3-guarded'].Report.summary.target_met -and -not $polarRuns['3-guarded'].Report.diagnostics_pass) 'guarded LOD3 keeps its unmet target as an explicit failure (exit 2)'
    $exhausted = Join-Path $work 'polar-exhausted'
    Check ((Run-Cli @('op', 'geometry.simplify', '--source', "input=$polar", '--output-dir', $exhausted, '--ratio', '0.25', '--uv-weight', '10', '--max-error', '0.024', '--uv-floor', '100000')) -eq 2) 'an unreachable UV floor fails the simplify explicitly'
    $exhaustedReport = Read-Json (Join-Path $exhausted 'report.json')
    Check ($exhaustedReport.summary.result_triangles -eq 3968 -and -not $exhaustedReport.summary.target_met -and $exhaustedReport.summary.uv_illegal_candidates -gt 0 -and
        $exhaustedReport.summary.uv_guard_clean -and $exhaustedReport.summary.passes -ge 2) 'lock exhaustion keeps every source triangle, ends the loop and reports the target unmet'

    # geometry.remesh (native voxel retopology): a closed sphere passes at 20 mm voxels (automatic rule non-zero, one
    # closed component, distance within the voxel, materials carried). The concentric spheres are one solid under the
    # non-zero rule (the buried inner shell is unioned away, 10 mm from the result) and, under even-odd, a 10 mm shell
    # thinner than the 20 mm voxel: the documented thin-layer limit. Acceptance contract (panel, 2026-11-02): the op gates
    # topology and the target; distances are reported, and only an explicit caller bound turns them into a failure.
    $solidSphere = Join-Path $ctx.Root 'sphere.glb'
    $spherePositions = [Collections.Generic.List[double]]::new(); $sphereIndices = [Collections.Generic.List[uint32]]::new()
    Add-Sphere $spherePositions $sphereIndices 1.0 32 16
    $sphereHash = Write-Glb $solidSphere $spherePositions.ToArray() $sphereIndices.ToArray()
    $remeshed = Join-Path $work 'remesh-sphere'
    Check ((Run-Cli @('op', 'geometry.remesh', $solidSphere, '--output-dir', $remeshed, '--voxel', '0.02', '--smooth', '0')) -eq 0) 'remesh CLI passes on a closed sphere'
    $remeshReport = Read-Json (Join-Path $remeshed 'report.json')
    Check ($remeshReport.diagnostics_pass -and $remeshReport.summary.result_closed_manifold -and $remeshReport.summary.measured_within_max_error -and
        $remeshReport.summary.source_components -eq 1 -and $remeshReport.summary.result_components -eq 1) 'the sphere remesh is one closed manifold component within the voxel'
    Check ($remeshReport.lattice.fill_rule_applied -eq 'non_zero' -and $remeshReport.lattice.surface_cells -gt 0 -and $remeshReport.lattice.disputed_corners -eq 0 -and
        $remeshReport.options.max_error_m -eq 1e6 -and -not $remeshReport.options.error_bound_given -and
        ((@($remeshReport.notes) -join ' ') -match 'no voxel-size bound')) 'lattice evidence recorded; automatic rule non-zero; no distance bound by default (contract)'
    Check ($remeshReport.surface_distance.max_m -lt 0.02 -and $remeshReport.summary.materials_carried -and $remeshReport.written.round_trip_ok) 'distance within the voxel, materials carried, GLB reload-verified'
    Check ((@($remeshReport.files) -join ',') -eq ((@('remeshed.glb') + $previewNames) -join ',')) 'remesh lists its GLB and seven previews'
    $remeshCheck = Join-Path $work 'remesh-sphere-check.json'
    Check ((Run-Cli @('op', 'geometry.validate', (Join-Path $remeshed 'remeshed.glb'), '--output', $remeshCheck)) -eq 0) 'remeshed GLB validates'
    $remeshValidation = Read-Json $remeshCheck
    Check ($remeshValidation.summary.components -eq 1 -and $remeshValidation.summary.boundary_edges -eq 0 -and $remeshValidation.summary.non_manifold_edges -eq 0 -and
        $remeshValidation.summary.triangles -eq $remeshReport.summary.result_triangles) 'written remesh is one closed shell'
    $solid = Join-Path $work 'remesh-solid'
    # Decimated to 2000 triangles (about 32 segments: 4.8 mm chords on r = 1.01 m); 400 would leave 25 mm chords, beyond the
    # 20 mm bound, and the gate must refuse that.
    Check ((Run-Cli @('op', 'geometry.remesh', $spheres, '--output-dir', $solid, '--voxel', '0.02', '--non-zero', '--smooth', '0', '--target', '2000')) -eq 0) 'remesh CLI passes on the unioned concentric spheres'
    $solidReport = Read-Json (Join-Path $solid 'report.json')
    Check ($solidReport.lattice.fill_rule_applied -eq 'non_zero' -and $solidReport.summary.source_components -eq 2 -and $solidReport.summary.result_components -eq 1 -and
        $solidReport.summary.decimated -and $solidReport.summary.target_met -and $solidReport.summary.result_triangles -le 2000 -and
        $solidReport.summary.result_closed_manifold -and $solidReport.surface_distance.max_m -lt 0.02) 'non-zero unions the buried inner shell; decimated to 2000 closed triangles within the voxel'
    $coarse = Join-Path $work 'remesh-coarse-decimation'
    Check ((Run-Cli @('op', 'geometry.remesh', $spheres, '--output-dir', $coarse, '--voxel', '0.02', '--non-zero', '--smooth', '0', '--target', '400',
        '--max-error', '0.02')) -eq 2) 'a decimation whose chords exceed an explicit caller bound fails the gate'
    $coarseReport = Read-Json (Join-Path $coarse 'report.json')
    Check (-not $coarseReport.diagnostics_pass -and $coarseReport.summary.target_met -and -not $coarseReport.summary.measured_within_max_error -and
        $coarseReport.options.error_bound_given -and $coarseReport.surface_distance.max_m -gt 0.02 -and
        (Test-Path -LiteralPath (Join-Path $coarse 'remeshed.glb'))) 'the over-decimated result is beyond the explicit bound and still written for inspection'
    $coarseDefault = Join-Path $work 'remesh-coarse-default'
    Check ((Run-Cli @('op', 'geometry.remesh', $spheres, '--output-dir', $coarseDefault, '--voxel', '0.02', '--non-zero', '--smooth', '0', '--target', '400')) -eq 0) 'without a caller bound the same decimation passes the topology and target gates'
    $coarseDefaultReport = Read-Json (Join-Path $coarseDefault 'report.json')
    Check ($coarseDefaultReport.surface_distance.max_m -eq $coarseReport.surface_distance.max_m -and -not $coarseDefaultReport.options.error_bound_given) 'the same distance is reported, not gated'
    $thin = Join-Path $work 'remesh-thin-shell'
    Check ((Run-Cli @('op', 'geometry.remesh', $spheres, '--output-dir', $thin, '--voxel', '0.02', '--even-odd', '--smooth', '0', '--max-error', '0.02')) -eq 2) 'a 10 mm shell at 20 mm voxels fails an explicit bound (the thin-layer limit)'
    $thinReport = Read-Json (Join-Path $thin 'report.json')
    Check (-not $thinReport.diagnostics_pass -and $thinReport.lattice.fill_rule_applied -eq 'even_odd' -and
        (($thinReport.summary.result_triangles -eq 0) -or ($thinReport.surface_distance.max_m -gt 0.02))) 'the lost shell is reported by the distance beyond the bound or by an empty result'
    Check ($thinReport.summary.result_components -ne $thinReport.summary.source_components) 'the lost shell also shows in the reported component count (the construction gate of the pipeline decides)'
    # Degenerate-collapse regression (root seq 2065): without smoothing, the post-pass used to glue a non-manifold edge on
    # this rotated tetrahedron (exact float32 vertices; 74,224 extracted, 1 non-manifold edge before the fix). Now an
    # unsafe collapse is refused, the zero-area triangle it leaves is counted and fails the gate, and no edge is non-manifold.
    $tetra = Join-Path $ctx.Root 'rotated tetrahedron.glb'
    $tetraHash = Write-Glb $tetra ([double[]]@(0.14647218585014343, 0.08728047460317612, 0.030463365837931633, 0.0014596758410334587,
        -0.060361381620168686, -0.16234029829502106, -0.13561756908893585, 0.10565448552370071, 0.021095141768455505,
        -0.012314295396208763, -0.13257357478141785, 0.11078178882598877)) ([uint32[]]@(0, 1, 2, 0, 3, 1, 0, 2, 3, 1, 3, 2))
    $tetraOut = Join-Path $work 'remesh-degenerate'
    $tetraCode = Run-Cli @('op', 'geometry.remesh', $tetra, '--output-dir', $tetraOut, '--voxel', '0.004', '--target', '3000', '--smooth', '0', '--threads', '4')
    $tetraReport = Read-Json (Join-Path $tetraOut 'report.json')
    Check ($tetraReport.summary.extracted_triangles -eq 74224) 'the degenerate regression input reproduces its recorded extraction'
    Check ($tetraReport.result_validation.non_manifold_edges -eq 0 -and $tetraReport.result_validation.boundary_edges -eq 0 -and
        $tetraReport.result_validation.inconsistent_winding_edges -eq 0) 'no non-manifold, boundary or inconsistent edge after the degenerate post-pass'
    Check ($tetraReport.summary.degenerate_triangles_collapsed -gt 0 -and
        $tetraReport.summary.degenerate_triangles_kept -eq $tetraReport.result_validation.zero_area_triangles) 'collapses applied; every zero-area triangle left is reported as kept'
    Check (($tetraReport.summary.degenerate_triangles_kept -eq 0) -or (-not $tetraReport.summary.result_closed_manifold -and
        -not $tetraReport.diagnostics_pass -and $tetraCode -eq 2)) 'a kept zero-area triangle fails the gate'
    Write-Output "degenerate regression: collapsed $($tetraReport.summary.degenerate_triangles_collapsed), kept $($tetraReport.summary.degenerate_triangles_kept), non-manifold $($tetraReport.result_validation.non_manifold_edges), exit $tetraCode"
    $tooFine = Join-Path $work 'remesh-too-fine'
    Check ((Run-Cli @('op', 'geometry.remesh', $solidSphere, '--output-dir', $tooFine, '--voxel', '0.02', '--max-cells', '1000')) -eq 1) 'a lattice beyond max_cells is refused'
    Check (-not (Test-Path -LiteralPath $tooFine)) 'the refused remesh writes nothing'
    Check ((Run-Cli @('op', 'geometry.remesh', $solidSphere, '--output-dir', (Join-Path $work 'remesh-bad-rule'), '--even-odd', '--non-zero')) -eq 1) 'both fill rules at once refused'

    # geometry.layers: the source against itself has no crossing; a hard decimation crosses its layers.
    $self = Join-Path $work 'layers-self.json'
    Check ((Run-Cli @('op', 'geometry.layers', '--source', "high=$spheres", '--source', "low=$spheres", '--max-source-gap', '0.05',
        '--output', $self)) -eq 0) 'layers of the source against itself pass'
    $selfReport = Read-Json $self
    Check ($selfReport.summary.layers -eq 2 -and $selfReport.summary.cross_layer_pairs -eq 0 -and $selfReport.summary.crossings_complete) 'source against itself: zero crossings'
    Check ($selfReport.gaps.thin_samples -gt 0 -and $selfReport.gaps.collapsed_samples -eq 0) 'source gaps measured, none collapsed'
    Check ($selfReport.summary.same_layer_pairs_low -eq $selfReport.summary.same_layer_pairs_high -and $selfReport.summary.same_layer_within_high) 'same-layer pairs of the source against itself are equal and gated within'
    Check ($selfReport.summary.max_relative_silhouette_difference -eq 0) 'identical silhouettes'
    $hard = Join-Path $work 'hard'
    $null = Run-Cli @('op', 'geometry.simplify', $spheres, '--output-dir', $hard, '--target', '96')
    $hardLayers = Join-Path $work 'layers-hard.json'
    Check ((Run-Cli @('op', 'geometry.layers', '--source', "high=$spheres", '--source', "low=$(Join-Path $hard 'simplified.glb')",
        '--max-source-gap', '0.05', '--output', $hardLayers)) -eq 2) 'hard decimation fails the layer gate'
    $hardReport = Read-Json $hardLayers
    Check ($hardReport.summary.cross_layer_pairs -gt 0 -and $hardReport.high_crossings.cross_layer_pairs -eq 0) 'hard decimation crosses its layers'
    Check ($hardReport.label_transfer.by_vertices -eq $hardReport.summary.low_triangles) 'simplified labels transfer by vertices'

    # geometry.layer_search: the chosen mesh is layer-safe and written.
    $search = Join-Path $work 'search'
    Check ((Run-Cli @('op', 'geometry.layer_search', $spheres, '--output-dir', $search, '--tolerance', '8', '--samples', '1000')) -eq 0) 'layer search passes'
    $searchReport = Read-Json (Join-Path $search 'report.json')
    Check ($searchReport.summary.found -and $searchReport.summary.consistent -and $searchReport.summary.written_mesh_verified) 'search found a verified count'
    Check ($searchReport.chosen.crossings.cross_layer_pairs -eq 0 -and $searchReport.chosen.result_triangles -lt 1920) 'chosen mesh has zero crossings and fewer triangles'
    Check (@($searchReport.curve).Count -eq $searchReport.summary.evaluations -and @($searchReport.curve | Where-Object { -not $_.passes }).Count -gt 0) 'search reports its full curve'
    $safe = Join-Path $search 'layer_safe.glb'
    Check ((Run-Cli @('op', 'geometry.validate', $safe)) -eq 0) 'layer-safe GLB validates'
    $safeLayers = Join-Path $work 'layers-safe.json'
    $null = Run-Cli @('op', 'geometry.layers', '--source', "high=$spheres", '--source', "low=$safe", '--max-source-gap', '0.05', '--output', $safeLayers)
    Check ((Read-Json $safeLayers).summary.cross_layer_pairs -eq 0) 'written layer-safe mesh has zero crossings'

    # Refusals: existing output directories and invalid parameters.
    $existing = Join-Path $work 'existing'
    [IO.Directory]::CreateDirectory($existing) | Out-Null
    Check ((Run-Cli @('op', 'geometry.simplify', $spheres, '--output-dir', $existing)) -eq 1) 'simplify refuses an existing output directory'
    Check ((Run-Cli @('op', 'geometry.layer_search', $spheres, '--output-dir', $existing)) -eq 1) 'search refuses an existing output directory'
    Check (@(Get-ChildItem -LiteralPath $existing -Force).Count -eq 0) 'existing directory untouched'
    $invalid = @(
        @('op', 'geometry.simplify', $spheres, '--output-dir', (Join-Path $work 'bad1'), '--ratio', '0'),
        @('op', 'geometry.simplify', $spheres, '--output-dir', (Join-Path $work 'bad2'), '--target', '5000'),
        @('op', 'geometry.simplify', $spheres, '--output-dir', (Join-Path $work 'bad3'), '--max-error', '-1'),
        @('op', 'geometry.layers', '--source', "high=$spheres", '--source', "low=$spheres", '--min-gap-ratio', '1.5'),
        @('op', 'geometry.layers', '--source', "high=$spheres"),
        @('op', 'geometry.layers', '--source', "high=$spheres", '--source', "low=$spheres", '--output-dir', (Join-Path $work 'bad4')),
        @('op', 'geometry.layer_search', $spheres, '--output-dir', (Join-Path $work 'bad5'), '--min-triangles', '1920'),
        @('op', 'geometry.layer_search', $spheres, '--output-dir', (Join-Path $work 'bad6'), '--bogus', '1'),
        @('op', 'geometry.simplify', $spheres, '--output-dir', (Join-Path $work 'bad7'), '--uv-floor', '0'),
        @('op', 'geometry.lod_chain', $spheres, '--output-dir', (Join-Path $work 'bad8'), '--uv-texture', '70000'))
    foreach ($arguments in $invalid) {
        Check ((Run-Cli $arguments) -eq 1) "invalid invocation refused: $($arguments[1]) $($arguments[-2]) $($arguments[-1])"
    }
    foreach ($name in @('bad1', 'bad3', 'bad6', 'bad7', 'bad8')) { Check (-not (Test-Path -LiteralPath (Join-Path $work $name))) "$name wrote nothing" }

    # Job service: the same operations with reports equal to the CLI and outputs equal byte for byte.
    $server = Start-Service
    Check (-not $server.Process.HasExited) 'service starts'
    $registry = (Request GET '/v1/operations').Json.operations
    foreach ($name in @('geometry.simplify', 'geometry.lod_chain', 'geometry.remesh', 'geometry.layers', 'geometry.layer_search')) {
        $entry = @($registry | Where-Object { $_.name -eq $name })
        Check ($entry.Count -eq 1 -and $entry[0].version -eq 1 -and -not $entry[0].parameters_schema.additionalProperties) "registry lists $name"
    }
    Check ((@(@($registry | Where-Object { $_.name -eq 'geometry.layers' })[0].sources) -join ',') -eq 'high,low') 'layers declares high and low'
    $jobs = @(
        @{ Name = 'simplify'; Body = (Single-Body 'geometry.simplify' 'two spheres.glb' $spheresHash 'job-simplify' @{ target_triangles = 960 });
           Cli = (Join-Path $simple 'report.json'); File = (Join-Path $simple 'simplified.glb'); Extra = @($previewNames | ForEach-Object { Join-Path $simple $_ }) },
        @{ Name = 'search'; Body = (Single-Body 'geometry.layer_search' 'two spheres.glb' $spheresHash 'job-search' @{ tolerance_triangles = 8; samples_per_layer = 1000 });
           Cli = (Join-Path $search 'report.json'); File = $safe },
        @{ Name = 'lod_chain'; Body = (Single-Body 'geometry.lod_chain' 'grid.glb' $gridHash 'job-chain' @{ ratios = @(1.0, 0.5, 0.25); self_intersections = $true });
           Cli = (Join-Path $chain 'report.json'); File = (Join-Path $chain 'lod1.glb'); Extra = @((Join-Path $chain 'lod2.glb')) },
        @{ Name = 'remesh'; Body = (Single-Body 'geometry.remesh' 'sphere.glb' $sphereHash 'job-remesh' @{ voxel_size_m = 0.02; smooth_iterations = 0 });
           Cli = (Join-Path $remeshed 'report.json'); File = (Join-Path $remeshed 'remeshed.glb'); Extra = @($previewNames | ForEach-Object { Join-Path $remeshed $_ }) },
        @{ Name = 'layers'; Body = (Layers-Body 'two spheres.glb' $spheresHash 'two spheres.glb' $spheresHash 'job-layers' @{ max_source_gap_m = 0.05 });
           Cli = $self; File = $null })
    foreach ($job in $jobs) {
        $accepted = Request POST '/v1/jobs' $job.Body
        Check ($accepted.Status -eq 202) "$($job.Name) job accepted"
        $done = Wait-Job $accepted.Json.id
        Check ($done.state -eq 'succeeded') "$($job.Name) job succeeds"
        $jobReport = (Request GET "/v1/jobs/$($accepted.Json.id)/report").Json
        Check ((Comparable (Read-Json $job.Cli)) -ceq (Comparable $jobReport)) "$($job.Name) CLI and job reports are equal"
        if ($null -ne $job.File) {
            $outputs = @($done.outputs)
            $expected = @($job.File) + @(if ($job.ContainsKey('Extra')) { $job.Extra })
            $published = @{}
            foreach ($o in $outputs) { $published[$o.name] = $o.sha256 }
            $same = $outputs.Count -eq $expected.Count
            foreach ($file in $expected) { $same = $same -and $published[(Split-Path -Leaf $file)] -eq (Hash $file) }
            Check $same "$($job.Name) job outputs equal the CLI files"
        } else {
            Check (-not $done.ContainsKey('outputs')) "$($job.Name) job publishes no files"
        }
    }
    $rejections = @(
        @{ Body = (Single-Body 'geometry.simplify' 'two spheres.glb' $spheresHash 'bad-unknown' @{ bogus = 1 }); Status = 400; Why = 'unknown parameter' },
        @{ Body = (Single-Body 'geometry.simplify' 'two spheres.glb' $spheresHash 'bad-range' @{ target_ratio = 1.5 }); Status = 422; Why = 'ratio out of range' },
        @{ Body = (Single-Body 'geometry.layer_search' 'two spheres.glb' $spheresHash 'bad-type' @{ min_triangles = 'x' }); Status = 400; Why = 'wrong parameter type' },
        @{ Body = (Single-Body 'geometry.layers' 'two spheres.glb' $spheresHash 'bad-single'  @{}); Status = 400; Why = 'layers without named sources' })
    foreach ($case in $rejections) {
        Check ((Request POST '/v1/jobs' $case.Body).Status -eq $case.Status) "$($case.Why) rejected with $($case.Status)"
    }
    Check ((Hash $spheres) -eq $spheresHash -and (Hash $grid) -eq $gridHash -and (Hash $strip) -eq $stripHash -and (Hash $solidSphere) -eq $sphereHash -and
        (Hash $tetra) -eq $tetraHash) 'sources preserved'
    Write-Output "geometry_mesh family checks passed: $($ctx.Count)"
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
