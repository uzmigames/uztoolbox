param([Parameter(Mandatory = $true)][string]$Exe)
# Export operation family through the generic 'op' CLI and the HTTP job service: export.skinned_glb on a generated
# two-bone tube weighted by rig.weights, in glTF Y-up and Blender Z-up, with the reimport verification in the report
# and the published SKM_ file read back; refusals for a frame mismatch, foreign weights, tangents without UVs and an
# existing output directory. export.textured_glb on the same tube with a uzasset.material-manifest/1 (RGB base colour,
# 16-bit normal, ORM): image and binding hashes, the glTF material layout, CLI and job report equality, and refusals
# (path escape, missing image, wrong channel layout, non-PNG, existing output) that write nothing.
# export.skinned_textured_glb on the same tube, weights and manifest: one SKM_ file passing both verifications,
# source and image hashes, changed-image provenance, CLI and job equality, and refusals (another mesh's weights,
# no UVs, domain-count mismatch, existing output) that write nothing and change no source.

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

# The JSON chunk of a GLB.
function Read-GlbJson([string]$Path) {
    $bytes = [IO.File]::ReadAllBytes($Path)
    if ([BitConverter]::ToUInt32($bytes, 0) -ne 0x46546C67 -or [BitConverter]::ToUInt32($bytes, 16) -ne 0x4E4F534A) { throw "Not a GLB: $Path" }
    $length = [BitConverter]::ToUInt32($bytes, 12)
    return [Text.Encoding]::UTF8.GetString($bytes, 20, $length) | ConvertFrom-Json -AsHashtable -Depth 64
}

