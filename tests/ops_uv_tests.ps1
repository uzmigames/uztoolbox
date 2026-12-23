param([Parameter(Mandatory = $true)][string]$Exe)
# uv.charts through the generic CLI and the job service: a two-material box is charted, the published charted.glb is
# re-checked by uv.islands and asset.inspect (no flips, no overlaps, density at the floor), the job publishes the same
# report and bytes, an existing output directory is refused and invalid parameters are rejected. uv.charts_locked forces
# an open cut, uv.floor_repair lifts the layout to a higher floor, uv.charts_floor lifts a sphere's local-floor
# violations that uv.charts alone leaves (and refuses a too small page budget) and uv.repair re-charts one changed island.
# uv.checker draws one PNG per used UDIM tile with the documented tints, reruns byte-identically and refuses a mesh
# without UVs.

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Exe = (Resolve-Path -LiteralPath $Exe).Path
$workRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out/test-work'))
$work = Join-Path $workRoot ([Guid]::NewGuid().ToString('N'))
$ctx = @{ Count = 0; Token = [Guid]::NewGuid().ToString('N') + [Guid]::NewGuid().ToString('N');
    Exe = $Exe; Processes = [Collections.Generic.List[object]]::new();
    Root = (Join-Path $work 'assets'); Store = (Join-Path $work 'store'); Client = [Net.Http.HttpClient]::new(); Port = 0 }
$ctx.Client.Timeout = [TimeSpan]::FromSeconds(10)
$ctx.Client.DefaultRequestHeaders.ConnectionClose = $true   # a new connection per request: the server closes an idle one after 2 s, which can drop a POST sent at that moment

function Check($Condition, [string]$Message) {
    if (-not $Condition) { throw "Assertion failed: $Message" }
    $ctx.Count++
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
    Check ($record.Process.WaitForExit(120000)) "CLI $($Arguments -join ' ') finishes"
    return $record.Process.ExitCode
}

function Read-Json([string]$Path) { return Get-Content -LiteralPath $Path -Raw | ConvertFrom-Json -AsHashtable -Depth 64 }

