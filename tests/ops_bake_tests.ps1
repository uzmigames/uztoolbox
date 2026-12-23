param([Parameter(Mandatory = $true)][string]$Exe)
# bake.maps operation family: every selected map is written with its PNG contract, Normal/AO bytes equal
# bake.normal_ao, the unit check refuses a high in other units, CLI and job reports are equal, and nothing is
# published on a failed coverage floor or a cancel. bake.maps_cage: an explicit cage source is recorded with its
# hash, CLI and job agree, and a cage whose topology differs from the low is refused with nothing written.

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$Exe = (Resolve-Path -LiteralPath $Exe).Path
$workRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out/test-work'))
$work = Join-Path $workRoot ([Guid]::NewGuid().ToString('N'))
$ctx = @{ Count = 0; Token = [Guid]::NewGuid().ToString('N') + [Guid]::NewGuid().ToString('N');
    Exe = $Exe; Processes = [Collections.Generic.List[object]]::new();
    Root = (Join-Path $work 'assets'); Store = (Join-Path $work 'store');
    Client = [Net.Http.HttpClient]::new(); Port = 0 }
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
    $record = @{ Process = $process; Out = $process.StandardOutput.ReadToEndAsync(); Err = $process.StandardError.ReadToEndAsync() }
    $ctx.Processes.Add($record)
    return $record
}