# Open tube along +Y from 0 to 1 m, radius 0.1 m: 21 rings every 5 cm, 12 segments, outward winding; TEXCOORD_0
# (u around, v along) unless -NoUv; the mesh node is named $Name (none when empty).
function Write-Tube([string]$Path, [string]$Name, [switch]$NoUv) {
    $rings = 21; $segments = 12; $radius = 0.1
    $memory = [IO.MemoryStream]::new()
    $writer = [IO.BinaryWriter]::new($memory)
    for ($r = 0; $r -lt $rings; $r++) { for ($s = 0; $s -lt $segments; $s++) {
        $angle = 2.0 * [Math]::PI * $s / $segments
        $writer.Write([single]($radius * [Math]::Cos($angle))); $writer.Write([single]($r * 0.05))
        $writer.Write([single]($radius * [Math]::Sin($angle))) } }
    $count = $rings * $segments
    $positions = 12 * $count
    $uvBytes = 0
    if (-not $NoUv) {
        for ($r = 0; $r -lt $rings; $r++) { for ($s = 0; $s -lt $segments; $s++) {
            $writer.Write([single]($s / $segments)); $writer.Write([single](1.0 - $r / ($rings - 1))) } }
        $uvBytes = 8 * $count
    }
    $indexCount = 0
    for ($r = 0; $r -lt $rings - 1; $r++) { for ($s = 0; $s -lt $segments; $s++) {
        $a = [uint32]($r * $segments + $s); $b = [uint32]($r * $segments + ($s + 1) % $segments)
        $c = [uint32]($b + $segments); $d = [uint32]($a + $segments)
        foreach ($i in @($a, $c, $b, $a, $d, $c)) { $writer.Write([uint32]$i) }
        $indexCount += 6 } }
    $bytes = $memory.ToArray()
    $writer.Dispose(); $memory.Dispose()
    $attributes = @{ POSITION = 0 }
    $views = @(@{ buffer = 0; byteOffset = 0; byteLength = $positions })
    $accessors = @(@{ bufferView = 0; componentType = 5126; count = $count; type = 'VEC3'; min = @(-$radius, 0, -$radius); max = @($radius, 1, $radius) })
    if (-not $NoUv) {
        $views += @{ buffer = 0; byteOffset = $positions; byteLength = $uvBytes }
        $accessors += @{ bufferView = 1; componentType = 5126; count = $count; type = 'VEC2' }
        $attributes.TEXCOORD_0 = 1
    }
    $views += @{ buffer = 0; byteOffset = $positions + $uvBytes; byteLength = 4 * $indexCount }
    $accessors += @{ bufferView = $views.Count - 1; componentType = 5125; count = $indexCount; type = 'SCALAR' }
    $node = @{ mesh = 0 }
    if ($Name) { $node.name = $Name }
    $doc = @{
        asset = @{ version = '2.0' }; scene = 0; scenes = @(@{ nodes = @(0) }); nodes = @($node)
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
}

# A bone along the up axis with an identity bind rotation: +Y for glTF Y-up, +Z for Blender Z-up.
function Bone([string]$Name, [int]$Parent, [double]$Head, [double]$Tail, [switch]$ZUp) {
    if ($ZUp) {
        return [ordered]@{ name = $Name; parent = $Parent; head = @(0, 0, $Head); tail = @(0, 0, $Tail);
            bind = @(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, $Head, 0, 0, 0, 1); deform = $true }
    }
    return [ordered]@{ name = $Name; parent = $Parent; head = @(0, $Head, 0); tail = @(0, $Tail, 0);
        bind = @(1, 0, 0, 0, 0, 1, 0, $Head, 0, 0, 1, 0, 0, 0, 0, 1); deform = $true }
}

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

# Weights for a mesh and skeleton through rig.weights, copied into the asset root under $Name.
function Weights([string]$Mesh, [string]$Skeleton, [string]$Name, [string[]]$Extra = @()) {
    $dir = Join-Path $work "weights-$Name"
    Check ((Op 'rig.weights' @{ mesh = $Mesh; skeleton = $Skeleton } (@('--output-dir', $dir, '--seed-radius', '0.15', '--blend-width', '0.1') + $Extra)) -eq 0) "rig.weights for $Name"
    $null = Copy-Item -LiteralPath (Join-Path $dir 'weights.json') -Destination (Join-Path $ctx.Root $Name)
}

function Crc32([byte[]]$Bytes) {
    [int64]$crc = 4294967295
    foreach ($b in $Bytes) {
        $crc = $crc -bxor $b
        for ($k = 0; $k -lt 8; $k++) {
            if ($crc -band 1) { $crc = ($crc -shr 1) -bxor 3988292384 } else { $crc = $crc -shr 1 }
        }
    }
    return [uint32]($crc -bxor 4294967295)
}

function Be32([Collections.Generic.List[byte]]$Out, [uint32]$Value) {
    foreach ($shift in 24, 16, 8, 0) { $Out.Add([byte](($Value -shr $shift) -band 0xFF)) }
}

function Add-Chunk([Collections.Generic.List[byte]]$Png, [string]$Type, [byte[]]$Data) {
    Be32 $Png ([uint32]$Data.Length)
    $body = [Collections.Generic.List[byte]]::new()
    $body.AddRange([Text.Encoding]::ASCII.GetBytes($Type))
    $body.AddRange($Data)
    $Png.AddRange($body)
    Be32 $Png (Crc32 $body.ToArray())
}

# A real PNG (one stored deflate block): $ColorType 0 grey, 2 RGB, 6 RGBA; $Depth 8 or 16; bytes from $Seed.
function Write-Png([string]$Path, [int]$Width, [int]$Height, [int]$ColorType, [int]$Depth, [int]$Seed) {
    $channels = @{ 0 = 1; 2 = 3; 6 = 4 }[$ColorType]
    $raw = [Collections.Generic.List[byte]]::new()
    for ($y = 0; $y -lt $Height; $y++) {
        $raw.Add(0)
        for ($i = 0; $i -lt $Width * $channels * $Depth / 8; $i++) { $raw.Add([byte](($Seed + $y * 7 + $i) % 256)) }
    }
    $z = [Collections.Generic.List[byte]]::new()
    $z.AddRange([byte[]](0x78, 0x01, 0x01))
    $n = $raw.Count
    $z.AddRange([byte[]](($n -band 0xFF), ($n -shr 8), ((-bnot $n) -band 0xFF), (((-bnot $n) -shr 8) -band 0xFF)))
    $z.AddRange($raw)
    [uint32]$a = 1; [uint32]$b = 0
    foreach ($c in $raw) { $a = ($a + $c) % 65521; $b = ($b + $a) % 65521 }
    Be32 $z ([uint32](($b -shl 16) -bor $a))
    $png = [Collections.Generic.List[byte]]::new()
    $png.AddRange([byte[]](0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A))
    $ihdr = [Collections.Generic.List[byte]]::new()
    Be32 $ihdr ([uint32]$Width); Be32 $ihdr ([uint32]$Height)
    $ihdr.AddRange([byte[]]($Depth, $ColorType, 0, 0, 0))
    Add-Chunk $png 'IHDR' $ihdr.ToArray()
    Add-Chunk $png 'IDAT' $z.ToArray()
    Add-Chunk $png 'IEND' ([byte[]]@())
    [IO.File]::WriteAllBytes($Path, $png.ToArray())
}

function Manifest([string]$Name, $Material) {
    return Write-Json $Name ([ordered]@{ schema = 'uzasset.material-manifest/1'; materials = @($Material) })
}

function Material([hashtable]$Override = @{}) {
    $m = [ordered]@{ domain = 0; name = 'MI_Tube'; base_color = 'tex/T_Tube_BC.png'; normal = 'tex\T_Tube_N.png';
        orm = 'tex/T_Tube_ORM.png'; base_color_factor = @(1, 0.5, 0.25, 1); metallic_factor = 0; roughness_factor = 0.75;
        alpha_mode = 'OPAQUE'; double_sided = $false }
    foreach ($key in $Override.Keys) { $m[$key] = $Override[$key] }
    return $m
}

function Node($Gltf, [string]$Name) { return @($Gltf.nodes | Where-Object { $_.ContainsKey('name') -and $_.name -eq $Name })[0] }

try {
    [IO.Directory]::CreateDirectory($ctx.Root) | Out-Null
    Write-Tube (Join-Path $ctx.Root 'tube.glb') 'Tube'
    Write-Tube (Join-Path $ctx.Root 'plain.glb') 'SM_Plain' -NoUv
    Write-Tube (Join-Path $ctx.Root 'unnamed.glb') ''
    $null = Write-Json 'skeleton.json' ([ordered]@{ schema = 'uzasset.skeleton/1'; units = 'm'; bones = @(
        (Bone 'lower' -1 0.0 0.5), (Bone 'upper' 0 0.5 1.0)) })
    $null = Write-Json 'skeleton-zup.json' ([ordered]@{ schema = 'uzasset.skeleton/1'; units = 'm'; bones = @(
        (Bone 'lower' -1 0.0 0.5 -ZUp), (Bone 'upper' 0 0.5 1.0 -ZUp)) })
    Weights 'tube.glb' 'skeleton.json' 'weights.json'
    Weights 'tube.glb' 'skeleton-zup.json' 'weights-zup.json' @('--z-up')
    Weights 'plain.glb' 'skeleton.json' 'weights-plain.json'
    $sources = @{ mesh = 'tube.glb'; skeleton = 'skeleton.json'; weights = 'weights.json' }

    # Y-up with tangents: published SKM_Tube.glb, verification in the report, skin and joints in the file.
    $yDir = Join-Path $work 'export-y'
    Check ((Op 'export.skinned_glb' $sources @('--output-dir', $yDir, '--tangents')) -eq 0) 'export.skinned_glb passes'
    $y = Read-Json (Join-Path $yDir 'report.json')
    $yGlb = Join-Path $yDir 'SKM_Tube.glb'
    Check ((Test-Path -LiteralPath $yGlb) -and (@($y.files) -join ',') -eq 'SKM_Tube.glb') 'SKM_Tube.glb published'
    Check ($y.diagnostics_pass -and $y.verification.ok -and @($y.verification.mismatches).Count -eq 0) 'reimport verification ok'
    Check ($y.verification.max_inverse_bind_error -le 1e-5 -and $y.verification.max_rest_skin_error_m -le 1e-5 -and
        $y.verification.max_weight_sum_error -le 1e-6 -and $y.verification.corners -eq 1440) "verification errors within tolerance ($($y.verification.max_inverse_bind_error), $($y.verification.max_rest_skin_error_m))"
    Check ($y.summary.joints -eq 2 -and $y.summary.influence_sets -eq 1 -and $y.summary.joint_component -eq 'uint8' -and
        $y.summary.skin -eq 'SK_Tube' -and $y.summary.tangents -eq 'MikkTSpace') 'summary names the skin and layout'
    Check ($y.glb_sha256 -eq (Hash $yGlb)) 'report names the GLB hash'
    $gltf = Read-GlbJson $yGlb
    $attributes = $gltf.meshes[0].primitives[0].attributes
    Check ($attributes.ContainsKey('JOINTS_0') -and $attributes.ContainsKey('WEIGHTS_0') -and $attributes.ContainsKey('TANGENT') -and
        $attributes.ContainsKey('NORMAL') -and $attributes.ContainsKey('TEXCOORD_0')) 'skinned attributes written'
    Check ($gltf.skins.Count -eq 1 -and @($gltf.skins[0].joints).Count -eq 2 -and $gltf.nodes[0].skin -eq 0 -and
        $gltf.nodes[0].name -eq 'SKM_Tube') 'mesh node skinned by one skin'
    $upper = Node $gltf 'upper'
    Check ($null -ne $upper -and [Math]::Abs($upper.translation[1] - 0.5) -lt 1e-6 -and [Math]::Abs($upper.translation[0]) -lt 1e-6 -and
        [Math]::Abs($upper.translation[2]) -lt 1e-6) 'upper joint 0.5 m above lower'
    Check (@((Node $gltf 'lower').children) -contains $gltf.skins[0].joints[1]) 'upper is a child of lower'

    # Z-up: the same file geometry and joint layout in glTF Y-up.
    $zDir = Join-Path $work 'export-z'
    Check ((Op 'export.skinned_glb' @{ mesh = 'tube.glb'; skeleton = 'skeleton-zup.json'; weights = 'weights-zup.json' } @('--output-dir', $zDir, '--z-up')) -eq 0) 'Z-up export passes'
    $z = Read-Json (Join-Path $zDir 'report.json')
    Check ($z.verification.ok -and $z.coordinate_contract.source_frame -eq 'blender_z_up') 'Z-up verification ok'
    $zGltf = Read-GlbJson (Join-Path $zDir 'SKM_Tube.glb')
    $zUpper = Node $zGltf 'upper'
    Check ([Math]::Abs($zUpper.translation[1] - 0.5) -lt 1e-6 -and [Math]::Abs($zUpper.translation[2]) -lt 1e-6) 'Z-up joint converted to +Y'
    $position = $zGltf.accessors[$zGltf.meshes[0].primitives[0].attributes.POSITION]
    Check ([Math]::Abs($position.max[1] - 1) -lt 1e-6 -and [Math]::Abs($position.min[1]) -lt 1e-6 -and
        [Math]::Abs($position.max[2] - 0.1) -lt 1e-6) 'Z-up positions back in Y-up'

    # Refusals write nothing.
    Check ((Op 'export.skinned_glb' $sources @('--output-dir', (Join-Path $work 'refuse-frame'), '--z-up')) -eq 1) 'frame mismatch refused'
    Check ((Op 'export.skinned_glb' @{ mesh = 'plain.glb'; skeleton = 'skeleton.json'; weights = 'weights.json' } @('--output-dir', (Join-Path $work 'refuse-mesh'))) -eq 1) 'weights of another mesh refused'
    Check ((Op 'export.skinned_glb' @{ mesh = 'plain.glb'; skeleton = 'skeleton.json'; weights = 'weights-plain.json' } @('--output-dir', (Join-Path $work 'refuse-uv'), '--tangents')) -eq 1) 'tangents without UVs refused'
    Check ((Op 'export.skinned_glb' $sources @('--output-dir', $yDir)) -eq 1) 'existing output directory refused'
    foreach ($name in @('refuse-frame', 'refuse-mesh', 'refuse-uv')) { Check (-not (Test-Path -LiteralPath (Join-Path $work $name))) "$name wrote nothing" }
    # Weights bind to the hash of one self-contained file: the tube as a .gltf with an external .bin is refused, even
    # when the weights name the .gltf's hash and only the .bin changed (vertex 0 x 0.1 -> 0.05; same bytes and count).
    $glb = [IO.File]::ReadAllBytes((Join-Path $ctx.Root 'tube.glb'))
    $jsonLength = [BitConverter]::ToInt32($glb, 12)
    $gltf = [Text.Encoding]::UTF8.GetString($glb, 20, $jsonLength).TrimEnd() | ConvertFrom-Json
    $binLength = [BitConverter]::ToInt32($glb, 20 + $jsonLength)
    $bin = [byte[]]::new($binLength); [Array]::Copy($glb, 28 + $jsonLength, $bin, 0, $binLength)
    $gltf.buffers[0] | Add-Member -NotePropertyName uri -NotePropertyValue 'tube.bin'
    [IO.File]::WriteAllText((Join-Path $ctx.Root 'tube.gltf'), ($gltf | ConvertTo-Json -Depth 20 -Compress))
    Check ([BitConverter]::ToSingle($bin, 0) -eq [single]0.1) 'vertex 0 x is 0.1 in the external buffer'
    [BitConverter]::GetBytes([single]0.05).CopyTo($bin, 0)
    [IO.File]::WriteAllBytes((Join-Path $ctx.Root 'tube.bin'), $bin)
    $gltfWeights = Read-Json (Join-Path $ctx.Root 'weights.json')
    $gltfWeights.mesh_sha256 = Hash (Join-Path $ctx.Root 'tube.gltf')
    $null = Write-Json 'weights-gltf.json' $gltfWeights
    $gltfDir = Join-Path $work 'refuse-gltf'
    Check ((Op 'export.skinned_glb' @{ mesh = 'tube.gltf'; skeleton = 'skeleton.json'; weights = 'weights-gltf.json' } @('--output-dir', $gltfDir)) -eq 1 -and
        $ctx.LastErr -match 'self-contained mesh') 'external-buffer mesh refused for its identity'
    Check (-not (Test-Path -LiteralPath $gltfDir)) 'refused external-buffer export wrote no output directory, GLB or report'
    $plainDir = Join-Path $work 'export-plain'
    Check ((Op 'export.skinned_glb' @{ mesh = 'plain.glb'; skeleton = 'skeleton.json'; weights = 'weights-plain.json' } @('--output-dir', $plainDir, '--flat-normals')) -eq 0) 'flat normals without UVs pass'
    $plain = Read-Json (Join-Path $plainDir 'report.json')
    Check ($plain.summary.normals -eq 'flat' -and (@($plain.files) -join ',') -eq 'SKM_Plain.glb') 'flat normals reported; SM_ prefix not repeated'
    Check ((Op 'export.skinned_glb' @{ mesh = 'unnamed.glb'; skeleton = 'skeleton.json'; weights = 'weights.json' } @('--output-dir', (Join-Path $work 'refuse-name'))) -eq 1 -and
        $ctx.LastErr -match 'names no mesh node') 'unnamed mesh source refused'

    # export.textured_glb: images and bindings hashed, ORM as metallicRoughness and occlusion, TANGENT with the normal map.
    $tex = Join-Path $ctx.Root 'tex'
    [IO.Directory]::CreateDirectory($tex) | Out-Null
    Write-Png (Join-Path $tex 'T_Tube_BC.png') 8 4 2 8 10
    Write-Png (Join-Path $tex 'T_Tube_N.png') 8 4 2 16 20
    Write-Png (Join-Path $tex 'T_Tube_ORM.png') 8 4 2 8 30
    Write-Png (Join-Path $tex 'T_Grey.png') 4 4 0 8 40
    $trailing = [Collections.Generic.List[byte]]::new([IO.File]::ReadAllBytes((Join-Path $tex 'T_Tube_ORM.png')))
    $trailing.AddRange([Text.Encoding]::ASCII.GetBytes('garbage after IEND'))
    [IO.File]::WriteAllBytes((Join-Path $tex 'T_Trailing.png'), $trailing.ToArray())
    [IO.File]::WriteAllText((Join-Path $tex 'T_Fake.png'), 'not a png, but long enough to be read as one by the size check')
    $null = Manifest 'materials.json' (Material)
    $tSources = @{ mesh = 'tube.glb'; manifest = 'materials.json' }
    $tDir = Join-Path $work 'export-textured'
    Check ((Op 'export.textured_glb' $tSources @('--output-dir', $tDir)) -eq 0) 'export.textured_glb passes'
    $t = Read-Json (Join-Path $tDir 'report.json')
    $tGlb = Join-Path $tDir 'SM_Tube.glb'
    # --preserve-normals: a GLB that carries normals is re-exported with exactly those normals (verified in the written
    # file); a source without normals, and flat plus preserve, are refused with nothing written.
    $flatDir = Join-Path $work 'export-flat'
    Check ((Op 'export.textured_glb' $tSources @('--output-dir', $flatDir, '--flat-normals')) -eq 0) 'flat-normal textured export passes'
    Check ((Hash (Join-Path $flatDir 'SM_Tube.glb')) -ne (Hash $tGlb)) 'flat and smooth exports differ, so the normals are observable'
    Copy-Item -LiteralPath (Join-Path $flatDir 'SM_Tube.glb') -Destination (Join-Path $ctx.Root 'flat-tube.glb')
    $flatSourceHash = Hash (Join-Path $ctx.Root 'flat-tube.glb')
    $pDir = Join-Path $work 'export-preserved'
    Check ((Op 'export.textured_glb' @{ mesh = 'flat-tube.glb'; manifest = 'materials.json' } @('--output-dir', $pDir, '--preserve-normals')) -eq 0) 'preserve-normals export of a GLB with normals passes'
    $pr = Read-Json (Join-Path $pDir 'report.json')
    Check ($pr.options.normals -eq 'authored' -and $pr.verification.attributes.ok -and $pr.verification.attributes.corners -gt 0) "authored normals verified exactly in the written file ($($pr.verification.attributes | ConvertTo-Json -Compress))"
    # Bytes may differ in the last float32 bit (authored normals are renormalized); the exact verifier above is the
    # proof. The same source exported with generated smooth normals must differ, so the option is observable.
    $sDir = Join-Path $work 'export-flat-source-smooth'
    Check ((Op 'export.textured_glb' @{ mesh = 'flat-tube.glb'; manifest = 'materials.json' } @('--output-dir', $sDir)) -eq 0) 'smooth export of the authored-normal source passes'
    Check ((Hash (Join-Path $sDir 'SM_Tube.glb')) -ne (Hash (Join-Path $pDir 'SM_Tube.glb'))) 'generated smooth normals differ from the preserved authored ones'
    Check (@($pr.limitations | Where-Object { $_ -match 'authored per-corner normal' }).Count -eq 1) 'the report states authored normals'
    Check ((Hash (Join-Path $ctx.Root 'flat-tube.glb')) -eq $flatSourceHash) 'the authored-normal source is unchanged'
    $noNormals = Join-Path $work 'refuse-no-normals'
    Check ((Op 'export.textured_glb' $tSources @('--output-dir', $noNormals, '--preserve-normals')) -eq 1 -and $ctx.LastErr -match 'NORMAL|normal') "preserve-normals refuses a source without normals ($($ctx.LastErr.Trim()))"
    Check (-not (Test-Path -LiteralPath $noNormals)) 'nothing written for a source without normals'
    $both = Join-Path $work 'refuse-flat-preserve'
    Check ((Op 'export.textured_glb' @{ mesh = 'flat-tube.glb'; manifest = 'materials.json' } @('--output-dir', $both, '--flat-normals', '--preserve-normals')) -eq 1 -and $ctx.LastErr -match 'exclusive') 'flat and preserve normals together are refused'
    Check (-not (Test-Path -LiteralPath $both)) 'nothing written for flat plus preserve'
    Check ((Test-Path -LiteralPath $tGlb) -and (@($t.files) -join ',') -eq 'SM_Tube.glb' -and $t.glb_sha256 -eq (Hash $tGlb)) 'SM_Tube.glb published and hashed'
    Check ($t.diagnostics_pass -and $t.verification.ok -and $t.verification.geometry_round_trip -and $t.sources_preserved) 'textured verification ok, sources preserved'
    $pngs = @{ base_color = 'T_Tube_BC.png'; normal = 'T_Tube_N.png'; orm = 'T_Tube_ORM.png'; occlusion = 'T_Tube_ORM.png' }
    Check (@($t.images).Count -eq 3) 'three images in the report'
    foreach ($image in $t.images) {
        Check ($image.sha256 -eq (Hash (Join-Path $ctx.Root $image.path))) "image $($image.role) hash equals its PNG"
    }
    Check ((@($t.images | Where-Object { $_.role -eq 'normal' })[0].bit_depth -eq 16) -and
        (@($t.images | Where-Object { $_.role -eq 'base_color' })[0].color_space -eq 'sRGB')) '16-bit normal accepted; base colour sRGB'
    Check (@($t.bindings).Count -eq 4) 'four bindings: base, normal, orm, occlusion'
    foreach ($binding in $t.bindings) {
        Check ($binding.sha256 -eq (Hash (Join-Path $tex $pngs[$binding.role])) -and $binding.mime_type -eq 'image/png') "binding $($binding.role) image hash equals its PNG"
    }
    $tGltf = Read-GlbJson $tGlb
    $mat = $tGltf.materials[0]
    Check ($mat.name -eq 'MI_Tube' -and $mat.alphaMode -eq 'OPAQUE' -and -not $mat.doubleSided -and
        $mat.occlusionTexture.index -eq $mat.pbrMetallicRoughness.metallicRoughnessTexture.index -and
        $mat.pbrMetallicRoughness.roughnessFactor -eq 0.75 -and $mat.pbrMetallicRoughness.baseColorFactor[2] -eq 0.25) 'glTF material layout'
    Check (@($tGltf.images).Count -eq 3 -and @($tGltf.images | Where-Object { $_.mimeType -ne 'image/png' }).Count -eq 0) 'embedded PNG images'
    Check ($tGltf.meshes[0].primitives[0].attributes.ContainsKey('TANGENT') -and $tGltf.nodes[0].name -eq 'SM_Tube') 'TANGENT written; SM_ node'

    # A double-sided, alpha-masked card material (RGBA base colour only) passes; refusals write nothing.
    Write-Png (Join-Path $tex 'T_Card_BC.png') 4 8 6 8 50
    $null = Manifest 'card.json' (Material @{ base_color = 'tex/T_Card_BC.png'; alpha_mode = 'MASK'; alpha_cutoff = 0.25; double_sided = $true })
    $cDir = Join-Path $work 'export-card'
    Check ((Op 'export.textured_glb' @{ mesh = 'tube.glb'; manifest = 'card.json' } @('--output-dir', $cDir)) -eq 0) 'MASK double-sided card passes'
    $card = (Read-GlbJson (Join-Path $cDir 'SM_Tube.glb')).materials[0]
    Check ($card.alphaMode -eq 'MASK' -and $card.alphaCutoff -eq 0.25 -and $card.doubleSided) 'card alpha and doubleSided written'
    $refusals = [ordered]@{
        'escape' = (Material @{ orm = '../outside.png' }); 'missing' = (Material @{ orm = 'tex/T_None.png' });
        'grey' = (Material @{ base_color = 'tex/T_Grey.png' }); 'fake' = (Material @{ orm = 'tex/T_Fake.png' });
        'mask-rgb' = (Material @{ alpha_mode = 'MASK' }); 'not-png' = (Material @{ orm = 'tex/T_Tube_ORM.jpg' });
        'trailing' = (Material @{ orm = 'tex/T_Trailing.png' }) }
    foreach ($name in $refusals.Keys) {
        $null = Manifest "refuse-$name.json" $refusals[$name]
        $dir = Join-Path $work "refuse-textured-$name"
        Check ((Op 'export.textured_glb' @{ mesh = 'tube.glb'; manifest = "refuse-$name.json" } @('--output-dir', $dir)) -eq 1) "textured $name refused"
        Check (-not (Test-Path -LiteralPath $dir)) "textured $name wrote nothing"
    }
    # A mesh without UVs: base colour only and ORM only are refused (any bound texture needs TEXCOORD_0).
    $noUv = [ordered]@{ 'bc' = (Material @{ normal = $null; orm = $null }); 'orm' = (Material @{ normal = $null; base_color = $null }) }
    foreach ($name in $noUv.Keys) {
        $m = $noUv[$name]
        foreach ($key in @($m.Keys)) { if ($null -eq $m[$key]) { $m.Remove($key) } }
        $null = Manifest "no-uv-$name.json" $m
        $dir = Join-Path $work "refuse-no-uv-$name"
        Check ((Op 'export.textured_glb' @{ mesh = 'plain.glb'; manifest = "no-uv-$name.json" } @('--output-dir', $dir)) -eq 1 -and
            $ctx.LastErr -match 'TEXCOORD_0') "no-UV $name texture refused"
        Check (-not (Test-Path -LiteralPath $dir)) "no-UV $name wrote nothing"
    }
    Check ((Op 'export.textured_glb' $tSources @('--output-dir', $tDir)) -eq 1) 'textured existing output directory refused'

    # export.skinned_textured_glb: one SKM_ file with the skin and the materials, both verifications in the report.
    $kSources = @{ mesh = 'tube.glb'; skeleton = 'skeleton.json'; weights = 'weights.json'; manifest = 'materials.json' }
    $kHashes = @{}
    foreach ($file in @('tube.glb', 'plain.glb', 'skeleton.json', 'weights.json', 'weights-plain.json', 'materials.json',
            'tex/T_Tube_BC.png', 'tex/T_Tube_N.png', 'tex/T_Tube_ORM.png')) { $kHashes[$file] = Hash (Join-Path $ctx.Root $file) }
    $kDir = Join-Path $work 'export-skinned-textured'
    Check ((Op 'export.skinned_textured_glb' $kSources @('--output-dir', $kDir)) -eq 0) 'export.skinned_textured_glb passes'
    $k = Read-Json (Join-Path $kDir 'report.json')
    $kGlb = Join-Path $kDir 'SKM_Tube.glb'
    Check ((Test-Path -LiteralPath $kGlb) -and (@($k.files) -join ',') -eq 'SKM_Tube.glb' -and $k.glb_sha256 -eq (Hash $kGlb)) 'SKM_Tube.glb published and hashed'
    Check ($k.diagnostics_pass -and $k.verification.skin.ok -and $k.verification.materials.ok -and $k.sources_preserved -and
        @($k.verification.skin.mismatches).Count -eq 0 -and @($k.verification.materials.mismatches).Count -eq 0) 'both verifications ok, sources preserved'
    Check ($k.verification.skin.max_inverse_bind_error -le 1e-5 -and $k.verification.skin.max_rest_skin_error_m -le 1e-5 -and
        $k.summary.joints -eq 2 -and $k.summary.skin -eq 'SK_Tube' -and $k.summary.tangents -eq 'MikkTSpace') 'skin within tolerance; tangents with the normal map'
    Check ($k.source_files[0].sha256 -eq $kHashes['tube.glb'] -and $k.weights_source_files[0].sha256 -eq $kHashes['weights.json'] -and
        $k.skeleton_source_files[0].sha256 -eq $kHashes['skeleton.json'] -and $k.manifest_source_files[0].sha256 -eq $kHashes['materials.json']) 'source hashes reported'
    foreach ($binding in $k.bindings) {
        Check ($binding.sha256 -eq (Hash (Join-Path $tex $pngs[$binding.role]))) "skinned binding $($binding.role) hash equals its PNG"
    }
    Check (@($k.limitations | Where-Object { $_ -match 'NORMAL is generated' }).Count -eq 1) 'generated-normals limitation stated'
    $kGltf = Read-GlbJson $kGlb
    $kAttributes = $kGltf.meshes[0].primitives[0].attributes
    Check ($kAttributes.ContainsKey('JOINTS_0') -and $kAttributes.ContainsKey('WEIGHTS_0') -and $kAttributes.ContainsKey('TANGENT') -and
        $kAttributes.ContainsKey('TEXCOORD_0') -and $kGltf.skins.Count -eq 1 -and $kGltf.nodes[0].skin -eq 0) 'skin attributes in the file'
    $kMat = $kGltf.materials[0]
    Check ($kMat.name -eq 'MI_Tube' -and $kMat.occlusionTexture.index -eq $kMat.pbrMetallicRoughness.metallicRoughnessTexture.index -and
        $kMat.normalTexture.index -ge 0 -and @($kGltf.images).Count -eq 3) 'material and ORM dual binding in the same file'
    # Changed-image provenance: another base colour changes its reported hash and the GLB, nothing else.
    $tex2 = Join-Path $ctx.Root 'tex2'
    [IO.Directory]::CreateDirectory($tex2) | Out-Null
    Write-Png (Join-Path $tex2 'T_Tube_BC.png') 8 4 2 8 11
    $null = Manifest 'materials-bc2.json' (Material @{ base_color = 'tex2/T_Tube_BC.png' })
    $k2Dir = Join-Path $work 'export-skinned-textured-bc2'
    Check ((Op 'export.skinned_textured_glb' @{ mesh = 'tube.glb'; skeleton = 'skeleton.json'; weights = 'weights.json'; manifest = 'materials-bc2.json' } @('--output-dir', $k2Dir)) -eq 0) 'changed base colour passes'
    $k2 = Read-Json (Join-Path $k2Dir 'report.json')
    $bc1 = @($k.images | Where-Object { $_.role -eq 'base_color' })[0].sha256
    $bc2 = @($k2.images | Where-Object { $_.role -eq 'base_color' })[0].sha256
    Check ($bc2 -eq (Hash (Join-Path $tex2 'T_Tube_BC.png')) -and $bc2 -ne $bc1 -and $k2.glb_sha256 -ne $k.glb_sha256 -and
        (@($k2.images | Where-Object { $_.role -eq 'normal' })[0].sha256) -eq (@($k.images | Where-Object { $_.role -eq 'normal' })[0].sha256)) 'changed image provenance reported'
    # Refusals: wrong mesh hash, missing UV, domain-count mismatch and existing output write nothing and change no source.
    $twoDomains = [ordered]@{ schema = 'uzasset.material-manifest/1'; materials = @((Material), (Material @{ domain = 1; name = 'MI_Extra' })) }
    $null = Write-Json 'materials-two.json' $twoDomains
    $null = Manifest 'materials-bc-only.json' ([ordered]@{ domain = 0; name = 'MI_Plain'; base_color = 'tex/T_Tube_BC.png' })
    $kRefusals = [ordered]@{
        'mesh-hash' = @(@{ mesh = 'plain.glb'; skeleton = 'skeleton.json'; weights = 'weights.json'; manifest = 'materials.json' }, 'another mesh');
        'no-uv' = @(@{ mesh = 'plain.glb'; skeleton = 'skeleton.json'; weights = 'weights-plain.json'; manifest = 'materials-bc-only.json' }, 'TEXCOORD_0');
        'domains' = @(@{ mesh = 'tube.glb'; skeleton = 'skeleton.json'; weights = 'weights.json'; manifest = 'materials-two.json' }, 'material domains') }
    foreach ($name in $kRefusals.Keys) {
        $dir = Join-Path $work "refuse-skinned-textured-$name"
        Check ((Op 'export.skinned_textured_glb' $kRefusals[$name][0] @('--output-dir', $dir)) -eq 1 -and
            $ctx.LastErr -match $kRefusals[$name][1]) "skinned textured $name refused"
        Check (-not (Test-Path -LiteralPath $dir)) "skinned textured $name wrote nothing"
    }
    $kBefore = Hash $kGlb
    Check ((Op 'export.skinned_textured_glb' $kSources @('--output-dir', $kDir)) -eq 1 -and (Hash $kGlb) -eq $kBefore) 'skinned textured existing output refused, GLB unchanged'
    foreach ($file in $kHashes.Keys) { Check ((Hash (Join-Path $ctx.Root $file)) -eq $kHashes[$file]) "source $file unchanged" }

    # Job service: the same report and bytes.
    $server = Start-Service
    $entry = @((Request GET '/v1/operations').Json.operations | Where-Object { $_.name -eq 'export.skinned_glb' })[0]
    Check ((@($entry.source_kinds) -join ',') -eq 'glb,json,json' -and $entry.writes_outputs) 'registry declares export.skinned_glb'
    $accepted = Request POST '/v1/jobs' (Source-Body 'export.skinned_glb' 'export-1' $sources @{ tangents = $true })
    Check ($accepted.Status -eq 202) 'export job accepted'
    $done = Wait-Job $accepted.Json.id
    Check ($done.state -eq 'succeeded') 'export job succeeds'
    $jobReport = (Request GET "/v1/jobs/$($accepted.Json.id)/report").Json
    Check ((Comparable $jobReport) -ceq (Comparable $y)) 'job report equals the CLI report'
    $output = @($done.outputs | Where-Object { $_.name -eq 'SKM_Tube.glb' })[0]
    Check ($null -ne $output -and $output.sha256 -eq (Hash $yGlb)) 'job SKM_Tube.glb equals the CLI bytes'
    $bad = Request POST '/v1/jobs' (Source-Body 'export.skinned_glb' 'export-bad' $sources @{ z_up = $true })
    Check ((Wait-Job $bad.Json.id).state -eq 'failed') 'export job with a frame mismatch fails'
    $tEntry = @((Request GET '/v1/operations').Json.operations | Where-Object { $_.name -eq 'export.textured_glb' })[0]
    Check ((@($tEntry.source_kinds) -join ',') -eq 'glb,json' -and $tEntry.writes_outputs) 'registry declares export.textured_glb'
    $tAccepted = Request POST '/v1/jobs' (Source-Body 'export.textured_glb' 'textured-1' $tSources)
    Check ($tAccepted.Status -eq 202) 'textured job accepted'
    $tDone = Wait-Job $tAccepted.Json.id
    Check ($tDone.state -eq 'succeeded') 'textured job succeeds'
    $tJob = (Request GET "/v1/jobs/$($tAccepted.Json.id)/report").Json
    Check ((Comparable $tJob) -ceq (Comparable $t)) 'textured job report equals the CLI report'
    $tOut = @($tDone.outputs | Where-Object { $_.name -eq 'SM_Tube.glb' })[0]
    Check ($null -ne $tOut -and $tOut.sha256 -eq (Hash $tGlb)) 'job SM_Tube.glb equals the CLI bytes'
    $tBad = Request POST '/v1/jobs' (Source-Body 'export.textured_glb' 'textured-bad' @{ mesh = 'tube.glb'; manifest = 'refuse-escape.json' })
    Check ($tBad.Status -ge 400 -or (Wait-Job $tBad.Json.id).state -eq 'failed') 'textured job with an escaping image path refused'
    $kEntry = @((Request GET '/v1/operations').Json.operations | Where-Object { $_.name -eq 'export.skinned_textured_glb' })[0]
    Check ((@($kEntry.source_kinds) -join ',') -eq 'glb,json,json,json' -and $kEntry.writes_outputs) 'registry declares export.skinned_textured_glb'
    $kAccepted = Request POST '/v1/jobs' (Source-Body 'export.skinned_textured_glb' 'skinned-textured-1' $kSources)
    Check ($kAccepted.Status -eq 202) 'skinned textured job accepted'
    $kDone = Wait-Job $kAccepted.Json.id
    Check ($kDone.state -eq 'succeeded') 'skinned textured job succeeds'
    $kJob = (Request GET "/v1/jobs/$($kAccepted.Json.id)/report").Json
    Check ((Comparable $kJob) -ceq (Comparable $k)) 'skinned textured job report equals the CLI report'
    $kOut = @($kDone.outputs | Where-Object { $_.name -eq 'SKM_Tube.glb' })[0]
    Check ($null -ne $kOut -and $kOut.sha256 -eq (Hash $kGlb)) 'job SKM_Tube.glb equals the CLI bytes'
    Write-Output "Export operation checks passed: $($ctx.Count)"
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