function Start-Service {
    $listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
    $listener.Start()
    try { $ctx.Port = $listener.LocalEndpoint.Port } finally { $listener.Stop() }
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

function Body([string]$InputName, [string]$Hash, [string]$Key, $Options, [string]$Operation = 'uv.charts') {
    return @{ schema_version = 1; operation = $Operation; operation_version = 1; input = $InputName;
        source_sha256 = $Hash; idempotency_key = $Key; timeout_ms = 120000; options = $Options }
}

# Reports compare equal except for the absolute path of the read source (CLI file vs job snapshot).
function Comparable($Report) {
    $copy = $Report | ConvertTo-Json -Depth 64 | ConvertFrom-Json -AsHashtable -Depth 64
    foreach ($file in $copy.source_files) { $file.path = '' }
    return ($copy | ConvertTo-Json -Depth 64 -Compress)
}

function Sha([string]$Path) { return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant() }

# Axis-aligned box of side S metres without UVs: 8 shared corners, the top and bottom faces use material 0 and the
# four sides material 1 (two primitives over one POSITION accessor).
function Write-Box([string]$Path, [double]$S) {
    $corners = @(@(0, 0, 0), @($S, 0, 0), @($S, $S, 0), @(0, $S, 0), @(0, 0, $S), @($S, 0, $S), @($S, $S, $S), @(0, $S, $S))
    # Outward counter-clockwise quads (a, b, c, d) in glTF Y-up: bottom y=0, top y=S, then the sides.
    $capQuads = @(@(0, 1, 5, 4), @(3, 7, 6, 2))
    $sideQuads = @(@(0, 4, 7, 3), @(1, 2, 6, 5), @(0, 3, 2, 1), @(4, 5, 6, 7))
    $memory = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($memory)
    foreach ($c in $corners) { foreach ($v in $c) { $writer.Write([single]$v) } }
    foreach ($set in @($capQuads, $sideQuads)) {
        foreach ($q in $set) { foreach ($i in @($q[0], $q[1], $q[2], $q[0], $q[2], $q[3])) { $writer.Write([uint32]$i) } }
    }
    $bytes = $memory.ToArray()
    $writer.Dispose(); $memory.Dispose()
    $capBytes = 4 * 6 * $capQuads.Count; $sideBytes = 4 * 6 * $sideQuads.Count
    $doc = @{
        asset = @{ version = '2.0' }; scene = 0; scenes = @(@{ nodes = @(0) }); nodes = @(@{ mesh = 0 })
        materials = @(@{ name = 'cap' }, @{ name = 'side' })
        meshes = @(@{ primitives = @(
            @{ attributes = @{ POSITION = 0 }; indices = 1; material = 0; mode = 4 },
            @{ attributes = @{ POSITION = 0 }; indices = 2; material = 1; mode = 4 }) })
        buffers = @(@{ byteLength = $bytes.Length })
        bufferViews = @(@{ buffer = 0; byteOffset = 0; byteLength = 96 },
            @{ buffer = 0; byteOffset = 96; byteLength = $capBytes },
            @{ buffer = 0; byteOffset = 96 + $capBytes; byteLength = $sideBytes })
        accessors = @(@{ bufferView = 0; componentType = 5126; count = 8; type = 'VEC3'; min = @(0, 0, 0); max = @($S, $S, $S) },
            @{ bufferView = 1; componentType = 5125; count = 6 * $capQuads.Count; type = 'SCALAR' },
            @{ bufferView = 2; componentType = 5125; count = 6 * $sideQuads.Count; type = 'SCALAR' })
    }
    return Write-Glb $Path $doc $bytes
}

# Closed UV sphere of radius R without UVs (the uv_charts_tests fixture), one primitive: its small pole fans and curved
# charts keep triangles under the local (sigma_min) floor while uv.charts passes its area-density gate.
function Write-Sphere([string]$Path, [double]$R, [int]$Seg, [int]$Rings) {
    $points = [Collections.Generic.List[double[]]]::new()
    $points.Add(@(0.0, 0.0, $R))
    for ($i = 1; $i -lt $Rings; $i++) {
        for ($j = 0; $j -lt $Seg; $j++) {
            $th = [Math]::PI * $i / $Rings; $ph = 2 * [Math]::PI * $j / $Seg
            $points.Add(@(($R * [Math]::Sin($th) * [Math]::Cos($ph)), ($R * [Math]::Sin($th) * [Math]::Sin($ph)), ($R * [Math]::Cos($th))))
        }
    }
    $points.Add(@(0.0, 0.0, (-$R)))
    $south = $points.Count - 1
    $tris = [Collections.Generic.List[uint32]]::new()
    $ring = { param($i, $j) 1 + ($i - 1) * $Seg + ($j % $Seg) }
    for ($j = 0; $j -lt $Seg; $j++) { foreach ($v in @(0, (& $ring 1 $j), (& $ring 1 ($j + 1)))) { $tris.Add($v) } }
    for ($i = 1; $i + 1 -lt $Rings; $i++) {
        for ($j = 0; $j -lt $Seg; $j++) {
            foreach ($v in @((& $ring $i $j), (& $ring ($i + 1) $j), (& $ring ($i + 1) ($j + 1)),
                    (& $ring $i $j), (& $ring ($i + 1) ($j + 1)), (& $ring $i ($j + 1)))) { $tris.Add($v) }
        }
    }
    for ($j = 0; $j -lt $Seg; $j++) { foreach ($v in @($south, (& $ring ($Rings - 1) ($j + 1)), (& $ring ($Rings - 1) $j))) { $tris.Add($v) } }
    $memory = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($memory)
    $min = @([double]::MaxValue) * 3; $max = @([double]::MinValue) * 3
    foreach ($p in $points) {
        for ($k = 0; $k -lt 3; $k++) {
            $v = [single]$p[$k]
            $writer.Write($v)
            $min[$k] = [Math]::Min($min[$k], [double]$v); $max[$k] = [Math]::Max($max[$k], [double]$v)
        }
    }
    foreach ($i in $tris) { $writer.Write($i) }
    $bytes = $memory.ToArray()
    $writer.Dispose(); $memory.Dispose()
    $positionBytes = 12 * $points.Count
    $doc = @{
        asset = @{ version = '2.0' }; scene = 0; scenes = @(@{ nodes = @(0) }); nodes = @(@{ mesh = 0 })
        materials = @(@{ name = 'skin' })
        meshes = @(@{ primitives = @(@{ attributes = @{ POSITION = 0 }; indices = 1; material = 0; mode = 4 }) })
        buffers = @(@{ byteLength = $bytes.Length })
        bufferViews = @(@{ buffer = 0; byteOffset = 0; byteLength = $positionBytes },
            @{ buffer = 0; byteOffset = $positionBytes; byteLength = 4 * $tris.Count })
        accessors = @(@{ bufferView = 0; componentType = 5126; count = $points.Count; type = 'VEC3'; min = $min; max = $max },
            @{ bufferView = 1; componentType = 5125; count = $tris.Count; type = 'SCALAR' })
    }
    return Write-Glb $Path $doc $bytes
}

# Four separate triangles with TEXCOORD_0 (file convention v = 1 - v'), the uv_checker_tests fixture: a healthy one, one
# under the 30 px/cm floor at 4096, one flipped in tile 1001, and a healthy one in tile 1002.
function Write-UvTriangles([string]$Path) {
    $points = @(@(0, 0, 0), @(0.1, 0, 0), @(0, 0.1, 0), @(1, 0, 0), @(3, 0, 0), @(1, 0.1, 0),
        @(0, 1, 0), @(0.1, 1, 0), @(0, 1.1, 0), @(0, 2, 0), @(0.1, 2, 0), @(0, 2.1, 0))
    $uvs = @(@(0, 0), @(0.5, 0), @(0, 0.5), @(0.6, 0), @(1.0, 0), @(0.6, 0.4),
        @(0, 0.6), @(0, 1.0), @(0.4, 0.6), @(1.1, 0.1), @(1.6, 0.1), @(1.1, 0.6))
    $memory = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($memory)
    foreach ($p in $points) { foreach ($v in $p) { $writer.Write([single]$v) } }
    foreach ($t in $uvs) { $writer.Write([single]$t[0]); $writer.Write([single](1.0 - $t[1])) }
    for ($i = 0; $i -lt 12; $i++) { $writer.Write([uint32]$i) }
    $bytes = $memory.ToArray()
    $writer.Dispose(); $memory.Dispose()
    $doc = @{
        asset = @{ version = '2.0' }; scene = 0; scenes = @(@{ nodes = @(0) }); nodes = @(@{ mesh = 0 })
        materials = @(@{ name = 'skin' })
        meshes = @(@{ primitives = @(@{ attributes = @{ POSITION = 0; TEXCOORD_0 = 1 }; indices = 2; material = 0; mode = 4 }) })
        buffers = @(@{ byteLength = $bytes.Length })
        bufferViews = @(@{ buffer = 0; byteOffset = 0; byteLength = 144 }, @{ buffer = 0; byteOffset = 144; byteLength = 96 },
            @{ buffer = 0; byteOffset = 240; byteLength = 48 })
        accessors = @(@{ bufferView = 0; componentType = 5126; count = 12; type = 'VEC3'; min = @(0, 0, 0); max = @(3, 2.1, 0) },
            @{ bufferView = 1; componentType = 5126; count = 12; type = 'VEC2' },
            @{ bufferView = 2; componentType = 5125; count = 12; type = 'SCALAR' })
    }
    return Write-Glb $Path $doc $bytes
}

# RGBA of one texel of a PNG, as '#rrggbbaa'.
function Texel([string]$Path, [int]$X, [int]$Y) {
    Add-Type -AssemblyName System.Drawing
    $bitmap = [Drawing.Bitmap]::new($Path)
    try { $c = $bitmap.GetPixel($X, $Y) } finally { $bitmap.Dispose() }
    if ($c.A -eq 0) { return '#00000000' }
    return ('#{0:x2}{1:x2}{2:x2}{3:x2}' -f $c.R, $c.G, $c.B, $c.A)
}

# A GLB container around a glTF JSON document and its single binary buffer.
function Write-Glb([string]$Path, $doc, [byte[]]$bytes) {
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
    return Sha $Path
}

try {
    [IO.Directory]::CreateDirectory($ctx.Root) | Out-Null
    $box = Join-Path $ctx.Root 'box.glb'
    $boxHash = Write-Box $box 0.3
    $floor = 30.0
    $flags = @('--resolution', '2048', '--padding', '8', '--density', '31', '--density-floor', "$floor")
    $options = @{ texture_resolution = 2048; padding_px = 8; target_density_px_cm = 31.0; density_floor_px_cm = $floor }

    # CLI: chart the box into a new directory.
    $cliDir = Join-Path $work 'cli'
    Check ((Run-Cli (@('op', 'uv.charts', $box, '--output-dir', $cliDir) + $flags)) -eq 0) 'uv.charts CLI passes'
    $report = Read-Json (Join-Path $cliDir 'report.json')
    $charted = Join-Path $cliDir 'charted.glb'
    Check ($report.operation -eq 'uv.charts' -and $report.diagnostics_pass) 'report passes its diagnostics'
    Check ($report.source_files[0].sha256 -eq $boxHash) 'report names the exact source'
    Check ((@($report.files) -join ',') -eq 'charted.glb' -and (Test-Path -LiteralPath $charted)) 'charted.glb written and listed'
    Check ($report.summary.complete -and $report.summary.charts -ge 6 -and $report.summary.triangles -eq 12) 'every box face charted'
    Check (@($report.tiles).Count -ge 2 -and $report.summary.tiles -eq @($report.tiles).Count) 'charts at 31 px/cm need several 2048 tiles'
    foreach ($tile in $report.tiles) { Check ($tile.occupancy -gt 0 -and $tile.occupancy -le 1 -and $tile.tile_set -eq 0) "tile $($tile.udim) occupancy in (0, 1]" }
    Check ($report.summary.min_density_px_cm -ge $floor -and $report.summary.mean_density_px_cm -ge $floor) 'density at or above the floor'
    $v = $report.verification
    Check ($v.passed -and $v.overlaps -eq 0 -and $v.flipped -eq 0 -and $v.tile_straddles -eq 0 -and $v.under_floor_area_m2 -eq 0 -and
        $v.overlap_complete) 'verification block clean'
    Check ($report.glb.round_trip_ok -and $report.glb.material_count -eq 2) 'GLB publish verified by reload'
    Check ($report.islands.analyzed -eq 'charted.glb' -and @($report.islands.close_pairs).Count -eq 0 -and
        $report.islands.padding_complete -and $report.islands.min_gap_px -ge 8) 'island padding evidence on the published file'
    Check ((Sha $box) -eq $boxHash) 'source preserved'

    # Independent re-check of the published file.
    $islandsPath = Join-Path $work 'islands.json'
    $code = Run-Cli @('op', 'uv.islands', $charted, '--width', '2048', '--height', '2048', '--density-floor', "$floor",
        '--padding', '8', '--output', $islandsPath)
    $islands = Read-Json $islandsPath
    Check ($code -eq 0 -and $islands.diagnostics_pass) 'uv.islands passes on charted.glb'
    Check ($islands.summary.flipped_triangles -eq 0 -and $islands.summary.folded_triangles -eq 0) 'uv.islands: 0 flipped, 0 folded'
    Check ($islands.summary.close_pairs -eq 0 -and $islands.summary.islands_crossing_tiles -eq 0) 'uv.islands: no close or crossing islands'
    Check ($islands.summary.min_local_density_px_cm -ge $floor) "uv.islands: min local density $($islands.summary.min_local_density_px_cm) >= $floor"
    $inspectPath = Join-Path $work 'inspect.json'
    $code = Run-Cli @('op', 'asset.inspect', $charted, '--width', '2048', '--height', '2048', '--density-floor', "$floor",
        '--output', $inspectPath)
    $inspect = Read-Json $inspectPath
    # asset.inspect reads TEXCOORD_0 in the file convention (v not flipped), so only its overlap count is used here.
    Check (($code -eq 0 -or $code -eq 2) -and @($inspect.uv.overlaps).Count -eq 0 -and $inspect.uv.overlap_complete) 'asset.inspect: 0 overlaps'

    # Per-domain tile sets: each material domain starts its own set at 1001.
    $domainDir = Join-Path $work 'per-domain'
    Check ((Run-Cli (@('op', 'uv.charts', $box, '--output-dir', $domainDir, '--per-domain-tiles') + $flags)) -eq 0) 'per-domain charts pass'
    $domainReport = Read-Json (Join-Path $domainDir 'report.json')
    $firstTiles = @($domainReport.tiles | Where-Object { $_.udim -eq 1001 } | ForEach-Object { $_.tile_set })
    Check ($domainReport.options.tile_sets -eq 'per_material_domain' -and ($firstTiles -join ',') -eq '0,1') 'each domain has its own 1001'

    # An existing output directory is refused and left untouched; invalid parameters are rejected.
    $before = Sha $charted
    Check ((Run-Cli (@('op', 'uv.charts', $box, '--output-dir', $cliDir) + $flags)) -eq 1) 'existing --output-dir refused'
    Check ((Sha $charted) -eq $before -and @(Get-ChildItem -LiteralPath $cliDir).Count -eq 2) 'refused run leaves the directory unchanged'
    foreach ($bad in @(@('--resolution', '32'), @('--density', '0'), @('--max-tiles', '0'), @('--density', '20', '--density-floor', '30'),
            @('--resolution', '256', '--padding', '64'), @('--bogus', '1'))) {
        $dir = Join-Path $work ('bad-' + [Guid]::NewGuid().ToString('N'))
        Check ((Run-Cli (@('op', 'uv.charts', $box, '--output-dir', $dir) + $bad)) -eq 1) "invalid $($bad -join ' ') rejected"
        Check (-not (Test-Path -LiteralPath $dir)) "invalid $($bad -join ' ') writes nothing"
    }
    Check ((Run-Cli @('op', 'uv.charts', $box)) -eq 1) 'uv.charts without --output-dir rejected'

    # uv.charts_locked: the top face's diagonal (corners 3 and 6) is an open cut inside one planar face; it is forced.
    $seams = Join-Path $ctx.Root 'seams.json'
    [IO.File]::WriteAllText($seams, '{"schema":"uzasset.uv-seams/1","edges":[[[0,0.3,0],[0.3,0.3,0.3]]]}')
    $lockedDir = Join-Path $work 'locked'
    Check ((Run-Cli (@('op', 'uv.charts_locked', '--source', "input=$box", '--source', "seams=$seams", '--output-dir', $lockedDir) +
            $flags)) -eq 0) 'uv.charts_locked CLI passes'
    $locked = Read-Json (Join-Path $lockedDir 'report.json')
    Check ($locked.operation -eq 'uv.charts_locked' -and $locked.diagnostics_pass -and $locked.seams.edges -eq 1 -and
        $locked.seams.max_match_distance_m -le 1e-6) 'locked report names its matched seam'
    Check ($locked.verification.locked_edges_uncut -eq 0 -and $locked.verification.passed -and $locked.summary.charts -ge 7) "locked diagonal cut ($($locked.summary.charts) charts)"
    Check ($locked.seams_source_files[0].sha256 -eq (Sha $seams)) 'locked report hashes the seams source'
    $farSeams = Join-Path $ctx.Root 'far-seams.json'
    [IO.File]::WriteAllText($farSeams, '{"schema":"uzasset.uv-seams/1","edges":[[[0,0.31,0],[0.3,0.3,0.3]]]}')
    $farDir = Join-Path $work 'far'
    Check ((Run-Cli (@('op', 'uv.charts_locked', '--source', "input=$box", '--source', "seams=$farSeams", '--output-dir', $farDir) +
            $flags)) -eq 1 -and -not (Test-Path -LiteralPath $farDir)) 'a seam endpoint off the mesh is rejected'

    # uv.floor_repair: a floor above the charted density lifts every island into free space; the result re-checks clean.
    $floorDir = Join-Path $work 'floor'
    Check ((Run-Cli @('op', 'uv.floor_repair', $charted, '--output-dir', $floorDir, '--resolution', '2048', '--density-floor', '31.5')) -eq 0) 'uv.floor_repair CLI passes'
    $floorReport = Read-Json (Join-Path $floorDir 'report.json')
    $repaired = Join-Path $floorDir 'repaired.glb'
    Check ($floorReport.diagnostics_pass -and $floorReport.summary.moved_islands -ge 1 -and $floorReport.summary.unplaced -eq 0 -and
        $floorReport.summary.under_floor_area_m2_before -gt 0) "floor repair moved $($floorReport.summary.moved_islands) islands"
    Check ($floorReport.verification.under_floor_area_m2 -eq 0 -and $floorReport.verification.overlaps -eq 0 -and
        $floorReport.verification.flipped -eq 0 -and (Test-Path -LiteralPath $repaired)) 'floor repair verification clean, repaired.glb written'
    $floorIslands = Join-Path $work 'floor-islands.json'
    $code = Run-Cli @('op', 'uv.islands', $repaired, '--width', '2048', '--height', '2048', '--density-floor', '31.5', '--padding', '8',
        '--output', $floorIslands)
    $fi = Read-Json $floorIslands
    Check ($code -eq 0 -and $fi.diagnostics_pass -and $fi.summary.min_local_density_px_cm -ge 31.5) "uv.islands: repaired min local $($fi.summary.min_local_density_px_cm) >= 31.5"

    # uv.repair: triangle 0 (a bottom-face triangle) changed; only its island is re-charted, the five others are kept.
    $changes = Join-Path $ctx.Root 'changes.json'
    [IO.File]::WriteAllText($changes, '{"schema":"uzasset.uv-changes/1","triangles":[0]}')
    $repairDir = Join-Path $work 'repair'
    Check ((Run-Cli @('op', 'uv.repair', '--source', "mesh=$box", '--source', "previous=$charted", '--source', "changes=$changes",
                '--output-dir', $repairDir, '--resolution', '2048', '--density', '31', '--density-floor', "$floor")) -eq 0) 'uv.repair CLI passes'
    $rr = Read-Json (Join-Path $repairDir 'report.json')
    Check ($rr.diagnostics_pass -and $rr.summary.islands_moved -eq 1 -and $rr.summary.islands_kept -eq 5 -and $rr.summary.unplaced -eq 0) "repair moved $($rr.summary.islands_moved), kept $($rr.summary.islands_kept) islands"
    Check ($rr.summary.kept_triangles -eq 10 -and $rr.summary.kept_bitwise_after_reload -ge 10) 'kept triangles bitwise unchanged after reload'
    Check ($rr.verification.overlaps -eq 0 -and $rr.verification.close_pairs_moved -eq 0 -and $rr.verification.passed) 'repair verification clean'
    $repairIslands = Join-Path $work 'repair-islands.json'
    $code = Run-Cli @('op', 'uv.islands', (Join-Path $repairDir 'repaired.glb'), '--width', '2048', '--height', '2048', '--density-floor',
        "$floor", '--padding', '8', '--output', $repairIslands)
    $ri = Read-Json $repairIslands
    Check ($code -eq 0 -and $ri.diagnostics_pass -and $ri.summary.flipped_triangles -eq 0 -and $ri.summary.close_pairs -eq 0) 'uv.islands passes on the repaired file'
    $repairInspect = Join-Path $work 'repair-inspect.json'
    $code = Run-Cli @('op', 'asset.inspect', (Join-Path $repairDir 'repaired.glb'), '--width', '2048', '--height', '2048', '--output', $repairInspect)
    $ai = Read-Json $repairInspect
    Check (($code -eq 0 -or $code -eq 2) -and @($ai.uv.overlaps).Count -eq 0 -and $ai.uv.overlap_complete) 'asset.inspect: repaired file has 0 overlaps'
    $badChanges = Join-Path $ctx.Root 'bad-changes.json'
    [IO.File]::WriteAllText($badChanges, '{"schema":"uzasset.uv-changes/9","triangles":[0]}')
    $badDir = Join-Path $work 'bad-repair'
    Check ((Run-Cli @('op', 'uv.repair', '--source', "mesh=$box", '--source', "previous=$charted", '--source', "changes=$badChanges",
                '--output-dir', $badDir)) -eq 1 -and -not (Test-Path -LiteralPath $badDir)) 'wrong changes schema rejected without output'

    # uv.charts_floor: on the sphere uv.charts passes its area-density gate but leaves triangles under the local floor;
    # the composed operation lifts every one of them in memory and publishes one verified charted.glb.
    $sphere = Join-Path $ctx.Root 'sphere.glb'
    $sphereHash = Write-Sphere $sphere 0.3 32 16
    $aloneDir = Join-Path $work 'sphere-charts'
    Check ((Run-Cli @('op', 'uv.charts', $sphere, '--output-dir', $aloneDir)) -eq 0) 'uv.charts passes its area gate on the sphere'
    $alone = Read-Json (Join-Path $aloneDir 'report.json')
    Check ($alone.summary.min_density_px_cm -ge $floor -and $alone.islands.min_local_density_px_cm -lt $floor -and
        $alone.islands.under_floor_area_m2 -gt 0) "uv.charts alone: local minimum $($alone.islands.min_local_density_px_cm) px/cm under $floor"
    $composedDir = Join-Path $work 'charts-floor'
    Check ((Run-Cli @('op', 'uv.charts_floor', $sphere, '--output-dir', $composedDir)) -eq 0) 'uv.charts_floor CLI passes'
    $cf = Read-Json (Join-Path $composedDir 'report.json')
    $composed = Join-Path $composedDir 'charted.glb'
    $densityBefore = @($cf.density.before_repair)[0]; $densityAfter = @($cf.density.after_repair)[0]
    Check ($cf.operation -eq 'uv.charts_floor' -and $cf.diagnostics_pass -and (@($cf.files) -join ',') -eq 'charted.glb' -and
        (Test-Path -LiteralPath $composed) -and $cf.glb.round_trip_ok) 'uv.charts_floor publishes one verified charted.glb'
    Check ($cf.summary.under_floor_triangles_before -gt 0 -and $cf.summary.under_floor_triangles_after -eq 0 -and
        $cf.summary.fixed_triangles -eq $cf.summary.under_floor_triangles_before) "uv.charts_floor fixed $($cf.summary.fixed_triangles) under-floor triangles"
    Check ($densityBefore.min_area_density_px_cm -ge $floor -and $densityBefore.min_local_density_px_cm -lt $floor -and
        $densityAfter.min_local_density_px_cm -ge $floor -and $densityAfter.anisotropy_p90 -le 1.3) "local minimum $($densityBefore.min_local_density_px_cm) -> $($densityAfter.min_local_density_px_cm) px/cm, stretch p90 $($densityAfter.anisotropy_p90)"
    Check ($cf.charts_verification.passed -and $cf.verification.passed -and $cf.verification.overlaps -eq 0 -and
        $cf.verification.flipped -eq 0 -and $cf.verification.tile_straddles -eq 0 -and $cf.islands.analyzed -eq 'charted.glb' -and
        $cf.islands.under_floor_area_m2 -eq 0) 'uv.charts_floor: chart, overlap, tile and local-floor gates clean on the published file'
    Check ((Sha $sphere) -eq $sphereHash) 'sphere source preserved'
    $cfIslands = Join-Path $work 'charts-floor-islands.json'
    $code = Run-Cli @('op', 'uv.islands', $composed, '--density-floor', "$floor", '--output', $cfIslands)
    $cfi = Read-Json $cfIslands
    Check ($code -eq 0 -and $cfi.diagnostics_pass -and $cfi.summary.min_local_density_px_cm -ge $floor -and
        $cfi.summary.flipped_triangles -eq 0) "uv.islands: composed min local $($cfi.summary.min_local_density_px_cm) >= $floor"
    $againDir = Join-Path $work 'charts-floor-again'
    Check ((Run-Cli @('op', 'uv.charts_floor', $sphere, '--output-dir', $againDir)) -eq 0 -and
        (Sha (Join-Path $againDir 'charted.glb')) -eq (Sha $composed)) 'uv.charts_floor is deterministic: identical bytes'
    # No new tile allowed and 2048 tiles too full for the lifted islands: refused with the measured shortfall, no GLB.
    $refusedDir = Join-Path $work 'charts-floor-refused'
    Check ((Run-Cli @('op', 'uv.charts_floor', $sphere, '--output-dir', $refusedDir, '--resolution', '2048', '--max-new-tiles', '0')) -eq 2) 'page budget too small: refused'
    $cr = Read-Json (Join-Path $refusedDir 'report.json')
    Check (-not $cr.diagnostics_pass -and @($cr.files).Count -eq 0 -and $null -eq $cr.glb -and $cr.repair.unplaced -gt 0 -and
        $cr.summary.shortfall_px_cm -gt 0 -and $cr.summary.refusal -and
        (@(Get-ChildItem -LiteralPath $refusedDir | ForEach-Object { $_.Name }) -join ',') -eq 'report.json') "refused with shortfall $($cr.summary.shortfall_px_cm) px/cm, nothing but the report written"
    # Stretch is gated per domain: the sphere's p90 (about 1.296) passes the default 1.3 and is refused under 1.2.
    Check ($cf.options.max_stretch_p90 -eq 1.3 -and $cf.summary.domains_over_stretch -eq 0 -and $cf.summary.max_anisotropy_p90 -le 1.3) 'default stretch gate 1.3 passes'
    $stretchDir = Join-Path $work 'charts-floor-stretch'
    Check ((Run-Cli @('op', 'uv.charts_floor', $sphere, '--output-dir', $stretchDir, '--max-stretch-p90', '1.2')) -eq 2) 'stretch limit 1.2: refused'
    $cs = Read-Json (Join-Path $stretchDir 'report.json')
    Check (-not $cs.diagnostics_pass -and $cs.summary.domains_over_stretch -eq 1 -and $cs.summary.max_anisotropy_p90 -gt 1.2 -and
        $cs.summary.refusal -match 'stretch' -and $null -eq $cs.glb -and
        (@(Get-ChildItem -LiteralPath $stretchDir | ForEach-Object { $_.Name }) -join ',') -eq 'report.json') "stretch refused at p90 $($cs.summary.max_anisotropy_p90), nothing but the report written"

    # uv.checker: one PNG per used tile, exact tints through the file convention, counts, hashes, deterministic bytes.
    $uvTris = Join-Path $ctx.Root 'uv-tris.glb'
    $uvTrisHash = Write-UvTriangles $uvTris
    $checkerFlags = @('--tile-px', '64', '--cell', '8')
    $checkerDir = Join-Path $work 'checker'
    Check ((Run-Cli (@('op', 'uv.checker', $uvTris, '--output-dir', $checkerDir) + $checkerFlags)) -eq 2) 'uv.checker CLI flags the fixture (exit 2)'
    $ck = Read-Json (Join-Path $checkerDir 'report.json')
    Check ($ck.operation -eq 'uv.checker' -and -not $ck.diagnostics_pass -and $ck.acceptance -eq 'evidence only, never artistic acceptance') 'checker report is evidence only'
    Check ((@($ck.files) -join ',') -eq 'checker_1001.png,checker_1002.png' -and
        (@(Get-ChildItem -LiteralPath $checkerDir | ForEach-Object { $_.Name } | Sort-Object) -join ',') -eq 'checker_1001.png,checker_1002.png,report.json') 'two tiles: two PNGs and the report'
    Check ($ck.summary.triangles -eq 4 -and $ck.summary.under_floor_triangles -eq 1 -and $ck.summary.flipped_triangles -eq 1 -and
        $ck.summary.outside_tiles_triangles -eq 0) 'checker summary counts'
    $t1001 = $ck.tiles[0]; $t1002 = $ck.tiles[1]
    Check ($t1001.udim -eq 1001 -and $t1001.width -eq 64 -and $t1001.triangles -eq 3 -and $t1001.covered_triangles -eq 3 -and
        $t1001.under_floor_triangles -eq 1 -and $t1001.flipped_triangles -eq 1 -and $t1001.covered_pixels -gt 0 -and
        $t1001.covered_fraction -eq ($t1001.covered_pixels / 4096.0)) 'tile 1001 counts'
    Check ($t1002.udim -eq 1002 -and $t1002.triangles -eq 1 -and $t1002.under_floor_triangles -eq 0 -and $t1002.flipped_triangles -eq 0) 'tile 1002 counts'
    foreach ($tile in $ck.tiles) { Check ($tile.sha256 -eq (Sha (Join-Path $checkerDir $tile.file))) "$($tile.file) hash in the report" }
    Check ($ck.legend.under_floor_light -eq '#ff9628ff' -and $ck.legend.flipped_light -eq '#50a0ffff' -and $ck.legend.uncovered -eq '#00000000') 'legend colours'
    $png1001 = Join-Path $checkerDir 'checker_1001.png'
    Check ((Texel $png1001 5 55) -eq $ck.legend.checker_light -and (Texel $png1001 13 55) -eq $ck.legend.checker_dark) 'healthy triangle checker parity through the file'
    Check ((Texel $png1001 42 60) -eq $ck.legend.under_floor_light -and (Texel $png1001 4 20) -eq $ck.legend.flipped_light -and
        (Texel $png1001 60 4) -eq $ck.legend.uncovered) 'under-floor and flipped tints, transparent outside, through the file'
    Check ((Sha $uvTris) -eq $uvTrisHash) 'checker source preserved'
    $checkerAgain = Join-Path $work 'checker-again'
    Check ((Run-Cli (@('op', 'uv.checker', $uvTris, '--output-dir', $checkerAgain) + $checkerFlags)) -eq 2 -and
        (Sha (Join-Path $checkerAgain 'checker_1001.png')) -eq $t1001.sha256 -and
        (Sha (Join-Path $checkerAgain 'checker_1002.png')) -eq $t1002.sha256) 'uv.checker rerun gives identical PNG bytes'
    Check ((Run-Cli (@('op', 'uv.checker', $uvTris, '--output-dir', $checkerDir) + $checkerFlags)) -eq 1 -and
        (Sha $png1001) -eq $t1001.sha256) 'existing checker directory refused and unchanged'
    $noUvDir = Join-Path $work 'checker-no-uv'
    Check ((Run-Cli @('op', 'uv.checker', $box, '--output-dir', $noUvDir)) -eq 1 -and -not (Test-Path -LiteralPath $noUvDir)) 'mesh without UVs refused, nothing written'
    $badCellDir = Join-Path $work 'checker-bad-cell'
    Check ((Run-Cli @('op', 'uv.checker', $uvTris, '--output-dir', $badCellDir, '--tile-px', '64', '--cell', '65')) -eq 1 -and
        -not (Test-Path -LiteralPath $badCellDir)) 'cell above tile refused, nothing written'

    # Job service: the registry lists the operation, and a job publishes the same report and bytes.
    $server = Start-Service
    Check (-not $server.Process.HasExited) 'service starts'
    $entry = @((Request GET '/v1/operations').Json.operations | Where-Object { $_.name -eq 'uv.charts' })
    Check ($entry.Count -eq 1 -and $entry[0].writes_outputs -and $entry[0].parameters_schema.properties.ContainsKey('density_floor_px_cm')) 'registry lists uv.charts'
    $names = @((Request GET '/v1/operations').Json.operations | ForEach-Object { $_.name })
    foreach ($name in @('uv.charts_locked', 'uv.floor_repair', 'uv.charts_floor', 'uv.repair')) { Check ($names -contains $name) "registry lists $name" }
    $accepted = Request POST '/v1/jobs' (Body 'box.glb' $boxHash 'charts' $options)
    Check ($accepted.Status -eq 202) 'uv.charts job accepted'
    $done = Wait-Job $accepted.Json.id
    Check ($done.state -eq 'succeeded') 'uv.charts job succeeds'
    $outputs = @($done.outputs)
    Check ($outputs.Count -eq 1 -and $outputs[0].name -eq 'charted.glb' -and $outputs[0].sha256 -eq (Sha $charted)) 'job publishes the same charted.glb bytes'
    $published = Join-Path $ctx.Store "jobs/$($accepted.Json.id)/outputs/charted.glb"
    Check ((Sha $published) -eq $outputs[0].sha256) 'published file matches its receipt'
    $jobReport = (Request GET "/v1/jobs/$($accepted.Json.id)/report").Json
    Check ((Comparable $jobReport) -ceq (Comparable $report)) 'CLI and job reports are equal'

    foreach ($case in @(
            @{ Options = @{ texture_resolution = 32 }; Status = 422; Why = 'resolution out of range'; Key = 'bad-resolution' },
            @{ Options = @{ bogus = 1 }; Status = 400; Why = 'unknown parameter'; Key = 'bad-unknown' },
            @{ Options = @{ padding_px = '8' }; Status = 400; Why = 'wrong parameter type'; Key = 'bad-type' })) {
        Check ((Request POST '/v1/jobs' (Body 'box.glb' $boxHash $case.Key $case.Options)).Status -eq $case.Status) "job $($case.Why) rejected with $($case.Status)"
    }
    $crossed = Wait-Job (Request POST '/v1/jobs' (Body 'box.glb' $boxHash 'floor-above-target' @{ target_density_px_cm = 20.0 })).Json.id
    Check ($crossed.state -eq 'failed' -and -not $crossed.ContainsKey('outputs')) 'floor above target fails without outputs'
    $cfJob = Request POST '/v1/jobs' (Body 'sphere.glb' $sphereHash 'charts-floor' @{} 'uv.charts_floor')
    Check ($cfJob.Status -eq 202) 'uv.charts_floor job accepted'
    $cfDone = Wait-Job $cfJob.Json.id
    Check ($cfDone.state -eq 'succeeded' -and @($cfDone.outputs).Count -eq 1 -and $cfDone.outputs[0].sha256 -eq (Sha $composed)) 'uv.charts_floor job publishes the same charted.glb bytes'
    Check ((Comparable (Request GET "/v1/jobs/$($cfJob.Json.id)/report").Json) -ceq (Comparable $cf)) 'uv.charts_floor CLI and job reports are equal'
    Check ($names -contains 'uv.checker') 'registry lists uv.checker'
    $ckJob = Request POST '/v1/jobs' (Body 'uv-tris.glb' $uvTrisHash 'checker' @{ tile_px = 64; cell_px = 8 } 'uv.checker')
    Check ($ckJob.Status -eq 202) 'uv.checker job accepted'
    $ckDone = Wait-Job $ckJob.Json.id
    $ckOutputs = @($ckDone.outputs | Sort-Object { $_.name })
    Check ($ckDone.state -eq 'succeeded' -and $ckOutputs.Count -eq 2 -and $ckOutputs[0].sha256 -eq $t1001.sha256 -and
        $ckOutputs[1].sha256 -eq $t1002.sha256) 'uv.checker job publishes the same PNG bytes'
    Check ((Comparable (Request GET "/v1/jobs/$($ckJob.Json.id)/report").Json) -ceq (Comparable $ck)) 'uv.checker CLI and job reports are equal'
    Write-Output "uv.charts checks passed: $($ctx.Count)"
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