function Run-Cli([string[]]$Arguments) {
    $record = Start-Owned $Arguments
    Check ($record.Process.WaitForExit(120000)) "CLI $($Arguments[0..1] -join ' ') finishes"
    return @{ Code = $record.Process.ExitCode; Err = $record.Err.GetAwaiter().GetResult() }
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
    $listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
    $listener.Start()
    try { $ctx.Port = $listener.LocalEndpoint.Port } finally { $listener.Stop() }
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

# GLB with POSITION (metres), optional TEXCOORD_0 (glTF top-left origin) and uint32 indices.
function Write-Glb([string]$Path, [double[]]$Positions, [double[]]$Uvs, [uint32[]]$Indices) {
    $memory = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($memory)
    foreach ($v in $Positions) { $writer.Write([single]$v) }
    foreach ($v in $Uvs) { $writer.Write([single]$v) }
    foreach ($i in $Indices) { $writer.Write([uint32]$i) }
    $bytes = $memory.ToArray()
    $writer.Dispose(); $memory.Dispose()
    $count = $Positions.Count / 3
    $min = [double[]]@([double]::MaxValue, [double]::MaxValue, [double]::MaxValue)
    $max = [double[]]@([double]::MinValue, [double]::MinValue, [double]::MinValue)
    for ($i = 0; $i -lt $Positions.Count; $i++) {
        $value = [double][single]$Positions[$i]
        $min[$i % 3] = [Math]::Min($min[$i % 3], $value); $max[$i % 3] = [Math]::Max($max[$i % 3], $value)
    }
    $pBytes = 12 * $count; $uBytes = 4 * $Uvs.Count; $iBytes = 4 * $Indices.Count
    $attributes = @{ POSITION = 0 }
    $views = @(@{ buffer = 0; byteOffset = 0; byteLength = $pBytes })
    $accessors = @(@{ bufferView = 0; componentType = 5126; count = $count; type = 'VEC3'; min = $min; max = $max })
    if ($Uvs.Count -gt 0) {
        $attributes.TEXCOORD_0 = 1
        $views += @{ buffer = 0; byteOffset = $pBytes; byteLength = $uBytes }
        $accessors += @{ bufferView = 1; componentType = 5126; count = $count; type = 'VEC2' }
    }
    $views += @{ buffer = 0; byteOffset = $pBytes + $uBytes; byteLength = $iBytes }
    $accessors += @{ bufferView = $views.Count - 1; componentType = 5125; count = $Indices.Count; type = 'SCALAR' }
    $doc = @{ asset = @{ version = '2.0' }; scene = 0; scenes = @(@{ nodes = @(0) }); nodes = @(@{ mesh = 0 })
        meshes = @(@{ primitives = @(@{ attributes = $attributes; indices = $accessors.Count - 1; mode = 4 }) })
        buffers = @(@{ byteLength = $bytes.Length }); bufferViews = $views; accessors = $accessors }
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

# Low: two 1 m quads side by side in the XY plane (normal +Z), the left one in UDIM 1001, the right one in 1002.
function Write-Low([string]$Path) {
    $positions = @(0,0,0, 1,0,0, 1,1,0, 0,1,0,  1,0,0, 2,0,0, 2,1,0, 1,1,0)
    $uvs = @(0,1, 1,1, 1,0, 0,0,  1,1, 2,1, 2,0, 1,0)  # glTF v = 1 - v_udim
    return Write-Glb $Path $positions $uvs @(0,1,2, 0,2,3, 4,5,6, 4,6,7)
}

# Cage: the low's quads lifted by Lift metres (same topology); Triangles < 4 keeps only the first triangles (mismatch).
function Write-Cage([string]$Path, [double]$Lift, [int]$Triangles = 4) {
    $positions = @(0,0,0, 1,0,0, 1,1,0, 0,1,0,  1,0,0, 2,0,0, 2,1,0, 1,1,0) | ForEach-Object { $_ }
    for ($i = 2; $i -lt $positions.Count; $i += 3) { $positions[$i] = $Lift }
    $uvs = @(0,1, 1,1, 1,0, 0,0,  1,1, 2,1, 2,0, 1,0)
    $indices = [uint32[]]@(0,1,2, 0,2,3, 4,5,6, 4,6,7)[0..(3 * $Triangles - 1)]
    return Write-Glb $Path ([double[]]$positions) $uvs $indices
}

# High: a 2 x 1 m grid of N x (N/2) cells with a 4 mm bump field, at Scale and lifted by Lift metres.
function Write-High([string]$Path, [int]$N, [double]$Scale = 1.0, [double]$Lift = 0.0) {
    $rows = [int]($N / 2)
    $positions = [Collections.Generic.List[double]]::new()
    for ($y = 0; $y -le $rows; $y++) { for ($x = 0; $x -le $N; $x++) {
        $px = 2.0 * $x / $N; $py = 1.0 * $y / $rows
        $z = 0.004 * [Math]::Sin(8 * [Math]::PI * $px) * [Math]::Sin(4 * [Math]::PI * $py) + $Lift
        $positions.Add($px * $Scale); $positions.Add($py * $Scale); $positions.Add($z * $Scale) } }
    $indices = [Collections.Generic.List[uint32]]::new()
    for ($y = 0; $y -lt $rows; $y++) { for ($x = 0; $x -lt $N; $x++) {
        $a = [uint32]($y * ($N + 1) + $x); $b = $a + 1; $d = [uint32]($a + $N + 1); $c = $d + 1
        foreach ($i in @($a, $b, $c, $a, $c, $d)) { $indices.Add($i) } } }
    return Write-Glb $Path $positions.ToArray() @() $indices.ToArray()
}

# PNG signature, IHDR width/height, bit depth and colour type (0 grey, 2 RGB); no sRGB or gAMA chunk.
function Png-Info([string]$Path) {
    $bytes = [IO.File]::ReadAllBytes($Path)
    $signature = ($bytes[0..7] | ForEach-Object { $_.ToString('x2') }) -join ''
    $be = { param($o) ([uint32]$bytes[$o] -shl 24) -bor ([uint32]$bytes[$o + 1] -shl 16) -bor ([uint32]$bytes[$o + 2] -shl 8) -bor $bytes[$o + 3] }
    $ascii = [Text.Encoding]::ASCII.GetString($bytes)
    return @{ Png = ($signature -eq '89504e470d0a1a0a' -and [Text.Encoding]::ASCII.GetString($bytes, 12, 4) -eq 'IHDR');
        Width = (& $be 16); Height = (& $be 20); Depth = $bytes[24]; Colour = $bytes[25];
        Colourless = (-not $ascii.Contains('sRGB') -and -not $ascii.Contains('gAMA')) }
}

function Hash([string]$Path) { return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant() }

function Comparable($Report) {
    $copy = $Report | ConvertTo-Json -Depth 64 | ConvertFrom-Json -AsHashtable -Depth 64
    foreach ($field in @('source_files', 'high_source_files', 'cage_source_files')) { foreach ($file in $copy[$field]) { $file.path = '' } }
    $copy.summary.seconds = 0
    return ($copy | ConvertTo-Json -Depth 64 -Compress)
}

function Cage-Body([string]$Cage, [string]$CageHash, [string]$Key, $Options, [string]$High = 'high.glb', [string]$HighHash = $ctx.HighHash) {
    return @{ schema_version = 1; operation = 'bake.maps_cage'; operation_version = 1; idempotency_key = $Key;
        timeout_ms = 300000; options = $Options;
        sources = @{ low = @{ input = 'low.glb'; source_sha256 = $ctx.LowHash }; high = @{ input = $High; source_sha256 = $HighHash };
            cage = @{ input = $Cage; source_sha256 = $CageHash } } }
}

function Maps-Body([string]$High, [string]$HighHash, [string]$Key, $Options) {
    return @{ schema_version = 1; operation = 'bake.maps'; operation_version = 1; idempotency_key = $Key;
        timeout_ms = 300000; options = $Options;
        sources = @{ low = @{ input = 'low.glb'; source_sha256 = $ctx.LowHash }; high = @{ input = $High; source_sha256 = $HighHash } } }
}

try {
    [IO.Directory]::CreateDirectory($ctx.Root) | Out-Null
    $low = Join-Path $ctx.Root 'low.glb'
    $high = Join-Path $ctx.Root 'high.glb'
    $ctx.LowHash = Write-Low $low
    $highHash = Write-High $high 64
    $ctx.HighHash = $highHash
    $cage = Join-Path $ctx.Root 'cage.glb'
    $cageHash = Write-Cage $cage 0.006
    $badCage = Join-Path $ctx.Root 'cage-bad.glb'
    $badCageHash = Write-Cage $badCage 0.006 3
    $null = Write-High (Join-Path $ctx.Root 'high-cm.glb') 64 100.0
    $farHash = Write-High (Join-Path $ctx.Root 'far.glb') 64 1.0 1.0
    $heavyHash = Write-High (Join-Path $ctx.Root 'heavy.glb') 320

    # Registry: two sources, outputs, map switches with their defaults.
    $registry = (Start-Owned @('operations'))
    Check ($registry.Process.WaitForExit(20000) -and $registry.Process.ExitCode -eq 0) 'operations lists the registry'
    $entry = @(($registry.Out.GetAwaiter().GetResult() | ConvertFrom-Json -AsHashtable -Depth 64) | Where-Object { $_.name -eq 'bake.maps' })[0]
    Check ($null -ne $entry -and $entry.writes_outputs -and (@($entry.sources) -join ',') -eq 'low,high') 'bake.maps registered with low, high and outputs'
    $props = $entry.parameters_schema.properties
    foreach ($name in @('normal', 'ao', 'world_normal', 'position', 'curvature', 'thickness', 'id')) {
        Check ($props[$name].default -eq $true) "$name defaults to true"
    }
    Check ($props.miss.default -eq $false) 'miss defaults to false'
    Check ($props.noise.default -eq $false) 'noise defaults to false'
    foreach ($name in @('resolution', 'cage_extrusion_m', 'ray_distance_m', 'ao_samples', 'ao_distance_m', 'curvature_radius_m',
            'thickness_samples', 'thickness_max_m', 'thickness_cone_deg', 'padding_px', 'seed', 'threads', 'min_coverage',
            'min_scale_ratio', 'max_scale_ratio', 'averaged_high_normals', 'allow_failed', 'noise_scale_m', 'noise_octaves')) {
        Check ($props.ContainsKey($name)) "parameter $name exposed"
    }

    # CLI: every map, the miss mask included, on both UDIM tiles.
    $flags = @('--resolution', '64', '--ao-samples', '8', '--padding', '2', '--thickness-samples', '4')
    $cliAll = Join-Path $work 'cli-all'
    $run = Run-Cli (@('op', 'bake.maps', '--source', "low=$low", '--source', "high=$high", '--output-dir', $cliAll, '--miss', '--threads', '1') + $flags)
    Check ($run.Code -eq 0) "bake.maps CLI passes ($($run.Err))"
    $cliReport = Get-Content -LiteralPath (Join-Path $cliAll 'report.json') -Raw | ConvertFrom-Json -AsHashtable -Depth 64
    Check ($cliReport.diagnostics_pass -and $cliReport.summary.maps_published) 'report passes and publishes'
    Check (@($cliReport.tiles | ForEach-Object { $_.udim }) -join ',' -eq '1001,1002') 'tiles 1001 and 1002 baked'
    foreach ($tile in $cliReport.tiles) {
        Check ($tile.inside -gt 0 -and $tile.hits -eq $tile.inside -and $tile.misses -eq 0 -and $tile.coverage -eq 1) "tile $($tile.udim) full coverage"
        Check ($tile.normal_deviation_max_deg -gt 1.0 -and $tile.ao_mean -lt 1.0) "tile $($tile.udim) records the bump"
    }
    Check ($cliReport.scale_check.passed -and [Math]::Abs($cliReport.scale_check.high_low_diagonal_ratio - 1.0) -lt 1e-3) 'scale ratio near 1 recorded'
    $expected = @{ Normal = @(16, 2); AO = @(16, 0); WorldNormal = @(16, 2); Position = @(16, 2); Curvature = @(16, 0);
        Thickness = @(16, 0); ID = @(16, 2); Miss = @(8, 0) }
    Check (@($cliReport.files).Count -eq 16) 'sixteen map files listed (8 maps x 2 tiles)'
    foreach ($udim in @(1001, 1002)) {
        foreach ($map in $expected.Keys) {
            $file = Join-Path $cliAll "bake_${udim}_$map.png"
            Check (Test-Path -LiteralPath $file) "$map $udim exists"
            $info = Png-Info $file
            Check ($info.Png -and $info.Width -eq 64 -and $info.Height -eq 64) "$map $udim is a 64 px PNG"
            Check ($info.Depth -eq $expected[$map][0] -and $info.Colour -eq $expected[$map][1]) "$map $udim depth $($expected[$map][0]) colour type $($expected[$map][1])"
            Check $info.Colourless "$map $udim has no sRGB/gAMA chunk"
            Check ($cliReport.files -contains "bake_${udim}_$map.png") "$map $udim listed in the report"
        }
    }
    Check ($cliReport.map_contract.Count -eq 8 -and $cliReport.map_contract.Miss.encoding -match '8-bit') 'map contract names every map'
    Check ($cliReport.bake_contract -eq 'uzasset.bake/1') 'report names bake contract uzasset.bake/1'

    # Normal and AO bytes equal bake.normal_ao with the same settings.
    $cliPair = Join-Path $work 'cli-normal-ao'
    $run = Run-Cli (@('op', 'bake.normal_ao', '--source', "low=$low", '--source', "high=$high", '--output-dir', $cliPair, '--threads', '2',
        '--resolution', '64', '--ao-samples', '8', '--padding', '2'))
    Check ($run.Code -eq 0) 'bake.normal_ao CLI passes'
    foreach ($udim in @(1001, 1002)) { foreach ($map in @('Normal', 'AO')) {
        Check ((Hash (Join-Path $cliAll "bake_${udim}_$map.png")) -eq (Hash (Join-Path $cliPair "bake_${udim}_$map.png"))) "$map $udim equals bake.normal_ao"
    } }

    # bake.maps_cage: registry (cage source, no cage_extrusion_m), explicit cage recorded with its hash.
    $cageEntry = @(($registry.Out.GetAwaiter().GetResult() | ConvertFrom-Json -AsHashtable -Depth 64) | Where-Object { $_.name -eq 'bake.maps_cage' })[0]
    Check ($null -ne $cageEntry -and $cageEntry.writes_outputs -and (@($cageEntry.sources) -join ',') -eq 'low,high,cage') 'bake.maps_cage registered with low, high, cage'
    Check (-not $cageEntry.parameters_schema.properties.ContainsKey('cage_extrusion_m')) 'bake.maps_cage has no cage_extrusion_m'
    Check ($cageEntry.parameters_schema.properties.ContainsKey('ray_distance_m')) 'bake.maps_cage keeps ray_distance_m'
    $cliCage = Join-Path $work 'cli-cage'
    $run = Run-Cli (@('op', 'bake.maps_cage', '--source', "low=$low", '--source', "high=$high", '--source', "cage=$cage",
        '--output-dir', $cliCage, '--miss', '--threads', '1') + $flags)
    Check ($run.Code -eq 0) "bake.maps_cage CLI passes ($($run.Err))"
    $cageReport = Get-Content -LiteralPath (Join-Path $cliCage 'report.json') -Raw | ConvertFrom-Json -AsHashtable -Depth 64
    Check ($cageReport.operation -eq 'bake.maps_cage' -and $cageReport.diagnostics_pass -and $cageReport.summary.maps_published) 'cage report passes and publishes'
    Check ($cageReport.bake_contract -eq 'uzasset.bake/1') 'cage report names bake contract uzasset.bake/1'
    Check ($cageReport.cage.mode -eq 'explicit_mesh' -and $cageReport.cage.triangles -eq 4 -and $cageReport.cage.reversed_texels -eq 0) 'cage mode, triangles and reversed texels recorded'
    Check (@($cageReport.cage_source_files).Count -eq 1 -and $cageReport.cage_source_files[0].sha256 -eq $cageHash) 'cage source hash recorded'
    Check (-not $cageReport.settings.ContainsKey('cage_extrusion_m')) 'cage report has no cage extrusion'
    foreach ($tile in $cageReport.tiles) {
        Check ($tile.hits -eq $tile.inside -and $tile.misses -eq 0 -and $tile.cage_reversed -eq 0) "cage tile $($tile.udim) full coverage, no reversed texel"
    }
    Check (@($cageReport.files).Count -eq 16) 'cage bake writes sixteen maps'
    Check (-not $cliReport.ContainsKey('cage') -and -not $cliReport.ContainsKey('cage_source_files')) 'bake.maps report unchanged (no cage fields)'

    # A cage with another topology is refused before any output exists.
    $cliBadCage = Join-Path $work 'cli-cage-bad'
    $run = Run-Cli (@('op', 'bake.maps_cage', '--source', "low=$low", '--source', "high=$high", '--source', "cage=$badCage",
        '--output-dir', $cliBadCage) + $flags)
    Check ($run.Code -ne 0 -and $run.Code -ne 2 -and $run.Err -match 'cage topology mismatch') 'cage topology mismatch refused'
    Check (-not (Test-Path -LiteralPath $cliBadCage)) 'cage topology mismatch leaves no output directory'

    # The opt-in Noise mask alone: Gray16, no colour chunk, recorded with its scale and octaves.
    $cliNoise = Join-Path $work 'cli-noise'
    $run = Run-Cli (@('op', 'bake.maps', '--source', "low=$low", '--source', "high=$high", '--output-dir', $cliNoise, '--noise',
        '--noise-scale', '0.05', '--noise-octaves', '3', '--no-normal', '--no-ao', '--no-world-normal', '--no-position', '--no-curvature',
        '--no-thickness', '--no-id') + $flags)
    Check ($run.Code -eq 0) "bake.maps --noise passes ($($run.Err))"
    $noiseReport = Get-Content -LiteralPath (Join-Path $cliNoise 'report.json') -Raw | ConvertFrom-Json -AsHashtable -Depth 64
    Check ((@($noiseReport.files) -join ',') -eq 'bake_1001_Noise.png,bake_1002_Noise.png') 'only the Noise maps written'
    Check ($noiseReport.settings.noise_scale_m -eq 0.05 -and $noiseReport.settings.noise_octaves -eq 3 -and
        $noiseReport.map_contract.Noise.encoding -eq 'PNG greyscale 16-bit') 'noise scale, octaves and encoding recorded'
    $info = Png-Info (Join-Path $cliNoise 'bake_1001_Noise.png')
    Check ($info.Depth -eq 16 -and $info.Colour -eq 0 -and $info.Colourless) 'Noise is Gray16 without a colour chunk'

    # CLI switches turn maps off.
    $cliTwo = Join-Path $work 'cli-two'
    $run = Run-Cli (@('op', 'bake.maps', '--source', "low=$low", '--source', "high=$high", '--output-dir', $cliTwo,
        '--no-world-normal', '--no-position', '--no-curvature', '--no-thickness', '--no-id') + $flags)
    Check ($run.Code -eq 0) 'bake.maps with two maps passes'
    Check ((@(Get-ChildItem -LiteralPath $cliTwo -Filter '*.png' | ForEach-Object { $_.Name }) | Sort-Object) -join ',' -eq
        'bake_1001_AO.png,bake_1001_Normal.png,bake_1002_AO.png,bake_1002_Normal.png') 'only Normal and AO written'

    # A high in centimetres fails the unit check before any output exists.
    $cliCm = Join-Path $work 'cli-cm'
    $run = Run-Cli (@('op', 'bake.maps', '--source', "low=$low", '--source', "high=$(Join-Path $ctx.Root 'high-cm.glb')", '--output-dir', $cliCm) + $flags)
    Check ($run.Code -ne 0 -and $run.Code -ne 2 -and $run.Err -match 'unit mismatch') 'x100 high fails with the unit-mismatch error'
    Check (-not (Test-Path -LiteralPath $cliCm)) 'unit mismatch leaves no output directory'

    # A failed coverage floor writes the report only.
    $cliFar = Join-Path $work 'cli-far'
    $run = Run-Cli (@('op', 'bake.maps', '--source', "low=$low", '--source', "high=$(Join-Path $ctx.Root 'far.glb')", '--output-dir', $cliFar, '--miss') + $flags)
    Check ($run.Code -eq 2) 'failed coverage exits 2'
    $farReport = Get-Content -LiteralPath (Join-Path $cliFar 'report.json') -Raw | ConvertFrom-Json -AsHashtable -Depth 64
    Check (-not $farReport.diagnostics_pass -and -not $farReport.summary.maps_published -and @($farReport.files).Count -eq 0) 'failed report publishes no maps'
    Check (@(Get-ChildItem -LiteralPath $cliFar).Count -eq 1) 'failed bake folder holds only its report'
    Check (@($farReport.tiles | Where-Object { $_.misses -eq $_.inside -and -not $_.passed }).Count -eq 2) 'per-tile misses reported'
    $cliForced = Join-Path $work 'cli-forced'
    $run = Run-Cli (@('op', 'bake.maps', '--source', "low=$low", '--source', "high=$(Join-Path $ctx.Root 'far.glb')", '--output-dir', $cliForced,
        '--miss', '--allow-failed') + $flags)
    Check ($run.Code -eq 2 -and (Test-Path -LiteralPath (Join-Path $cliForced 'bake_1001_Miss.png'))) 'allow_failed writes the flagged maps'

    # Job service: same report and bytes as the CLI; failures and cancels publish nothing.
    $server = Start-Service
    $options = @{ resolution = 64; ao_samples = 8; padding_px = 2; thickness_samples = 4; miss = $true; threads = 2 }
    $id = (Request POST '/v1/jobs' (Maps-Body 'high.glb' $highHash 'maps' $options)).Json.id
    $done = Wait-Job $id
    Check ($done.state -eq 'succeeded' -and @($done.outputs).Count -eq 16) 'bake.maps job publishes sixteen maps'
    $jobReport = (Request GET "/v1/jobs/$id/report").Json
    Check ((Comparable $jobReport) -ceq (Comparable $cliReport)) 'CLI and job reports are equal (thread count differs)'
    foreach ($output in $done.outputs) {
        $file = Join-Path $ctx.Store "jobs/$id/outputs/$($output.name)"
        Check ((Hash $file) -eq $output.sha256 -and $output.sha256 -eq (Hash (Join-Path $cliAll $output.name))) "job $($output.name) equals receipt and CLI"
    }
    $cageId = (Request POST '/v1/jobs' (Cage-Body 'cage.glb' $cageHash 'maps-cage' $options)).Json.id
    $cageDone = Wait-Job $cageId
    Check ($cageDone.state -eq 'succeeded' -and @($cageDone.outputs).Count -eq 16) 'bake.maps_cage job publishes sixteen maps'
    $cageJobReport = (Request GET "/v1/jobs/$cageId/report").Json
    Check ((Comparable $cageJobReport) -ceq (Comparable $cageReport)) 'bake.maps_cage CLI and job reports are equal'
    foreach ($output in $cageDone.outputs) {
        $file = Join-Path $ctx.Store "jobs/$cageId/outputs/$($output.name)"
        Check ((Hash $file) -eq $output.sha256 -and $output.sha256 -eq (Hash (Join-Path $cliCage $output.name))) "cage job $($output.name) equals receipt and CLI"
    }
    $badCageId = (Request POST '/v1/jobs' (Cage-Body 'cage-bad.glb' $badCageHash 'maps-cage-bad' $options)).Json.id
    $badCageDone = Wait-Job $badCageId
    Check ($badCageDone.state -eq 'failed' -and -not $badCageDone.ContainsKey('outputs')) 'cage topology mismatch job fails without outputs'
    Check (-not (Test-Path -LiteralPath (Join-Path $ctx.Store "jobs/$badCageId/outputs"))) 'cage topology mismatch job has no output folder'
    Check ((Request POST '/v1/jobs' (Cage-Body 'cage.glb' $cageHash 'maps-cage-extrusion' @{ cage_extrusion_m = 0.006 })).Status -in @(400, 422)) 'cage_extrusion_m rejected on bake.maps_cage'

    $farId = (Request POST '/v1/jobs' (Maps-Body 'far.glb' $farHash 'maps-far' $options)).Json.id
    $farDone = Wait-Job $farId
    Check ($farDone.state -eq 'succeeded' -and @($farDone.outputs).Count -eq 0) 'failed-coverage job publishes no maps'
    Check (-not (Test-Path -LiteralPath (Join-Path $ctx.Store "jobs/$farId/outputs"))) 'failed-coverage job has no output folder'
    Check (-not (Request GET "/v1/jobs/$farId/report").Json.diagnostics_pass) 'failed-coverage job report fails diagnostics'
    Check ((Request POST '/v1/jobs' (Maps-Body 'high.glb' $highHash 'maps-none' @{ normal = $false; ao = $false; world_normal = $false;
        position = $false; curvature = $false; thickness = $false; id = $false })).Status -eq 202) 'empty map selection accepted for the worker'
    Check ((Request POST '/v1/jobs' (Maps-Body 'high.glb' $highHash 'maps-cone' @{ thickness_cone_deg = 90 })).Status -eq 422) 'cone out of range rejected'
    Check ((Request POST '/v1/jobs' (Maps-Body 'high.glb' $highHash 'maps-type' @{ normal = 1 })).Status -eq 400) 'non-boolean map switch rejected'

    $heavyId = (Request POST '/v1/jobs' (Maps-Body 'heavy.glb' $heavyHash 'maps-cancel' @{ resolution = 4096; ao_samples = 4096 })).Json.id
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $worker = $null
    while ($null -eq $worker -and $timer.Elapsed.TotalSeconds -lt 20) {
        $receipt = (Request GET "/v1/jobs/$heavyId").Json
        if ($receipt.state -eq 'running' -and $receipt.ContainsKey('worker_pid')) { $worker = [int]$receipt.worker_pid }
        elseif ($receipt.state -in @('succeeded', 'failed', 'cancelled')) { throw 'Heavy bake ended before worker observation' }
        else { Start-Sleep -Milliseconds 10 }
    }
    Check ($null -ne $worker) 'heavy bake.maps worker observed'
    Check ((Request POST "/v1/jobs/$heavyId/cancel").Status -eq 200) 'bake.maps cancel accepted'
    $cancelled = Wait-Job $heavyId
    Check ($cancelled.state -eq 'cancelled' -and -not $cancelled.ContainsKey('outputs')) 'cancelled bake.maps has no outputs'
    foreach ($leaf in @('outputs', 'staging', 'report.json')) {
        Check (-not (Test-Path -LiteralPath (Join-Path $ctx.Store "jobs/$heavyId/$leaf"))) "cancelled bake.maps leaves no $leaf"
    }
    # bake.maps_cage cancel: the same guarantees with the cage source.
    $heavyCageId = (Request POST '/v1/jobs' (Cage-Body 'cage.glb' $cageHash 'maps-cage-cancel' @{ resolution = 4096; ao_samples = 4096 } 'heavy.glb' $heavyHash)).Json.id
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $worker = $null
    while ($null -eq $worker -and $timer.Elapsed.TotalSeconds -lt 20) {
        $receipt = (Request GET "/v1/jobs/$heavyCageId").Json
        if ($receipt.state -eq 'running' -and $receipt.ContainsKey('worker_pid')) { $worker = [int]$receipt.worker_pid }
        elseif ($receipt.state -in @('succeeded', 'failed', 'cancelled')) { throw 'Heavy cage bake ended before worker observation' }
        else { Start-Sleep -Milliseconds 10 }
    }
    Check ($null -ne $worker) 'heavy bake.maps_cage worker observed'
    Check ((Request POST "/v1/jobs/$heavyCageId/cancel").Status -eq 200) 'bake.maps_cage cancel accepted'
    $cancelledCage = Wait-Job $heavyCageId
    Check ($cancelledCage.state -eq 'cancelled' -and -not $cancelledCage.ContainsKey('outputs')) 'cancelled bake.maps_cage has no outputs'
    foreach ($leaf in @('outputs', 'staging', 'report.json')) {
        Check (-not (Test-Path -LiteralPath (Join-Path $ctx.Store "jobs/$heavyCageId/$leaf"))) "cancelled bake.maps_cage leaves no $leaf"
    }
    $noneDone = Wait-Job (Request POST '/v1/jobs' (Maps-Body 'high.glb' $highHash 'maps-none' @{ normal = $false; ao = $false;
        world_normal = $false; position = $false; curvature = $false; thickness = $false; id = $false })).Json.id
    Check ($noneDone.state -eq 'failed' -and -not $noneDone.ContainsKey('outputs')) 'empty map selection fails without outputs'
    Check ((Hash $low) -eq $ctx.LowHash -and (Hash $high) -eq $highHash -and (Hash $cage) -eq $cageHash) 'sources preserved'
    Write-Output "bake.maps checks passed: $($ctx.Count)"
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
